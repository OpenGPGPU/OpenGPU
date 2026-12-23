/* SPDX-License-Identifier: MIT */

static struct {
    uint64_t features, pending;
    uint32_t context, active;
    unsigned begins, ends, resolves;
    bool fail_end;
    unsigned attachmentless_samples, attachmentless_layers;
    struct {
        uint32_t target;
        bool ready;
        uint64_t result;
    } objects[4];
} visibility_fixture;

static const GLubyte srgb_texels[4][4] = {
    {32, 80, 160, 48}, {96, 48, 192, 144},
    {160, 224, 32, 240}, {224, 128, 96, 96},
};
static struct color_mip_view_fixture {
    uint32_t format, handle;
    unsigned level, rows, block_bytes;
    const void *texels;
    bool linear, rgb;
} color_mip_view;

static struct {
    uint32_t format, handle, offset, bytes, slot;
} attachment_fixture;

static struct {
    uint32_t format, handle;
    unsigned depth_bytes;
} cube_fixture;
static struct {
    uint32_t handle;
    unsigned height;
} array_fixture;
enum { CUBE_RENDER_FACE = 3 };
enum { PUBLIC_ARRAY_LAYERS = 256 };
static const uint32_t cube_clear_texel = UINT32_C(0xff0000ff);
static const uint32_t cube_face_texels[] = {
    0xc00003ff, 0x400ffc00, 0x3ff00000, 0xc000a012, 0x90502203, 0x1820b1c9,
};

static unsigned depth_cube_value(unsigned face, unsigned mip, unsigned pixel)
{
    return 32 + 16 * face + 8 * mip + pixel;
}

static int visibility_fixture_parameter(unsigned param, uint64_t *value)
{
    int ret = sample_preflight_parameter(param, value);
    if (!ret && param == OPENGPU_PARAM_DRIVER_FEATURES)
        *value |= visibility_fixture.features;
    return ret;
}

static void verify_color_mip_view(const struct drm_opengpu_submit_native_binned *request)
{
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entry = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *binding = &entry->binding;
    const struct drm_opengpu_compute_texture_view *view = &binding->view;
    const struct drm_opengpu_compute_uniform_view *texels = &binding->texels;
    const unsigned rows = color_mip_view.rows, row_bytes = 2 * color_mip_view.block_bytes;
    const unsigned level = color_mip_view.level;
    assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && binding->unit == 0);
    assert(view->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D && view->format == color_mip_view.format &&
        view->base_level == level && view->max_level == level && view->level_count == 1 &&
        view->mag_filter == (color_mip_view.linear ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST) &&
        !!(view->min_filter & 1u) == color_mip_view.linear);
    assert(view->levels[0].width == 2 && view->levels[0].height == rows &&
        view->levels[0].row_pitch == 64 && view->levels[0].block_bytes == color_mip_view.block_bytes);
    assert(texels->offset == level * 64 * (rows == 1 ? 1 : 4) && texels->bytes == 64 * (rows - 1) + row_bytes &&
        texels->handle && texels->handle < next_bo && bos[texels->handle].data);
    assert(!color_mip_view.handle || texels->handle == color_mip_view.handle);
    if (view->format == OPENGPU_TEXTURE_FORMAT_RGB10_A2)
        assert(view->swizzle[3] == (color_mip_view.rgb ? PIPE_SWIZZLE_1 : PIPE_SWIZZLE_W));
    if (view->format == OPENGPU_TEXTURE_FORMAT_R8 || view->format == OPENGPU_TEXTURE_FORMAT_RG8)
        assert(view->swizzle[0] == PIPE_SWIZZLE_X && view->swizzle[2] == PIPE_SWIZZLE_0 &&
               view->swizzle[3] == PIPE_SWIZZLE_1 &&
               view->swizzle[1] == (view->format == OPENGPU_TEXTURE_FORMAT_RG8 ? PIPE_SWIZZLE_Y : PIPE_SWIZZLE_0));
    color_mip_view.handle = texels->handle;
    for (unsigned row = 0; row < rows; ++row) {
        const uint8_t *expected = (const uint8_t *)color_mip_view.texels + row * row_bytes;
        assert(!memcmp(bos[texels->handle].data + texels->offset + row * 64, expected, row_bytes));
    }
}

static void verify_cube_view(const struct drm_opengpu_submit_native_binned *request)
{
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entry = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *binding = &entry->binding;
    const struct drm_opengpu_compute_texture_view *view = &binding->view;
    const struct drm_opengpu_compute_uniform_view *texels = &binding->texels;
    const bool depth = cube_fixture.depth_bytes != 0;
    const unsigned bytes = depth ? cube_fixture.depth_bytes : sizeof(uint32_t);
    assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && !binding->unit);
    assert(view->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE && view->format == cube_fixture.format &&
        view->width == 2 && view->height == 2 && view->layers == 1 && !view->base_level &&
        view->max_level == 1 && view->level_count == 2 && !view->compare_enable &&
        view->mag_filter == (depth ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST) &&
        view->min_filter == (depth ? OPENGPU_TEXTURE_SAMPLER_MIN_LINEAR_MIPMAP_LINEAR :
                                    OPENGPU_TEXTURE_SAMPLER_MIN_NEAREST_MIPMAP_NEAREST));
    assert(!texels->offset && texels->bytes == 6 * 128 + 5 * 64 + bytes &&
           texels->handle && texels->handle < next_bo && bos[texels->handle].data);
    assert(!cube_fixture.handle || texels->handle == cube_fixture.handle);
    for (unsigned mip = 0; mip < 2; ++mip) {
        const unsigned size = 2 >> mip;
        const struct drm_opengpu_compute_texture_level *level = &view->levels[mip];
        assert(level->level == mip && level->width == size && level->height == size && level->layers == 1 &&
            level->offset == mip * 6 * 128 && level->row_pitch == 64 && level->layer_pitch == size * 64 &&
            level->block_bytes == bytes);
        for (unsigned face = 0; face < ARRAY_SIZE(cube_face_texels); ++face)
            for (unsigned y = 0; y < size; ++y)
                for (unsigned x = 0; x < size; ++x) {
                    uint32_t actual = 0;
                    memcpy(&actual, bos[texels->handle].data + level->offset + face * level->layer_pitch +
                           y * level->row_pitch + x * bytes, bytes);
                    const bool cleared = cube_fixture.handle && mip == 1 && face == CUBE_RENDER_FACE;
                    uint32_t expected;
                    if (depth) {
                        const unsigned value = cleared ? 255 : depth_cube_value(face, mip, y * size + x);
                        expected = value * (bytes == 2 ? 0x101u : 0x10101u);
                        if (view->format == OPENGPU_TEXTURE_FORMAT_DEPTH24_STENCIL8)
                            expected |= (UINT32_C(0x50) + face) << 24;
                    } else {
                        expected = cleared ? cube_clear_texel :
                            cube_face_texels[face] ^ (mip ? 0x10002u : y * 2 + x);
                    }
                    assert(actual == expected);
                }
    }
}

static uint32_t array_texel(unsigned mip, unsigned layer, unsigned pixel)
{
    return UINT32_C(0xff200000) | (mip << 16) | (pixel << 8) | layer;
}

static void verify_array_view(const struct drm_opengpu_submit_native_binned *request)
{
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entry = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *binding = &entry->binding;
    const struct drm_opengpu_compute_texture_view *view = &binding->view;
    const struct drm_opengpu_compute_uniform_view *texels = &binding->texels;
    const unsigned base_height = array_fixture.height;
    const unsigned tail = PUBLIC_ARRAY_LAYERS - 1;
    const unsigned mip_offset = PUBLIC_ARRAY_LAYERS * base_height * 64;
    assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && !binding->unit);
    assert(view->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY &&
        view->format == OPENGPU_TEXTURE_FORMAT_RGBA8 && view->width == 2 && view->height == base_height &&
        view->layers == PUBLIC_ARRAY_LAYERS && !view->base_level && view->max_level == 1 &&
        view->level_count == 2 && !view->compare_enable && view->mag_filter == PIPE_TEX_FILTER_LINEAR &&
        view->min_filter == OPENGPU_TEXTURE_SAMPLER_MIN_LINEAR_MIPMAP_LINEAR);
    assert(!texels->offset && texels->bytes == mip_offset + tail * 64 + sizeof(uint32_t) &&
        texels->handle == array_fixture.handle && texels->handle < next_bo && bos[texels->handle].data);
    for (unsigned mip = 0; mip < 2; ++mip) {
        const unsigned width = 2 >> mip, height = mip ? 1 : base_height;
        const struct drm_opengpu_compute_texture_level *level = &view->levels[mip];
        assert(level->level == mip && level->width == width && level->height == height &&
            level->layers == PUBLIC_ARRAY_LAYERS && level->offset == mip * mip_offset &&
            level->row_pitch == 64 && level->layer_pitch == height * 64 && level->block_bytes == sizeof(uint32_t));
        for (unsigned layer = 0; layer < PUBLIC_ARRAY_LAYERS; ++layer)
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x) {
                    uint32_t actual;
                    memcpy(&actual, bos[texels->handle].data + level->offset + layer * level->layer_pitch +
                           y * level->row_pitch + x * sizeof(actual), sizeof(actual));
                    const uint32_t expected = mip && layer == tail ? UINT32_C(0xff0000ff) :
                        array_texel(mip, layer, y * width + x);
                    assert(actual == expected);
                }
    }
}

static int visibility_fixture_ioctl(unsigned long ioctl, void *argument)
{
    if (ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED) {
        struct drm_opengpu_submit_native_binned *request = argument;
        assert(request->context_id == visibility_fixture.context && request->plan_count <= 1);
        const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
        const unsigned mode = frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE_WORD];
        if (visibility_fixture.attachmentless_samples) {
            assert(mode <= 2 && (1u << mode) == visibility_fixture.attachmentless_samples);
            assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_LAYERED_LAYERS_WORD] ==
                   visibility_fixture.attachmentless_layers);
            const struct opengpu_native_frame_resource *views = (const void *)(uintptr_t)request->resources;
            assert(request->plan_count == 1 && visibility_fixture.active);
            const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
            if (sample_live_directory)
                sample_live_plan = plan->draw;
            assert(request->states && request->states_bytes == sizeof(struct opengpu_typed_fragment_state));
            const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)request->states;
            assert(!state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_COLORMASK_WORD]);
            for (unsigned i = 0; i < request->resource_count; ++i) {
                assert(views[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE);
                assert(views[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_RESOLVE);
            }
        } else {
            assert(mode == 0 || mode == 2);
        }
        if (color_mip_view.texels)
            verify_color_mip_view(request);
        if (cube_fixture.format)
            verify_cube_view(request);
        if (array_fixture.handle)
            verify_array_view(request);
        if (attachment_fixture.bytes) {
            const struct opengpu_native_frame_resource *views = (const void *)(uintptr_t)request->resources;
            const bool depth = attachment_fixture.slot == GL_PROTECTED_DEPTH_SLOT;
            const unsigned format_word = depth ? OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_DEPTH_FORMAT_WORD :
                OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT_WORD;
            const unsigned pitch_word = depth ? OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_VIEWS4_ROWPITCH_WORD :
                OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_VIEWS0_ROWPITCH_WORD;
            assert(request->plan_count == 1 && !mode && frame->words[format_word] == attachment_fixture.format &&
                   frame->words[pitch_word] == 64);
            for (unsigned i = 0; i < request->resource_count; ++i) {
                if (views[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || views[i].index != attachment_fixture.slot)
                    continue;
                assert(views[i].offset == attachment_fixture.offset &&
                    views[i].bytes == attachment_fixture.bytes && !attachment_fixture.handle);
                attachment_fixture.handle = views[i].gem_handle;
            }
            assert(attachment_fixture.handle);
        }
        if (!request->plan_count)
            ++visibility_fixture.resolves;
        else if (visibility_fixture.active && !sample_live_directory)
            visibility_fixture.pending += WIDTH * HEIGHT * (1u << mode);
        assert(!native_kernel_syncobj_register(session, request->out_syncobj));
        assert(!native_kernel_submit(session, request, NULL, NULL) && request->fence_seqno);
        sample_expected.syncobj = request->out_syncobj;
        ++sample_expected.submits;
        return 0;
    }
    assert(ioctl == DRM_IOCTL_OPENGPU_VISIBILITY_QUERY);
    struct drm_opengpu_visibility_query *query = argument;
    assert(query->version == OPENGPU_VISIBILITY_QUERY_VERSION &&
        query->context_id == visibility_fixture.context && !query->available && !query->result);
    if (query->operation == OPENGPU_VISIBILITY_QUERY_CREATE) {
        assert(!query->query_id && query->target);
        for (unsigned i = 1; i < ARRAY_SIZE(visibility_fixture.objects); ++i)
            if (!visibility_fixture.objects[i].target) {
                visibility_fixture.objects[i].target = query->target;
                query->query_id = i;
                return 0;
            }
        assert(!"visibility fixture query capacity");
    }
    const unsigned id = query->query_id;
    assert(id && id < ARRAY_SIZE(visibility_fixture.objects) && visibility_fixture.objects[id].target &&
        !query->target);
    switch (query->operation) {
    case OPENGPU_VISIBILITY_QUERY_BEGIN:
        assert(!visibility_fixture.active);
        visibility_fixture.active = id;
        visibility_fixture.objects[id].ready = false;
        visibility_fixture.pending = 0;
        ++visibility_fixture.begins;
        break;
    case OPENGPU_VISIBILITY_QUERY_END:
        assert(visibility_fixture.active == id);
        visibility_fixture.active = 0;
        ++visibility_fixture.ends;
        if (visibility_fixture.fail_end) {
            visibility_fixture.fail_end = false;
            errno = EIO;
            return -1;
        }
        visibility_fixture.objects[id].ready = true;
        visibility_fixture.objects[id].result =
            visibility_fixture.objects[id].target == OPENGPU_VISIBILITY_QUERY_SAMPLES_PASSED ?
                visibility_fixture.pending : visibility_fixture.pending != 0;
        break;
    case OPENGPU_VISIBILITY_QUERY_RESULT:
        query->available = visibility_fixture.objects[id].ready;
        query->result = query->available ? visibility_fixture.objects[id].result : 0;
        break;
    case OPENGPU_VISIBILITY_QUERY_DESTROY:
        assert(visibility_fixture.active != id);
        visibility_fixture.objects[id].target = 0;
        break;
    default:
        assert(!"unexpected visibility query operation");
    }
    return 0;
}

static void check_conditional_pixel(const GLubyte color[4], GLfloat depth, GLuint stencil)
{
    GLubyte actual_color[4];
    GLfloat actual_depth;
    GLuint actual_stencil;

    glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, actual_color);
    glReadPixels(1, 1, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &actual_depth);
    glReadPixels(1, 1, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_INT, &actual_stencil);
    assert(glGetError() == GL_NO_ERROR && !memcmp(actual_color, color, sizeof(actual_color)) &&
        actual_depth == depth && actual_stencil == stencil);
}

static void public_conditional_draws(GLuint target, const GLuint color[2], GLuint empty, GLuint covered)
{
    const PFNGLBEGINCONDITIONALRENDERNVPROC begin = (PFNGLBEGINCONDITIONALRENDERNVPROC)
        _glapi_get_proc_address("glBeginConditionalRenderNV");
    const PFNGLENDCONDITIONALRENDERNVPROC end = (PFNGLENDCONDITIONALRENDERNVPROC)
        _glapi_get_proc_address("glEndConditionalRenderNV");
    const gl_framebuffer_blit_fn blit = (gl_framebuffer_blit_fn)
        _glapi_get_proc_address("glBlitFramebufferEXT");
    const gl_clear_depth_fn clear_depth = (gl_clear_depth_fn)_glapi_get_proc_address("glClearDepth");
    assert(begin && end && blit && clear_depth);
    const GLubyte red[] = {255, 0, 0, 255}, green[] = {0, 255, 0, 255};
    const GLenum modes[] = {GL_QUERY_WAIT_NV, GL_QUERY_NO_WAIT_NV,
                            GL_QUERY_BY_REGION_WAIT_NV, GL_QUERY_BY_REGION_NO_WAIT_NV};
    GLuint source, counted;
    glGenQueries(1, &counted);
    const GLuint source_color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, HEIGHT);
    glGenFramebuffers(1, &source);
    glBindFramebuffer(GL_FRAMEBUFFER, source);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, source_color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color[0]);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

    for (unsigned i = 0; i < ARRAY_SIZE(modes); ++i) {
        const unsigned draws = sample_expected.submits;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
        glClearColor(1, 0, 0, 1);
        clear_depth(1);
        glClearStencil(0x35);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        glClearColor(0, 0, 1, 1);
        clear_depth(0);
        glClearStencil(0x7a);
        glBeginQuery(GL_SAMPLES_PASSED, counted);
        begin(empty, modes[i]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        blit(0, 0, WIDTH, HEIGHT, 0, 0, WIDTH, HEIGHT, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        end();
        glEndQuery(GL_SAMPLES_PASSED);
        GLuint result;
        glGetQueryObjectuiv(counted, GL_QUERY_RESULT, &result);
        assert(!result && sample_expected.submits == draws && glGetError() == GL_NO_ERROR);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, target);
        check_conditional_pixel(red, 1, 0x35);

        glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
        glBeginQuery(GL_SAMPLES_PASSED, counted);
        begin(covered, modes[i]);
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        blit(0, 0, WIDTH, HEIGHT, 0, 0, WIDTH, HEIGHT, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        end();
        glEndQuery(GL_SAMPLES_PASSED);
        glGetQueryObjectuiv(counted, GL_QUERY_RESULT, &result);
        assert(result == WIDTH * HEIGHT && sample_expected.submits == draws + 1 &&
            glGetError() == GL_NO_ERROR);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, target);
        check_conditional_pixel(green, 0, 0x7a);
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
    glFramebufferRenderbuffer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color[1]);
    assert(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const unsigned before_resolve = visibility_fixture.resolves;
    begin(empty, GL_QUERY_WAIT_NV);
    blit(0, 0, WIDTH, HEIGHT, 0, 0, WIDTH, HEIGHT, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    end();
    assert(visibility_fixture.resolves == before_resolve && glGetError() == GL_NO_ERROR);
    begin(covered, GL_QUERY_WAIT_NV);
    blit(0, 0, WIDTH, HEIGHT, 0, 0, WIDTH, HEIGHT, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    end();
    assert(visibility_fixture.resolves == before_resolve + 1 && glGetError() == GL_NO_ERROR);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, target);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
    glDeleteQueries(1, &counted);
    glDeleteFramebuffers(1, &source);
    glDeleteRenderbuffers(1, &depth);
    glDeleteRenderbuffers(1, &source_color);
}

static void bind_color_mip_texture(GLenum target, GLuint texture, bool linear)
{
    glBindTexture(target, texture);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 1);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    if (target == GL_TEXTURE_2D)
        glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static void clear_color_mip(GLenum target, GLuint texture, GLuint draw_framebuffer, const GLfloat color[4])
{
    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    if (target == GL_TEXTURE_1D) {
        PFNGLFRAMEBUFFERTEXTURE1DEXTPROC attach_1d =
            (PFNGLFRAMEBUFFERTEXTURE1DEXTPROC)_glapi_get_proc_address("glFramebufferTexture1DEXT");
        assert(attach_1d);
        attach_1d(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, texture, 1);
    } else {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, texture, 1);
    }
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 1, 1);
    glClearColor(color[0], color[1], color[2], color[3]);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, draw_framebuffer);
    glDeleteFramebuffers(1, &framebuffer);
}

#define PUBLIC_FRAGMENT_LOD "#version 120\n#extension GL_ARB_shader_texture_lod : require\n"

static void public_fragment_lod_draw(const char *fragment)
{
    const GLuint program = link_gl_program("#version 120\nattribute vec4 a0; void main(){gl_Position=a0;}",
        fragment, 1, NULL);
    glUseProgram(program);
    const unsigned before = sample_expected.submits;
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(sample_expected.submits == before + 1 && glGetError() == GL_NO_ERROR);
    glUseProgram(0);
    glDeleteProgram(program);
}

static void public_srgb_texture_views(GLenum target, GLuint draw_framebuffer)
{
    const GLubyte base[4][4][4] = {0};
    GLubyte mip[ARRAY_SIZE(srgb_texels)][4];
    memcpy(mip, srgb_texels, sizeof(mip));
    memset(mip[0], 0, sizeof(mip[0]));
    const bool single_row = target == GL_TEXTURE_1D;
    const GLuint program = link_gl_program("attribute vec4 a0; void main(){gl_Position=a0;}", single_row ?
        "uniform sampler1D image; void main(){gl_FragColor=texture1D(image,gl_FragCoord.x*0.25);}" :
        "uniform sampler2D image; void main(){gl_FragColor=texture2D(image,gl_FragCoord.xy*0.25);}", 1, NULL);
    glUseProgram(program);
    GLuint texture;
    glGenTextures(1, &texture);
    bind_color_mip_texture(target, texture, true);
    if (single_row) {
        gl_tex_image_1d_fn image_1d = (gl_tex_image_1d_fn)_glapi_get_proc_address("glTexImage1D");
        assert(image_1d);
        image_1d(target, 0, GL_SRGB8_ALPHA8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, base);
        image_1d(target, 1, GL_SRGB8_ALPHA8, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, mip);
    } else {
        glTexImage2D(target, 0, GL_SRGB8_ALPHA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, base);
        glTexImage2D(target, 1, GL_SRGB8_ALPHA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, mip);
    }

    const GLfloat color[] = {srgb_texels[0][0] / 255.0f, srgb_texels[0][1] / 255.0f,
                             srgb_texels[0][2] / 255.0f, srgb_texels[0][3] / 255.0f};
    clear_color_mip(target, texture, draw_framebuffer, color);
    glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, 1);
    const GLenum decode[] = {GL_DECODE_EXT, GL_SKIP_DECODE_EXT, GL_DECODE_EXT};
    const unsigned before = sample_expected.submits;
    color_mip_view = (struct color_mip_view_fixture){
        .level = 1, .rows = single_row ? 1 : 2, .block_bytes = sizeof(srgb_texels[0]),
        .texels = srgb_texels, .linear = true,
    };
    for (unsigned i = 0; i < ARRAY_SIZE(decode); ++i) {
        glTexParameteri(target, GL_TEXTURE_SRGB_DECODE_EXT, decode[i]);
        color_mip_view.format = decode[i] == GL_DECODE_EXT ?
            OPENGPU_TEXTURE_FORMAT_SRGB8_ALPHA8 : OPENGPU_TEXTURE_FORMAT_RGBA8;
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        assert(sample_expected.submits == before + i + 1 && glGetError() == GL_NO_ERROR);
    }
    color_mip_view = (struct color_mip_view_fixture){0};
    glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, 0);
    public_fragment_lod_draw(single_row ?
        PUBLIC_FRAGMENT_LOD "uniform sampler1D image;"
        "void main(){gl_FragColor=texture1DProjGradARB(image,vec2(gl_FragCoord.x,2.0),0.5,0.0);}" :
        PUBLIC_FRAGMENT_LOD "uniform sampler2D image;"
        "void main(){gl_FragColor=texture2DProjLod(image,vec3(gl_FragCoord.xy,2.0),1.0);}");
    glDeleteTextures(1, &texture);
    glUseProgram(0);
    glDeleteProgram(program);
}

static void public_float_texture_views(GLuint draw_framebuffer, bool fp32_filtering)
{
    static const GLfloat rgba[][4] = {
        {0.125f, 0.5f, 0.75f, 0.875f}, {-0.5f, 2.0f, 0.25f, 1.0f},
        {4.0f, -0.25f, 0.0625f, 0.5f}, {0.0f, 1.5f, -2.0f, 0.125f},
    };
    static const uint16_t half[][4] = {
        {0x3000, 0x3800, 0x3a00, 0x3b00}, {0xb800, 0x4000, 0x3400, 0x3c00},
        {0x4400, 0xb400, 0x2c00, 0x3800}, {0, 0x3e00, 0xc000, 0x3000},
    };
    const struct {
        GLenum internal;
        unsigned format, block_bytes;
        const void *texels;
    } cases[] = {
        {GL_RGBA16F_ARB, OPENGPU_TEXTURE_FORMAT_RGBA16F, sizeof(half[0]), half},
        {GL_RGBA32F_ARB, OPENGPU_TEXTURE_FORMAT_RGBA32F, sizeof(rgba[0]), rgba},
    };
    const GLfloat base[4][4][4] = {0};
    GLfloat mip[ARRAY_SIZE(rgba)][4];
    memcpy(mip, rgba, sizeof(mip));
    memset(mip[0], 0, sizeof(mip[0]));
    const GLuint program = link_gl_program("attribute vec4 a0; void main(){gl_Position=a0;}",
        "uniform sampler2D image; void main(){gl_FragColor=texture2D(image,gl_FragCoord.xy*0.25);}", 1, NULL);
    glUseProgram(program);
    for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i) {
        GLuint texture;
        glGenTextures(1, &texture);
        const bool linear = cases[i].format == OPENGPU_TEXTURE_FORMAT_RGBA16F || fp32_filtering;
        bind_color_mip_texture(GL_TEXTURE_2D, texture, linear);
        glTexImage2D(GL_TEXTURE_2D, 0, cases[i].internal, 4, 4, 0, GL_RGBA, GL_FLOAT, base);
        glTexImage2D(GL_TEXTURE_2D, 1, cases[i].internal, 2, 2, 0, GL_RGBA, GL_FLOAT, mip);
        clear_color_mip(GL_TEXTURE_2D, texture, draw_framebuffer, rgba[0]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
        const unsigned before = sample_expected.submits;
        color_mip_view = (struct color_mip_view_fixture){
            .format = cases[i].format, .level = 1, .rows = 2, .block_bytes = cases[i].block_bytes,
            .texels = cases[i].texels, .linear = linear,
        };
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        assert(sample_expected.submits == before + 1 && glGetError() == GL_NO_ERROR);
        color_mip_view = (struct color_mip_view_fixture){0};
        if (!linear) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glFinish();
            assert(sample_expected.submits == before + 1 && glGetError() == GL_NO_ERROR);
        }
        glDeleteTextures(1, &texture);
    }
    glUseProgram(0);
    glDeleteProgram(program);
}

static unsigned public_attachment_draw(unsigned slot, unsigned format, unsigned offset, unsigned bytes)
{
    assert(!attachment_fixture.bytes);
    attachment_fixture.slot = slot;
    attachment_fixture.format = format;
    attachment_fixture.offset = offset;
    attachment_fixture.bytes = bytes;
    const unsigned before = sample_expected.submits;
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(sample_expected.submits == before + 1 && attachment_fixture.handle && glGetError() == GL_NO_ERROR);
    const unsigned handle = attachment_fixture.handle;
    memset(&attachment_fixture, 0, sizeof(attachment_fixture));
    return handle;
}

static unsigned public_color_attachment_draw(unsigned format, unsigned offset, unsigned bytes)
{
    return public_attachment_draw(0, format, offset, bytes);
}

static void public_packed_texture_views(GLuint draw_framebuffer, bool es)
{
    static const uint32_t packed[] = {0xa2345678, 0x31234567, 0x7abcdeff, 0xe543210a};
    const char *positions = "attribute vec4 a0; void main(){gl_Position=a0;}";
    const GLuint sample = link_gl_program(positions,
        "#ifdef GL_ES\nprecision highp float;\n#endif\n"
        "uniform sampler2D image;"
        "void main(){gl_FragColor=texture2D(image,gl_FragCoord.xy*0.25);}", 1, NULL);
    const GLenum formats[] = {GL_RGBA, GL_RGB};
    const GLenum filters[] = {GL_NEAREST, GL_LINEAR};
    const unsigned level = es ? 0 : 1;
    for (unsigned i = 0; i < (es ? ARRAY_SIZE(formats) : 1u); ++i) {
        const GLenum format = formats[i];
        GLuint texture;
        glGenTextures(1, &texture);
        if (level) {
            bind_color_mip_texture(GL_TEXTURE_2D, texture, true);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB10_A2, 4, 4, 0, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, NULL);
        } else {
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glTexImage2D(GL_TEXTURE_2D, level, es ? format : GL_RGB10_A2, 2, 2, 0,
                     format, GL_UNSIGNED_INT_2_10_10_10_REV, packed);
        assert(glGetError() == GL_NO_ERROR);

        uint32_t expected[ARRAY_SIZE(packed)];
        unsigned attachment = 0;
        memcpy(expected, packed, sizeof(expected));
        if (format == GL_RGB)
            for (unsigned p = 0; p < ARRAY_SIZE(expected); ++p)
                expected[p] |= UINT32_C(0xc0000000);
        if (level) {
            const GLuint writer = link_gl_program(positions,
                "void main(){gl_FragColor=vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
            GLuint framebuffer;
            glGenFramebuffers(1, &framebuffer);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, level);
            assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            glUseProgram(writer);
            glViewport(0, 0, 2, 2);
            attachment = public_color_attachment_draw(OPENGPU_TEXTURE_FORMAT_RGB10_A2, 256, 72);
            glBindFramebuffer(GL_FRAMEBUFFER, draw_framebuffer);
            glDeleteFramebuffers(1, &framebuffer);
            glUseProgram(0);
            glDeleteProgram(writer);
            const GLfloat red[] = {1, 0, 0, 1};
            clear_color_mip(GL_TEXTURE_2D, texture, draw_framebuffer, red);
            glViewport(0, 0, WIDTH, HEIGHT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, level);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level);
            expected[0] = UINT32_C(0xc00003ff);
        }
        glUseProgram(sample);
        const unsigned before = sample_expected.submits;
        color_mip_view = (struct color_mip_view_fixture){
            .format = OPENGPU_TEXTURE_FORMAT_RGB10_A2, .handle = attachment,
            .level = level, .rows = 2, .block_bytes = sizeof(packed[0]), .texels = expected, .rgb = format == GL_RGB,
        };
        for (unsigned filter = 0; filter < ARRAY_SIZE(filters); ++filter) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filters[filter]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filters[filter]);
            color_mip_view.linear = filters[filter] == GL_LINEAR;
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glFinish();
            assert(sample_expected.submits == before + filter + 1 && glGetError() == GL_NO_ERROR);
        }
        color_mip_view = (struct color_mip_view_fixture){0};
        glDeleteTextures(1, &texture);
    }
    glUseProgram(0);
    glDeleteProgram(sample);
}

static void public_rg_views(GLuint draw_framebuffer)
{
    const char *positions = "attribute vec4 a0; void main(){gl_Position=a0;}";
    const GLuint sample = link_gl_program(positions,
        "precision highp float; uniform sampler2D image;"
        "void main(){gl_FragColor=texture2D(image,gl_FragCoord.xy*0.25);}", 1, NULL);
    const GLuint writer = link_gl_program(positions,
        "precision highp float; void main(){gl_FragColor=vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    GLuint framebuffer;
    GLuint renderbuffer;
    glGenFramebuffers(1, &framebuffer);
    glGenRenderbuffers(1, &renderbuffer);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (unsigned channels = 1; channels <= 2; ++channels) {
        const GLenum gl_format = channels == 1 ? GL_RED : GL_RG;
        const unsigned native_format = channels == 1 ? OPENGPU_TEXTURE_FORMAT_R8 : OPENGPU_TEXTURE_FORMAT_RG8;
        GLubyte texels[] = {15, 31, 47, 63, 79, 95, 111, 127};
        GLuint texture;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, gl_format, 2, 2, 0, gl_format, GL_UNSIGNED_BYTE, texels);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glViewport(0, 0, 2, 2);
        glUseProgram(writer);
        const unsigned handle = public_color_attachment_draw(native_format, 0, 64 + 2 * channels);
        glScissor(1, 0, 1, 1);
        glEnable(GL_SCISSOR_TEST);
        glClearColor(1, 0, 1, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        texels[channels] = 255;
        if (channels == 2)
            texels[channels + 1] = 0;
        GLubyte read[16] = {0};
        glReadPixels(0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, read);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned p = 0; p < 4; ++p) {
            assert(read[4 * p] == texels[p * channels] &&
                read[4 * p + 1] == (channels == 2 ? texels[2 * p + 1] : 0) &&
                read[4 * p + 2] == 0 && read[4 * p + 3] == 255);
        }
        glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
        glRenderbufferStorage(GL_RENDERBUFFER, channels == 1 ? GL_R8 : GL_RG8, 2, 2);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
        assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        public_color_attachment_draw(native_format, 0, 64 + 2 * channels);
        glBindFramebuffer(GL_FRAMEBUFFER, draw_framebuffer);
        glViewport(0, 0, WIDTH, HEIGHT);
        glUseProgram(sample);
        color_mip_view = (struct color_mip_view_fixture){.format = native_format, .handle = handle,
            .rows = 2, .block_bytes = channels, .texels = texels, .linear = true};
        const unsigned before = sample_expected.submits;
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        assert(sample_expected.submits == before + 1 && glGetError() == GL_NO_ERROR);
        color_mip_view = (struct color_mip_view_fixture){0};
        glDeleteTextures(1, &texture);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glUseProgram(0);
    glDeleteProgram(writer);
    glDeleteProgram(sample);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &renderbuffer);
}

static void public_volume_texture(void)
{
    GLint extent;
    glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &extent);
    assert(extent == 256 && glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program("attribute vec4 a0; void main(){gl_Position=a0;}",
        "uniform sampler3D image;"
        "void main(){gl_FragColor=texture3D(image,vec3(gl_FragCoord.xy*0.25,0.75));}", 1, NULL);
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_3D, texture);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, 1);
    GLubyte data[32];
    memset(data, 0x83, sizeof(data));
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 2, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    glTexImage3D(GL_TEXTURE_3D, 1, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    glUseProgram(program);
    const unsigned before = sample_expected.submits;
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(sample_expected.submits == before + 1 && glGetError() == GL_NO_ERROR);
    public_fragment_lod_draw(PUBLIC_FRAGMENT_LOD "uniform sampler3D image;"
        "void main(){vec3 p=vec3(gl_FragCoord.xy*0.25,0.75);"
        "gl_FragColor=texture3DGradARB(image,p,vec3(0.25,0.0,0.5),vec3(0.0,0.25,0.75));}");
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
}

static void public_array_texture(GLenum target, GLuint draw_framebuffer)
{
    const bool single_row = target == GL_TEXTURE_1D_ARRAY;
    const unsigned base_height = single_row ? 1 : 2;
    const unsigned tail = PUBLIC_ARRAY_LAYERS - 1;
    const PFNGLFRAMEBUFFERTEXTURELAYEREXTPROC attach_layer = (PFNGLFRAMEBUFFERTEXTURELAYEREXTPROC)
        _glapi_get_proc_address("glFramebufferTextureLayerEXT");
    assert(attach_layer);
    const char *positions = "#version 120\nattribute vec4 a0; void main(){gl_Position=a0;}";
    const GLuint writer = link_gl_program(positions,
        "#version 120\nvoid main(){gl_FragColor=vec4(1.0);}", 1, NULL);
    const GLuint sample = link_gl_program(positions, single_row ?
        "#version 120\n#extension GL_EXT_texture_array : require\nuniform sampler1DArray image;"
        "void main(){gl_FragColor=texture1DArray(image,vec2(gl_FragCoord.x*0.25,255.0));}" :
        "#version 120\n#extension GL_EXT_texture_array : require\nuniform sampler2DArray image;"
        "void main(){gl_FragColor=texture2DArray(image,vec3(gl_FragCoord.xy*0.25,255.0));}", 1, NULL);
    GLuint texture, framebuffer;
    glGenTextures(1, &texture);
    glBindTexture(target, texture);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 1);
    uint32_t data[4 * PUBLIC_ARRAY_LAYERS];
    for (unsigned mip = 0; mip < 2; ++mip) {
        const unsigned width = 2 >> mip, height = mip ? 1 : base_height;
        const unsigned pixels = width * height;
        for (unsigned layer = 0; layer < PUBLIC_ARRAY_LAYERS; ++layer)
            for (unsigned i = 0; i < pixels; ++i)
                data[layer * pixels + i] = array_texel(mip, layer, i);
        if (single_row)
            glTexImage2D(target, mip, GL_RGBA8, width, PUBLIC_ARRAY_LAYERS, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
        else
            glTexImage3D(target, mip, GL_RGBA8, width, height, PUBLIC_ARRAY_LAYERS, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    }
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    attach_layer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, texture, 1, tail);
    assert(glGetError() == GL_NO_ERROR && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, 1, 1);
    glUseProgram(writer);
    const unsigned handle = public_color_attachment_draw(OPENGPU_TEXTURE_FORMAT_RGBA8,
        (PUBLIC_ARRAY_LAYERS * base_height + tail) * 64, sizeof(uint32_t));
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    uint32_t pixel = 0;
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &pixel);
    assert(glGetError() == GL_NO_ERROR && pixel == UINT32_C(0xff0000ff));

    glBindFramebuffer(GL_FRAMEBUFFER, draw_framebuffer);
    glViewport(0, 0, WIDTH, HEIGHT);
    glUseProgram(sample);
    array_fixture.handle = handle;
    array_fixture.height = base_height;
    const unsigned before = sample_expected.submits;
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(sample_expected.submits == before + 1 && glGetError() == GL_NO_ERROR);
    array_fixture.handle = 0;
    glUseProgram(0);
    glDeleteProgram(writer);
    glDeleteProgram(sample);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &texture);
}

static void public_cube_views(GLuint draw_framebuffer, bool packed, bool es)
{
    GLint limit;
    glGetIntegerv(GL_MAX_CUBE_MAP_TEXTURE_SIZE, &limit);
    assert(limit == 2048 && glGetError() == GL_NO_ERROR);
    const char *positions = "attribute vec4 a0; void main(){gl_Position=a0;}";
    const char *writer = "void main(){gl_FragColor=vec4(0.0,1.0,0.0,1.0);}";
    const GLuint program = es ? link_gl_program(positions,
        "precision highp float; uniform samplerCube image;"
        "void main(){gl_FragColor=textureCube(image,vec3(1.0,gl_FragCoord.xy*0.25-0.5));}", 1, NULL) : 0;
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_CUBE_MAP, texture);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const GLenum type = packed ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE;
    for (unsigned face = 0; face < ARRAY_SIZE(cube_face_texels); ++face) {
        const uint32_t value = cube_face_texels[face];
        const uint32_t level0[] = {value, value ^ 1u, value ^ 2u, value ^ 3u};
        const uint32_t level1 = value ^ 0x10002u;
        const GLenum target = GL_TEXTURE_CUBE_MAP_POSITIVE_X + face;
        glTexImage2D(target, 0, GL_RGBA, 2, 2, 0, GL_RGBA, type, level0);
        glTexImage2D(target, 1, GL_RGBA, 1, 1, 0, GL_RGBA, type, &level1);
    }
    assert(glGetError() == GL_NO_ERROR);
    if (!packed) {
        GLuint framebuffer;
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + CUBE_RENDER_FACE,
            texture, 1);
        assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glViewport(0, 0, 1, 1);
        const GLuint color_writer = link_gl_program(positions, es ?
            "precision highp float; void main(){gl_FragColor=vec4(0.0,1.0,0.0,1.0);}" : writer, 1, NULL);
        glUseProgram(color_writer);
        cube_fixture.handle = public_color_attachment_draw(OPENGPU_TEXTURE_FORMAT_RGBA8,
            6 * 128 + CUBE_RENDER_FACE * 64, sizeof(uint32_t));
        glClearColor(1, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        uint32_t pixel = 0;
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &pixel);
        assert(pixel == cube_clear_texel && glGetError() == GL_NO_ERROR);
        glBindFramebuffer(GL_FRAMEBUFFER, draw_framebuffer);
        glViewport(0, 0, WIDTH, HEIGHT);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteProgram(color_writer);
    }
    cube_fixture.format = packed ? OPENGPU_TEXTURE_FORMAT_RGB10_A2 : OPENGPU_TEXTURE_FORMAT_RGBA8;
    if (es) {
        glUseProgram(program);
        const unsigned before = sample_expected.submits;
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        assert(sample_expected.submits == before + 1 && glGetError() == GL_NO_ERROR);
        glUseProgram(0);
        glDeleteProgram(program);
    } else {
        public_fragment_lod_draw(PUBLIC_FRAGMENT_LOD "uniform samplerCube image;"
            "void main(){gl_FragColor=textureCubeLod(image,vec3(1.0,gl_FragCoord.xy*0.25-0.5),1.0);}");
    }
    memset(&cube_fixture, 0, sizeof(cube_fixture));
    glDeleteTextures(1, &texture);
}

static void public_depth_cube_views(GLuint draw_framebuffer)
{
    const char *positions = "attribute vec4 a0; void main(){gl_Position=a0;}";
    const GLuint writer = link_gl_program(positions,
        "precision highp float; void main(){gl_FragColor=vec4(1.0);}", 1, NULL);
    const GLuint sample = link_gl_program(positions,
        "precision highp float; uniform samplerCube image;"
        "void main(){vec2 uv=gl_FragCoord.xy*0.75-1.5;"
        "gl_FragColor=vec4(textureCube(image,vec3(uv.x,-1.0,uv.y),0.75).r);}", 1, NULL);
    const struct {
        GLenum format, type;
        unsigned storage, attachment, bytes;
    } cases[] = {
        {GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16, 1, 2},
        {GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT24, 2, 4},
        {GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, OPENGPU_TEXTURE_FORMAT_DEPTH24_STENCIL8, 4, 4},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i) {
        GLuint texture, framebuffer;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_CUBE_MAP, texture);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        for (unsigned face = 0; face < ARRAY_SIZE(cube_face_texels); ++face) {
            for (unsigned mip = 0; mip < 2; ++mip) {
                const unsigned extent = 2 >> mip;
                uint16_t depth16[4];
                uint32_t depth32[4];
                for (unsigned pixel = 0; pixel < extent * extent; ++pixel) {
                    const unsigned value = depth_cube_value(face, mip, pixel);
                    depth16[pixel] = value * 0x101u;
                    depth32[pixel] = cases[i].format == GL_DEPTH_STENCIL ?
                        (value * UINT32_C(0x010101) << 8) | (0x50u + face) : value * UINT32_C(0x01010101);
                }
                const void *data = cases[i].bytes == 2 ? (const void *)depth16 : (const void *)depth32;
                glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, mip, cases[i].format, extent, extent,
                    0, cases[i].format, cases[i].type, data);
            }
        }
        assert(glGetError() == GL_NO_ERROR);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        const GLenum face = GL_TEXTURE_CUBE_MAP_POSITIVE_X + CUBE_RENDER_FACE;
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, face, texture, 1);
        if (cases[i].format == GL_DEPTH_STENCIL)
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, face, texture, 1);
        assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glViewport(0, 0, 1, 1);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_ALWAYS);
        glUseProgram(writer);
        cube_fixture.handle = public_attachment_draw(GL_PROTECTED_DEPTH_SLOT, cases[i].attachment,
            6 * 128 + CUBE_RENDER_FACE * 64, cases[i].bytes);
        glClearDepthf(1.0f);
        glClear(GL_DEPTH_BUFFER_BIT);
        glDepthFunc(GL_LESS);
        glDisable(GL_DEPTH_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, draw_framebuffer);
        glViewport(0, 0, WIDTH, HEIGHT);
        glDeleteFramebuffers(1, &framebuffer);
        glUseProgram(sample);
        const unsigned before = sample_expected.submits;
        cube_fixture.format = cases[i].storage;
        cube_fixture.depth_bytes = cases[i].bytes;
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glFinish();
        assert(sample_expected.submits == before + 1 && glGetError() == GL_NO_ERROR);
        memset(&cube_fixture, 0, sizeof(cube_fixture));
        glDeleteTextures(1, &texture);
    }
    glUseProgram(0);
    glDeleteProgram(writer);
    glDeleteProgram(sample);
    puts("Public GLES depth cube faces and biased linear sampling retained both original mips and packed stencil.");
}

static GLuint bind_gl_positions(const void *data, GLsizeiptr bytes, GLsizei stride, GLsizei height)
{
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, bytes, data, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, NULL);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, WIDTH, height);
    glDisable(GL_DITHER);
    return buffer;
}

static GLuint bind_gl_triangle(void)
{
    return bind_gl_positions(gl_positions, sizeof(gl_positions), 0, HEIGHT);
}

static void close_sample_preflight_session(void)
{
    for (unsigned h = 1; h < next_bo; h++)
        if (bos[h].native_owned)
            maybe_free(h);
    assert(!native_kernel_session_destroy(session));
    session = NULL;
}

static int wait_public_attachmentless(unsigned handle, int *status)
{
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    assert(visibility_fixture.active && !visibility_fixture.pending);
    visibility_fixture.pending = native_sample_gl_visibility_live(session, sample_live_directory, &sample_live_plan);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static unsigned held_waits;
static bool release_wait;
static bool interrupt_wait;
static bool fail_wait;

static int wait_public_sync(unsigned handle, int *status)
{
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    if (fail_wait)
        return -EIO;
    if (!release_wait) {
        ++held_waits;
        return -ETIME;
    }
    if (interrupt_wait) {
        interrupt_wait = false;
        return -EINTR;
    }
    return sample_fixture_wait(handle, status);
}

static struct st_context_iface *shared_gl_context(struct st_manager *manager,
    struct st_context_iface *issuer)
{
    struct st_context_attribs attribs = {.profile = ST_PROFILE_DEFAULT, .major = 1};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *peer = st_api_create_context(manager, &attribs, &error, issuer);
    assert(peer && error == ST_CONTEXT_SUCCESS &&
           opengpu_gallium_context_id(peer->pipe) != opengpu_gallium_context_id(issuer->pipe));
    return peer;
}

/* The CPU peer deliberately times out the issuing context's ordinary draw.
 * Keep its real syncobj pending until a second GL context waits for it. */
static void public_pending_sync(struct st_manager *manager, struct st_context_iface *issuer)
{
    struct st_context_iface *peer = shared_gl_context(manager, issuer);
    const unsigned before = sample_expected.submits;
    release_wait = false;
    held_waits = 0;
    native_sync_wait = wait_public_sync;
    glDrawArrays(GL_TRIANGLES, 0, 3);
    const unsigned handle = sample_expected.syncobj;
    assert(sample_expected.submits == before + 1 && held_waits == 1 && live_sync[handle]);
    GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    assert(sync && glIsSync(sync) && glGetError() == GL_NO_ERROR);
    /* A new scope must not include work submitted before its begin. */
    struct pipe_context *origin = issuer->pipe;
    struct pipe_query *later = origin->create_query(origin, PIPE_QUERY_OCCLUSION_COUNTER, 0);
    const unsigned begins = visibility_fixture.begins;
    errno = 0;
    assert(later && !origin->begin_query(origin, later) && errno == ETIME);
    assert(visibility_fixture.begins == begins && !visibility_fixture.active && !sync_status[handle]);
    assert(st_api_make_current(peer, NULL, NULL) && glIsSync(sync));
    GLint value = -1;
    glGetSynciv(sync, GL_SYNC_STATUS, 1, NULL, &value);
    assert(value == GL_UNSIGNALED);
    assert(glClientWaitSync(sync, 0, 0) == GL_TIMEOUT_EXPIRED);
    assert(glClientWaitSync(sync, GL_SYNC_FLUSH_COMMANDS_BIT, 1) == GL_TIMEOUT_EXPIRED);
    assert(held_waits >= 4 && !sync_status[handle] && !native_kernel_syncobj_status(session, handle));

    /* A failed wait ioctl must not make dependent resource maps visible.
     * Unlike an execution error, this failure has no completion receipt. */
    struct pipe_screen *screen = manager->screen;
    struct pipe_context *failed = screen->context_create(screen, NULL, 0);
    struct pipe_fence_handle *held = NULL;
    issuer->pipe->flush(issuer->pipe, &held, 0);
    assert(failed && held && held->syncobj == handle);
    struct pipe_query *primitives = failed->create_query(failed, PIPE_QUERY_PRIMITIVES_EMITTED, 0);
    assert(primitives && failed->begin_query(failed, primitives));
    failed->set_active_query_state(failed, false);
    struct opengpu_native_joint_view bytes = view(screen, 64, 0);
    const struct pipe_box box = {.width = 1, .height = 1, .depth = 1};
    struct pipe_transfer *transfer = NULL;
    fail_wait = true;
    failed->fence_server_sync(failed, held);
    fail_wait = false;
    failed->set_active_query_state(failed, true);
    union pipe_query_result result = {.u64 = 51};
    assert(!failed->end_query(failed, primitives));
    assert(!failed->get_query_result(failed, primitives, true, &result) && result.u64 == 51);
    errno = 0;
    assert(!failed->begin_query(failed, primitives) && errno == EIO);
    failed->destroy_query(failed, primitives);
    errno = 0;
    assert(!failed->buffer_map(failed, bytes.resource, 0, PIPE_MAP_READ, &box, &transfer) &&
           !transfer && errno == EIO && !sync_status[handle]);
    screen->fence_reference(screen, &held, NULL);
    failed->destroy(failed);

    release_wait = true;
    interrupt_wait = true;
    glWaitSync(sync, 0, GL_TIMEOUT_IGNORED);
    assert(glGetError() == GL_NO_ERROR && !interrupt_wait && sync_status[handle] == 1 &&
           native_kernel_syncobj_status(session, handle) == 1);
    assert(glClientWaitSync(sync, 0, 0) == GL_ALREADY_SIGNALED);
    const uint8_t *ptr = peer->pipe->buffer_map(peer->pipe, bytes.resource, 0, PIPE_MAP_READ, &box, &transfer);
    assert(ptr && transfer && *ptr == 0xa5);
    peer->pipe->buffer_unmap(peer->pipe, transfer);
    pipe_resource_reference(&bytes.resource, NULL);
    glDeleteSync(sync);
    assert(!glIsSync(sync) && live_sync[handle] && glGetError() == GL_NO_ERROR);
    assert(st_api_make_current(issuer, NULL, NULL));
    peer->destroy(peer);
    assert(origin->begin_query(origin, later) && origin->end_query(origin, later));
    assert(origin->get_query_result(origin, later, true, &result) && !result.u64);
    assert(visibility_fixture.begins == begins + 1 && !visibility_fixture.active);
    origin->destroy_query(origin, later);
    native_sync_wait = sample_fixture_wait;
    puts("Shared GL sync passed pending polls, interrupted server wait and failed-wait isolation.");
}

static void finish_shared_visibility(struct st_manager *manager, struct st_context_iface *issuer)
{
    const unsigned handle = sample_expected.syncobj;
    assert(live_sync[handle] && sync_status[handle] == 1);
    struct st_context_iface *peer = shared_gl_context(manager, issuer);
    GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    assert(sync && glIsSync(sync) && glGetError() == GL_NO_ERROR);
    assert(st_api_make_current(peer, NULL, NULL));
    issuer->destroy(issuer);
    assert(glIsSync(sync) && live_sync[handle]);
    glWaitSync(sync, 0, GL_TIMEOUT_IGNORED);
    assert(glClientWaitSync(sync, 0, 0) == GL_ALREADY_SIGNALED);
    GLint value = -1;
    glGetSynciv(sync, GL_SYNC_STATUS, 1, NULL, &value);
    assert(value == GL_SIGNALED && !live_sync[handle]);
    glDeleteSync(sync);
    assert(!glIsSync(sync) && glGetError() == GL_NO_ERROR);
    assert(st_api_make_current(NULL, NULL, NULL));
    peer->destroy(peer);
    puts("Shared GL sync retained the draw fence across issuer teardown and released it on completion.");
}

static void public_attachmentless_draw(GLuint attached, GLuint previous_program,
                                      unsigned live_layers, unsigned live_samples)
{
    typedef void (GLAPIENTRY *framebuffer_parameter_fn)(GLenum, GLenum, GLint);
    const framebuffer_parameter_fn parameter =
        (framebuffer_parameter_fn)_glapi_get_proc_address("glFramebufferParameteri");
    assert(parameter);
    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLenum none = GL_NONE;
    glDrawBuffers(1, &none);
    glReadBuffer(GL_NONE);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT);
    parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_WIDTH, WIDTH);
    parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_HEIGHT, HEIGHT);
    parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_LAYERS, 1);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint program = link_gl_program("attribute vec4 a0; void main(){gl_Position=a0;}",
        "void main(){}", 1, NULL);
    glUseProgram(program);
    GLuint query;
    glGenQueries(1, &query);
    GLint max_width, max_height, max_layers, max_framebuffer_samples;
    glGetIntegerv(GL_MAX_FRAMEBUFFER_WIDTH, &max_width);
    glGetIntegerv(GL_MAX_FRAMEBUFFER_HEIGHT, &max_height);
    glGetIntegerv(GL_MAX_FRAMEBUFFER_LAYERS, &max_layers);
    glGetIntegerv(GL_MAX_FRAMEBUFFER_SAMPLES, &max_framebuffer_samples);
    assert(glGetError() == GL_NO_ERROR && max_width == 2048 && max_height == 2048 &&
           max_layers == PUBLIC_ARRAY_LAYERS && max_framebuffer_samples == 4);
    const unsigned layer_counts[] = {1, 2, PUBLIC_ARRAY_LAYERS};
    const unsigned layer_cases = sample_live_directory ? 1 : ARRAY_SIZE(layer_counts);
    const unsigned max_samples = sample_live_directory ? live_samples : 4;
    for (unsigned i = 0; i < layer_cases; ++i) {
        const unsigned layers = sample_live_directory ? live_layers : layer_counts[i];
        parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_LAYERS, layers);
        visibility_fixture.attachmentless_layers = layers;
        for (unsigned samples = sample_live_directory ? live_samples : 1; samples <= max_samples; samples *= 2) {
            parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_SAMPLES, samples == 1 ? 0 : samples);
            assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            const unsigned before = sample_expected.submits;
            visibility_fixture.attachmentless_samples = samples;
            glBeginQuery(GL_SAMPLES_PASSED, query);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glEndQuery(GL_SAMPLES_PASSED);
            GLuint result;
            glGetQueryObjectuiv(query, GL_QUERY_RESULT, &result);
            assert(glGetError() == GL_NO_ERROR && result == WIDTH * HEIGHT * samples &&
                   sample_expected.submits == before + 1);
        }
    }
    parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_LAYERS, max_layers + 1);
    assert(glGetError() == GL_INVALID_VALUE);
    visibility_fixture.attachmentless_samples = 0;
    glDeleteQueries(1, &query);
    glUseProgram(previous_program);
    glDeleteProgram(program);
    puts(sample_live_directory ? "Mesa attachmentless device visibility: PASS" :
         "Mesa attachmentless 1/2/256-layer submissions and modeled visibility: PASS");
    glBindFramebuffer(GL_FRAMEBUFFER, attached);
    glDeleteFramebuffers(1, &framebuffer);
}

static void public_bounded_pixel_read(bool es)
{
    const PFNGLREADNPIXELSARBPROC read_pixels =
        (PFNGLREADNPIXELSARBPROC)_glapi_get_proc_address(es ? "glReadnPixels" : "glReadnPixelsARB");
    assert(read_pixels);
    /* Distinguish both axes so swapped or repeated pixels cannot pass. */
    GLint scissor[4];
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    assert(!glIsEnabled(GL_SCISSOR_TEST));
    glEnable(GL_SCISSOR_TEST);
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            glScissor(x, y, 1, 1);
            glClearColor(x, y, 1, 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    }
    glDisable(GL_SCISSOR_TEST);
    glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
    assert(glGetError() == GL_NO_ERROR);
    /* Independent byte offsets for two visible rows of two RGBA8 pixels. */
    const struct {
        GLint x, y, alignment, row_length, skip;
        unsigned first, stride;
    } cases[] = {
        { 0,  0, 4, 5, 1, 24, 20},
        {-1, -1, 4, 5, 1, 48, 20},
        {-1, -1, 8, 0, 0, 20, 16},
    };
    enum { GUARD = 16, ROW_BYTES = 8 };
    const GLubyte rows[2][ROW_BYTES] = {
        {0,   0, 255, 255, 255,   0, 255, 255},
        {0, 255, 255, 255, 255, 255, 255, 255},
    };
    GLubyte bytes[128], expected[sizeof(bytes)];
    GLuint pbo;
    glGenBuffers(1, &pbo);
    for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i) {
        const GLint x = cases[i].x, y = cases[i].y;
        const unsigned first = GUARD + cases[i].first, second = first + cases[i].stride;
        const GLsizei end = second + ROW_BYTES - GUARD;
        assert(second + ROW_BYTES + GUARD <= sizeof(bytes));
        glPixelStorei(GL_PACK_ALIGNMENT, cases[i].alignment);
        glPixelStorei(GL_PACK_ROW_LENGTH, cases[i].row_length);
        glPixelStorei(GL_PACK_SKIP_ROWS, cases[i].skip);
        glPixelStorei(GL_PACK_SKIP_PIXELS, cases[i].skip);
        memset(expected, 0xa5, sizeof(expected));
        memset(bytes, 0xa5, sizeof(bytes));
        read_pixels(x, y, 2 - x, 2 - y, GL_RGBA, GL_UNSIGNED_BYTE, end - 1, bytes + GUARD);
        assert(glGetError() == GL_INVALID_OPERATION && !memcmp(bytes, expected, sizeof(bytes)));
        read_pixels(x, y, 2 - x, 2 - y, GL_RGBA, GL_UNSIGNED_BYTE, end, bytes + GUARD);
        assert(glGetError() == GL_NO_ERROR);
        memcpy(expected + first, rows[0], ROW_BYTES);
        memcpy(expected + second, rows[1], ROW_BYTES);
        assert(!memcmp(bytes, expected, sizeof(bytes)));

        glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
        memset(bytes, 0xa5, sizeof(bytes));
        for (int missing = 1; missing >= 0; --missing) {
            const GLsizei size = GUARD + end - missing;
            glBufferData(GL_PIXEL_PACK_BUFFER, size, bytes, GL_STREAM_READ);
            assert(glGetError() == GL_NO_ERROR);
            read_pixels(x, y, 2 - x, 2 - y, GL_RGBA, GL_UNSIGNED_BYTE, end, (void *)(uintptr_t)GUARD);
            assert(glGetError() == (missing ? GL_INVALID_OPERATION : GL_NO_ERROR));
            const void *mapped = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, size, GL_MAP_READ_BIT);
            assert(mapped && !memcmp(mapped, missing ? bytes : expected, size));
            assert(glUnmapBuffer(GL_PIXEL_PACK_BUFFER));
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    glDeleteBuffers(1, &pbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    assert(glGetError() == GL_NO_ERROR);
    glClearColor(0, 0, 0, 0);
    puts("Bounded pixel read preserved skipped bytes and destination guards: PASS");
}

static void public_bounded_uniform_read(bool es)
{
    const PFNGLGETNUNIFORMFVARBPROC read_float =
        (PFNGLGETNUNIFORMFVARBPROC)_glapi_get_proc_address(es ? "glGetnUniformfv" : "glGetnUniformfvARB");
    const PFNGLGETNUNIFORMIVARBPROC read_int =
        (PFNGLGETNUNIFORMIVARBPROC)_glapi_get_proc_address(es ? "glGetnUniformiv" : "glGetnUniformivARB");
    assert(read_float && read_int);
    const GLuint program = es ? link_gl_program(
        "#version 320 es\nvoid main() { gl_Position = vec4(0.0); }",
        "#version 320 es\nprecision highp float; uniform vec4 value; uniform highp uvec4 bits;"
        "uniform mat2x3 basis[2]; out vec4 color; void main() {"
        "color = value + vec4(bits) + vec4((basis[0] + basis[1]) * value.xy, 0.0); }", 0, NULL) : link_gl_program(
        "#version 120\nvoid main() { gl_Position = gl_Vertex; }",
        "#version 120\nuniform vec4 value; uniform mat2x3 basis[2]; void main() {"
        "gl_FragColor = value + vec4((basis[0] + basis[1]) * value.xy, 0.0); }", 0, NULL);
    GLint previous;
    glGetIntegerv(GL_CURRENT_PROGRAM, &previous);
    glUseProgram(program);
    const GLint location = glGetUniformLocation(program, "value");
    assert(location >= 0);
    glUniform4f(location, 1, -2, 3, -4);
    assert(glGetError() == GL_NO_ERROR);

    const GLfloat expected_float[] = {1, -2, 3, -4};
    const GLint expected_int[] = {1, -2, 3, -4};
    GLfloat float_values[] = {-123, -123, -123, -123, -123, -123};
    GLint int_values[] = {-123, -123, -123, -123, -123, -123};
    read_float(program, location, sizeof(expected_float) - 1, float_values + 1);
    assert(glGetError() == GL_INVALID_OPERATION);
    read_int(program, location, sizeof(expected_int) - 1, int_values + 1);
    assert(glGetError() == GL_INVALID_OPERATION);
    for (unsigned i = 0; i < ARRAY_SIZE(float_values); ++i)
        assert(float_values[i] == -123 && int_values[i] == -123);

    read_float(program, location, sizeof(expected_float), float_values + 1);
    assert(glGetError() == GL_NO_ERROR && !memcmp(float_values + 1, expected_float, sizeof(expected_float)));
    read_int(program, location, sizeof(expected_int), int_values + 1);
    assert(glGetError() == GL_NO_ERROR && !memcmp(int_values + 1, expected_int, sizeof(expected_int)));
    assert(float_values[0] == -123 && float_values[5] == -123 && int_values[0] == -123 && int_values[5] == -123);

    /* Each location returns one packed matrix, without vec3 column padding. */
    const GLint basis[] = {glGetUniformLocation(program, "basis[0]"),
                           glGetUniformLocation(program, "basis[1]")};
    assert(basis[0] >= 0 && basis[1] >= 0 && basis[0] != basis[1]);
    const GLfloat matrices[] = {1, 2, 3, 4, 5, 6, -7, -8, -9, -10, -11, -12};
    glUniformMatrix2x3fv(basis[0], 2, GL_FALSE, matrices);
    assert(glGetError() == GL_NO_ERROR);
    for (unsigned i = 0; i < ARRAY_SIZE(basis); ++i) {
        GLfloat result[] = {-123, -123, -123, -123, -123, -123, -123, -123};
        const GLsizei size = 6 * sizeof(GLfloat);
        read_float(program, basis[i], size - 1, result + 1);
        assert(glGetError() == GL_INVALID_OPERATION);
        for (unsigned j = 0; j < ARRAY_SIZE(result); ++j)
            assert(result[j] == -123);
        read_float(program, basis[i], size, result + 1);
        assert(glGetError() == GL_NO_ERROR && !memcmp(result + 1, matrices + 6 * i, size));
        assert(result[0] == -123 && result[7] == -123);
    }

    if (es) {
        const PFNGLGETNUNIFORMUIVPROC read_uint =
            (PFNGLGETNUNIFORMUIVPROC)_glapi_get_proc_address("glGetnUniformuiv");
        const GLint bits = glGetUniformLocation(program, "bits");
        assert(read_uint && bits >= 0);
        const GLuint expected[] = {0, 1, 0x80000000u, 0xffffffffu};
        GLuint actual[] = {99, 99, 99, 99, 99, 99};
        glUniform4uiv(bits, 1, expected);
        assert(glGetError() == GL_NO_ERROR);
        read_uint(program, bits, sizeof(expected) - 1, actual + 1);
        assert(glGetError() == GL_INVALID_OPERATION);
        for (unsigned i = 0; i < ARRAY_SIZE(actual); ++i)
            assert(actual[i] == 99);
        read_uint(program, bits, sizeof(expected), actual + 1);
        assert(glGetError() == GL_NO_ERROR && !memcmp(actual + 1, expected, sizeof(expected)));
        assert(actual[0] == 99 && actual[5] == 99);
    }
    glUseProgram(previous);
    glDeleteProgram(program);
    puts("Bounded uniform reads preserved destination guards: PASS");
}

static int public_visibility_preflight(const char *path, bool attachmentless, const char *directory,
                                       unsigned live_layers, unsigned live_samples)
{
    assert(!getenv("MESA_GL_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE") &&
           !getenv("MESA_GLSL_VERSION_OVERRIDE") && !getenv("MESA_GLES_VERSION_OVERRIDE"));
    sample_preflight_load(path);
    native_parameter_query = visibility_fixture_parameter;
    visibility_fixture.features = OPENGPU_DRIVER_FEATURE_NATIVE_VISIBILITY_QUERY;
    struct pipe_screen *screen = sample_preflight_screen();
    assert(!screen->get_param(screen, PIPE_CAP_OCCLUSION_QUERY) &&
           !screen->get_param(screen, PIPE_CAP_CONDITIONAL_RENDER));
    screen->destroy(screen);
    visibility_fixture.features |= OPENGPU_DRIVER_FEATURE_NATIVE_COUNTED_VISIBILITY_QUERY;
    screen = sample_preflight_screen();
    if (attachmentless) {
        assert(screen->get_param(screen, PIPE_CAP_FRAMEBUFFER_NO_ATTACHMENT));
        for (unsigned samples = 1; samples <= 4; samples *= 2)
            assert(screen->is_format_supported(screen, PIPE_FORMAT_NONE, PIPE_TEXTURE_2D,
                                               samples, samples, PIPE_BIND_RENDER_TARGET));
        assert(!screen->is_format_supported(screen, PIPE_FORMAT_NONE, PIPE_TEXTURE_2D,
                                            8, 8, PIPE_BIND_RENDER_TARGET));
        assert(!screen->is_format_supported(screen, PIPE_FORMAT_NONE, PIPE_TEXTURE_2D,
                                            4, 2, PIPE_BIND_RENDER_TARGET));
    }
    const bool fp32_filtering = pipe_opengpu_screen_native_fp32_filtering(opengpu_screen_gpu(screen));
    assert(!!screen->get_param(screen, PIPE_CAP_TEXTURE_FLOAT_LINEAR) == fp32_filtering);
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_DEFAULT, .major = 1};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_ARB_occlusion_query ") &&
           strstr(extensions, "GL_ARB_occlusion_query2 ") &&
           strstr(extensions, "GL_NV_conditional_render "));
    assert(strstr(extensions, "GL_EXT_texture_sRGB ") && strstr(extensions, "GL_EXT_texture_sRGB_decode "));
    assert(strstr(extensions, "GL_ARB_texture_float ") && strstr(extensions, "GL_EXT_texture_array ") &&
           strstr(extensions, "GL_ARB_shader_texture_lod "));
    assert(!strstr(extensions, "GL_EXT_transform_feedback "));
    GLint layers;
    glGetIntegerv(GL_MAX_ARRAY_TEXTURE_LAYERS, &layers);
    assert(glGetError() == GL_NO_ERROR && layers == PUBLIC_ARRAY_LAYERS);
    assert(!strstr(extensions, "GL_ARB_texture_rg ") && !strstr(extensions, "GL_EXT_texture_snorm ") &&
           !strstr(extensions, "GL_EXT_packed_float "));
    printf("Default OpenGL %s, GLSL %s, with the modeled query capabilities.\n",
           (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));
    visibility_fixture.context = opengpu_gallium_context_id(context->pipe);
    session = sample_preflight_open_session(visibility_fixture.context);
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = visibility_fixture_ioctl;
    native_sync_wait = sample_fixture_wait;
    if (directory) {
        assert(attachmentless);
        sample_live_directory = directory;
        native_sync_wait = wait_public_attachmentless;
        const GLuint buffer = bind_gl_triangle();
        public_attachmentless_draw(0, 0, live_layers, live_samples);
        assert(sample_expected.submits == 1 && sample_expected.waits == 1);
        glDeleteBuffers(1, &buffer);
        finish_shared_visibility(&manager, context);
        close_sample_preflight_session();
        screen->destroy(screen);
        return 0;
    }

    const gl_multisample_storage_fn storage =
        (gl_multisample_storage_fn)_glapi_get_proc_address("glRenderbufferStorageMultisampleEXT");
    assert(storage);
    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLuint color[] = {
        new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, HEIGHT),
        new_sample_renderbuffer(storage, GL_RGBA8, 4, WIDTH, HEIGHT),
    };
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color[0]);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_ARB_robustness "));
    public_bounded_pixel_read(false);
    public_bounded_uniform_read(false);
    const GLuint program = link_gl_program("attribute vec4 a0; void main(){gl_Position=a0;}",
        "void main(){gl_FragColor=vec4(0.25,0.5,0.75,1.0);}", 1, NULL);
    glUseProgram(program);
    const GLuint buffer = bind_gl_triangle();
    GLuint queries[2], result;
    glGenQueries(ARRAY_SIZE(queries), queries);
    glBeginQuery(GL_SAMPLES_PASSED, queries[0]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    context->pipe->set_active_query_state(context->pipe, false);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    context->pipe->set_active_query_state(context->pipe, true);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color[1]);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glEndQuery(GL_SAMPLES_PASSED);
    glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT_AVAILABLE, &result);
    assert(result == GL_TRUE);
    glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &result);
    assert(result == WIDTH * HEIGHT * 5);
    glBeginQuery(GL_SAMPLES_PASSED, queries[0]);
    glEndQuery(GL_SAMPLES_PASSED);
    glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &result);
    assert(result == 0);
    glBeginQuery(GL_ANY_SAMPLES_PASSED, queries[1]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glEndQuery(GL_ANY_SAMPLES_PASSED);
    glGetQueryObjectuiv(queries[1], GL_QUERY_RESULT, &result);
    assert(result == GL_TRUE && glGetError() == GL_NO_ERROR);
    assert(sample_expected.submits == 4 && sample_expected.waits == 4 &&
           visibility_fixture.begins == 4 && visibility_fixture.ends == 4);
    public_pending_sync(&manager, context);
    glBeginQuery(GL_SAMPLES_PASSED, queries[0]);
    visibility_fixture.fail_end = true;
    glEndQuery(GL_SAMPLES_PASSED);
    assert(glGetError() == GL_OUT_OF_MEMORY);
    glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &result);
    assert(!result && glGetError() == GL_NO_ERROR);
    glBeginQuery(GL_SAMPLES_PASSED, queries[0]);
    glEndQuery(GL_SAMPLES_PASSED);
    glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &result);
    assert(!result && glGetError() == GL_NO_ERROR);

    struct pipe_context *pipe = context->pipe;
    struct pipe_query *saturated = pipe->create_query(pipe, PIPE_QUERY_OCCLUSION_COUNTER, 0);
    union pipe_query_result exact;
    assert(saturated && pipe->begin_query(pipe, saturated));
    assert(!pipe->get_query_result(pipe, saturated, false, &exact));
    visibility_fixture.pending = UINT64_MAX - 3u;
    pipe->set_active_query_state(pipe, false);
    pipe->set_active_query_state(pipe, true);
    visibility_fixture.pending = 10;
    assert(pipe->end_query(pipe, saturated));
    assert(pipe->get_query_result(pipe, saturated, false, &exact) && exact.u64 == UINT64_MAX);
    struct pipe_context *peer = screen->context_create(screen, NULL, 0);
    assert(peer && opengpu_gallium_context_id(peer) != opengpu_gallium_context_id(pipe));
    exact.u64 = 37;
    assert(!peer->get_query_result(peer, saturated, false, &exact) && exact.u64 == 37);
    assert(!peer->get_query_result(peer, saturated, true, &exact) && exact.u64 == 37);
    errno = 0;
    peer->render_condition(peer, saturated, true, PIPE_RENDER_COND_WAIT);
    assert(errno == EINVAL);
    peer->set_active_query_state(peer, false);
    assert(!peer->begin_query(peer, saturated));
    peer->set_active_query_state(peer, true);
    assert(!peer->begin_query(peer, saturated));
    assert(!peer->end_query(peer, saturated));
    errno = 0;
    peer->destroy_query(peer, saturated);
    assert(errno == EINVAL);
    peer->destroy(peer);
    assert(pipe->get_query_result(pipe, saturated, true, &exact) && exact.u64 == UINT64_MAX);
    pipe->destroy_query(pipe, saturated);

    struct pipe_query *conservative = pipe->create_query(pipe, PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE, 0);
    assert(conservative && pipe->begin_query(pipe, conservative));
    visibility_fixture.pending = 2;
    assert(pipe->end_query(pipe, conservative));
    assert(pipe->get_query_result(pipe, conservative, true, &exact) && exact.b);
    pipe->destroy_query(pipe, conservative);

    if (attachmentless)
        public_attachmentless_draw(framebuffer, program, 0, 0);

    public_conditional_draws(framebuffer, color, queries[0], queries[1]);
    public_srgb_texture_views(GL_TEXTURE_1D, framebuffer);
    public_srgb_texture_views(GL_TEXTURE_2D, framebuffer);
    public_float_texture_views(framebuffer, fp32_filtering);
    public_packed_texture_views(framebuffer, false);
    public_volume_texture();
    public_array_texture(GL_TEXTURE_1D_ARRAY, framebuffer);
    public_array_texture(GL_TEXTURE_2D_ARRAY, framebuffer);
    public_cube_views(framebuffer, false, false);
    glDeleteQueries(ARRAY_SIZE(queries), queries);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(ARRAY_SIZE(color), color);
    finish_shared_visibility(&manager, context);
    close_sample_preflight_session();
    attribs.profile = ST_PROFILE_OPENGL_ES2;
    attribs.major = 2;
    struct gl_constants es_limits = {0};
    struct gl_extensions es_formats = {0};
    struct st_config_options es_options = {0};
    st_init_limits(screen, &es_limits, &es_formats, API_OPENGLES2);
    st_init_extensions(screen, &es_limits, &es_formats, &es_options, API_OPENGLES2);
    assert(es_formats.ARB_texture_rg && es_formats.EXT_packed_float &&
           es_formats.EXT_texture_snorm && es_formats.EXT_texture_shared_exponent &&
           es_formats.EXT_texture_array && es_limits.MaxArrayTextureLayers == PUBLIC_ARRAY_LAYERS &&
           es_formats.ARB_shader_texture_lod);
    const bool depth_cube = screen->get_param(screen, PIPE_CAP_TEXTURE_SHADOW_MAP) != 0;
    assert(es_formats.OES_depth_texture_cube_map == depth_cube);
    assert(!screen->is_format_supported(screen, PIPE_FORMAT_R11G11B10_FLOAT, PIPE_TEXTURE_2D,
        0, 0, PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW));
    context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_OES_texture_float ") &&
           strstr(extensions, "GL_OES_texture_half_float ") &&
           !!strstr(extensions, "GL_OES_texture_float_linear ") == fp32_filtering &&
           strstr(extensions, "GL_OES_texture_half_float_linear ") &&
           strstr(extensions, "GL_EXT_texture_type_2_10_10_10_REV ") &&
           strstr(extensions, "GL_EXT_texture_rg "));
    assert(!!strstr(extensions, "GL_OES_depth_texture_cube_map ") == depth_cube);
    printf("Default %s, %s, exposes packed 2:10:10:10 texture uploads.\n",
           (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));
    visibility_fixture.context = opengpu_gallium_context_id(context->pipe);
    session = sample_preflight_open_session(visibility_fixture.context);
    assert(session);
    const GLuint es_buffer = bind_gl_triangle();
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLuint es_color;
    glGenRenderbuffers(1, &es_color);
    glBindRenderbuffer(GL_RENDERBUFFER, es_color);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, es_color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    public_packed_texture_views(framebuffer, true);
    public_rg_views(framebuffer);
    public_cube_views(framebuffer, true, true);
    public_cube_views(framebuffer, false, true);
    if (depth_cube)
        public_depth_cube_views(framebuffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &es_color);
    glDeleteBuffers(1, &es_buffer);
    assert(st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    close_sample_preflight_session();
    manager.destroy(&manager);
    screen->destroy(screen);
    native_kernel_profile_destroy(profile);
    no_leaks();
    puts("Public OpenGL occlusion and Gallium query preflight: original 1x/4x draws, pause, saturation and error recovery passed with modeled query retirement.");
    puts("Public conditional rendering: all four modes, draw submission, clear, blit pixels and multisample resolve passed the CPU preflight.");
    puts("Public sRGB textures: mip clears and decode changes retained the original 1D and 2D storage.");
    printf("Public RGBA16F linear and RGBA32F %s sampling retained the original cleared mip. GLES exposed the corresponding filters.\n",
           fp32_filtering ? "linear" : "nearest");
    puts("Public packed RGB/RGBA uploads and packed mip rendering retained the original 10:10:10:2 texels.");
    puts("Public GLES R8 and RG8 FBO views retained their original backing through draw, clear, readback and sampling.");
    puts("Mesa ES negotiation accepted the native packed-float and signed-normalized sampler formats.");
    puts("Public OpenGL RGBA8 volume sampling passed with the original two-mip resource.");
    puts("Public GLES cube sampling retained all original packed faces at both mip levels.");
    puts("Public GLES RGBA8 cube face draw and clear retained the original mip, adjacent faces and other level.");
    return 0;
}
