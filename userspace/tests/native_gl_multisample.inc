/* SPDX-License-Identifier: MIT */

typedef void (GL_APIENTRYP gl_multisample_storage_fn)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
typedef void (GL_APIENTRYP gl_framebuffer_blit_fn)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint,
                                                GLbitfield, GLenum);
typedef void (GL_APIENTRYP gl_clear_depth_fn)(double);
typedef void (GL_APIENTRYP gl_active_stencil_face_fn)(GLenum);
typedef void (GL_APIENTRYP gl_min_sample_shading_fn)(GLfloat);

enum { GL_RESOLVE_SIZE = 6, GL_PROTECTED_DEPTH_SLOT = 4 };
enum public_multisample_case {
    GL_SAMPLE_COVERAGE_DRAW, GL_SAMPLE_DITHER_DRAW, GL_SAMPLE_STENCIL_DRAW, GL_SAMPLE_CENTER_DRAW,
    GL_SAMPLE_TEXTURE_DRAW,
    GL_SAMPLE_RATE_DRAW, GLES_SAMPLE_RATE_DRAW, GLES_SAMPLE_INTERPOLATION_DRAW,
    GLES_SAMPLE_MINIMUM_ZERO_DRAW, GLES_SAMPLE_MINIMUM_HALF_DRAW,
    GLES_SAMPLE_POLYGON_OFFSET_DRAW, GLES_SAMPLE_DUAL_STAGE_DRAW,
    GLES_SAMPLE_DITHER_ON_DRAW, GLES_SAMPLE_DITHER_OFF_DRAW,
};

static bool public_gles_dither_case(enum public_multisample_case test)
{
    return test == GLES_SAMPLE_DITHER_ON_DRAW || test == GLES_SAMPLE_DITHER_OFF_DRAW;
}

static bool public_sample_dither_enabled(enum public_multisample_case test)
{
    return test == GL_SAMPLE_DITHER_DRAW || test == GLES_SAMPLE_DITHER_ON_DRAW;
}

static bool public_sample_minimum_case(enum public_multisample_case test)
{
    return test == GLES_SAMPLE_MINIMUM_ZERO_DRAW || test == GLES_SAMPLE_MINIMUM_HALF_DRAW;
}

static bool public_gles_sample_case(enum public_multisample_case test)
{
    return test == GLES_SAMPLE_RATE_DRAW || test == GLES_SAMPLE_INTERPOLATION_DRAW ||
           public_sample_minimum_case(test);
}

static bool public_gles_context_case(enum public_multisample_case test)
{
    return public_gles_sample_case(test) || public_gles_dither_case(test) || test == GLES_SAMPLE_POLYGON_OFFSET_DRAW ||
           test == GLES_SAMPLE_DUAL_STAGE_DRAW;
}

static bool public_sample_rate_case(enum public_multisample_case test)
{
    return test == GL_SAMPLE_RATE_DRAW || public_gles_sample_case(test);
}

static unsigned public_sample_count;
static enum public_multisample_case public_sample_case;
static bool public_sample_resolve;
static unsigned public_sample_images[5], public_resolve_source, public_resolve_destination;
static struct drm_opengpu_compute_uniform_view public_fragment_textures[2];
static const GLubyte public_color_texels[4][4] = {
    {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {0, 255, 255, 255},
};
static const GLushort public_depth_texels[] = {0, 65535, 0x8080, 0x4040};

/* Counterclockwise below the midline and clockwise above it. */
static const float gl_stencil_positions[] = {
    -1, -1, 0, 1,   1, -1, 0, 1,  -1,  0, 0, 1,
     1, -1, 0, 1,   1,  0, 0, 1,  -1,  0, 0, 1,
    -1,  0, 0, 1,  -1,  1, 0, 1,   1,  0, 0, 1,
     1,  0, 0, 1,  -1,  1, 0, 1,   1,  1, 0, 1,
};

/* The sides at window x=0.625 and x=2.625 separate center from quarter-sample coverage.
 * The sloped depth plane is z=0.25+x/8 in window coordinates. */
static const float gl_center_positions[] = {
    -0.6875f, -1, -0.34375f, 1,  0.3125f, -1, 0.15625f, 1,  -0.6875f, 1, -0.34375f, 1,
     0.3125f, -1,  0.15625f, 1,  0.3125f,  1, 0.15625f, 1,  -0.6875f, 1, -0.34375f, 1,
};

/* The left edge at x=5/8 excludes the low-X samples of the first column. */
static const float gl_interpolation_positions[] = {
    -0.6875f, -1, 0, 1,   1, -1, 0, 1,   -0.6875f, 1, 0, 1,
};

/* The triangle writes NDC z=0 (window depth 0.5), matching the depth
 * clear. LESS rejects equal depth unless the negative polygon offset lowers
 * it first. */
static const float gl_polygon_offset_positions[] = {
    -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
};

static const float *public_multisample_vertices(size_t *bytes)
{
    if (public_sample_case == GL_SAMPLE_STENCIL_DRAW) {
        *bytes = sizeof(gl_stencil_positions);
        return gl_stencil_positions;
    }
    if (public_sample_case == GL_SAMPLE_CENTER_DRAW) {
        *bytes = sizeof(gl_center_positions);
        return gl_center_positions;
    }
    if (public_sample_case == GLES_SAMPLE_INTERPOLATION_DRAW) {
        *bytes = sizeof(gl_interpolation_positions);
        return gl_interpolation_positions;
    }
    if (public_sample_case == GLES_SAMPLE_POLYGON_OFFSET_DRAW) {
        *bytes = sizeof(gl_polygon_offset_positions);
        return gl_polygon_offset_positions;
    }
    *bytes = sizeof(gl_positions);
    return gl_positions;
}

static int submit_public_multisample(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED);
    struct drm_opengpu_submit_native_binned *request = argument;
    const bool textured = public_sample_case == GL_SAMPLE_TEXTURE_DRAW && !public_sample_resolve;
    assert(request->version == (textured ? OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION :
                                  OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION) &&
           request->plan_count == !public_sample_resolve);
    if (textured) {
        const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
        assert(list && list->count == ARRAY_SIZE(public_fragment_textures) &&
               list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
        const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
        for (unsigned i = 0; i < list->count; ++i) {
            const struct drm_opengpu_joint_texture_binding *entry = &entries[i].binding;
            assert(entry->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && entry->unit == i &&
                entry->view.width == 2 && entry->view.height == 2 && entry->view.level_count == 1 &&
                entry->texels.handle && !entry->view.compare_enable);
            public_fragment_textures[i] = entry->texels;
        }
        assert(public_fragment_textures[0].handle != public_fragment_textures[1].handle);
    }
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
    const unsigned mode = public_sample_count == 4 ? 2 : public_sample_count - 1;
    assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE_WORD] == mode);
    const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)request->states;
    if (public_sample_resolve) {
        for (unsigned i = 0; i < request->resource_count; i++) {
            if (images[i].role == OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE) {
                assert(!public_resolve_source && !images[i].index && images[i].access == 1);
                assert(!images[i].offset && images[i].bytes == 128 + 16 * public_sample_count);
                public_resolve_source = images[i].gem_handle;
            } else if (images[i].role == OPENGPU_NATIVE_FRAME_RESOURCE_RESOLVE) {
                assert(!public_resolve_destination && !images[i].index && images[i].access == 2);
                const unsigned offset = public_gles_context_case(public_sample_case) ? 0 : 68;
                assert(images[i].offset == offset && images[i].bytes == 144);
                public_resolve_destination = images[i].gem_handle;
            }
        }
        const unsigned slot = public_sample_case == GLES_SAMPLE_DUAL_STAGE_DRAW ? 1 : 0;
        assert(public_resolve_source == public_sample_images[slot] && public_resolve_destination);
    } else {
        const bool center = public_sample_case == GL_SAMPLE_CENTER_DRAW;
        const bool rate = public_sample_rate_case(public_sample_case);
        const bool polygon_offset = public_sample_case == GLES_SAMPLE_POLYGON_OFFSET_DRAW;
        const unsigned raster_mask = center ? OPENGPU_NATIVE_SAMPLE_TRANSPORT_CENTER_COVERAGE_WORD :
            !textured && !rate && !polygon_offset && public_sample_count == 4 ? 0x1e : 0;
        assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_RASTERMASK_WORD] == raster_mask);
        assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_STENCILENABLE_WORD] ==
               (center || public_sample_case == GL_SAMPLE_STENCIL_DRAW));
        const bool dither = public_sample_dither_enabled(public_sample_case) &&
            sample_profile.limits.sample_words[0] == 0x47535307;
        const bool coverage = !center && !textured && !rate && !polygon_offset && public_sample_count > 1;
        assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_WORD] ==
               (dither ? (coverage ? 4u : 3u) : (coverage ? 2u : 1u)));
        if (rate) {
            const unsigned version = public_sample_case == GLES_SAMPLE_MINIMUM_ZERO_DRAW ?
                OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTROID_POINT_COORD :
                OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_SAMPLE;
            assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_WORD] == version);
            assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_SAMPLEMODE_WORD] == mode);
        }
        const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
        if (public_sample_case == GLES_SAMPLE_INTERPOLATION_DRAW) {
            assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_INTERPOLATIONPROGRAMVERSION_WORD] == 1);
            const struct drm_opengpu_native_program_view *program = &plan->draw.fragment_program;
            assert(program->handle && program->handle < ARRAY_SIZE(bos) &&
                   program->offset <= bos[program->handle].size &&
                   program->bytes <= bos[program->handle].size - program->offset &&
                   program->entry_offset < program->bytes && !(program->entry_offset % sizeof(uint32_t)) &&
                   !(program->bytes % sizeof(uint32_t)));
            unsigned modes = 0;
            for (unsigned i = program->entry_offset; i < program->bytes; i += sizeof(uint32_t)) {
                uint32_t instruction;
                memcpy(&instruction, bos[program->handle].data + program->offset + i, sizeof(instruction));
                if ((instruction & 0xfc00007fu) == 0x8800002bu)
                    modes |= 1u << ((instruction >> 12) & 7u);
            }
            if (modes != 0xf)
                fprintf(stderr, "Public GLES interpolation emitted selector mask %#x.\n", modes);
            assert(modes == 0xf);
        }
        if (rate && !public_sample_minimum_case(public_sample_case)) {
            const struct drm_opengpu_compute_uniform_view *defaults = &plan->draw.fragment_uniforms.defaults;
            /* The pinned Mesa linker puts the window-position transform in the first vec4. */
            const unsigned count_offset = 4 * sizeof(uint32_t);
            uint32_t samples;
            assert(defaults->handle && defaults->bytes >= count_offset + sizeof(samples) &&
                   defaults->offset + defaults->bytes <= bos[defaults->handle].size);
            memcpy(&samples, bos[defaults->handle].data + defaults->offset + count_offset, sizeof(samples));
            assert(samples == public_sample_count);
        }
        size_t vertex_bytes;
        public_multisample_vertices(&vertex_bytes);
        assert(!plan->draw.indices.handle && plan->draw.bindings[0].offset == GL_ATTRIBUTE_OFFSET &&
               plan->draw.bindings[0].bytes == vertex_bytes);
        sample_live_plan = plan->draw;
        for (unsigned i = 0; i < request->resource_count; i++) {
            if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
                continue;
            assert(images[i].index < ARRAY_SIZE(public_sample_images) && images[i].access == 3 &&
                   !public_sample_images[images[i].index]);
            public_sample_images[images[i].index] = images[i].gem_handle;
        }
        for (unsigned i = 0; i < ARRAY_SIZE(public_sample_images); i++)
            assert(public_sample_images[i]);
    }
    assert(!native_kernel_syncobj_register(session, request->out_syncobj));
    int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    sample_expected.submits++;
    return 0;
}

static int wait_public_multisample(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    if (public_sample_resolve)
        native_sample_gl_resolve_live(session, sample_live_directory,
                                      public_resolve_source, public_resolve_destination);
    else {
        if (public_sample_case == GL_SAMPLE_TEXTURE_DRAW)
            native_sample_gl_textures_live(session, sample_live_directory,
                public_fragment_textures, ARRAY_SIZE(public_fragment_textures));
        native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, 1,
                                     public_sample_images, ARRAY_SIZE(public_sample_images),
                                     !public_sample_rate_case(public_sample_case) || public_sample_count > 1);
    }
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    sample_expected.waits++;
    return 0;
}

static GLuint new_sample_renderbuffer(gl_multisample_storage_fn storage, GLenum format, unsigned samples,
                                      unsigned width, unsigned height)
{
    GLuint renderbuffer;
    glGenRenderbuffers(1, &renderbuffer);
    glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    if (samples > 1)
        storage(GL_RENDERBUFFER, samples, format, width, height);
    else
        glRenderbufferStorage(GL_RENDERBUFFER, format, width, height);
    GLint actual;
    glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &actual);
    assert(glGetError() == GL_NO_ERROR && actual == (samples > 1 ? (GLint)samples : 0));
    return renderbuffer;
}

static void public_stencil_setup(void)
{
    gl_clear_depth_fn clear_depth = (gl_clear_depth_fn)_glapi_get_proc_address("glClearDepth");
    gl_active_stencil_face_fn active_face =
        (gl_active_stencil_face_fn)_glapi_get_proc_address("glActiveStencilFaceEXT");
    assert(clear_depth && active_face);

    /* Column 0 is discarded. Columns 1, 2 and 3 then exercise stencil
     * failure, depth failure and passage of both tests, respectively. */
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 0, 1, HEIGHT);
    glClearStencil(0x41);
    glClear(GL_STENCIL_BUFFER_BIT);
    glScissor(2, 0, 1, HEIGHT);
    clear_depth(0.25);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);

    glEnable(GL_STENCIL_TEST);
    glEnable(GL_STENCIL_TEST_TWO_SIDE_EXT);
    active_face(GL_BACK);
    glStencilFunc(GL_NOTEQUAL, 0xb1, 0x07);
    glStencilOp(GL_INVERT, GL_ZERO, GL_REPLACE);
    glStencilMask(0xf0);
    active_face(GL_FRONT);
    glStencilFunc(GL_EQUAL, 0xda, 0x0b);
    glStencilOp(GL_REPLACE, GL_INCR_WRAP, GL_INVERT);
    glStencilMask(0x0f);
    assert(glGetError() == GL_NO_ERROR);
}

static void public_coverage_draw(void)
{
    const bool center = public_sample_case == GL_SAMPLE_CENTER_DRAW;
    const bool textured = public_sample_case == GL_SAMPLE_TEXTURE_DRAW;
    const bool interpolation = public_sample_case == GLES_SAMPLE_INTERPOLATION_DRAW;
    const bool gles = public_gles_context_case(public_sample_case);
    const bool rate = public_sample_rate_case(public_sample_case);
    const bool polygon_offset = public_sample_case == GLES_SAMPLE_POLYGON_OFFSET_DRAW;
    const bool coverage = !textured && !rate && !polygon_offset;
    const char *vertex = interpolation ?
        "#version 300 es\n#extension GL_OES_shader_multisample_interpolation : require\n"
        "in vec4 a0; out vec4 centerValue; sample out vec4 sampleValue; centroid out vec4 centroidValue;"
        "void main(){gl_Position=a0;vec4 v=(a0+vec4(1.0,1.0,0.0,0.0))*0.25;"
        "centerValue=v;sampleValue=v;centroidValue=v;}" :
                         gles ? "#version 300 es\nin vec4 a0; void main(){gl_Position=a0;}" :
                         rate ? "#version 130\nin vec4 a0; void main(){gl_Position=a0;}" :
                                 "attribute vec4 a0; void main(){gl_Position=a0;}";
    const char *fragment = interpolation ?
        "#version 300 es\n#extension GL_OES_sample_variables : require\n"
        "#extension GL_OES_shader_multisample_interpolation : require\n"
        "precision highp float; precision highp int;"
        "in vec4 centerValue; sample in vec4 sampleValue; centroid in vec4 centroidValue;"
        "layout(location=0) out vec4 c0;layout(location=1) out vec4 c1;"
        "layout(location=2) out vec4 c2;layout(location=3) out vec4 c3;"
        "void main(){"
        "int selected=gl_SampleID ^ (gl_NumSamples-1);"
        "vec2 offset=vec2(0.0,gl_SamplePosition.y*0.5-0.1875);"
        "c0=vec4(centerValue.x,sampleValue.x,centroidValue.x,1.0);"
        "c1=vec4(interpolateAtCentroid(centerValue).x,interpolateAtSample(centerValue,selected).x,"
        "interpolateAtOffset(centroidValue,offset).y,1.0);"
        "c2=vec4(gl_SamplePosition,float(gl_SampleID+gl_NumSamples)*0.125,float(gl_SampleMaskIn[0])*0.0625);"
        "c3=vec4(centerValue.y,sampleValue.y,centroidValue.y,1.0);"
        "gl_SampleMask[0]=gl_SampleMaskIn[0]&11;}" : public_sample_minimum_case(public_sample_case) ?
        "#version 300 es\nprecision highp float;\n"
        "layout(location=0) out vec4 c0;layout(location=1) out vec4 c1;"
        "layout(location=2) out vec4 c2;layout(location=3) out vec4 c3;"
        "void main(){vec2 p=gl_FragCoord.xy*0.25;vec4 c=vec4(p*p,0.25,1.0);"
        "c0=c;c1=c.zxyw;c2=c.yzxw;c3=c.wxyz;}" :
        polygon_offset ?
        "#version 300 es\nprecision highp float;\n"
        "layout(location=0) out vec4 c0;layout(location=1) out vec4 c1;"
        "layout(location=2) out vec4 c2;layout(location=3) out vec4 c3;"
        "void main(){c0=vec4(1.0,0.0,0.0,1.0);c1=vec4(0.0,1.0,0.0,1.0);"
        "c2=vec4(0.0,0.0,1.0,1.0);c3=vec4(1.0,1.0,1.0,1.0);}" :
        public_gles_dither_case(public_sample_case) ?
        "#version 300 es\nprecision highp float;\n"
        "layout(location=0) out vec4 c0;layout(location=1) out vec4 c1;"
        "layout(location=2) out vec4 c2;layout(location=3) out vec4 c3;"
        "void main(){if(gl_FragCoord.x<1.0) discard;"
        "vec4 v=vec4(0.24609375,0.5,0.75,0.75);"
        "c0=v;c1=v.gbra;c2=v.brga;c3=v.abrg;}" :
        gles ?
        "#version 300 es\n#extension GL_OES_sample_variables : require\nprecision highp float;\n"
        "layout(location=0) out vec4 c0;layout(location=1) out vec4 c1;"
        "layout(location=2) out vec4 c2;layout(location=3) out vec4 c3;"
        "void main(){vec4 c=vec4(gl_SamplePosition,float(gl_SampleID+gl_NumSamples)*0.125,1.0);"
        "gl_SampleMask[0]=gl_SampleMaskIn[0]&5;"
        "c0=c;c1=c.zxyw;c2=c.yzxw;c3=c.wxyz;}" : rate ?
        "#version 130\n#extension GL_ARB_sample_shading : require\n"
        "void main(){vec4 c=vec4(gl_SamplePosition,float(gl_SampleID+gl_NumSamples)*0.125,1.0);"
        "gl_SampleMask[0]=5;"
        "gl_FragData[0]=c;gl_FragData[1]=c.zxyw;gl_FragData[2]=c.yzxw;gl_FragData[3]=c.wxyz;}" :
        textured ?
        "uniform sampler2D colorImage, depthImage;"
        "void main(){vec2 p=gl_FragCoord.xy*0.25;"
        "vec4 c=texture2D(colorImage,p);float d=texture2D(depthImage,p).r;"
        "gl_FragData[0]=c;gl_FragData[1]=vec4(d,d,d,1.0);"
        "gl_FragData[2]=vec4(c.bgr,1.0);gl_FragData[3]=vec4(d,c.r,c.g,1.0);}" : center ?
        "void main(){"
        "if(gl_FragCoord.y<1.0) discard;"
        "gl_FragData[0]=vec4(gl_FragCoord.x*0.25,0.0,0.0,0.25);gl_FragData[1]=vec4(0.0,1.0,0.0,0.25);"
        "gl_FragData[2]=vec4(0.0,0.0,1.0,0.5);gl_FragData[3]=vec4(1.0,1.0,1.0,1.0);}" :
        "void main(){"
        "if(gl_FragCoord.x<1.0) discard;"
        "gl_FragData[0]=vec4(1.0,0.0,0.0,0.75);gl_FragData[1]=vec4(0.0,1.0,0.0,0.25);"
        "gl_FragData[2]=vec4(0.0,0.0,1.0,0.5);gl_FragData[3]=vec4(1.0,1.0,1.0,1.0);}";
    GLuint program = link_gl_program(vertex, fragment, 1, NULL);
    glUseProgram(program);
    GLuint textures[2];
    if (textured) {
        glGenTextures(ARRAY_SIZE(textures), textures);
        for (unsigned i = 0; i < ARRAY_SIZE(textures); ++i) {
            const GLint unit = i ? 5 : 3;
            glActiveTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glUniform1i(glGetUniformLocation(program, i ? "depthImage" : "colorImage"), unit);
        }
        glActiveTexture(GL_TEXTURE3);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, public_color_texels);
        glActiveTexture(GL_TEXTURE5);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, 2, 2, 0,
                     GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, public_depth_texels);
        assert(glGetError() == GL_NO_ERROR);
    }
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    size_t bytes;
    const float *positions = public_multisample_vertices(&bytes);
    float data[GL_ATTRIBUTE_OFFSET / sizeof(float) + ARRAY_SIZE(gl_stencil_positions)] = {0};
    memcpy(data + GL_ATTRIBUTE_OFFSET / sizeof(float), positions, bytes);
    glBufferData(GL_ARRAY_BUFFER, GL_ATTRIBUTE_OFFSET + bytes, data, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)GL_ATTRIBUTE_OFFSET);
    glEnableVertexAttribArray(0);

    if (!gles)
        glEnable(GL_MULTISAMPLE_EXT);
    if (coverage) {
        glEnable(GL_SAMPLE_COVERAGE);
        glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    }
    if (interpolation) {
        /* The shader's sample inputs select sample execution while its
         * ordinary varyings keep the default center location. */
        assert(!glIsEnabled(GL_SAMPLE_SHADING_OES));
    } else if (rate) {
        gl_min_sample_shading_fn minimum =
            (gl_min_sample_shading_fn)_glapi_get_proc_address(gles ? "glMinSampleShadingOES" :
                                                                    "glMinSampleShadingARB");
        assert(minimum);
        glEnable(GL_SAMPLE_SHADING_OES);
        const GLfloat fraction = public_sample_case == GLES_SAMPLE_MINIMUM_ZERO_DRAW ? 0.0f :
            public_sample_case == GLES_SAMPLE_MINIMUM_HALF_DRAW ? 0.5f : 1.0f;
        minimum(fraction);
        GLfloat actual;
        glGetFloatv(GL_MIN_SAMPLE_SHADING_VALUE_OES, &actual);
        assert(glGetError() == GL_NO_ERROR && glIsEnabled(GL_SAMPLE_SHADING_OES) && actual == fraction);
    }
    glSampleCoverage(center ? 0.0f : 0.25f, center ? GL_FALSE : GL_TRUE);
    if (center) {
        glDisable(GL_MULTISAMPLE_EXT);
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_ALWAYS, 0, 0xff);
        glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
        glDepthFunc(GL_ALWAYS);
        GLint samples;
        glGetIntegerv(GL_SAMPLES, &samples);
        assert(!glIsEnabled(GL_MULTISAMPLE_EXT) && samples == (GLint)public_sample_count);
    }
    GLfloat fraction;
    GLboolean invert;
    glGetFloatv(GL_SAMPLE_COVERAGE_VALUE, &fraction);
    glGetBooleanv(GL_SAMPLE_COVERAGE_INVERT, &invert);
    assert(fraction == (center ? 0.0f : 0.25f) && invert == (center ? GL_FALSE : GL_TRUE) &&
           glIsEnabled(GL_SAMPLE_COVERAGE) == coverage && glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE) == coverage);
    glDisable(GL_DITHER);
    if (public_sample_dither_enabled(public_sample_case))
        glEnable(GL_DITHER);
    assert(glIsEnabled(GL_DITHER) == public_sample_dither_enabled(public_sample_case));
    glEnable(GL_DEPTH_TEST);
    if (polygon_offset) {
        glDepthMask(GL_FALSE);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-1.0f, -1.0f);
    }
    glViewport(0, 0, WIDTH, HEIGHT);
    glDrawArrays(GL_TRIANGLES, 0, bytes / (4 * sizeof(float)));
    glFinish();
    assert(glGetError() == GL_NO_ERROR);
    if (textured)
        glDeleteTextures(ARRAY_SIZE(textures), textures);
    glDeleteBuffers(1, &buffer);
    glUseProgram(0);
    glDeleteProgram(program);
}

static void public_interpolation_readback(unsigned x, unsigned y, GLubyte pixel[4])
{
    /* Positions in eighths of a pixel. The right edge joins (32,0) to (5,32). */
    static const unsigned positions[3][4][2] = {
        {{4, 4}}, {{2, 2}, {6, 6}}, {{2, 2}, {6, 2}, {2, 6}, {6, 6}},
    };
    const unsigned mode = public_sample_count == 4 ? 2 : public_sample_count - 1;
    unsigned coverage = 0, centroid_x = 0;
    for (unsigned i = 0; i < public_sample_count; ++i) {
        const unsigned sx = 8 * x + positions[mode][i][0];
        const unsigned sy = 8 * y + positions[mode][i][1];
        if (sx > 5 && 32 * (sx - 5) + 27 * sy < 864) {
            if (!coverage)
                centroid_x = sx;
            coverage |= 1u << i;
        }
    }
    unsigned sums[4] = {0};
    for (unsigned i = 0; i < public_sample_count; ++i) {
        if (!(coverage & 11u & (1u << i)))
            continue;
        const unsigned coords[] = {8 * x + 4, 8 * x + positions[mode][i][0], centroid_x};
        for (unsigned c = 0; c < ARRAY_SIZE(coords); ++c)
            sums[c] += (coords[c] * 255 + 32) / 64;
        sums[3] += 255;
    }
    for (unsigned c = 0; c < ARRAY_SIZE(sums); ++c)
        pixel[c] = (sums[c] + public_sample_count / 2) / public_sample_count;
}

static void read_public_single_sample(void)
{
    GLubyte pixels[WIDTH * HEIGHT][4];
    glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    assert(glGetError() == GL_NO_ERROR);
    for (unsigned i = 0; i < ARRAY_SIZE(pixels); ++i) {
        GLubyte expected[] = {128, 128, 32, 255};
        if (public_sample_case == GLES_SAMPLE_INTERPOLATION_DRAW)
            public_interpolation_readback(i % WIDTH, i / WIDTH, expected);
        assert(!memcmp(pixels[i], expected, sizeof(expected)));
    }
}

static void public_minimum_readback(unsigned x, unsigned y, GLubyte pixel[4])
{
    const bool per_sample = public_sample_case == GLES_SAMPLE_MINIMUM_HALF_DRAW;
    const unsigned origin[] = {4 * x, 4 * y};
    for (unsigned i = 0; i < ARRAY_SIZE(origin); ++i) {
        /* The shader squares the window position divided by four. Use
         * sixteenths to evaluate its two X or Y sample locations exactly. */
        const unsigned low = origin[i] + (per_sample ? 1 : 2);
        const unsigned high = origin[i] + (per_sample ? 3 : 2);
        const unsigned a = (low * low * 255 + 128) / 256;
        const unsigned b = (high * high * 255 + 128) / 256;
        pixel[i] = (a + b + 1) / 2;
    }
    pixel[2] = 64;
    pixel[3] = 255;
}

static void resolve_public_samples(GLuint framebuffer, bool gles)
{
    gl_framebuffer_blit_fn blit = (gl_framebuffer_blit_fn)_glapi_get_proc_address(gles ?
        "glBlitFramebuffer" : "glBlitFramebufferEXT");
    assert(blit);
    GLuint destination;
    glGenFramebuffers(1, &destination);
    glBindFramebuffer(GL_FRAMEBUFFER, destination);
    GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, GL_RESOLVE_SIZE, GL_RESOLVE_SIZE);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    glEnable(GL_SCISSOR_TEST);
    /* GLES requires identical rectangles when resolving a multisample source. */
    const unsigned origin = gles ? 0 : 1;
    glScissor(origin, origin, WIDTH, HEIGHT - 1);
    blit(0, 0, WIDTH, HEIGHT, origin, origin, WIDTH + origin, HEIGHT + origin,
         GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glDisable(GL_SCISSOR_TEST);
    glFinish();
    assert(glGetError() == GL_NO_ERROR);
    if (sample_live_directory) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, destination);
        GLubyte pixels[GL_RESOLVE_SIZE * GL_RESOLVE_SIZE][4];
        const GLubyte untouched[] = {0, 255, 0, 255}, dark[] = {0, 0, 0, 0}, covered[] = {128, 0, 0, 96};
        const GLubyte polygon_covered[] = {255, 0, 0, 255};
        const GLubyte sample_rate_colors[][4] = {{32, 32, 32, 128}, {32, 64, 80, 128}};
        const GLubyte center_colors[][4] = {{96, 0, 0, 64}, {159, 0, 0, 64}};
        glReadPixels(0, 0, GL_RESOLVE_SIZE, GL_RESOLVE_SIZE, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < GL_RESOLVE_SIZE; y++)
            for (unsigned x = 0; x < GL_RESOLVE_SIZE; x++) {
                const unsigned first_covered_column = public_sample_case == GL_SAMPLE_STENCIL_DRAW ? WIDTH : 2;
                const GLubyte *expected = untouched;
                GLubyte computed[4];
                if (x >= origin && x < origin + WIDTH && y >= origin && y < origin + HEIGHT - 1) {
                    if (public_sample_case == GL_SAMPLE_CENTER_DRAW)
                        expected = (x == 2 || x == 3) && y > 1 ? center_colors[x - 2] : dark;
                    else if (public_sample_case == GL_SAMPLE_TEXTURE_DRAW)
                        expected = public_color_texels[((y - 1) / 2) * 2 + (x - 1) / 2];
                    else if (public_sample_case == GLES_SAMPLE_DUAL_STAGE_DRAW) {
                        /* Color 1 subtracts the destination and preserves green and alpha.
                         * Two covered samples (186,64,85,9) and two clear samples. */
                        static const GLubyte clear[] = {32, 64, 72, 9}, mixed[] = {109, 64, 79, 9};
                        expected = x == 0 && (y == 1 || y == 2) ? mixed : clear;
                    } else if (public_gles_dither_case(public_sample_case)) {
                        /* Red is 63/256. Bayer ranks 0..3 produce 62, the rest
                         * 63. Two of four samples survive coverage in columns 1..3. */
                        const bool low = public_sample_dither_enabled(public_sample_case) && x == 2 && !(y & 1);
                        const GLubyte resolved[] = {low ? 31 : 32, 64, 96, 96};
                        memcpy(computed, resolved, sizeof(computed));
                        expected = x ? computed : dark;
                    } else if (public_sample_case == GLES_SAMPLE_INTERPOLATION_DRAW) {
                        public_interpolation_readback(x - origin, y - origin, computed);
                        expected = computed;
                    } else if (public_sample_minimum_case(public_sample_case)) {
                        public_minimum_readback(x - origin, y - origin, computed);
                        expected = computed;
                    } else if (public_sample_rate_case(public_sample_case))
                        expected = sample_rate_colors[public_sample_count == 4];
                    else if (public_sample_case == GLES_SAMPLE_POLYGON_OFFSET_DRAW)
                        expected = polygon_covered;
                    else
                        expected = x < first_covered_column ? dark : covered;
                }
                assert(!memcmp(pixels[y * GL_RESOLVE_SIZE + x], expected, sizeof(dark)));
            }
    }
    glDeleteFramebuffers(1, &destination);
    glDeleteRenderbuffers(1, &color);
}

struct sample_extension_case {
    gl_api api;
    int glsl, essl, sample_shading;
    bool arb_sample_shading, gpu_shader5, oes_bundle;
};
static const struct sample_extension_case *sample_extension_case;
static int (*sample_original_get_param)(struct pipe_screen *, enum pipe_cap);

static int sample_extension_get_param(struct pipe_screen *screen, enum pipe_cap cap)
{
    switch (cap) {
    case PIPE_CAP_GLSL_FEATURE_LEVEL:
    case PIPE_CAP_GLSL_FEATURE_LEVEL_COMPATIBILITY:
        return sample_extension_case->glsl;
    case PIPE_CAP_ESSL_FEATURE_LEVEL:
        return sample_extension_case->essl;
    case PIPE_CAP_SAMPLE_SHADING:
        return sample_extension_case->sample_shading;
    default:
        return sample_original_get_param(screen, cap);
    }
}

static int sample_context_get_param(struct pipe_screen *screen, enum pipe_cap cap)
{
    if (cap == PIPE_CAP_TEXTURE_SHADOW_MAP || cap == PIPE_CAP_MAX_RENDER_TARGETS ||
        cap == PIPE_CAP_OCCLUSION_QUERY)
        return 1;
    return sample_extension_get_param(screen, cap);
}

static void check_desktop_sample_context(struct pipe_screen *screen, unsigned major,
    const char *version_prefix, bool shadow, bool counted_query)
{
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_DEFAULT, .major = major};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    const char *version = (const char *)glGetString(GL_VERSION);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(version && !strncmp(version, version_prefix, strlen(version_prefix)));
    assert(!strcmp((const char *)glGetString(GL_SHADING_LANGUAGE_VERSION), "1.20"));
    assert(extensions && !!strstr(extensions, "GL_ARB_shadow ") == shadow &&
        !!strstr(extensions, "GL_ARB_occlusion_query ") == counted_query &&
        !strstr(extensions, "GL_ARB_sample_shading "));
    assert(st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    manager.destroy(&manager);
}

static int public_sample_extension_preflight(const char *path)
{
    sample_preflight_load(path);
    struct pipe_screen *screen = sample_preflight_screen();
    const int sample_bundle = screen->get_param(screen, PIPE_CAP_SAMPLE_SHADING);
    assert(sample_bundle == OPENGPU_MESA_SAMPLE_SHADING_WITH_INTERPOLATION);
    const bool shadow = screen->get_param(screen, PIPE_CAP_TEXTURE_SHADOW_MAP);
    check_desktop_sample_context(screen, 1, shadow ? "1.4 " : "1.3 ", shadow, false);
    const struct sample_extension_case cases[] = {
        {API_OPENGL_COMPAT, 120, 100, sample_bundle, false, false, false},
        {API_OPENGL_COMPAT, 130, 100, sample_bundle, true,  false, false},
        {API_OPENGLES2,     120, 100, sample_bundle, false, false, false},
        {API_OPENGLES2,     120, 300, sample_bundle, true,  false, true},
        {API_OPENGLES2,     120, 300, 0,             false, false, false},
        {API_OPENGLES2,     120, 300, 1,             true,  false, false},
        {API_OPENGLES2,     120, 320, 1,             true,  true,  true},
    };
    sample_original_get_param = screen->get_param;
    screen->get_param = sample_extension_get_param;
    for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
        const struct sample_extension_case *expected = &cases[i];
        struct gl_constants constants = {0};
        struct gl_extensions extensions = {0};
        struct st_config_options options = {0};
        sample_extension_case = expected;
        st_init_limits(screen, &constants, &extensions, expected->api);
        st_init_extensions(screen, &constants, &extensions, &options, expected->api);
        assert(extensions.ARB_sample_shading == expected->arb_sample_shading);
        assert(extensions.ARB_gpu_shader5 == expected->gpu_shader5);
        assert(extensions.OES_sample_variables == expected->oes_bundle);
    }
    /* One render target keeps the modeled context on GL 2.x and GLSL 1.20. */
    sample_extension_case = &cases[1];
    screen->get_param = sample_context_get_param;
    check_desktop_sample_context(screen, 2, "2.", true, true);
    screen->get_param = sample_original_get_param;
    screen->destroy(screen);
    native_kernel_profile_destroy(profile);
    no_leaks();
    puts("Mesa sample extension selection and negotiated desktop GLSL limits passed.");
    return 0;
}

static int public_gl_multisample(int argc, char **argv, enum public_multisample_case test)
{
    assert(argc >= 2 && argc <= 4 && !getenv("MESA_GL_VERSION_OVERRIDE") &&
           !getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_GLSL_VERSION_OVERRIDE") &&
           !getenv("MESA_EXTENSION_OVERRIDE"));
    const bool minimum = public_sample_minimum_case(test);
    assert(minimum || !strcmp(argv[1], "1") || !strcmp(argv[1], "2") || !strcmp(argv[1], "4"));
    public_sample_count = minimum ? 4 : argv[1][0] - '0';
    public_sample_case = test;
    const bool center = test == GL_SAMPLE_CENTER_DRAW;
    const bool gles = public_gles_context_case(test);
    const bool rate = public_sample_rate_case(test);
    const bool polygon_offset = test == GLES_SAMPLE_POLYGON_OFFSET_DRAW;
    assert(!gles || argc >= 3);
    assert(test != GL_SAMPLE_TEXTURE_DRAW || (argc >= 3 && public_sample_count == 4));
    assert(center ? argc >= 3 && public_sample_count > 1 :
           rate || polygon_offset || argc < 4 || public_sample_count == 4);
    if (argc >= 3) {
        sample_preflight_load(argv[2]);
        assert(!center || opengpu_native_sample_center_coverage(&sample_profile.limits));
        assert(!public_gles_dither_case(test) || (public_sample_count == 4 &&
               opengpu_native_sample_ordered_dither(&sample_profile.limits)));
    }
    if (argc == 4)
        sample_live_directory = argv[3];
    struct pipe_screen *screen = sample_preflight_screen();
    assert(screen && (!!opengpu_screen_sample_runtime(screen) == (argc >= 3)));
    assert(!!screen->get_param(screen, PIPE_CAP_DITHERING) ==
           (argc >= 3 && sample_profile.limits.sample_words[0] == 0x47535307));
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {
        .profile = gles ? ST_PROFILE_OPENGL_ES2 : ST_PROFILE_DEFAULT, .major = gles ? 2 : 1,
    };
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    assert(ext && (gles || !!strstr(ext, "GL_EXT_framebuffer_multisample ") == (argc >= 3)));
    const char *glsl = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
    unsigned glsl_major = 0, glsl_minor = 0;
    const char *version_format = gles ? "OpenGL ES GLSL ES %u.%u" : "%u.%u";
    assert(glsl && sscanf(glsl, version_format, &glsl_major, &glsl_minor) == 2);
    const bool sample_glsl = gles ? glsl_major >= 3 :
        glsl_major > 1 || (glsl_major == 1 && glsl_minor >= 30);
    assert(!public_gles_dither_case(test) || sample_glsl);
    const bool native_sample_shading = argc >= 3 && opengpu_native_sample_center_coverage(&sample_profile.limits);
    assert(screen->get_param(screen, PIPE_CAP_FORCE_PERSAMPLE_INTERP) == native_sample_shading);
    const bool sample_shading = sample_glsl && native_sample_shading;
    if (!gles)
        assert(!!strstr(ext, "GL_ARB_sample_shading ") == sample_shading);
    const bool sample_extensions = !gles ||
        (strstr(ext, "GL_OES_sample_shading ") && strstr(ext, "GL_OES_sample_variables ") &&
         strstr(ext, "GL_OES_shader_multisample_interpolation "));
    const bool sample_rate_available = !rate || argc < 3 || (sample_shading && sample_extensions);
    if (gles && !sample_rate_available)
        fprintf(stderr, "Default GLES reports %s and %s. Stream-output buffers %d.\n",
                (const char *)glGetString(GL_VERSION), glsl,
                screen->get_param(screen, PIPE_CAP_MAX_STREAM_OUTPUT_BUFFERS));
    if (test == GL_SAMPLE_STENCIL_DRAW)
        assert(strstr(ext, "GL_EXT_stencil_two_side ") && strstr(ext, "GL_EXT_stencil_wrap "));
    if (argc >= 3 && sample_rate_available) {
        session = sample_preflight_open_session(opengpu_gallium_context_id(context->pipe));
        assert(session);
        native_original_allocate = allocate;
        native_original_close = close_original;
        native_original_refcount = references;
        resource_ioctl = submit_public_multisample;
        native_sync_wait = wait_public_multisample;

        gl_multisample_storage_fn storage =
            (gl_multisample_storage_fn)_glapi_get_proc_address(gles ? "glRenderbufferStorageMultisample" :
                                                                    "glRenderbufferStorageMultisampleEXT");
        assert(storage);
        GLint max_samples;
        glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
        assert(max_samples == 4);
        GLuint framebuffer, images[GL_COLOR_TARGETS + 1];
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        for (unsigned slot = 0; slot < GL_COLOR_TARGETS; slot++) {
            images[slot] = new_sample_renderbuffer(storage, GL_RGBA8, public_sample_count, WIDTH, HEIGHT);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + slot, GL_RENDERBUFFER, images[slot]);
        }
        images[GL_PROTECTED_DEPTH_SLOT] =
            new_sample_renderbuffer(storage, GL_DEPTH24_STENCIL8, public_sample_count, WIDTH, HEIGHT);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER,
                                  images[GL_PROTECTED_DEPTH_SLOT]);
        PFNGLDRAWBUFFERSEXTPROC draw_buffers =
            (PFNGLDRAWBUFFERSEXTPROC)_glapi_get_proc_address("glDrawBuffers");
        const GLenum targets[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1,
                                 GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
        assert(draw_buffers);
        draw_buffers(GL_COLOR_TARGETS, targets);
        if (public_sample_count > 1) {
            GLuint single = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, HEIGHT);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_RENDERBUFFER, single);
            assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_INCOMPLETE_MULTISAMPLE);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT3, GL_RENDERBUFFER, images[3]);
            glDeleteRenderbuffers(1, &single);
        }
        assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        GLint sample_buffers, samples;
        glGetIntegerv(GL_SAMPLE_BUFFERS, &sample_buffers);
        glGetIntegerv(GL_SAMPLES, &samples);
        assert(glGetError() == GL_NO_ERROR && sample_buffers == (public_sample_count > 1) &&
               samples == (public_sample_count > 1 ? (GLint)public_sample_count : 0));
        glClearColor(0, 0, 0, 0);
        glClearStencil(0x5a);
        if (polygon_offset)
            glClearDepthf(0.5f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        if (test == GL_SAMPLE_STENCIL_DRAW)
            public_stencil_setup();
        public_coverage_draw();
        assert(sample_expected.submits == 1 && sample_expected.waits == 1);
        if (public_sample_count == 4 || center || polygon_offset || (rate && public_sample_count == 2)) {
            public_sample_resolve = true;
            resolve_public_samples(framebuffer, gles);
            assert(sample_expected.submits == 2 && sample_expected.waits == 2);
        } else if (rate && sample_live_directory)
            read_public_single_sample();
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteRenderbuffers(ARRAY_SIZE(images), images);
        assert(glGetError() == GL_NO_ERROR);
    }
    assert(st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    manager.destroy(&manager);
    screen->destroy(screen);
    if (session) {
        for (unsigned h = 1; h < next_bo; h++)
            if (bos[h].native_owned)
                maybe_free(h);
        assert(!native_kernel_session_destroy(session));
    }
    native_kernel_profile_destroy(profile);
    no_leaks();
    if (!sample_rate_available) {
        if (gles)
            fputs("GLES sample-rate qualification requires ESSL 3.00 and all three OES sample extensions.\n",
                  stderr);
        else
            fprintf(stderr, "GL_ARB_sample_shading qualification requires GLSL 1.30 and GSS6. Mesa reports %u.%02u.\n",
                    glsl_major, glsl_minor);
        return 2;
    }
    const char *api = gles ? "OpenGL ES" : "OpenGL";
    if (sample_live_directory && rate && public_sample_count == 1)
        printf("Public %s 1x sample-rate draw completed with device readback.\n", api);
    else if (sample_live_directory)
        printf("Public %s %ux draw and resolve completed with device readback.\n", api, public_sample_count);
    else if (argc >= 3)
        printf("Public %s %ux sample state and original submission passed modeled retirement.\n",
               api, public_sample_count);
    else
        puts("The legacy OpenGL context omitted the multisample renderbuffer extension.");
    return 0;
}

enum public_depth_case { GL_SAMPLE_D16, GL_SAMPLE_D24, GL_SAMPLE_D32F, GL_SAMPLE_D32FS8 };
struct public_depth_layout {
    const char *name;
    GLenum internal_format, pixel_format, pixel_type;
    unsigned bytes, attachment_format, sampler_format;
    uint64_t base, mip, depth_mask, stencil_mask;
};
static const struct public_depth_layout public_depth_formats[] = {
    [GL_SAMPLE_D16] = {"D16", GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT,
        2, 1, OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16, 0x2468, 0x1357, 0xffff, 0},
    [GL_SAMPLE_D24] = {"D24", GL_DEPTH_COMPONENT24_OES, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT,
        4, 2, OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT24, 0x55555555, 0x33333333, 0xffffff00, 0},
    [GL_SAMPLE_D32F] = {"D32F", GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT,
        4, 3, OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT32F, 0x3ec00000, 0x3e000000, 0xffffffff, 0},
    [GL_SAMPLE_D32FS8] = {"D32FS8", GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV,
        8, 5, OPENGPU_TEXTURE_FORMAT_DEPTH32F_STENCIL8, UINT64_C(0x673ec00000), UINT64_C(0x353e000000),
        0xffffffff, UINT64_C(0xff00000000)},
};
static const struct public_depth_layout *depth_texture_layout;
static unsigned depth_texture_writer, depth_draw_colors[2], depth_texture_height;
static GLenum depth_comparison;
static bool depth_texture_clamp, depth_texture_filter;
static struct drm_opengpu_compute_uniform_view depth_texture_view;
static void (*draw_before_compare)(struct pipe_context *, const struct pipe_draw_info *, unsigned,
    const struct pipe_draw_indirect_info *, const struct pipe_draw_start_count_bias *, unsigned);

static int submit_depth_texture_draw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED);
    struct drm_opengpu_submit_native_binned *request = argument;
    const unsigned pass = sample_expected.submits;
    assert(pass < ARRAY_SIZE(depth_draw_colors) && request->plan_count == 1);
    assert(request->version == (pass ? OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION :
                                      OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION));
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    const struct opengpu_native_frame_resource *resources = (const void *)(uintptr_t)request->resources;
    const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
    assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_DEPTH_FORMAT_WORD] ==
           (pass ? 0 : depth_texture_layout->attachment_format));
    const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)request->states;
    assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_STENCILENABLE_WORD] ==
           (!pass && !!depth_texture_layout->stencil_mask));
    sample_live_plan = plan->draw;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        const struct opengpu_native_frame_resource *view = &resources[i];
        if (view->role == OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE && view->index == 0)
            depth_draw_colors[pass] = view->gem_handle;
        if (view->role == OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE && view->index == GL_PROTECTED_DEPTH_SLOT) {
            assert(!pass && !depth_texture_writer && view->offset == 64 * (depth_texture_height == 1 ? 1 : 8) &&
                view->bytes == 64 * (depth_texture_height - 1) + WIDTH * depth_texture_layout->bytes);
            depth_texture_writer = view->gem_handle;
        }
    }
    assert(depth_texture_writer && depth_draw_colors[pass]);
    if (pass) {
        const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
        assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
        const struct drm_opengpu_joint_texture_binding_v2 *entry = (const void *)(uintptr_t)list->bindings;
        const struct drm_opengpu_compute_texture_view *view = &entry->binding.view;
        const unsigned base_level = depth_texture_clamp ? 0 : 1;
        const unsigned base_height = depth_texture_height == 1 ? 1 : 8;
        const unsigned mip_offset = 64 * base_height;
        const unsigned texel_offset = base_level ? mip_offset : 0;
        const unsigned function = depth_texture_filter ? OPENGPU_TEXTURE_SAMPLER_COMPARE_NEVER :
            depth_comparison == GL_GEQUAL ? OPENGPU_TEXTURE_SAMPLER_COMPARE_GEQUAL : OPENGPU_TEXTURE_SAMPLER_COMPARE_LEQUAL;
        assert(entry->binding.stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && !entry->binding.unit &&
            view->format == depth_texture_layout->sampler_format &&
            view->base_level == base_level &&
            view->max_level == 1 && view->level_count == 2 - base_level &&
            view->compare_enable == !depth_texture_filter && view->compare_function == function);
        depth_texture_view = entry->binding.texels;
        assert(depth_texture_view.handle == depth_texture_writer &&
            depth_texture_view.offset == texel_offset &&
            depth_texture_view.bytes == mip_offset - texel_offset + 64 * (depth_texture_height - 1) +
                WIDTH * depth_texture_layout->bytes &&
            view->levels[1 - base_level].row_pitch == 64 &&
            view->levels[1 - base_level].height == depth_texture_height);
        if (depth_texture_clamp) {
            assert(view->min_filter == OPENGPU_TEXTURE_SAMPLER_MIN_LINEAR_MIPMAP_NEAREST &&
                view->wrap_s == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER &&
                view->levels[0].width == 8 && view->levels[0].height == base_height &&
                !view->levels[0].offset && view->levels[1].offset == mip_offset &&
                entry->border_flags == OPENGPU_JOINT_TEXTURE_HAS_BORDER_COLOR &&
                entry->border_float[0] == 0x3f800000u);
        }
        if (depth_texture_filter) {
            assert(view->min_filter == OPENGPU_TEXTURE_SAMPLER_MIN_LINEAR &&
                view->mag_filter == OPENGPU_TEXTURE_SAMPLER_MAG_LINEAR &&
                view->wrap_s == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_EDGE &&
                view->wrap_t == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_EDGE && !entry->border_flags);
        }
    }
    assert(!native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    sample_expected.submits++;
    return 0;
}

static int wait_depth_texture_draw(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    if (sample_expected.waits == 0) {
        const unsigned images[] = {depth_draw_colors[0], depth_texture_writer};
        native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, 1,
            images, ARRAY_SIZE(images), true);
    } else {
        assert(sample_expected.waits == 1);
        native_sample_gl_continue_draw_live(session, sample_live_directory, &sample_live_plan, &depth_texture_view, "depthTexture",
            &depth_draw_colors[1], 1);
    }
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    sample_expected.waits++;
    return 0;
}

static void draw_with_gallium_comparison(struct pipe_context *pipe, const struct pipe_draw_info *info,
    unsigned drawid, const struct pipe_draw_indirect_info *indirect,
    const struct pipe_draw_start_count_bias *draws, unsigned count)
{
    const struct pipe_sampler_state comparison = {
        .wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .min_img_filter = PIPE_TEX_FILTER_LINEAR, .mag_img_filter = PIPE_TEX_FILTER_LINEAR,
        .min_mip_filter = PIPE_TEX_MIPFILTER_NONE, .max_lod = 1000.0f,
        .compare_mode = PIPE_TEX_COMPARE_R_TO_TEXTURE, .compare_func = PIPE_FUNC_LEQUAL,
    };
    /* Mesa supplies the linked shadow shader and its original view. This
     * exercise drives the comparison directly through Gallium. */
    void *sampler = pipe->create_sampler_state(pipe, &comparison);
    assert(sampler);
    pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, 0, 1, &sampler);
    draw_before_compare(pipe, info, drawid, indirect, draws, count);
    pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, 0, 1, NULL);
    pipe->delete_sampler_state(pipe, sampler);
}

static int (*shadow_fixture_get_param)(struct pipe_screen *, enum pipe_cap);

/* Exercise Mesa's compatibility API under an explicit test capability. */
static int shadow_capable_fixture(struct pipe_screen *screen, enum pipe_cap cap)
{
    return cap == PIPE_CAP_TEXTURE_SHADOW_MAP ? 1 : shadow_fixture_get_param(screen, cap);
}

typedef void (GL_APIENTRYP gl_tex_image_1d_fn)(GLenum, GLint, GLint, GLsizei, GLint, GLenum, GLenum, const void *);
typedef void (GL_APIENTRYP gl_framebuffer_texture_1d_fn)(GLenum, GLenum, GLenum, GLuint, GLint);

static void check_public_depth_pixels(const struct public_depth_layout *format, uint64_t expected)
{
    _Alignas(uint64_t) uint8_t pixels[WIDTH * HEIGHT * sizeof(uint64_t)];
    glReadPixels(0, 0, WIDTH, depth_texture_height, format->pixel_format, format->pixel_type, pixels);
    assert(glGetError() == GL_NO_ERROR);
    const uint64_t mask = format->depth_mask | format->stencil_mask;
    for (unsigned i = 0; i < WIDTH * depth_texture_height; ++i) {
        uint64_t value = 0;
        memcpy(&value, pixels + i * format->bytes, format->bytes);
        assert((value & mask) == (expected & mask));
    }
}

static int public_gl_depth_texture(int argc, char **argv, GLenum target, GLenum comparison, enum public_depth_case type,
    bool legacy_clamp, bool filter_depth, bool gles)
{
    const bool fp32 = type == GL_SAMPLE_D32F || type == GL_SAMPLE_D32FS8;
    assert((argc == 2 || (argc == 3 && !fp32)) && !getenv("MESA_GL_VERSION_OVERRIDE") &&
        !getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_GLSL_VERSION_OVERRIDE") &&
        !getenv("MESA_EXTENSION_OVERRIDE"));
    sample_preflight_load(argv[1]);
    if (argc == 3)
        sample_live_directory = argv[2];
    struct pipe_screen *screen = sample_preflight_screen();
    assert(screen && opengpu_screen_fragment_textures(screen));
    const bool fixed_depth = pipe_opengpu_screen_native_fixed_depth_filtering(opengpu_screen_gpu(screen));
    const bool float_depth = pipe_opengpu_screen_native_fp32_filtering(opengpu_screen_gpu(screen));
    if (fp32) {
        const unsigned bindings = PIPE_BIND_DEPTH_STENCIL | PIPE_BIND_SAMPLER_VIEW;
        assert(screen->is_format_supported(screen, PIPE_FORMAT_Z32_FLOAT, PIPE_TEXTURE_2D, 0, 0, bindings) == float_depth);
        assert(screen->is_format_supported(screen, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
            PIPE_TEXTURE_2D, 0, 0, bindings) == float_depth);
    }
    if ((fp32 && !float_depth) || (filter_depth && !fp32 && !fixed_depth)) {
        screen->destroy(screen);
        native_kernel_profile_destroy(profile);
        no_leaks();
        fprintf(stderr, "OpenGL %s-depth filtering requires GTX1 and GTO1 discovery.\n", fp32 ? "float" : "fixed");
        return 2;
    }
    const bool single_row = target == GL_TEXTURE_1D;
    const bool api_comparison = comparison != GL_NONE;
    const bool fixture_shadow = api_comparison && !fp32 && !fixed_depth;
    if (gles)
        assert(!single_row && !fp32 && !legacy_clamp && api_comparison && fixed_depth);
    const struct public_depth_layout *format = &public_depth_formats[type];
    const GLenum attachment = format->stencil_mask ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
    depth_texture_height = single_row ? 1 : HEIGHT;
    depth_texture_layout = format;
    depth_texture_clamp = legacy_clamp;
    depth_texture_filter = filter_depth;
    depth_comparison = comparison;
    if (fixture_shadow) {
        shadow_fixture_get_param = screen->get_param;
        screen->get_param = shadow_capable_fixture;
    }
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {
        .profile = gles ? ST_PROFILE_OPENGL_ES2 : ST_PROFILE_DEFAULT, .major = gles ? 2 : 1,
    };
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    if (gles) {
        assert(!strncmp((const char *)glGetString(GL_VERSION), "OpenGL ES ", 10));
        gl_require_integer(GL_MAJOR_VERSION, 3);
        gl_require_integer(GL_MINOR_VERSION, 1);
    } else if (api_comparison)
        assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_ARB_shadow "));
    if (fp32)
        assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_ARB_depth_buffer_float "));
    session = sample_preflight_open_session(opengpu_gallium_context_id(context->pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_depth_texture_draw;
    native_sync_wait = wait_depth_texture_draw;

    _Alignas(uint64_t) uint8_t base[8 * 8 * sizeof(uint64_t)], mip[WIDTH * HEIGHT * sizeof(uint64_t)];
    for (unsigned i = 0; i < 8 * 8; ++i)
        memcpy(base + i * format->bytes, &format->base, format->bytes);
    for (unsigned i = 0; i < WIDTH * HEIGHT; ++i)
        memcpy(mip + i * format->bytes, &format->mip, format->bytes);
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(target, texture);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 1);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    gl_framebuffer_texture_1d_fn attach_1d = NULL;
    if (single_row) {
        gl_tex_image_1d_fn image_1d = (gl_tex_image_1d_fn)_glapi_get_proc_address("glTexImage1D");
        attach_1d = (gl_framebuffer_texture_1d_fn)_glapi_get_proc_address("glFramebufferTexture1D");
        assert(image_1d && attach_1d);
        image_1d(target, 0, format->internal_format, 8, 0, format->pixel_format, format->pixel_type, base);
        image_1d(target, 1, format->internal_format, WIDTH, 0, format->pixel_format, format->pixel_type, mip);
    } else {
        glTexImage2D(target, 0, format->internal_format, 8, 8, 0, format->pixel_format, format->pixel_type, base);
        glTexImage2D(target, 1, format->internal_format, WIDTH, HEIGHT, 0, format->pixel_format, format->pixel_type, mip);
    }
    assert(glGetError() == GL_NO_ERROR);

    GLuint frames[2], colors[2];
    glGenFramebuffers(ARRAY_SIZE(frames), frames);
    glBindFramebuffer(GL_FRAMEBUFFER, frames[0]);
    colors[0] = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, depth_texture_height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colors[0]);
    if (single_row)
        attach_1d(GL_FRAMEBUFFER, attachment, target, texture, 1);
    else
        glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, target, texture, 1);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

    GLuint source;
    glGenFramebuffers(1, &source);
    glBindFramebuffer(GL_FRAMEBUFFER, source);
    if (single_row)
        attach_1d(GL_FRAMEBUFFER, attachment, target, texture, 0);
    else
        glFramebufferTexture2D(GL_FRAMEBUFFER, attachment, target, texture, 0);
    const GLenum no_color = GL_NONE;
    glDrawBuffers(1, &no_color);
    glReadBuffer(GL_NONE);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, frames[0]);
    gl_framebuffer_blit_fn blit = (gl_framebuffer_blit_fn)_glapi_get_proc_address("glBlitFramebuffer");
    assert(blit);
    blit(0, 0, 8, single_row ? 1 : 8, 0, 0, WIDTH, depth_texture_height, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, frames[0]);
    /* GLES reads the depth mip through the shadow sampler below. */
    if (!gles)
        check_public_depth_pixels(format, (format->base & format->depth_mask) | (format->mip & format->stencil_mask));
    assert(glGetError() == GL_NO_ERROR);
    if (format->stencil_mask) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
        blit(0, 0, 8, single_row ? 1 : 8, 0, 0, WIDTH, depth_texture_height, GL_STENCIL_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, frames[0]);
        check_public_depth_pixels(format, format->base);
    }
    glDeleteFramebuffers(1, &source);

    const char *vertex = gles ? "#version 300 es\nin vec4 a0;void main(){gl_Position=a0;}" :
                                "attribute vec4 a0; void main(){gl_Position=a0;}";
    const char *writer = gles ? "#version 300 es\nprecision highp float;out vec4 color;"
                                "void main(){color=vec4(1.0);gl_FragDepth=0.0;}" :
                                "void main(){gl_FragColor=vec4(1.0);gl_FragDepth=0.0;}";
    GLuint producer = link_gl_program(vertex, writer, 1, NULL);
    const char *dim = single_row ? "1D" : "2D";
    char fragment[256];
    int fragment_length;
    if (gles) {
        fragment_length = snprintf(fragment, sizeof(fragment),
            "#version 300 es\nprecision highp float;uniform highp sampler2DShadow depthImage;out vec4 color;"
            "void main(){float s=texture(depthImage,vec3(gl_FragCoord.x*0.25+0.125,0.5,0.5));"
            "color=vec4(s,s,s,1.0);}");
    } else if (filter_depth) {
        fragment_length = snprintf(fragment, sizeof(fragment), "uniform sampler%s depthImage;"
            "void main(){float s=texture%s(depthImage,%s).r;gl_FragColor=vec4(s,s,s,1.0);}", dim, dim,
            single_row ? "gl_FragCoord.x*0.25+0.125" : "vec2(gl_FragCoord.x*0.25+0.125,0.5)");
    } else {
        fragment_length = snprintf(fragment, sizeof(fragment), "uniform sampler%sShadow depthImage;"
            "void main(){float s=shadow%s(depthImage,vec3(gl_FragCoord.x*0.25%s,%s,0.5)).r;"
            "gl_FragColor=vec4(s,s,s,1.0);}", dim, dim, legacy_clamp ? "-0.25" : "+0.125",
            single_row ? "0.0" : "0.5");
    }
    assert(fragment_length > 0 && (size_t)fragment_length < sizeof(fragment));
    GLuint consumer = link_gl_program(vertex, fragment, 1, NULL);
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    float data[GL_ATTRIBUTE_OFFSET / sizeof(float) + ARRAY_SIZE(gl_positions)] = {0};
    memcpy(data + GL_ATTRIBUTE_OFFSET / sizeof(float), gl_positions, sizeof(gl_positions));
    glBufferData(GL_ARRAY_BUFFER, sizeof(data), data, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)GL_ATTRIBUTE_OFFSET);
    glEnableVertexAttribArray(0);
    glDisable(GL_DITHER);
    glViewport(0, 0, WIDTH, depth_texture_height);
    glClearColor(0, 0, 0, 0);
    if (format->stencil_mask) {
        glClearStencil(0x6c);
        glClear(GL_STENCIL_BUFFER_BIT);
        check_public_depth_pixels(format, (format->base & format->depth_mask) | UINT64_C(0x6c00000000));
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_ALWAYS, 0x4b, 0xff);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    }
    if (gles) {
        glClearDepthf(1.0f);
    } else {
        gl_clear_depth_fn clear_depth = (gl_clear_depth_fn)_glapi_get_proc_address("glClearDepth");
        assert(clear_depth);
        clear_depth(1.0);
    }
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (format->stencil_mask)
        check_public_depth_pixels(format, UINT64_C(0x6c3f800000));
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, WIDTH / 2, depth_texture_height);
    glUseProgram(producer);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);

    glBindFramebuffer(GL_FRAMEBUFFER, frames[1]);
    /* The continuation appends the initialized comparison target to device
     * memory after the first draw retires. */
    colors[1] = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colors[1]);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(0, 0, WIDTH, HEIGHT);
    glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, legacy_clamp ? 0 : 1);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, legacy_clamp ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR);
    if (api_comparison || filter_depth) {
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(target, GL_TEXTURE_WRAP_S, legacy_clamp ? GL_CLAMP : GL_CLAMP_TO_EDGE);
        if (legacy_clamp) {
            const GLfloat border[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            glTexParameterfv(target, GL_TEXTURE_BORDER_COLOR, border);
        }
        if (!single_row)
            glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    if (api_comparison) {
        GLint mode, func;
        glTexParameteri(target, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(target, GL_TEXTURE_COMPARE_FUNC, comparison);
        glGetTexParameteriv(target, GL_TEXTURE_COMPARE_MODE, &mode);
        glGetTexParameteriv(target, GL_TEXTURE_COMPARE_FUNC, &func);
        assert(glGetError() == GL_NO_ERROR && mode == GL_COMPARE_REF_TO_TEXTURE && func == (GLint)comparison);
    }
    glUseProgram(consumer);
    glUniform1i(glGetUniformLocation(consumer, "depthImage"), 0);
    if (!api_comparison && !filter_depth) {
        draw_before_compare = context->pipe->draw_vbo;
        context->pipe->draw_vbo = draw_with_gallium_comparison;
    }
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (!api_comparison && !filter_depth)
        context->pipe->draw_vbo = draw_before_compare;
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 2 && sample_expected.waits == 2);
    if (sample_live_directory) {
        GLubyte pixels[WIDTH * HEIGHT][4];
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        for (unsigned i = 0; i < ARRAY_SIZE(pixels); ++i) {
            const unsigned column = i % WIDTH;
            const bool lit = (column > (legacy_clamp ? 2u : 1u)) != (comparison == GL_GEQUAL);
            const GLubyte expected = column == (legacy_clamp ? 0u : 1u) ? 128 : (lit ? 255 : 0);
            assert(pixels[i][0] == expected && pixels[i][1] == expected && pixels[i][2] == expected &&
                pixels[i][3] == 255);
        }
        assert(glGetError() == GL_NO_ERROR);
    }

    glUseProgram(0);
    glDeleteProgram(consumer);
    glDeleteProgram(producer);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(ARRAY_SIZE(frames), frames);
    glDeleteRenderbuffers(ARRAY_SIZE(colors), colors);
    glDeleteTextures(1, &texture);
    if (fp32 && filter_depth && !single_row) {
        const struct sample_resolve_fixture resolve = {.name = format->name,
            .format = format->stencil_mask ? PIPE_FORMAT_Z32_FLOAT_S8X24_UINT : PIPE_FORMAT_Z32_FLOAT,
            .samples = format->stencil_mask ? 4 : 2, .depth_format = format->attachment_format};
        resource_ioctl = sample_preflight_submit;
        native_sync_wait = sample_fixture_wait;
        sample_resolve_case(context->pipe, &resolve);
        printf("Gallium %ux %s resolve passed protected admission.\n", resolve.samples, format->name);
    }
    assert(glGetError() == GL_NO_ERROR && st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    manager.destroy(&manager);
    if (fixture_shadow)
        screen->get_param = shadow_fixture_get_param;
    screen->destroy(screen);
    for (unsigned h = 1; h < next_bo; h++)
        if (bos[h].native_owned)
            maybe_free(h);
    assert(!native_kernel_session_destroy(session));
    native_kernel_profile_destroy(profile);
    no_leaks();
    const char *result = sample_live_directory ? "completed with device readback" : "passed modeled retirement";
    if (filter_depth)
        printf("OpenGL %s %s draw and linear filtering %s.\n", dim, format->name, result);
    else if (api_comparison)
        printf("%s %s %s draw and API %s comparison%s%s %s.\n", gles ? "OpenGL ES 3.1" : "OpenGL", dim,
               format->name, comparison == GL_GEQUAL ? "GEQUAL" : "LEQUAL",
               legacy_clamp ? " with GL_CLAMP" : "", fixture_shadow ? "" : " through default Mesa", result);
    else
        printf("OpenGL D16 draw and Gallium comparison %s.\n", result);
    return 0;
}
