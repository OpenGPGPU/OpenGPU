/* SPDX-License-Identifier: MIT */

static const GLfloat public_border_float[4] = {0, 1, 1, 0};
static const GLuint public_border_uint[4] = {73, 11, 207, 199};
static struct drm_opengpu_compute_uniform_view public_texture_views[OPENGPU_LINKED_TEXTURE_IMAGE_UNITS_PER_STAGE];
static unsigned public_texture_count, public_texture_color, public_mrt_colors[4];

static int submit_public_textured_draw(struct drm_opengpu_submit_native_binned *request)
{
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        assert(!public_texture_color && !images[i].index && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int submit_public_border_textures(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 2 &&
           list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    for (unsigned i = 0; i < list->count; ++i) {
        const struct drm_opengpu_joint_texture_binding *entry = &entries[i].binding;
        const bool integer = entry->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8UI;
        assert(entry->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && entry->unit == i);
        assert(integer || entry->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8);
        assert(entry->view.width == 2 && entry->view.height == 2 && entry->view.level_count == 1);
        assert(entry->view.wrap_s == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER);
        /* Mesa emits nearest mip selection for integer textures, even with one level. */
        const unsigned min_filter = integer ? OPENGPU_TEXTURE_SAMPLER_MIN_NEAREST_MIPMAP_NEAREST :
            OPENGPU_TEXTURE_SAMPLER_MIN_LINEAR;
        assert(entry->view.min_filter == min_filter && entry->view.mag_filter == !integer);
        assert(entries[i].border_flags == OPENGPU_JOINT_TEXTURE_HAS_BORDER_COLOR);
        assert(integer ? !memcmp(entries[i].border_int, public_border_uint, sizeof(public_border_uint)) :
                         !memcmp(entries[i].border_float, public_border_float, sizeof(public_border_float)));
        assert(entry->texels.handle);
        public_texture_views[i] = entry->texels;
    }
    assert(public_texture_views[0].handle != public_texture_views[1].handle &&
           entries[0].binding.view.format != entries[1].binding.view.format);
    public_texture_count = list->count;
    return submit_public_textured_draw(request);
}

static int wait_public_textures(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    native_sample_gl_textures_live(session, sample_live_directory, public_texture_views, public_texture_count);
    unsigned bindings = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(sample_live_plan.bindings); ++i)
        if (sample_live_plan.bindings[i].handle)
            bindings = i + 1;
    assert(bindings);
    native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, bindings,
                                 &public_texture_color, 1, false);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static int wait_public_mrt_textures(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    native_sample_gl_textures_live(session, sample_live_directory, public_texture_views, public_texture_count);
    unsigned bindings = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(sample_live_plan.bindings); ++i)
        if (sample_live_plan.bindings[i].handle)
            bindings = i + 1;
    assert(bindings && public_mrt_colors[0] && public_mrt_colors[1] &&
           public_mrt_colors[2] && public_mrt_colors[3]);
    native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, bindings,
                                 public_mrt_colors, ARRAY_SIZE(public_mrt_colors), false);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static struct st_context_iface *public_texture_context_ex(struct st_manager *manager, const char *path,
    const char *directory, int (*submit)(unsigned long, void *), bool desktop, bool es32)
{
    assert(!getenv("MESA_GL_VERSION_OVERRIDE") && !getenv("MESA_GLES_VERSION_OVERRIDE") &&
           !getenv("MESA_GLSL_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE"));
    sample_preflight_load(path);
    sample_live_directory = directory;
    *manager = (struct st_manager){.screen = sample_preflight_screen(), .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = desktop ? ST_PROFILE_DEFAULT : ST_PROFILE_OPENGL_ES2,
                                        .major = desktop ? 1 : (es32 ? 3 : 2),
                                        .minor = desktop ? 0 : (es32 ? 2 : 0)};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    assert(desktop || !strncmp((const char *)glGetString(GL_VERSION), "OpenGL ES 3.", 12));
    session = sample_preflight_open_session(opengpu_gallium_context_id(context->pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit;
    native_sync_wait = wait_public_textures;
    return context;
}

static struct st_context_iface *public_texture_context(struct st_manager *manager, const char *path,
    const char *directory, int (*submit)(unsigned long, void *), bool desktop)
{
    return public_texture_context_ex(manager, path, directory, submit, desktop, false);
}

static void close_public_texture_context(struct st_manager *manager, struct st_context_iface *context)
{
    struct pipe_screen *screen = manager->screen;
    assert(glGetError() == GL_NO_ERROR && st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    close_sample_preflight_session();
    manager->destroy(manager);
    screen->destroy(screen);
    native_kernel_profile_destroy(profile);
    no_leaks();
}

enum public_stencil_case { STENCIL_UPLOAD, STENCIL_CLEAR, STENCIL_ARRAY };

static int submit_public_stencil_texture(unsigned long request, void *argument)
{
    assert(request == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *draw = argument;
    assert(draw->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && draw->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)draw->reserved[1];
    assert(list && list->count == 1 &&
           (list->version == 1 || list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION));
    const struct drm_opengpu_joint_texture_binding *entry = (const void *)(uintptr_t)list->bindings;
    assert(entry->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && !entry->unit);
    assert(entry->view.format == OPENGPU_TEXTURE_FORMAT_STENCIL_INDEX8 ||
           entry->view.format == OPENGPU_TEXTURE_FORMAT_X24_STENCIL8);
    assert(entry->texels.handle && entry->view.width == 2 && entry->view.height == 2 &&
           entry->view.level_count == 1 && entry->view.mag_filter == OPENGPU_TEXTURE_SAMPLER_MAG_NEAREST);
    if (!sample_live_directory) {
        const struct bo *buffer = &bos[entry->texels.handle];
        const unsigned bytes = entry->view.format == OPENGPU_TEXTURE_FORMAT_STENCIL_INDEX8 ? 1 : 4;
        const unsigned pitch = 64;
        const bool array = entry->view.layers == 2;
        const unsigned layer_pitch = array ? 2 * pitch : 0;
        assert((array || entry->view.layers == 1) && entry->view.levels[0].row_pitch == pitch &&
               entry->view.levels[0].layer_pitch == layer_pitch);
        assert(buffer->data && entry->texels.offset + layer_pitch + pitch + 2 * bytes <= buffer->size);
        const uint8_t *texels = buffer->data + entry->texels.offset + bytes - 1;
        assert(texels[0] == 3 && texels[bytes] == 7 &&
               texels[pitch] == 11 && texels[pitch + bytes] == (array ? 19 : 23));
        if (array)
            assert(texels[layer_pitch] == 29 && texels[layer_pitch + bytes] == 47 &&
                   texels[layer_pitch + pitch] == 67 && texels[layer_pitch + pitch + bytes] == 89);
    }
    public_texture_views[0] = entry->texels;
    public_texture_count = 1;
    return submit_public_textured_draw(draw);
}

static int public_stencil_texture(const char *path, const char *directory, enum public_stencil_case stencil_case)
{
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, directory, submit_public_stencil_texture, false);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_OES_texture_stencil8 "));
    if (!directory && stencil_case == STENCIL_CLEAR) {
        struct pipe_screen *screen = manager.screen;
        const struct pipe_resource template = {
            .target = PIPE_TEXTURE_2D_ARRAY,
            .format = PIPE_FORMAT_X24S8_UINT,
            .width0 = 2,
            .height0 = 2,
            .depth0 = 1,
            .array_size = 2,
            .last_level = 1,
            .bind = PIPE_BIND_SAMPLER_VIEW,
        };
        assert(screen->is_format_supported(screen, template.format, template.target, 1, 1, template.bind));
        assert(!screen->is_format_supported(screen, template.format, template.target, 2, 2, template.bind));
        assert(!screen->is_format_supported(screen, template.format, template.target, 1, 1,
                                            PIPE_BIND_DEPTH_STENCIL));
        struct pipe_resource *resource = screen->resource_create(screen, &template);
        assert(resource);
        pipe_resource_reference(&resource, NULL);
    }
    GLuint texture, framebuffer;
    static const GLubyte stencil[] = {3, 7, 11, 19, 29, 47, 67, 89};
    const bool array = stencil_case == STENCIL_ARRAY;
    const GLenum target = array ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
    glGenTextures(1, &texture);
    glBindTexture(target, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (array)
        glTexImage3D(target, 0, GL_STENCIL_INDEX8, 2, 2, 2, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, stencil);
    else
        glTexImage2D(target, 0, GL_STENCIL_INDEX8, 2, 2, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, stencil);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);

    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    if (array)
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, texture, 0, 1);
    else
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, target, texture, 0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    GLint bits;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
                                           GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &bits);
    assert(bits == 8 && glGetError() == GL_NO_ERROR);
    if (stencil_case == STENCIL_CLEAR) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(1, 1, 1, 1);
        glClearStencil(23);
        glClear(GL_STENCIL_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        assert(glGetError() == GL_NO_ERROR);
    }
    if (array)
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, 0, 0, 0);
    else
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, target, 0, 0);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 2);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint buffer = bind_gl_positions(gl_positions, sizeof(gl_positions), 4 * sizeof(float), 2);
    const GLuint program = link_gl_program("#version 300 es\n in vec4 a0; void main(){gl_Position=a0;}", array ?
        "#version 300 es\n precision highp float; precision highp usampler2DArray;"
        "uniform usampler2DArray stencilImage; layout(location=0) out vec4 color;"
        "void main(){int x=int(gl_FragCoord.x),y=int(gl_FragCoord.y);"
        "int layer=(x+3*(y-1))/2+1-y;"
        "uint s=texelFetch(stencilImage,ivec3(x%2,y,layer),0).r;"
        "color=vec4(float(s)*(1.0/255.0),0.0,0.0,1.0);}" :
        "#version 300 es\n precision highp float; precision highp usampler2D;"
        "uniform usampler2D stencilImage; layout(location=0) out vec4 color;"
        "void main(){uint s=texelFetch(stencilImage,ivec2(gl_FragCoord.x*0.5,gl_FragCoord.y),0).r;"
        "color=vec4(float(s)*(1.0/255.0),0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "stencilImage"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[2][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 2, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 2; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const unsigned index = array ? 4 * (x / 2) + 2 * y + x % 2 : 2 * y + x / 2;
                const GLubyte value = stencil_case == STENCIL_CLEAR && index == 3 ? 23 : stencil[index];
                const GLubyte expected[] = {value, 0, 0, 255};
                assert(!memcmp(pixels[y][x], expected, sizeof(expected)));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteTextures(1, &texture);
    close_public_texture_context(&manager, context);
    puts(directory ? "Default OpenGL ES standalone stencil texture completed with device readback." :
                     "Default GLES standalone stencil upload, attachment and original texture submission: PASS");
    return 0;
}

static unsigned public_stencil_raster_images[2];

static int submit_public_stencil_raster(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *draw = argument;
    assert(draw->version == OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION && draw->plan_count == 1);
    const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)draw->frame;
    const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)draw->states;
    assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_DEPTH_FORMAT_WORD] == 4);
    assert(!state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_DEPTHENABLE_WORD] &&
           !state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_DEPTHWRITE_WORD] &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_STENCILENABLE_WORD]);
    assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_FRONT_REFERENCE_WORD] == 37 &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_FRONT_WRITEMASK_WORD] == 0x3f &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_FRONT_DEPTHPASS_WORD] == PIPE_STENCIL_OP_REPLACE);
    const struct opengpu_native_frame_resource *resources = (const void *)(uintptr_t)draw->resources;
    for (unsigned i = 0; i < draw->resource_count; ++i) {
        if (resources[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        assert((resources[i].index == 0 || resources[i].index == 4) && resources[i].access == 3);
        public_stencil_raster_images[resources[i].index == 4] = resources[i].gem_handle;
    }
    assert(public_stencil_raster_images[0] && public_stencil_raster_images[1]);
    assert(!native_kernel_syncobj_register(session, draw->out_syncobj));
    const int error = native_kernel_submit(session, draw, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(draw->fence_seqno);
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)draw->plans;
    sample_live_plan = plan->draw;
    sample_expected.syncobj = draw->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int wait_public_stencil_raster(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, 1,
        public_stencil_raster_images, ARRAY_SIZE(public_stencil_raster_images), false);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static int public_stencil_raster(const char *path, const char *directory)
{
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, directory, submit_public_stencil_raster, false);
    native_sync_wait = wait_public_stencil_raster;
    GLuint texture, framebuffer;
    static const GLubyte stencil[2][WIDTH] = {{3, 71, 139, 19}, {67, 135, 203, 51}};
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_STENCIL_INDEX8, WIDTH, 2, 0, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, stencil);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_TEXTURE_2D, texture, 0);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 2);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 0, 2, 2);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 37, 0xff);
    glStencilMask(0x3f);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    const GLuint buffer = bind_gl_positions(gl_positions, sizeof(gl_positions), 4 * sizeof(float), 2);
    const GLuint program = link_gl_program("#version 300 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 300 es\n precision highp float; out vec4 color; void main(){color=vec4(1.0);}", 1, NULL);
    glUseProgram(program);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[2][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 2, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 2; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                for (unsigned channel = 0; channel < 4; ++channel)
                    assert(pixels[y][x][channel] == (x == 1 || x == 2 ? 255 : 0));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteTextures(1, &texture);
    close_public_texture_context(&manager, context);
    puts(directory ? "Default OpenGL ES standalone stencil texture completed with device readback." :
                     "Default GLES standalone stencil raster submission: PASS");
    return 0;
}

static int public_border_textures(const char *path, const char *directory)
{
    enum { height = 1, stride = 2048, position_bytes = 4 * sizeof(float) };
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, directory, submit_public_border_textures, false);
    assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_EXT_texture_border_clamp "));
    const struct gl_context *mesa = _glapi_get_context();
    assert(mesa && mesa->Const.MaxVertexAttribStride == stride);
    printf("Default GLES state tracker initialized a %u-byte vertex attribute stride limit.\n",
           mesa->Const.MaxVertexAttribStride);
    fflush(stdout);
    const PFNGLTEXPARAMETERIUIVEXTPROC set_uint =
        (PFNGLTEXPARAMETERIUIVEXTPROC)_glapi_get_proc_address("glTexParameterIuivEXT");
    const PFNGLGETTEXPARAMETERIUIVEXTPROC get_uint =
        (PFNGLGETTEXPARAMETERIUIVEXTPROC)_glapi_get_proc_address("glGetTexParameterIuivEXT");
    assert(set_uint && get_uint);
    GLuint framebuffer, textures[2];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    GLubyte positions[2 * stride + position_bytes];
    memset(positions, 0xa5, sizeof(positions));
    for (unsigned i = 0; i < 3; ++i)
        memcpy(positions + i * stride, gl_positions + i * 4, position_bytes);
    const GLuint buffer = bind_gl_positions(positions, sizeof(positions), stride, height);
    glGenTextures(ARRAY_SIZE(textures), textures);
    const unsigned units[] = {3, 5};
    const GLubyte texels[2][16] = {
        {64, 128, 0, 255, 192, 0, 128, 255, 32, 96, 224, 255, 224, 64, 32, 255},
        {48, 15, 23, 33, 160, 27, 39, 51, 120, 59, 71, 83, 195, 87, 99, 111},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(textures); ++i) {
        glActiveTexture(GL_TEXTURE0 + units[i]);
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, i ? GL_RGBA8UI : GL_RGBA8, 2, 2, 0,
                     i ? GL_RGBA_INTEGER : GL_RGBA, GL_UNSIGNED_BYTE, texels[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, i ? GL_NEAREST : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, i ? GL_NEAREST : GL_LINEAR);
    }
    GLuint seen_uint[4];
    set_uint(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, public_border_uint);
    get_uint(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, seen_uint);
    assert(!memcmp(seen_uint, public_border_uint, sizeof(seen_uint)));
    glActiveTexture(GL_TEXTURE0 + units[0]);
    GLfloat seen_float[4];
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, public_border_float);
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, seen_float);
    assert(!memcmp(seen_float, public_border_float, sizeof(seen_float)));

    const GLuint program = link_gl_program("#version 300 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 300 es\n precision highp float; precision highp usampler2D;"
        "uniform sampler2D normalizedImage; uniform usampler2D integerImage;"
        "layout(location=0) out vec4 color;"
        "void main(){vec2 p=vec2(0.5*gl_FragCoord.x-0.375,0.25);"
        "color=vec4(texture(normalizedImage,p).rgb,float(texture(integerImage,p).r)*(1.0/255.0));}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "normalizedImage"), units[0]);
    glUniform1i(glGetUniformLocation(program, "integerImage"), units[1]);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        const GLubyte expected[4][4] = {
            {16, 223, 191, 73}, {96, 96, 32, 48}, {144, 64, 160, 160}, {0, 255, 255, 73},
        };
        GLubyte pixels[WIDTH][4];
        glReadPixels(0, 0, WIDTH, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR && !memcmp(pixels, expected, sizeof(expected)));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(ARRAY_SIZE(textures), textures);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    puts(directory ? "Default OpenGL ES border textures completed with device readback." :
                     "Default OpenGL ES border textures passed original normalized and integer submission.");
    return 0;
}

static int submit_public_texture_capacity(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    const unsigned units = ARRAY_SIZE(public_texture_views);
    assert(list && list->count == 2 * units &&
           list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    for (unsigned slot = 0; slot < units; ++slot) {
        const struct drm_opengpu_joint_texture_binding *vertex = &entries[slot].binding;
        const struct drm_opengpu_joint_texture_binding *fragment = &entries[units + slot].binding;
        assert(vertex->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX && vertex->unit == slot &&
               fragment->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && fragment->unit == slot &&
               !memcmp(&vertex->view, &fragment->view, sizeof(vertex->view)) &&
               !memcmp(&vertex->texels, &fragment->texels, sizeof(vertex->texels)) &&
               vertex->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8UI && vertex->view.width == WIDTH &&
               vertex->view.height == 1 && vertex->view.level_count == 1 &&
               vertex->texels.handle && vertex->texels.bytes == WIDTH * 4);
        for (unsigned previous = 0; previous < slot; ++previous)
            assert(vertex->texels.handle != public_texture_views[previous].handle);
        public_texture_views[slot] = vertex->texels;
    }
    public_texture_count = units;
    return submit_public_textured_draw(request);
}

static int legacy_vertex_texture_parameter(unsigned param, uint64_t *value)
{
    return param == OPENGPU_PARAM_NATIVE_VERTEX_TEXTURES ? -EINVAL : sample_preflight_parameter(param, value);
}

static int public_texture_capacity(const char *path, const char *directory)
{
    const unsigned height = 1; /* All four source coordinates vary along X. */
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, directory, submit_public_texture_capacity, false);
    if (!directory) {
        native_parameter_query = legacy_vertex_texture_parameter;
        struct pipe_screen *legacy = sample_preflight_screen();
        assert(legacy->get_shader_param(legacy, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) == 8 &&
               legacy->get_shader_param(legacy, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) == 16);
        legacy->destroy(legacy);
        native_parameter_query = sample_preflight_parameter;
    }
    GLint vertex_limit, limit, combined;
    glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, &vertex_limit);
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &limit);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &combined);
    printf("Default GLES reported %d vertex, %d fragment and %d combined texture units.\n", vertex_limit, limit, combined);
    fflush(stdout);
    assert(limit == (GLint)ARRAY_SIZE(public_texture_views) && vertex_limit == limit &&
           combined >= limit + vertex_limit && glGetError() == GL_NO_ERROR);

    const char *vertex =
        "#version 300 es\n precision highp int; precision highp usampler2D;"
        "in vec4 a0; flat out uint vertexSum; uniform usampler2D vertexImages[%d];"
        "void main(){vec2 p0=vec2(0.125,0.5),p1=vec2(0.375,0.5),"
        "p2=vec2(0.625,0.5),p3=vec2(0.875,0.5); gl_Position=a0;"
        "uint s=textureLod(vertexImages[0],p0,0.0).r+textureLod(vertexImages[1],p1,0.0).r"
        "+textureLod(vertexImages[2],p2,0.0).r+textureLod(vertexImages[3],p3,0.0).r;"
        "s+=textureLod(vertexImages[4],p1,0.0).r+textureLod(vertexImages[5],p2,0.0).r"
        "+textureLod(vertexImages[6],p3,0.0).r+textureLod(vertexImages[7],p0,0.0).r;"
        "s+=textureLod(vertexImages[8],p2,0.0).r+textureLod(vertexImages[9],p3,0.0).r"
        "+textureLod(vertexImages[10],p0,0.0).r+textureLod(vertexImages[11],p1,0.0).r;"
        "vertexSum=s+textureLod(vertexImages[12],p3,0.0).r+textureLod(vertexImages[13],p0,0.0).r"
        "+textureLod(vertexImages[14],p1,0.0).r+textureLod(vertexImages[15],p2,0.0).r%s;}";
    const char *fragment =
        "#version 300 es\n precision highp float; precision highp int; precision highp usampler2D;"
        "flat in uint vertexSum; uniform usampler2D images[%d]; layout(location=0) out vec4 color;"
        "void main(){vec2 p=vec2(gl_FragCoord.x*0.25,0.5);"
        "uint r=texture(images[0],p).r+texture(images[1],p).r+texture(images[2],p).r+texture(images[3],p).r;"
        "uint g=texture(images[4],p).r+texture(images[5],p).r+texture(images[6],p).r+texture(images[7],p).r;"
        "uint b=texture(images[8],p).r+texture(images[9],p).r+texture(images[10],p).r+texture(images[11],p).r;"
        "uint a=texture(images[12],p).r+texture(images[13],p).r+texture(images[14],p).r+texture(images[15],p).r%s;"
        "color=vec4(r,g,b,a^(vertexSum^1020u))*(1.0/255.0);}";
    char vertex_shader[1024], fragment_shader[1024];
    int length = snprintf(fragment_shader, sizeof(fragment_shader), fragment, limit, "");
    assert(length > 0 && (size_t)length < sizeof(fragment_shader));
    length = snprintf(vertex_shader, sizeof(vertex_shader), vertex, vertex_limit + 1, "+textureLod(vertexImages[16],p0,0.0).r");
    assert(length > 0 && (size_t)length < sizeof(vertex_shader));
    glDeleteProgram(link_gl_program(vertex_shader, fragment_shader, 1, "Too many vertex shader texture samplers"));
    length = snprintf(vertex_shader, sizeof(vertex_shader), vertex, vertex_limit, "");
    assert(length > 0 && (size_t)length < sizeof(vertex_shader));
    length = snprintf(fragment_shader, sizeof(fragment_shader), fragment, limit + 1, "+texture(images[16],p).r");
    assert(length > 0 && (size_t)length < sizeof(fragment_shader));
    glDeleteProgram(link_gl_program(vertex_shader, fragment_shader, 1, "Too many fragment shader texture samplers"));

    GLuint framebuffer, textures[ARRAY_SIZE(public_texture_views)];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint buffer = bind_gl_triangle();
    glViewport(0, 0, WIDTH, height);
    glGenTextures(ARRAY_SIZE(textures), textures);
    GLint units[ARRAY_SIZE(textures)];
    for (unsigned slot = 0; slot < ARRAY_SIZE(textures); ++slot) {
        const unsigned channel = slot / 4, bit = slot % 4;
        GLubyte texels[WIDTH][4] = {{0}};
        texels[(channel + bit) % 4][0] = 17u << bit;
        units[slot] = combined - 1 - (GLint)slot;
        glActiveTexture(GL_TEXTURE0 + units[slot]);
        glBindTexture(GL_TEXTURE_2D, textures[slot]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, WIDTH, 1, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, texels);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    length = snprintf(fragment_shader, sizeof(fragment_shader), fragment, limit, "");
    assert(length > 0 && (size_t)length < sizeof(fragment_shader));
    const GLuint program = link_gl_program(vertex_shader, fragment_shader, 1, NULL);
    glUseProgram(program);
    glUniform1iv(glGetUniformLocation(program, "vertexImages[0]"), ARRAY_SIZE(units), units);
    glUniform1iv(glGetUniformLocation(program, "images[0]"), ARRAY_SIZE(units), units);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[WIDTH][4];
        glReadPixels(0, 0, WIDTH, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned x = 0; x < WIDTH; ++x)
            for (unsigned channel = 0; channel < 4; ++channel)
                assert(pixels[x][channel] == (17u << ((x + 4 - channel) % 4)));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(ARRAY_SIZE(textures), textures);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    puts(directory ? "Default OpenGL ES sixteen vertex and fragment textures completed with device readback." :
                     "Default OpenGL ES sixteen textures per stage passed original texture submission.");
    return 0;
}

static const GLubyte public_astc_blocks[2][16] = {
    {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x20, 0x20, 0xa0, 0xa0, 0, 0, 0xff, 0xff},
    {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x80, 0x80, 0x40, 0x40, 0, 0, 0xff, 0xff},
};

static const unsigned astc_footprints[][2] = {
    {4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6},
    {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12},
};
static unsigned public_astc_count = 1;
static bool public_astc_srgb, public_texture_etc2, public_astc_block_modes;

static int submit_public_astc(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == public_astc_count &&
           list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    for (unsigned slot = 0; slot < list->count; ++slot) {
        const struct drm_opengpu_joint_texture_binding *entry = &entries[slot].binding;
        const unsigned format = public_texture_etc2 ? OPENGPU_TEXTURE_FORMAT_RGB8_ETC2 + slot :
            OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR + 2 * slot + public_astc_srgb;
        const unsigned width = public_astc_block_modes ? 152 : public_texture_etc2 ? 8 : 2 * astc_footprints[slot][0];
        const unsigned height = public_texture_etc2 ? 4 : astc_footprints[slot][1];
        const unsigned bytes = (public_astc_block_modes ? 38 : 2) * opengpu_compute_texture_formats[format].block_bytes;
        assert(entry->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && entry->unit == slot &&
               !entries[slot].border_flags && entry->view.format == format &&
               entry->view.width == width && entry->view.height == height && entry->view.level_count == 1 &&
               entry->texels.handle && entry->texels.bytes == bytes);
        public_texture_views[slot] = entry->texels;
    }
    public_texture_count = list->count;
    return submit_public_textured_draw(request);
}

enum public_astc_recipe { ASTC_VOID_EXTENT, ASTC_SUBIMAGE, ASTC_BLOCK_MODES, ASTC_BLOCK_MODES_SRGB };

static int public_gles_astc(const char *path, const char *directory, enum public_astc_recipe recipe)
{
    const bool subimage = recipe == ASTC_SUBIMAGE;
    public_astc_block_modes = recipe == ASTC_BLOCK_MODES || recipe == ASTC_BLOCK_MODES_SRGB;
    public_astc_srgb = recipe == ASTC_BLOCK_MODES_SRGB;
    /* Block modes use an 8x3 frame (one 16x16 frame tile) over the 152x4
     * texture: pixel (x,y) samples block y*8+x+9 texel (2,2). */
    const unsigned columns = public_astc_block_modes ? 8 : WIDTH;
    const unsigned rows = public_astc_block_modes ? 3 : 1;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, directory, submit_public_astc, false);
    assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_KHR_texture_compression_astc_ldr "));

    GLuint framebuffer, texture;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, columns, rows);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint buffer = bind_gl_triangle();
    glViewport(0, 0, columns, rows);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    const PFNGLCOMPRESSEDTEXIMAGE2DPROC upload =
        (PFNGLCOMPRESSEDTEXIMAGE2DPROC)_glapi_get_proc_address("glCompressedTexImage2D");
    assert(upload);
    GLubyte blocks[38][16] = {{0}};
    if (public_astc_block_modes) {
        for (unsigned block = 0; block < 24; ++block)
            compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, block, blocks[block]);
        /* Block 24 has an illegal zero header. Block 25 is an HDR void extent.
         * Blocks 26/27 are CEM 2 HDR luminance blocks and 28/29 CEM 3 HDR
         * luminance+alpha blocks (unsupported modes, hence the error color
         * like the padding blocks). */
        memcpy(blocks[25], public_astc_blocks[0], sizeof(blocks[25]));
        blocks[25][1] |= 2;
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 24, blocks[26]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 25, blocks[27]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 26, blocks[28]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 27, blocks[29]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 28, blocks[30]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 29, blocks[31]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 30, blocks[32]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 31, blocks[33]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 32, blocks[34]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 33, blocks[35]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 34, blocks[36]);
        compressed_catalog_block(OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR, 35, blocks[37]);
    } else {
        memcpy(blocks[0], public_astc_blocks[0], sizeof(blocks[0]));
        memcpy(blocks[1], public_astc_blocks[subimage ? 0 : 1], sizeof(blocks[1]));
    }
    const unsigned block_count = public_astc_block_modes ? 38 : 2;
    upload(GL_TEXTURE_2D, 0, public_astc_srgb ? GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR :
             GL_COMPRESSED_RGBA_ASTC_4x4_KHR,
           4 * block_count, 4, 0, block_count * sizeof(blocks[0]), blocks);
    assert(glGetError() == GL_NO_ERROR);
    if (subimage) {
        const PFNGLCOMPRESSEDTEXSUBIMAGE2DPROC update =
            (PFNGLCOMPRESSEDTEXSUBIMAGE2DPROC)_glapi_get_proc_address("glCompressedTexSubImage2D");
        assert(update);
        update(GL_TEXTURE_2D, 0, 2, 0, 4, 4, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,
               sizeof(blocks[1]), public_astc_blocks[1]);
        assert(glGetError() == GL_INVALID_OPERATION);
        update(GL_TEXTURE_2D, 0, 4, 0, 4, 4, GL_COMPRESSED_RGBA_ASTC_4x4_KHR,
               sizeof(blocks[1]), public_astc_blocks[1]);
        assert(glGetError() == GL_NO_ERROR);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    char fragment[256];
    const int fragment_length = snprintf(fragment, sizeof(fragment),
        "#version 300 es\n precision highp float; uniform sampler2D blocks; out vec4 color;"
        "void main(){color=texture(blocks,vec2(%s,0.5));}",
        public_astc_block_modes ?
            "(gl_FragCoord.x*4.0+gl_FragCoord.y*32.0+36.5)*0.0065789474" :
            "gl_FragCoord.x*0.25");
    assert(fragment_length > 0 && (size_t)fragment_length < sizeof(fragment));
    const GLuint program = link_gl_program(
        "#version 300 es\n in vec4 a0; void main(){gl_Position=a0;}", fragment, 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "blocks"), 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[3][8][4];
        glReadPixels(0, 0, columns, rows, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        if (public_astc_block_modes) {
            /* Catalog blocks 2/3 use a 2x2 dual-plane weight grid with
             * high-precision quantization; blocks 6/7 share CEM 12 across
             * two partitions (seeds 0 and 3 put texel (2,2) in partitions
             * 0 and 1); blocks 8/9 use CEM 4 luminance+alpha endpoints;
             * blocks 10/11 use CEM 0 luminance endpoints; blocks 12/13 use
             * CEM 1 derived luminance endpoints with zero delta; blocks
             * 14/15 are HDR general blocks (CEM 9/13); the LDR endpoint
             * unit unpacks base/offset pairs with the blue contract, so
             * they decode to (124,173,174,255) and (74,88,74,102); blocks
             * 16/17 use per-partition formats (CEM 12 + CEM 8); blocks
             * 18/19 use CEM 5 base/offset luminance+alpha endpoints;
             * blocks 20/21 use CEM 6 scaled luminance endpoints; blocks
             * 22/23 use CEM 10 scaled RGBA endpoints.
             * Both endpoints match per partition, so every weight decodes
             * to that partition's color. sRGB blocks decode to linear
             * light; alpha and the rejected-block magenta are unchanged. */
            /* The positive-constant coordinate lands thirteen blocks ahead:
             * pixel (x,y) samples block x+8y+13 texel 2 (uniform per
             * block). Blocks 24/25 (illegal header, HDR void extent),
             * 26/27 (unsupported CEM 2), 28/29 (unsupported CEM 3),
             * 30/31 (unsupported CEM 7), 32/33 (unsupported CEM 11),
             * 34/35 (unsupported CEM 14) and 36 (unsupported CEM 15,
             * pixel row 2 column 7) are magenta; block 37 (CEM 15) is
             * uploaded but unsampled. */
            static const GLubyte expected_linear[3][8][4] = {{
                {88, 88, 88, 255}, {124, 173, 174, 255}, {74, 88, 74, 102}, {85, 170, 136, 255},
                {34, 221, 119, 255}, {173, 173, 173, 231}, {52, 52, 52, 90}, {200, 76, 144, 255},
            }, {
                {45, 90, 15, 255}, {200, 76, 144, 60}, {45, 90, 15, 200}, {255, 0, 255, 255},
                {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255},
            }, {
                {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255},
                {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255},
            }};
            static const GLubyte expected_srgb[3][8][4] = {{
                {25, 25, 25, 255}, {51, 107, 108, 255}, {17, 25, 17, 102}, {23, 103, 63, 255},
                {4, 184, 47, 255}, {107, 107, 107, 231}, {9, 9, 9, 90}, {147, 18, 71, 255},
            }, {
                {7, 26, 1, 255}, {147, 18, 71, 60}, {7, 26, 1, 200}, {255, 0, 255, 255},
                {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255},
            }, {
                {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255},
                {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255}, {255, 0, 255, 255},
            }};
            const GLubyte (*expected)[8][4] = public_astc_srgb ? expected_srgb : expected_linear;
            assert(!memcmp(pixels, expected, sizeof(expected_linear)));
        } else {
            for (unsigned x = 0; x < WIDTH; ++x) {
                const GLubyte *block = public_astc_blocks[x / 2];
                const GLubyte expected[] = {block[8], block[10], 0, 255};
                assert(!memcmp(pixels[0][x], expected, sizeof(expected)));
            }
        }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    const char *label = public_astc_block_modes ? (public_astc_srgb ? " sRGB block modes" : " block modes") :
        subimage ? " subimage" : "";
    printf("Default OpenGL ES native ASTC%s %s.\n", label,
        directory ? "completed with device readback" : "passed original compressed submission");
    return 0;
}

static int public_gles_compressed_matrix(const char *path, const char *directory, bool srgb, bool etc2)
{
    const unsigned count = etc2 ? 10 : ARRAY_SIZE(astc_footprints);
    public_astc_count = count;
    public_astc_srgb = srgb;
    public_texture_etc2 = etc2;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, directory, submit_public_astc, false);
    if (!etc2)
        assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_KHR_texture_compression_astc_ldr "));
    const PFNGLCOMPRESSEDTEXIMAGE2DPROC upload =
        (PFNGLCOMPRESSEDTEXIMAGE2DPROC)_glapi_get_proc_address("glCompressedTexImage2D");
    assert(upload);

    GLuint framebuffer, textures[ARRAY_SIZE(astc_footprints)];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint buffer = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    glGenTextures(count, textures);
    GLint units[ARRAY_SIZE(astc_footprints)];
    GLubyte expected[WIDTH][4] = {{0}};
    char fragment[2048] =
        "#version 300 es\n precision highp float; uniform sampler2D blocks[14]; out vec4 color;"
        "void main(){vec2 p=vec2(gl_FragCoord.x*0.25,0.5);color=vec4(0.0);";
    size_t length = strlen(fragment);
    for (unsigned slot = 0; slot < count; ++slot) {
        GLubyte blocks[32] = {0};
        GLenum format;
        unsigned width, height, bytes, weight = 17u << (slot % 4);
        const char *sample = "texture(blocks[%u],p).r";
        if (etc2) {
            const unsigned native = OPENGPU_TEXTURE_FORMAT_RGB8_ETC2 + slot;
            const unsigned block_bytes = opengpu_compute_texture_formats[native].block_bytes;
            GLubyte next[16] = {0};
            compressed_catalog_block(native, 0, blocks);
            compressed_catalog_block(native, 1, next);
            memcpy(blocks + block_bytes, next, block_bytes);
            bytes = 2 * block_bytes;
            width = 8;
            height = 4;
            format = slot < 6 ? GL_COMPRESSED_RGB8_ETC2 + slot : GL_COMPRESSED_R11_EAC + slot - 6;
            if (slot >= 2 && slot <= 5)
                sample = "texture(blocks[%u],p).a";
            else if (slot == 7)
                sample = "(texture(blocks[%u],p).r*0.5+0.5)";
            else if (slot == 8)
                sample = "texture(blocks[%u],p).g";
            else if (slot == 9) {
                sample = "(texture(blocks[%u],p).g*0.5+0.5)";
                weight = 68;
            }
        } else {
            memcpy(blocks, public_astc_blocks, sizeof(blocks));
            for (unsigned block = 0; block < 2; ++block) {
                const unsigned offset = 16 * block;
                const GLubyte red = (slot % 2 == block) ? (srgb ? 128 : 255) : 0;
                blocks[offset + 8] = blocks[offset + 9] = red;
                blocks[offset + 10] = blocks[offset + 11] = slot;
                if (red)
                    for (unsigned x = block * 2; x < block * 2 + 2; ++x)
                        expected[x][slot / 4] += weight;
            }
            format = (srgb ? GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR : GL_COMPRESSED_RGBA_ASTC_4x4_KHR) + slot;
            width = 2 * astc_footprints[slot][0];
            height = astc_footprints[slot][1];
            bytes = sizeof(blocks);
        }
        units[slot] = slot;
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, textures[slot]);
        upload(GL_TEXTURE_2D, 0, format, width, height, 0, bytes, blocks);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        char value[64];
        const int expression = snprintf(value, sizeof(value), sample, slot);
        assert(expression > 0 && (size_t)expression < sizeof(value));
        const int written = snprintf(fragment + length, sizeof(fragment) - length,
            "color.%c+=%s*(%u.0/255.0);", "rgba"[slot / 4], value, weight);
        assert(written > 0 && (size_t)written < sizeof(fragment) - length);
        length += written;
    }
    assert(length + 2 <= sizeof(fragment));
    memcpy(fragment + length, "}", 2);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 300 es\n in vec4 a0; void main(){gl_Position=a0;}", fragment, 1, NULL);
    glUseProgram(program);
    glUniform1iv(glGetUniformLocation(program, "blocks[0]"), count, units);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[WIDTH][4];
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        if (etc2) {
            const GLubyte pixels_reference[2][4] = {{211, 168, 16, 0}, {30, 82, 49, 0}};
            for (unsigned x = 0; x < WIDTH; ++x)
                memcpy(expected[x], pixels_reference[x / 2], 4);
        } else if (srgb)
            for (unsigned x = 0; x < WIDTH; ++x)
                for (unsigned channel = 0; channel < 4; ++channel)
                    expected[x][channel] = (55 * expected[x][channel] + 127) / 255;
        assert(glGetError() == GL_NO_ERROR && !memcmp(pixels, expected, sizeof(expected)));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(count, textures);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    const char *label = etc2 ? "ETC2/EAC" : srgb ? "ASTC sRGB" : "ASTC linear";
    printf("Default OpenGL ES native %s %s.\n", label,
        directory ? "completed with device readback" : "passed original compressed submission");
    return 0;
}

static int submit_public_gl_gather(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entry = (const void *)(uintptr_t)list->bindings;
    assert(entry->binding.stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT &&
           !entry->binding.unit && !entry->border_flags &&
           entry->binding.view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 &&
           entry->binding.view.width == 2 && entry->binding.view.height == 2 &&
           entry->binding.view.level_count == 1 && entry->binding.texels.handle);
    public_texture_views[0] = entry->binding.texels;
    public_texture_count = 1;
    return submit_public_textured_draw(request);
}

static int public_gl_texture_gather(const char *path, const char *directory)
{
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, directory, submit_public_gl_gather, true);
    assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_ARB_texture_gather "));
    GLint min_offset, max_offset;
    glGetIntegerv(GL_MIN_PROGRAM_TEXTURE_GATHER_OFFSET_ARB, &min_offset);
    glGetIntegerv(GL_MAX_PROGRAM_TEXTURE_GATHER_OFFSET_ARB, &max_offset);
    assert(min_offset == -8 && max_offset == 7 && glGetError() == GL_NO_ERROR);

    GLuint framebuffer, texture;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint buffer = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    const GLubyte texels[4][4] = {{16, 0, 0, 255}, {64, 0, 0, 255}, {128, 0, 0, 255}, {224, 0, 0, 255}};
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    const GLuint program = link_gl_program(
        "#version 120\n attribute vec4 a0; void main(){gl_Position=a0;}",
        "#version 120\n #extension GL_ARB_texture_gather : require\n"
        "uniform sampler2D image;"
        "void main(){vec4 g=textureGather(image,vec2(0.5));"
        "vec4 h=textureGatherOffset(image,vec2(0.5),ivec2(1,0));"
        "gl_FragColor=vec4(g.xy,h.zw);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "image"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[WIDTH][4];
        const GLubyte expected[] = {128, 224, 64, 64};
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned x = 0; x < WIDTH; ++x)
            assert(!memcmp(pixels[x], expected, sizeof(expected)));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    puts(directory ? "Default OpenGL texture gather completed with device readback." :
                     "Default OpenGL texture gather passed original texture submission.");
    return 0;
}

static int public_gl_multisample_texture_storage(const char *path)
{
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, NULL, NULL, true);
    assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_ARB_texture_multisample "));
    const PFNGLTEXIMAGE2DMULTISAMPLEPROC image_2d =
        (PFNGLTEXIMAGE2DMULTISAMPLEPROC)_glapi_get_proc_address("glTexImage2DMultisample");
    const PFNGLTEXIMAGE3DMULTISAMPLEPROC image_3d =
        (PFNGLTEXIMAGE3DMULTISAMPLEPROC)_glapi_get_proc_address("glTexImage3DMultisample");
    assert(image_2d && image_3d);
    GLint limit;
    glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &limit);
    assert(limit == 4 && glGetError() == GL_NO_ERROR);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    for (unsigned samples = 2; samples <= (unsigned)limit; samples *= 2) {
        GLuint textures[2];
        glGenTextures(2, textures);
        glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, textures[0]);
        image_2d(GL_TEXTURE_2D_MULTISAMPLE, samples, GL_RGBA8, 4, 2, GL_TRUE);
        assert(glGetError() == GL_NO_ERROR);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D_MULTISAMPLE, textures[0], 0);
        assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        GLint actual;
        glGetIntegerv(GL_SAMPLES, &actual);
        assert(actual == (GLint)samples && glGetError() == GL_NO_ERROR);

        glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, textures[1]);
        image_3d(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, samples, GL_RGBA8, 4, 2, 2, GL_TRUE);
        assert(glGetError() == GL_NO_ERROR);
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textures[1], 0, 1);
        assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glGetIntegerv(GL_SAMPLES, &actual);
        assert(actual == (GLint)samples && glGetError() == GL_NO_ERROR);
        glDeleteTextures(2, textures);
    }
    glDeleteFramebuffers(1, &framebuffer);
    close_public_texture_context(&manager, context);
    puts("Default OpenGL 2x and 4x multisample texture storage and framebuffer layers: PASS");
    return 0;
}

static void seed_public_multisample_texture(const struct drm_opengpu_joint_texture_binding *entry,
                                            unsigned samples, unsigned layers, unsigned red)
{
    const struct drm_opengpu_compute_texture_level *level = entry->view.levels;
    assert(entry->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS + (layers > 1) &&
           entry->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 && entry->view.level_count == 1 &&
           level->width == 4 && level->height == 2 && level->layers == layers && level->samples == samples);
    assert(!level->sample_pitch && level->row_pitch == 64 &&
           level->layer_pitch == (layers > 1 ? 128 : 0));
    struct bo *buffer = &bos[entry->texels.handle];
    const uint64_t offset = entry->texels.offset + level->offset;
    assert(buffer->data && offset + (layers - 1) * level->layer_pitch + samples * 4 <= buffer->size);
    /* OpenGL has no upload entry point for multisample storage. Seed the
     * original allocation before the protected draw retains it. */
    for (unsigned layer = 0; layer < layers; ++layer)
        for (unsigned sample = 0; sample < samples; ++sample) {
            uint8_t *pixel = buffer->data + offset + layer * level->layer_pitch + sample * 4;
            pixel[0] = red + 13 * layer + 11 * sample;
            pixel[1] = pixel[2] = 0;
            pixel[3] = 255;
        }
}

static int submit_public_multisample_texture_fetch(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *draw = argument;
    assert(draw->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && draw->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)draw->reserved[1];
    assert(list && list->count == 2 &&
           (list->version == 1 || list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION));
    const size_t stride = list->version == 1 ? sizeof(struct drm_opengpu_joint_texture_binding) :
        sizeof(struct drm_opengpu_joint_texture_binding_v2);
    for (unsigned slot = 0; slot < list->count; ++slot) {
        const struct drm_opengpu_joint_texture_binding *entry =
            (const void *)(uintptr_t)(list->bindings + slot * stride);
        assert(entry->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && entry->unit == slot);
        seed_public_multisample_texture(entry, slot ? 4 : 2, slot + 1, 10 + 38 * slot);
        public_texture_views[slot] = entry->texels;
    }
    public_texture_count = list->count;
    return submit_public_textured_draw(draw);
}

static int public_gl_multisample_texture_fetch(const char *path, const char *directory)
{
    struct st_manager manager;
    struct st_context_iface *context =
        public_texture_context(&manager, path, directory, submit_public_multisample_texture_fetch, true);
    assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_ARB_texture_multisample "));
    const PFNGLTEXIMAGE2DMULTISAMPLEPROC image_2d =
        (PFNGLTEXIMAGE2DMULTISAMPLEPROC)_glapi_get_proc_address("glTexImage2DMultisample");
    const PFNGLTEXIMAGE3DMULTISAMPLEPROC image_3d =
        (PFNGLTEXIMAGE3DMULTISAMPLEPROC)_glapi_get_proc_address("glTexImage3DMultisample");
    assert(image_2d && image_3d);
    GLuint textures[2], framebuffer;
    glGenTextures(2, textures);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, textures[0]);
    image_2d(GL_TEXTURE_2D_MULTISAMPLE, 2, GL_RGBA8, 4, 2, GL_TRUE);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, textures[1]);
    image_3d(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 4, GL_RGBA8, 4, 2, 2, GL_TRUE);
    assert(glGetError() == GL_NO_ERROR);

    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint buffer = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    const GLuint program = link_gl_program(
        "#version 120\n attribute vec4 a0; void main(){gl_Position=a0;}",
        "#version 120\n #extension GL_ARB_texture_multisample : require\n"
        "uniform sampler2DMS image; uniform sampler2DMSArray layers;"
        "void main(){gl_FragColor=vec4(texelFetch(image,ivec2(0),1).r,"
        "texelFetch(image,ivec2(0),0).r,texelFetch(layers,ivec3(0,0,1),3).r,"
        "texelFetch(layers,ivec3(0),2).r);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "image"), 0);
    glUniform1i(glGetUniformLocation(program, "layers"), 1);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        const GLubyte expected[] = {21, 10, 94, 70};
        GLubyte pixels[WIDTH][4];
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        for (unsigned x = 0; x < WIDTH; x++)
            assert(!memcmp(pixels[x], expected, sizeof(expected)));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(2, textures);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    puts(directory ? "Default OpenGL multisample texture fetch completed with device readback." :
                     "Default OpenGL multisample texture fetch passed protected submission.");
    return 0;
}


static int submit_public_gl_combined_textures(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 3 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    for (unsigned slot = 0; slot < list->count; ++slot) {
        const struct drm_opengpu_joint_texture_binding *entry = &entries[slot].binding;
        assert(entry->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && entry->unit == slot &&
               entry->texels.handle && entry->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 &&
               entry->view.level_count == 1);
        public_texture_views[slot] = entry->texels;
    }
    const struct drm_opengpu_compute_texture_view *cube = &entries[0].binding.view;
    assert(cube->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY &&
           cube->width == 1 && cube->height == 1 && cube->layers == 42 && !entries[0].border_flags);
    assert(!entries[1].border_flags);
    seed_public_multisample_texture(&entries[1].binding, 4, 2, 48);
    const struct drm_opengpu_compute_texture_view *gather = &entries[2].binding.view;
    assert(gather->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D && gather->width == 2 && gather->height == 2 &&
           gather->wrap_s == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER &&
           entries[2].border_flags == OPENGPU_JOINT_TEXTURE_HAS_BORDER_COLOR &&
           entries[2].border_float[0] == 0x3f800000u);
    public_texture_count = list->count;
    return submit_public_textured_draw(request);
}

static int public_gl_combined_textures(const char *path, const char *directory)
{
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, directory,
                                                              submit_public_gl_combined_textures, true);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(strstr(extensions, "GL_ARB_texture_cube_map_array ") &&
           strstr(extensions, "GL_ARB_texture_multisample ") && strstr(extensions, "GL_ARB_texture_gather "));
    gl_require_integer(GL_MAX_CUBE_MAP_TEXTURE_SIZE, 2048);
    gl_require_integer(GL_MAX_ARRAY_TEXTURE_LAYERS, PUBLIC_ARRAY_LAYERS);
    gl_require_integer(GL_MIN_PROGRAM_TEXTURE_GATHER_OFFSET_ARB, -8);
    gl_require_integer(GL_MAX_PROGRAM_TEXTURE_GATHER_OFFSET_ARB, 7);
    const PFNGLTEXIMAGE3DMULTISAMPLEPROC image_ms_array =
        (PFNGLTEXIMAGE3DMULTISAMPLEPROC)_glapi_get_proc_address("glTexImage3DMultisample");
    assert(image_ms_array);

    enum { CUBE_FACES = PUBLIC_ARRAY_LAYERS - PUBLIC_ARRAY_LAYERS % 6 };
    GLubyte faces[CUBE_FACES][4];
    for (unsigned face = 0; face < CUBE_FACES; ++face) {
        faces[face][0] = faces[face][2] = 0;
        faces[face][1] = face == CUBE_FACES - 1 ? 179 : face & 127;
        faces[face][3] = 255;
    }
    GLuint textures[3], framebuffer;
    glGenTextures(ARRAY_SIZE(textures), textures);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, textures[0]);
    glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_RGBA8, 1, 1, CUBE_FACES + 6, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    assert(glGetError() == GL_INVALID_VALUE);
    glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_RGBA8, 1, 1, CUBE_FACES, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, faces);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, textures[1]);
    image_ms_array(GL_TEXTURE_2D_MULTISAMPLE_ARRAY, 4, GL_RGBA8, 4, 2, 2, GL_TRUE);

    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, textures[2]);
    const GLubyte pixels[4][4] = {{16, 0, 0, 255}, {64, 0, 0, 255}, {128, 0, 0, 255}, {224, 0, 0, 255}};
    const GLfloat border[] = {1, 0, 0, 1};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
    assert(glGetError() == GL_NO_ERROR);

    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint buffer = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    const GLuint program = link_gl_program(
        "#version 120\n attribute vec4 a0; void main(){gl_Position=a0;}",
        "#version 120\n #extension GL_ARB_texture_cube_map_array : require\n"
        "#extension GL_ARB_texture_multisample : require\n"
        "#extension GL_ARB_texture_gather : require\n"
        "uniform samplerCubeArray cubes; uniform sampler2DMSArray samples; uniform sampler2D gatherImage;"
        "void main(){float c=textureLod(cubes,vec4(0,0,-1,41),0.0).g;"
        "float m=texelFetch(samples,ivec3(0,0,1),3).r;"
        "vec4 g=textureGatherOffset(gatherImage,vec2(0.5),ivec2(-1,0));"
        "gl_FragColor=vec4(c,m,g.xy);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "cubes"), 3);
    glUniform1i(glGetUniformLocation(program, "samples"), 4);
    glUniform1i(glGetUniformLocation(program, "gatherImage"), 5);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte result[WIDTH][4];
        const GLubyte expected[] = {179, 94, 255, 128};
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, result);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned x = 0; x < WIDTH; ++x)
            assert(!memcmp(result[x], expected, sizeof(expected)));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(ARRAY_SIZE(textures), textures);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    puts(directory ? "Default OpenGL combined texture targets completed with device readback." :
                     "Default OpenGL combined texture targets passed protected submission.");
    return 0;
}

#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
static int submit_public_es31_textures(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 4 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *vertex = &entries[0].binding;
    const struct drm_opengpu_joint_texture_binding *fragment = &entries[1].binding;
    assert(vertex->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX && !vertex->unit &&
           vertex->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_BUFFER &&
           vertex->view.format == OPENGPU_TEXTURE_FORMAT_RGB32F &&
           vertex->texels.offset == SAMPLE_BUFFER_OFFSET && vertex->texels.bytes == SAMPLE_BUFFER_BYTES);
    assert(!memcmp(&vertex->texels, &fragment->texels, sizeof(vertex->texels)) &&
           !memcmp(&vertex->view, &fragment->view, sizeof(vertex->view)));
    for (unsigned slot = 0; slot < 3; ++slot) {
        const struct drm_opengpu_joint_texture_binding *binding = &entries[slot + 1].binding;
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && binding->unit == slot &&
               binding->texels.handle && binding->view.level_count == 1);
        public_texture_views[slot] = binding->texels;
    }
    assert(!entries[2].border_flags);
    seed_public_multisample_texture(&entries[2].binding, 4, 2, 48);
    const struct drm_opengpu_joint_texture_binding *gather = &entries[3].binding;
    assert(gather->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D &&
           gather->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 && gather->view.width == 2 &&
           gather->view.height == 2 && gather->view.wrap_s == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER &&
           entries[3].border_flags == OPENGPU_JOINT_TEXTURE_HAS_BORDER_COLOR &&
           entries[3].border_float[0] == 0x3f800000u);
    public_texture_count = 3;
    return submit_public_textured_draw(request);
}

static int public_es31_textures(const char *graphics_profile, const char *compute_profile, const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_textures, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    gl_require_integer(GL_MAX_TEXTURE_BUFFER_SIZE_OES, OPENGPU_TEXTURE_BUFFER_MAX_TEXELS);
    gl_require_integer(GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT_OES, 4);
    gl_require_integer(GL_MIN_PROGRAM_TEXTURE_GATHER_OFFSET_ARB, -8);
    gl_require_integer(GL_MAX_PROGRAM_TEXTURE_GATHER_OFFSET_ARB, 7);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(strstr(extensions, "GL_OES_texture_buffer ") &&
           strstr(extensions, "GL_OES_texture_storage_multisample_2d_array "));
    const PFNGLTEXBUFFERRANGEOESPROC tex_buffer_range =
        (PFNGLTEXBUFFERRANGEOESPROC)_glapi_get_proc_address("glTexBufferRangeOES");
    const PFNGLTEXSTORAGE3DMULTISAMPLEOESPROC storage_ms_array =
        (PFNGLTEXSTORAGE3DMULTISAMPLEOESPROC)_glapi_get_proc_address("glTexStorage3DMultisampleOES");
    assert(tex_buffer_range && storage_ms_array);

    GLuint textures[3], backing, framebuffer;
    glGenTextures(ARRAY_SIZE(textures), textures);
    glGenBuffers(1, &backing);
    glBindBuffer(GL_TEXTURE_BUFFER_OES, backing);
    glBufferData(GL_TEXTURE_BUFFER_OES, SAMPLE_BUFFER_OFFSET + SAMPLE_BUFFER_BYTES, NULL, GL_STATIC_DRAW);
    const GLfloat first[] = {0.125f, 0.0f, 0.0f}, last[] = {0.375f, 0.125f, 0.0f};
    glBufferSubData(GL_TEXTURE_BUFFER_OES, SAMPLE_BUFFER_OFFSET, sizeof(first), first);
    glBufferSubData(GL_TEXTURE_BUFFER_OES, SAMPLE_BUFFER_OFFSET + SAMPLE_BUFFER_BYTES - sizeof(last), sizeof(last), last);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_BUFFER_OES, textures[0]);
    assert(glGetError() == GL_NO_ERROR);
    tex_buffer_range(GL_TEXTURE_BUFFER_OES, GL_RGB32F, backing, SAMPLE_BUFFER_OFFSET + 1, SAMPLE_BUFFER_BYTES - 4);
    assert(glGetError() == GL_INVALID_VALUE);
    tex_buffer_range(GL_TEXTURE_BUFFER_OES, GL_RGB32F, backing, SAMPLE_BUFFER_OFFSET, SAMPLE_BUFFER_BYTES + 4);
    assert(glGetError() == GL_INVALID_VALUE);
    tex_buffer_range(GL_TEXTURE_BUFFER_OES, GL_RGB32F, backing, SAMPLE_BUFFER_OFFSET, SAMPLE_BUFFER_BYTES);

    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE_ARRAY_OES, textures[1]);
    storage_ms_array(GL_TEXTURE_2D_MULTISAMPLE_ARRAY_OES, 4, GL_RGBA8, 4, 2, 2, GL_TRUE);

    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, textures[2]);
    const GLubyte pixels[4][4] = {{16, 0, 0, 255}, {64, 0, 0, 255}, {128, 0, 0, 255}, {224, 0, 0, 255}};
    const GLfloat border[] = {1, 0, 0, 1};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
    assert(glGetError() == GL_NO_ERROR);

    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint vertices = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    const GLuint program = link_gl_program(
        "#version 310 es\n #extension GL_OES_texture_buffer : require\n"
        "precision highp float; in vec4 a0; uniform highp samplerBuffer dataView; flat out float lastGreen;"
        "void main(){gl_Position=a0; lastGreen=texelFetch(dataView,textureSize(dataView)-1).g;}",
        "#version 310 es\n #extension GL_OES_texture_buffer : require\n"
        "#extension GL_OES_texture_storage_multisample_2d_array : require\n"
        "precision highp float; precision highp int;"
        "uniform highp samplerBuffer dataView; uniform highp sampler2DMSArray samples;"
        "uniform highp sampler2D gatherImage; flat in float lastGreen; layout(location=0) out vec4 color;"
        "void main(){int index=(int(gl_FragCoord.x)&1)*(textureSize(dataView)-1);"
        "float r=texelFetch(dataView,index).r+lastGreen;"
        "float m=texelFetch(samples,ivec3(0,0,1),3).r;"
        "vec4 g=textureGatherOffset(gatherImage,vec2(0.5),ivec2(-1,0)); color=vec4(r,m,g.xy);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "dataView"), 3);
    glUniform1i(glGetUniformLocation(program, "samples"), 4);
    glUniform1i(glGetUniformLocation(program, "gatherImage"), 5);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte result[WIDTH][4];
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, result);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned x = 0; x < WIDTH; ++x) {
            const GLubyte expected[] = {x & 1 ? 128 : 64, 94, 255, 128};
            assert(!memcmp(result[x], expected, sizeof(expected)));
        }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(ARRAY_SIZE(textures), textures);
    glDeleteBuffers(1, &vertices);
    glDeleteBuffers(1, &backing);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 combined textures completed with device readback." :
                     "Default OpenGL ES 3.1 combined textures passed protected submission.");
    return 0;
}

static int submit_public_es31_sampler_array(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    const unsigned units = ARRAY_SIZE(public_texture_views);
    assert(list && list->count == units &&
           list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    for (unsigned slot = 0; slot < units; ++slot) {
        const struct drm_opengpu_joint_texture_binding *binding = &entries[slot].binding;
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && binding->unit == slot &&
               binding->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8UI &&
               binding->view.width == WIDTH && binding->view.height == 1 && binding->view.level_count == 1 &&
               binding->texels.handle && binding->texels.bytes == WIDTH * 4);
        for (unsigned previous = 0; previous < slot; ++previous)
            assert(binding->texels.handle != public_texture_views[previous].handle);
        public_texture_views[slot] = binding->texels;
    }
    public_texture_count = units;
    return submit_public_textured_draw(request);
}

static int public_es31_sampler_array(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_sampler_array, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_EXT_gpu_shader5 "));

    const unsigned units = ARRAY_SIZE(public_texture_views);
    char fragment[1024];
    const int length = snprintf(fragment, sizeof(fragment),
        "#version 310 es\n #extension GL_EXT_gpu_shader5 : require\n"
        "precision highp float; precision highp int; precision highp usampler2D;"
        "uniform usampler2D images[%u]; uniform int selector; layout(location=0) out vec4 color;"
        "void main(){float u=(gl_FragCoord.x+0.5)*%g;"
        "uint value=texture(images[selector],vec2(u,0.5)).r; color=vec4(float(value)*(1.0/255.0),0.0,0.0,1.0);}",
        units, 1.0 / (double)WIDTH);
    assert(length > 0 && (size_t)length < sizeof(fragment));

    GLuint framebuffer, textures[ARRAY_SIZE(public_texture_views)];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    glGenTextures(ARRAY_SIZE(textures), textures);
    GLint slots[ARRAY_SIZE(textures)];
    for (unsigned slot = 0; slot < ARRAY_SIZE(textures); ++slot) {
        GLubyte texels[WIDTH][4] = {{0}};
        const unsigned value = 16 + slot;
        for (unsigned x = 0; x < WIDTH; ++x)
            texels[x][0] = (GLubyte)value, texels[x][3] = 255;
        slots[slot] = (GLint)slot;
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, textures[slot]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, WIDTH, 1, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, texels);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}", fragment, 1, NULL);
    glUseProgram(program);
    glUniform1iv(glGetUniformLocation(program, "images[0]"), ARRAY_SIZE(slots), slots);
    glUniform1i(glGetUniformLocation(program, "selector"), (GLint)(units - 1));
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[WIDTH][4];
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned x = 0; x < WIDTH; ++x)
            assert(pixels[x][0] == 16 + units - 1 && !pixels[x][1] && !pixels[x][2] && pixels[x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(ARRAY_SIZE(textures), textures);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 dynamic sampler array completed with device readback." :
                     "Default OpenGL ES 3.1 dynamic sampler array passed protected submission.");
    return 0;
}

static int submit_public_es31_multisample_texture(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *binding = &entries[0].binding;
    assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && !binding->unit &&
           binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS &&
           binding->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 && binding->view.width == 4 &&
           binding->view.height == 2 && binding->view.layers == 1 && binding->view.level_count == 1 &&
           binding->texels.handle && binding->texels.bytes == 128);
    seed_public_multisample_texture(binding, 4, 1, 21);
    public_texture_views[0] = binding->texels;
    public_texture_count = 1;
    return submit_public_textured_draw(request);
}

static int public_es31_multisample_texture(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_multisample_texture, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_OES_texture_storage_multisample_2d_array "));
    const PFNGLTEXSTORAGE2DMULTISAMPLEPROC storage_msaa =
        (PFNGLTEXSTORAGE2DMULTISAMPLEPROC)_glapi_get_proc_address("glTexStorage2DMultisample");
    assert(storage_msaa);

    GLuint framebuffer, texture;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, texture);
    storage_msaa(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, 4, 2, GL_TRUE);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n #extension GL_OES_texture_storage_multisample_2d_array : require\n"
        "precision highp float; uniform highp sampler2DMS samples; layout(location=0) out vec4 color;"
        "void main(){float r=texelFetch(samples,ivec2(0),int(gl_FragCoord.x)).r; color=vec4(r,0.0,0.0,1.0);}",
        1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "samples"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[WIDTH][4];
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned x = 0; x < WIDTH; ++x)
            assert(pixels[x][0] == 21 + 11 * x && !pixels[x][1] && !pixels[x][2] && pixels[x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 multisample texture fetch completed with device readback." :
                     "Default OpenGL ES 3.1 multisample texture fetch passed protected submission.");
    return 0;
}

static int submit_public_es31_cube_texture(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *binding = &entries[0].binding;
    assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && !binding->unit &&
           binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE &&
           binding->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 && binding->view.width == 2 &&
           binding->view.height == 2 && binding->view.layers == 1 && binding->view.level_count == 1 &&
           binding->texels.handle && binding->texels.bytes == 712);
    public_texture_views[0] = binding->texels;
    public_texture_count = 1;
    return submit_public_textured_draw(request);
}

static int public_es31_cube_texture(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_cube_texture, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer, texture;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP, texture);
    for (unsigned face = 0; face < 6; ++face) {
        GLubyte pixels[4][4];
        for (unsigned texel = 0; texel < 4; ++texel) {
            pixels[texel][0] = (GLubyte)(30 + 40 * face);
            pixels[texel][1] = pixels[texel][2] = 0;
            pixels[texel][3] = 255;
        }
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA8, 2, 2, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    }
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp samplerCube samples;"
        "layout(location=0) out vec4 color;"
        "void main(){vec3 d=vec3(gl_FragCoord.x*0.5,0.25,1.0);"
        "float r=textureLod(samples,d,0.0).r; color=vec4(r,0.0,0.0,1.0);}",
        1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "samples"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[WIDTH][4];
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        /* Direction x-major threshold at |x|=|z|: pixels 0,1 hit +Z (face 4),
         * pixels 2,3 hit +X (face 0). */
        for (unsigned x = 0; x < WIDTH; ++x)
            assert(pixels[x][0] == (x < 2 ? 190 : 30) && !pixels[x][1] && !pixels[x][2] && pixels[x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 cube texture fetch completed with device readback." :
                     "Default OpenGL ES 3.1 cube texture fetch passed protected submission.");
    return 0;
}

static int submit_public_es31_cube_array_texture(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *binding = &entries[0].binding;
    assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && !binding->unit &&
           binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY &&
           binding->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 && binding->view.width == 2 &&
           binding->view.height == 2 && binding->view.layers == 4 && binding->view.level_count == 1 &&
           binding->texels.handle && binding->texels.bytes == 3016);
    public_texture_views[0] = binding->texels;
    public_texture_count = 1;
    return submit_public_textured_draw(request);
}

static int public_es31_cube_array_texture(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_cube_array_texture, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_OES_texture_cube_map_array "));

    GLuint framebuffer, texture;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, texture);
    GLubyte planes[24][4][4];
    for (unsigned plane = 0; plane < 24; ++plane)
        for (unsigned texel = 0; texel < 4; ++texel) {
            planes[plane][texel][0] = (GLubyte)(20 + 10 * plane);
            planes[plane][texel][1] = planes[plane][texel][2] = 0;
            planes[plane][texel][3] = 255;
        }
    glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_RGBA8, 2, 2, 24, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, planes);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n #extension GL_OES_texture_cube_map_array : require\n"
        "precision highp float; uniform highp samplerCubeArray samples;"
        "layout(location=0) out vec4 color;"
        "void main(){float r=textureLod(samples,vec4(1.0,0.0,0.0,gl_FragCoord.x-0.5),0.0).r;"
        "color=vec4(r,0.0,0.0,1.0);}",
        1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "samples"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[WIDTH][4];
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        /* Pixel x samples cube layer x face +X: plane 6x, red 20+60x. */
        for (unsigned x = 0; x < WIDTH; ++x)
            assert(pixels[x][0] == 20 + 60 * x && !pixels[x][1] && !pixels[x][2] && pixels[x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 cube array texture fetch completed with device readback." :
                     "Default OpenGL ES 3.1 cube array texture fetch passed protected submission.");
    return 0;
}

/* Link-only enabler check: the ES 3.1 combined profile reports
 * GL_OES_geometry_shader and Mesa links a VS+GS+FS program through the
 * Gallium geometry-shader state. Ordinary-draw GS routing (the sample
 * submit path rejects bound geometry stages) is a follow-up. */
static int public_es31_geometry_preflight(const char *graphics_profile, const char *compute_profile)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, NULL,
                                                             submit_public_es31_sampler_array, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_OES_geometry_shader ") &&
           strstr(extensions, "GL_OES_tessellation_shader "));
    const GLuint program = glCreateProgram();
    const GLuint vs = compile_gl_shader(GL_VERTEX_SHADER,
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}");
    const GLuint tcs = compile_gl_shader(GL_TESS_CONTROL_SHADER,
        "#version 310 es\n #extension GL_OES_tessellation_shader : require\n"
        "layout(vertices=3) out;"
        "void main(){gl_out[gl_InvocationID].gl_Position=gl_in[gl_InvocationID].gl_Position;}");
    const GLuint tes = compile_gl_shader(GL_TESS_EVALUATION_SHADER,
        "#version 310 es\n #extension GL_OES_tessellation_shader : require\n"
        "layout(triangles) in;"
        "void main(){gl_Position=gl_in[0].gl_Position*gl_TessCoord.x+"
        "gl_in[1].gl_Position*gl_TessCoord.y+gl_in[2].gl_Position*gl_TessCoord.z;}");
    const GLuint gs = compile_gl_shader(GL_GEOMETRY_SHADER,
        "#version 310 es\n #extension GL_OES_geometry_shader : require\n"
        "layout(triangles) in; layout(triangle_strip, max_vertices=3) out;"
        "void main(){for(int i=0;i<3;i++){gl_Position=gl_in[i].gl_Position; EmitVertex();} EndPrimitive();}");
    const GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER,
        "#version 310 es\n precision highp float; layout(location=0) out vec4 color;"
        "void main(){color=vec4(1.0,0.0,0.0,1.0);}");
    glAttachShader(program, vs);
    glAttachShader(program, tcs);
    glAttachShader(program, tes);
    glAttachShader(program, gs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "a0");
    glLinkProgram(program);
    GLint linked;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[4096];
        glGetProgramInfoLog(program, sizeof(message), NULL, message);
        fprintf(stderr, "%s\n", message);
    }
    assert(linked && glGetError() == GL_NO_ERROR);
    glDeleteProgram(program);
    glDeleteShader(vs);
    glDeleteShader(tcs);
    glDeleteShader(tes);
    glDeleteShader(gs);
    glDeleteShader(fs);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts("Default OpenGL ES 3.1 geometry shader linked on the combined profile.");
    return 0;
}

static unsigned public_geometry_context_id;
static struct pipe_context *public_geometry_pipe;

static int wait_public_geometry(unsigned handle, int *status)
{
    assert(handle == sample_expected.syncobj);
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    joint_geometry_live_export(session, sample_live_directory);
    joint_geometry_live_run(session, 1, false, JOINT_GEOMETRY_LIVE_NORMAL, false);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static int submit_public_es31_geometry_draw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY && !sample_expected.submits);
    struct drm_opengpu_submit_tessellation_joint_geometry *request = argument;
    if (sample_live_directory) {
        char path[4096];
        const int path_length = snprintf(path, sizeof(path), "%s/original-inputs.json",
                                         sample_live_directory);
        assert(path_length > 0 && (size_t)path_length < sizeof(path));
        FILE *layout = fopen(path, "wx");
        assert(layout);
        const struct opengpu_native_frame_resource *resources =
            (const void *)(uintptr_t)request->joint.resources;
        fprintf(layout, "{\"context\":%u,\"cpuPreflight\":false,\"galliumInputs\":true,"
            "\"ordinaryDraw\":true,\"records\":[{\"record\":0,\"domain\":1,\"pass\":1,"
            "\"generation\":1,\"images\":[", public_geometry_context_id);
        unsigned image_index = 0;
        for (unsigned r = 0; r < request->joint.resource_count; ++r) {
            if (resources[r].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
                continue;
            uint64_t physical, allocation;
            assert(!native_kernel_original_physical(session, resources[r].gem_handle,
                                                    &physical, &allocation));
            fprintf(layout, "%s{\"allocation\":%llu,\"allocationBytes\":%llu,"
                "\"imageOffset\":0,\"imageBytes\":%llu}", image_index ? "," : "",
                (unsigned long long)physical, (unsigned long long)allocation,
                (unsigned long long)(WIDTH * 4 * 4 * 16));
            ++image_index;
        }
        assert(image_index == 4);
        fputs("]}]}\n", layout);
        assert(!fclose(layout));
        struct opengpu_native_five_source *source =
            opengpu_native_five_context_source(public_geometry_pipe);
        assert(source);
        struct opengpu_native_five_description shader;
        assert(!opengpu_native_five_source_describe(source, &shader));
        write_code(&shader, 0, sample_live_directory);
        opengpu_native_five_source_destroy(source);
    }
    assert(request && !native_kernel_syncobj_register(session, request->joint.out_syncobj));
    const int error = native_kernel_submit_joint_geometry(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->joint.fence_seqno);
    sample_expected.syncobj = request->joint.out_syncobj;
    ++sample_expected.submits;
    return 0;
}

/* Public-entrypoint GS draw: a five-stage program linked and drawn
 * through the default ES 3.1 context takes the joint submission route
 * in the Gallium driver. Preflight validates the joint submission in
 * the unified modelled-kernel session; live mode exports the session
 * for the controller joint exchange and reads back the targets. */
static int public_es31_geometry_draw(const char *graphics_profile, const char *compute_profile,
                                     const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_geometry_draw, false);
    public_geometry_context_id = opengpu_gallium_context_id(context->pipe);
    public_geometry_pipe = context->pipe;
    if (directory)
        native_sync_wait = wait_public_geometry;
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_OES_geometry_shader ") &&
           strstr(extensions, "GL_OES_tessellation_shader "));

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    /* Joint ordinary captures use four 4x multisampled integer targets
     * cleared to the oracle frame-clear words. */
    GLuint textures[4];
    for (unsigned i = 0; i < 4; ++i) {
        glGenRenderbuffers(1, &textures[i]);
        glBindRenderbuffer(GL_RENDERBUFFER, textures[i]);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA32UI, WIDTH, 4);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i,
                                  GL_RENDERBUFFER, textures[i]);
    }
    static const GLenum draw_buffers[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1,
                                           GL_COLOR_ATTACHMENT0 + 2, GL_COLOR_ATTACHMENT0 + 3};
    glDrawBuffers(4, draw_buffers);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glDepthRangef(0.25f, 0.75f);
    for (unsigned i = 0; i < 4; ++i) {
        const GLuint clear[4] = {0x10203040u + 16u * i, 0x10203041u + 16u * i,
                                 0x10203042u + 16u * i, 0x10203043u + 16u * i};
        glClearBufferuiv(GL_COLOR, i, clear);
    }
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = glCreateProgram();
    const GLuint vs = compile_gl_shader(GL_VERTEX_SHADER,
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}");
    const GLuint tcs = compile_gl_shader(GL_TESS_CONTROL_SHADER,
        "#version 310 es\n #extension GL_OES_tessellation_shader : require\n"
        "layout(vertices=3) out;"
        "void main(){gl_out[gl_InvocationID].gl_Position=gl_in[0].gl_Position;"
        "gl_TessLevelOuter[gl_InvocationID]=1.0;"
        "if(gl_InvocationID==0)gl_TessLevelInner[0]=1.0;barrier();}");
    const GLuint tes = compile_gl_shader(GL_TESS_EVALUATION_SHADER,
        "#version 310 es\n #extension GL_OES_tessellation_shader : require\n"
        "layout(triangles) in;"
        "void main(){gl_Position=gl_in[0].gl_Position*gl_TessCoord.x+"
        "gl_in[1].gl_Position*gl_TessCoord.y+gl_in[2].gl_Position*gl_TessCoord.z;"
        "gl_Position.x+=gl_TessLevelOuter[0]-1.0;}");
    const GLuint gs = compile_gl_shader(GL_GEOMETRY_SHADER,
        "#version 310 es\n #extension GL_OES_geometry_shader : require\n"
        "layout(triangles) in; layout(triangle_strip, max_vertices=3) out;"
        "void main(){gl_Position=gl_in[0].gl_Position; EmitVertex(); EndPrimitive();}");
    const GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER,
        "#version 310 es\n precision highp float;"
        "layout(location=0) out highp uvec4 out0;layout(location=1) out highp uvec4 out1;"
        "layout(location=2) out highp uvec4 out2;layout(location=3) out highp uvec4 out3;"
        "void main(){out0=uvec4(255u,0u,0u,255u);out1=out0;out2=out0;out3=out0;}");
    glAttachShader(program, vs);
    glAttachShader(program, tcs);
    glAttachShader(program, tes);
    glAttachShader(program, gs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "a0");
    glLinkProgram(program);
    GLint linked;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[4096];
        glGetProgramInfoLog(program, sizeof(message), NULL, message);
        fprintf(stderr, "%s\n", message);
    }
    assert(linked && glGetError() == GL_NO_ERROR);
    glUseProgram(program);
    assert(glGetError() == GL_NO_ERROR);
    /* Tessellation programs draw patches through the public API. */
    glDrawArrays(GL_PATCHES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    /* Multisample targets cannot be read back directly; the controller
     * verifies the retired targets against the clear pattern. */
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteShader(vs);
    glDeleteShader(tcs);
    glDeleteShader(tes);
    glDeleteShader(gs);
    glDeleteShader(fs);
    glDeleteRenderbuffers(4, textures);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 geometry draw completed with device readback." :
                     "Default OpenGL ES 3.1 geometry draw passed protected submission.");
    return 0;
}

/* Public-entrypoint ES 3.2 geometry draw: the same five-stage draw
 * through a core ES 3.2 context (GLSL ES 3.20 shaders, no
 * extension directives) on the joint submission route. */
static int public_es32_geometry_draw(const char *graphics_profile, const char *compute_profile,
                                     const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    setenv("OPENGPU_ES32_VERSION", "1", 1);
    struct st_context_iface *context = public_texture_context_ex(&manager, graphics_profile, directory,
                                                                submit_public_es31_geometry_draw, false, true);
    public_geometry_context_id = opengpu_gallium_context_id(context->pipe);
    public_geometry_pipe = context->pipe;
    if (directory)
        native_sync_wait = wait_public_geometry;
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 2);
    assert(!strncmp((const char *)glGetString(GL_VERSION), "OpenGL ES 3.2", 13));

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    /* Joint ordinary captures use four 4x multisampled integer targets
     * cleared to the oracle frame-clear words. */
    GLuint textures[4];
    for (unsigned i = 0; i < 4; ++i) {
        glGenRenderbuffers(1, &textures[i]);
        glBindRenderbuffer(GL_RENDERBUFFER, textures[i]);
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA32UI, WIDTH, 4);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i,
                                  GL_RENDERBUFFER, textures[i]);
    }
    static const GLenum draw_buffers[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1,
                                           GL_COLOR_ATTACHMENT0 + 2, GL_COLOR_ATTACHMENT0 + 3};
    glDrawBuffers(4, draw_buffers);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glDepthRangef(0.25f, 0.75f);
    for (unsigned i = 0; i < 4; ++i) {
        const GLuint clear[4] = {0x10203040u + 16u * i, 0x10203041u + 16u * i,
                                 0x10203042u + 16u * i, 0x10203043u + 16u * i};
        glClearBufferuiv(GL_COLOR, i, clear);
    }
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = glCreateProgram();
    const GLuint vs = compile_gl_shader(GL_VERTEX_SHADER,
        "#version 320 es\n in vec4 a0; void main(){gl_Position=a0;}");
    const GLuint tcs = compile_gl_shader(GL_TESS_CONTROL_SHADER,
        "#version 320 es\n"
        "layout(vertices=3) out;"
        "void main(){gl_out[gl_InvocationID].gl_Position=gl_in[0].gl_Position;"
        "gl_TessLevelOuter[gl_InvocationID]=1.0;"
        "if(gl_InvocationID==0)gl_TessLevelInner[0]=1.0;barrier();}");
    const GLuint tes = compile_gl_shader(GL_TESS_EVALUATION_SHADER,
        "#version 320 es\n"
        "layout(triangles) in;"
        "void main(){gl_Position=gl_in[0].gl_Position*gl_TessCoord.x+"
        "gl_in[1].gl_Position*gl_TessCoord.y+gl_in[2].gl_Position*gl_TessCoord.z;"
        "gl_Position.x+=gl_TessLevelOuter[0]-1.0;}");
    const GLuint gs = compile_gl_shader(GL_GEOMETRY_SHADER,
        "#version 320 es\n"
        "layout(triangles) in; layout(triangle_strip, max_vertices=3) out;"
        "void main(){gl_Position=gl_in[0].gl_Position; EmitVertex(); EndPrimitive();}");
    const GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER,
        "#version 320 es\n precision highp float;"
        "layout(location=0) out highp uvec4 out0;layout(location=1) out highp uvec4 out1;"
        "layout(location=2) out highp uvec4 out2;layout(location=3) out highp uvec4 out3;"
        "void main(){out0=uvec4(255u,0u,0u,255u);out1=out0;out2=out0;out3=out0;}");
    glAttachShader(program, vs);
    glAttachShader(program, tcs);
    glAttachShader(program, tes);
    glAttachShader(program, gs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "a0");
    glLinkProgram(program);
    GLint linked;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[4096];
        glGetProgramInfoLog(program, sizeof(message), NULL, message);
        fprintf(stderr, "%s\n", message);
    }
    assert(linked && glGetError() == GL_NO_ERROR);
    glUseProgram(program);
    assert(glGetError() == GL_NO_ERROR);
    /* Tessellation programs draw patches through the public API. */
    glDrawArrays(GL_PATCHES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    /* Multisample targets cannot be read back directly; the controller
     * verifies the retired targets against the clear pattern. */
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteShader(vs);
    glDeleteShader(tcs);
    glDeleteShader(tes);
    glDeleteShader(gs);
    glDeleteShader(fs);
    glDeleteRenderbuffers(4, textures);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.2 geometry draw completed with device readback." :
                     "Default OpenGL ES 3.2 geometry draw passed protected submission.");
    return 0;
}

/* Public raster-state queries: the GRI1 line-width word (1..64,
 * granularity 1, multisample-same) and point-size bounds reach Mesa
 * through the Gallium screen callbacks. No draw is submitted. */
static int public_es31_raster_query(const char *graphics_profile, const char *compute_profile)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, NULL,
                                                             submit_public_es31_sampler_array, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    GLfloat line_width[2] = {0, 0}, point_size[2] = {0, 0};
    glGetFloatv(GL_ALIASED_LINE_WIDTH_RANGE, line_width);
    glGetFloatv(GL_ALIASED_POINT_SIZE_RANGE, point_size);
    assert(glGetError() == GL_NO_ERROR);
    printf("ALIASED_LINE_WIDTH_RANGE %g %g ALIASED_POINT_SIZE_RANGE %g %g\n",
           line_width[0], line_width[1], point_size[0], point_size[1]);
    assert(line_width[0] == 1.0f && line_width[1] == 64.0f);
    assert(point_size[0] == 1.0f && point_size[1] == 64.0f);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts("Default OpenGL ES 3.1 raster range queries matched the GRI1 bounds.");
    return 0;
}

/* Public resource-limit queries on the combined ES 3.1 profile: the
 * advertised limits must match the joint/sample discovery bounds. */
static int public_es31_resource_limits(const char *graphics_profile, const char *compute_profile)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, NULL,
                                                             submit_public_es31_sampler_array, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    struct {
        GLenum name;
        GLint expected;
        const char *label;
    } const limits[] = {
        {GL_MAX_VERTEX_ATTRIBS, 16, "MAX_VERTEX_ATTRIBS"},
        {GL_MAX_DRAW_BUFFERS, 4, "MAX_DRAW_BUFFERS"},
        {GL_MAX_COLOR_ATTACHMENTS, 4, "MAX_COLOR_ATTACHMENTS"},
        {GL_MAX_TEXTURE_SIZE, 2048, "MAX_TEXTURE_SIZE"},
        {GL_MAX_CUBE_MAP_TEXTURE_SIZE, 2048, "MAX_CUBE_MAP_TEXTURE_SIZE"},
        {GL_MAX_3D_TEXTURE_SIZE, 256, "MAX_3D_TEXTURE_SIZE"},
        {GL_MAX_ARRAY_TEXTURE_LAYERS, 256, "MAX_ARRAY_TEXTURE_LAYERS"},
        {GL_MAX_RENDERBUFFER_SIZE, 2048, "MAX_RENDERBUFFER_SIZE"},
        {GL_MAX_SAMPLES, 4, "MAX_SAMPLES"},
        {GL_MAX_VERTEX_ATTRIB_STRIDE, 2048, "MAX_VERTEX_ATTRIB_STRIDE"},
        {GL_MAX_VERTEX_UNIFORM_COMPONENTS, 1024, "MAX_VERTEX_UNIFORM_COMPONENTS"},
        {GL_MAX_VERTEX_UNIFORM_VECTORS, 256, "MAX_VERTEX_UNIFORM_VECTORS"},
        {GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, 1024, "MAX_FRAGMENT_UNIFORM_COMPONENTS"},
        {GL_MAX_FRAGMENT_UNIFORM_VECTORS, 256, "MAX_FRAGMENT_UNIFORM_VECTORS"},
        {GL_MAX_VERTEX_UNIFORM_BLOCKS, 12, "MAX_VERTEX_UNIFORM_BLOCKS"},
        {GL_MAX_FRAGMENT_UNIFORM_BLOCKS, 12, "MAX_FRAGMENT_UNIFORM_BLOCKS"},
        {GL_MAX_COMBINED_UNIFORM_BLOCKS, 72, "MAX_COMBINED_UNIFORM_BLOCKS"},
        {GL_MAX_UNIFORM_BUFFER_BINDINGS, 72, "MAX_UNIFORM_BUFFER_BINDINGS"},
        {GL_MAX_UNIFORM_BLOCK_SIZE, 16384, "MAX_UNIFORM_BLOCK_SIZE"},
        {GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, 64, "UNIFORM_BUFFER_OFFSET_ALIGNMENT"},
        {GL_MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS, 50176, "MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS"},
        {GL_MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS, 50176, "MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS"},
        {GL_MAX_VERTEX_OUTPUT_COMPONENTS, 64, "MAX_VERTEX_OUTPUT_COMPONENTS"},
        {GL_MAX_FRAGMENT_INPUT_COMPONENTS, 64, "MAX_FRAGMENT_INPUT_COMPONENTS"},
        {GL_MAX_VARYING_COMPONENTS, 64, "MAX_VARYING_COMPONENTS"},
        {GL_MAX_VARYING_VECTORS, 16, "MAX_VARYING_VECTORS"},
        {GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, 16, "MAX_VERTEX_TEXTURE_IMAGE_UNITS"},
        {GL_MAX_TEXTURE_IMAGE_UNITS, 16, "MAX_TEXTURE_IMAGE_UNITS"},
        {GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, 112, "MAX_COMBINED_TEXTURE_IMAGE_UNITS"},
        {GL_MAX_COMPUTE_UNIFORM_BLOCKS, 12, "MAX_COMPUTE_UNIFORM_BLOCKS"},
        {GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS, 32, "MAX_COMPUTE_TEXTURE_IMAGE_UNITS"},
        {GL_MAX_COMPUTE_UNIFORM_COMPONENTS, 1024, "MAX_COMPUTE_UNIFORM_COMPONENTS"},
        {GL_MAX_COMBINED_COMPUTE_UNIFORM_COMPONENTS, 50176, "MAX_COMBINED_COMPUTE_UNIFORM_COMPONENTS"},
        {GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, 16384, "MAX_COMPUTE_SHARED_MEMORY_SIZE"},
        {GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, 128, "MAX_COMPUTE_WORK_GROUP_INVOCATIONS"},
        {GL_MAX_COMPUTE_ATOMIC_COUNTERS, 8, "MAX_COMPUTE_ATOMIC_COUNTERS"},
        {GL_MAX_COMPUTE_ATOMIC_COUNTER_BUFFERS, 1, "MAX_COMPUTE_ATOMIC_COUNTER_BUFFERS"},
        {GL_MAX_COMBINED_ATOMIC_COUNTERS, 8, "MAX_COMBINED_ATOMIC_COUNTERS"},
        {GL_MAX_COMBINED_ATOMIC_COUNTER_BUFFERS, 1, "MAX_COMBINED_ATOMIC_COUNTER_BUFFERS"},
        {GL_MAX_ATOMIC_COUNTER_BUFFER_BINDINGS, 1, "MAX_ATOMIC_COUNTER_BUFFER_BINDINGS"},
        {GL_MAX_ATOMIC_COUNTER_BUFFER_SIZE, 32, "MAX_ATOMIC_COUNTER_BUFFER_SIZE"},
        {GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, 4, "MAX_COMPUTE_SHADER_STORAGE_BLOCKS"},
        {GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS, 4, "MAX_COMBINED_SHADER_STORAGE_BLOCKS"},
        {GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, 4, "MAX_SHADER_STORAGE_BUFFER_BINDINGS"},
        {GL_MAX_SHADER_STORAGE_BLOCK_SIZE, 134217728, "MAX_SHADER_STORAGE_BLOCK_SIZE"},
        {GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, 256, "SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT"},
        {GL_MAX_COMPUTE_IMAGE_UNIFORMS, 4, "MAX_COMPUTE_IMAGE_UNIFORMS"},
        {GL_MAX_COMBINED_IMAGE_UNIFORMS, 4, "MAX_COMBINED_IMAGE_UNIFORMS"},
        {GL_MAX_GEOMETRY_UNIFORM_BLOCKS_OES, 12, "MAX_GEOMETRY_UNIFORM_BLOCKS_OES"},
        {GL_MAX_GEOMETRY_UNIFORM_COMPONENTS_OES, 1024, "MAX_GEOMETRY_UNIFORM_COMPONENTS_OES"},
        {GL_MAX_COMBINED_GEOMETRY_UNIFORM_COMPONENTS_OES, 50176, "MAX_COMBINED_GEOMETRY_UNIFORM_COMPONENTS_OES"},
        {GL_MAX_GEOMETRY_INPUT_COMPONENTS_OES, 64, "MAX_GEOMETRY_INPUT_COMPONENTS_OES"},
        {GL_MAX_GEOMETRY_OUTPUT_COMPONENTS_OES, 64, "MAX_GEOMETRY_OUTPUT_COMPONENTS_OES"},
        {GL_MAX_GEOMETRY_OUTPUT_VERTICES_OES, 256, "MAX_GEOMETRY_OUTPUT_VERTICES_OES"},
        {GL_MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS_OES, 1024, "MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS_OES"},
        {GL_MAX_GEOMETRY_SHADER_INVOCATIONS_OES, 32, "MAX_GEOMETRY_SHADER_INVOCATIONS_OES"},
        {GL_MAX_GEOMETRY_TEXTURE_IMAGE_UNITS_OES, 16, "MAX_GEOMETRY_TEXTURE_IMAGE_UNITS_OES"},
        {GL_MAX_TESS_GEN_LEVEL_OES, 64, "MAX_TESS_GEN_LEVEL_OES"},
        {GL_MAX_TESS_PATCH_COMPONENTS_OES, 128, "MAX_TESS_PATCH_COMPONENTS_OES"},
        {GL_MAX_TESS_CONTROL_TOTAL_OUTPUT_COMPONENTS_OES, 4096, "MAX_TESS_CONTROL_TOTAL_OUTPUT_COMPONENTS_OES"},
        {GL_MAX_TESS_CONTROL_UNIFORM_BLOCKS_OES, 12, "MAX_TESS_CONTROL_UNIFORM_BLOCKS_OES"},
        {GL_MAX_TESS_CONTROL_UNIFORM_COMPONENTS_OES, 1024, "MAX_TESS_CONTROL_UNIFORM_COMPONENTS_OES"},
        {GL_MAX_COMBINED_TESS_CONTROL_UNIFORM_COMPONENTS_OES, 50176, "MAX_COMBINED_TESS_CONTROL_UNIFORM_COMPONENTS_OES"},
        {GL_MAX_TESS_CONTROL_TEXTURE_IMAGE_UNITS_OES, 16, "MAX_TESS_CONTROL_TEXTURE_IMAGE_UNITS_OES"},
        {GL_MAX_TESS_CONTROL_INPUT_COMPONENTS_OES, 64, "MAX_TESS_CONTROL_INPUT_COMPONENTS_OES"},
        {GL_MAX_TESS_CONTROL_OUTPUT_COMPONENTS_OES, 64, "MAX_TESS_CONTROL_OUTPUT_COMPONENTS_OES"},
        {GL_MAX_TESS_EVALUATION_UNIFORM_BLOCKS_OES, 12, "MAX_TESS_EVALUATION_UNIFORM_BLOCKS_OES"},
        {GL_MAX_TESS_EVALUATION_UNIFORM_COMPONENTS_OES, 1024, "MAX_TESS_EVALUATION_UNIFORM_COMPONENTS_OES"},
        {GL_MAX_COMBINED_TESS_EVALUATION_UNIFORM_COMPONENTS_OES, 50176, "MAX_COMBINED_TESS_EVALUATION_UNIFORM_COMPONENTS_OES"},
        {GL_MAX_TESS_EVALUATION_TEXTURE_IMAGE_UNITS_OES, 16, "MAX_TESS_EVALUATION_TEXTURE_IMAGE_UNITS_OES"},
        {GL_MAX_TESS_EVALUATION_INPUT_COMPONENTS_OES, 64, "MAX_TESS_EVALUATION_INPUT_COMPONENTS_OES"},
        {GL_MAX_TESS_EVALUATION_OUTPUT_COMPONENTS_OES, 64, "MAX_TESS_EVALUATION_OUTPUT_COMPONENTS_OES"},
        {GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS, 4, "MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS"},
        {GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS, 64, "MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS"},
        {GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS, 4, "MAX_TRANSFORM_FEEDBACK_SEPARATE_ATTRIBS"},
        {GL_MAX_IMAGE_UNITS, 192, "MAX_IMAGE_UNITS"},
        {GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, 12, "MAX_COMBINED_SHADER_OUTPUT_RESOURCES"},
        {GL_MIN_PROGRAM_TEXTURE_GATHER_OFFSET_ARB, -8, "MIN_PROGRAM_TEXTURE_GATHER_OFFSET_ARB"},
        {GL_MAX_PROGRAM_TEXTURE_GATHER_OFFSET_ARB, 7, "MAX_PROGRAM_TEXTURE_GATHER_OFFSET_ARB"},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(limits); ++i) {
        GLint value = -1;
        glGetIntegerv(limits[i].name, &value);
        GLenum error = glGetError();
        if (error != GL_NO_ERROR || value != limits[i].expected)
            fprintf(stderr, "%s returned %d (error %#x), expected %d\n",
                    limits[i].label, value, error, limits[i].expected);
        assert(error == GL_NO_ERROR && value == limits[i].expected);
        printf("%s %d\n", limits[i].label, value);
    }
    GLint viewport[2] = {0, 0};
    glGetIntegerv(GL_MAX_VIEWPORT_DIMS, viewport);
    assert(glGetError() == GL_NO_ERROR && viewport[0] == 2048 && viewport[1] == 2048);
    GLint64 element_index = 0;
    glGetInteger64v(GL_MAX_ELEMENT_INDEX, &element_index);
    assert(glGetError() == GL_NO_ERROR && element_index == 4294967295ll);
    printf("MAX_ELEMENT_INDEX %lld\n", (long long)element_index);
    GLint group_count[3] = {0, 0, 0}, group_size[3] = {0, 0, 0};
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &group_count[0]);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 1, &group_count[1]);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 2, &group_count[2]);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, 0, &group_size[0]);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, 1, &group_size[1]);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, 2, &group_size[2]);
    assert(glGetError() == GL_NO_ERROR &&
           group_count[0] == 2147483646 && group_count[1] == 2147483646 && group_count[2] == 2147483646 &&
           group_size[0] == 128 && group_size[1] == 128 && group_size[2] == 128);
    {
        const PFNGLBINDBUFFERBASEPROC bind_base =
            (PFNGLBINDBUFFERBASEPROC)_glapi_get_proc_address("glBindBufferBase");
        const PFNGLBINDBUFFERRANGEPROC bind_range =
            (PFNGLBINDBUFFERRANGEPROC)_glapi_get_proc_address("glBindBufferRange");
        assert(bind_base && bind_range);
        GLuint buffers[2] = {0, 0};
        glGenBuffers(2, buffers);
        assert(buffers[0] && buffers[1] && buffers[0] != buffers[1]);
        bind_base(GL_UNIFORM_BUFFER, 0, buffers[0]);
        bind_base(GL_UNIFORM_BUFFER, 71, buffers[0]);
        bind_range(GL_UNIFORM_BUFFER, 5, buffers[1], 64, 128);
        assert(glGetError() == GL_NO_ERROR);
        GLint low = -1, last = -1, ranged = -1, start = -1, size = -1;
        glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 0, &low);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 71, &last);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 5, &ranged);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_START, 5, &start);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_SIZE, 5, &size);
        assert(glGetError() == GL_NO_ERROR && low == (GLint)buffers[0] &&
               last == (GLint)buffers[0] && ranged == (GLint)buffers[1] &&
               start == 64 && size == 128);
        bind_base(GL_UNIFORM_BUFFER, 72, buffers[0]);
        assert(glGetError() == GL_INVALID_VALUE);
        bind_range(GL_UNIFORM_BUFFER, 72, buffers[1], 64, 128);
        assert(glGetError() == GL_INVALID_VALUE);
        bind_range(GL_UNIFORM_BUFFER, 5, buffers[1], 32, 128);
        assert(glGetError() == GL_INVALID_VALUE);
        bind_range(GL_UNIFORM_BUFFER, 5, buffers[1], 64, 0);
        assert(glGetError() == GL_INVALID_VALUE);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 71, &last);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 5, &ranged);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_START, 5, &start);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_SIZE, 5, &size);
        assert(glGetError() == GL_NO_ERROR && last == (GLint)buffers[0] &&
               ranged == (GLint)buffers[1] && start == 64 && size == 128);
        bind_base(GL_SHADER_STORAGE_BUFFER, 0, buffers[0]);
        bind_base(GL_SHADER_STORAGE_BUFFER, 3, buffers[1]);
        bind_range(GL_SHADER_STORAGE_BUFFER, 2, buffers[1], 256, 16);
        assert(glGetError() == GL_NO_ERROR);
        GLint ssbo_alias = -1, ssbo_range = -1, ssbo_start = -1, ssbo_size = -1;
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 3, &ssbo_alias);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 2, &ssbo_range);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_START, 2, &ssbo_start);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_SIZE, 2, &ssbo_size);
        assert(glGetError() == GL_NO_ERROR && ssbo_alias == (GLint)buffers[1] &&
               ssbo_range == (GLint)buffers[1] && ssbo_start == 256 && ssbo_size == 16);
        bind_base(GL_SHADER_STORAGE_BUFFER, 4, buffers[0]);
        assert(glGetError() == GL_INVALID_VALUE);
        bind_range(GL_SHADER_STORAGE_BUFFER, 2, buffers[1], 128, 16);
        assert(glGetError() == GL_INVALID_VALUE);
        bind_range(GL_SHADER_STORAGE_BUFFER, 2, buffers[1], 256, 0);
        assert(glGetError() == GL_INVALID_VALUE);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 3, &ssbo_alias);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, 2, &ssbo_range);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_START, 2, &ssbo_start);
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_SIZE, 2, &ssbo_size);
        assert(glGetError() == GL_NO_ERROR && ssbo_alias == (GLint)buffers[1] &&
               ssbo_range == (GLint)buffers[1] && ssbo_start == 256 && ssbo_size == 16);
        bind_base(GL_UNIFORM_BUFFER, 0, 0);
        bind_base(GL_UNIFORM_BUFFER, 5, 0);
        bind_base(GL_UNIFORM_BUFFER, 71, 0);
        bind_base(GL_SHADER_STORAGE_BUFFER, 0, 0);
        bind_base(GL_SHADER_STORAGE_BUFFER, 2, 0);
        bind_base(GL_SHADER_STORAGE_BUFFER, 3, 0);
        glDeleteBuffers(2, buffers);
        assert(glGetError() == GL_NO_ERROR);
    }
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts("Default OpenGL ES 3.1 resource limits matched the combined profile bounds.");
    return 0;
}

static void public_es31_check_resource_properties(PFNGLGETPROGRAMRESOURCEIVPROC get_properties,
    GLuint program, GLenum interface, GLuint index, const GLenum *props, const GLint *expected,
    unsigned count)
{
    GLint values[16] = {0};
    GLsizei length = -1;
    assert(count && count <= ARRAY_SIZE(values));
    get_properties(program, interface, index, (GLsizei)count, props, (GLsizei)count, &length, values);
    GLenum error = glGetError();
    if (error != GL_NO_ERROR || length != (GLsizei)count) {
        fprintf(stderr, "program resource query failed: interface %#x index %u error %#x length %d\n",
                interface, index, error, length);
    }
    assert(error == GL_NO_ERROR && length == (GLsizei)count);
    for (unsigned i = 0; i < count; ++i) {
        if (values[i] != expected[i]) {
            fprintf(stderr, "program resource %#x index %u property %#x returned %d, expected %d\n",
                    interface, index, props[i], values[i], expected[i]);
        }
        assert(values[i] == expected[i]);
    }
}

static void public_es31_check_resource_name(PFNGLGETPROGRAMRESOURCENAMEPROC get_name,
    GLuint program, GLenum interface, GLuint index, const char *expected)
{
    GLchar name[64] = {0};
    GLsizei length = -1;
    get_name(program, interface, index, sizeof(name), &length, name);
    GLenum error = glGetError();
    if (error != GL_NO_ERROR || length != (GLsizei)strlen(expected) || strcmp(name, expected)) {
        fprintf(stderr, "program resource %#x index %u name '%s' (%d, error %#x), expected '%s'\n",
                interface, index, name, length, error, expected);
    }
    assert(error == GL_NO_ERROR && length == (GLsizei)strlen(expected) && !strcmp(name, expected));
}

static GLuint public_es31_find_program_resource(PFNGLGETPROGRAMRESOURCEINDEXPROC get_index,
    GLuint program, GLenum interface, const char *name, GLint active)
{
    const GLuint index = get_index(program, interface, name);
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR || index == GL_INVALID_INDEX || index >= (GLuint)active)
        fprintf(stderr, "program resource index interface %#x name '%s' returned %u active %d error %#x\n",
                interface, name, index, active, error);
    assert(error == GL_NO_ERROR && index != GL_INVALID_INDEX && index < (GLuint)active);
    return index;
}

/* Linked-stage interface queries through the ES 3.1 program interface API:
 * input/output locations, uniform block membership, stage references,
 * transform feedback varyings, compute resource namespaces and a five-stage
 * geometry/tessellation link. */
static int public_es31_stage_interfaces(const char *graphics_profile, const char *compute_profile)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, NULL,
                                                             submit_public_es31_sampler_array, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    const PFNGLGETPROGRAMINTERFACEIVPROC get_interface =
        (PFNGLGETPROGRAMINTERFACEIVPROC)_glapi_get_proc_address("glGetProgramInterfaceiv");
    const PFNGLGETPROGRAMRESOURCEINDEXPROC get_index =
        (PFNGLGETPROGRAMRESOURCEINDEXPROC)_glapi_get_proc_address("glGetProgramResourceIndex");
    const PFNGLGETPROGRAMRESOURCENAMEPROC get_name =
        (PFNGLGETPROGRAMRESOURCENAMEPROC)_glapi_get_proc_address("glGetProgramResourceName");
    const PFNGLGETPROGRAMRESOURCEIVPROC get_properties =
        (PFNGLGETPROGRAMRESOURCEIVPROC)_glapi_get_proc_address("glGetProgramResourceiv");
    const PFNGLGETPROGRAMRESOURCELOCATIONPROC get_location =
        (PFNGLGETPROGRAMRESOURCELOCATIONPROC)_glapi_get_proc_address("glGetProgramResourceLocation");
    const PFNGLGETUNIFORMBLOCKINDEXPROC get_block_index =
        (PFNGLGETUNIFORMBLOCKINDEXPROC)_glapi_get_proc_address("glGetUniformBlockIndex");
    const PFNGLGETACTIVEUNIFORMBLOCKIVPROC get_block =
        (PFNGLGETACTIVEUNIFORMBLOCKIVPROC)_glapi_get_proc_address("glGetActiveUniformBlockiv");
    const PFNGLGETACTIVEUNIFORMBLOCKNAMEPROC get_block_name =
        (PFNGLGETACTIVEUNIFORMBLOCKNAMEPROC)_glapi_get_proc_address("glGetActiveUniformBlockName");
    const PFNGLGETACTIVEUNIFORMSIVPROC get_uniforms =
        (PFNGLGETACTIVEUNIFORMSIVPROC)_glapi_get_proc_address("glGetActiveUniformsiv");
    const PFNGLUNIFORMBLOCKBINDINGPROC set_block_binding =
        (PFNGLUNIFORMBLOCKBINDINGPROC)_glapi_get_proc_address("glUniformBlockBinding");
    assert(get_interface && get_index && get_name && get_properties && get_location &&
           get_block_index && get_block && get_block_name && get_uniforms && set_block_binding);

    GLuint program = glCreateProgram();
    GLuint vs = compile_gl_shader(GL_VERTEX_SHADER,
        "#version 310 es\n"
        "layout(location=0) in vec4 a0;\n"
        "layout(location=1) in vec3 a1;\n"
        "layout(location=2) in float a2;\n"
        "layout(std140, binding=0) uniform VertexBlock { vec4 offset; float scale; } vb;\n"
        "uniform vec4 vertexDefault;\n"
        "out vec4 vColor;\n"
        "void main() {\n"
        "  gl_Position = a0 + vb.offset;\n"
        "  vColor = vertexDefault + vec4(a1, a2) * vb.scale;\n"
        "}\n");
    GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER,
        "#version 310 es\n"
        "precision highp float;\n"
        "uniform highp sampler2D tex;\n"
        "in vec4 vColor;\n"
        "layout(location=0) out vec4 color;\n"
        "void main() {\n"
        "  color = texture(tex, vec2(0.5, 0.5)) * vColor;\n"
        "}\n");
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    const GLchar *varyings[] = {"vColor"};
    glTransformFeedbackVaryings(program, 1, varyings, GL_SEPARATE_ATTRIBS);
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[4096];
        glGetProgramInfoLog(program, sizeof(message), NULL, message);
        fprintf(stderr, "%s\n", message);
    }
    assert(linked && glGetError() == GL_NO_ERROR);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint active = -1, max_length = -1;
    get_interface(program, GL_PROGRAM_INPUT, GL_ACTIVE_RESOURCES, &active);
    get_interface(program, GL_PROGRAM_INPUT, GL_MAX_NAME_LENGTH, &max_length);
    assert(glGetError() == GL_NO_ERROR && active == 3 && max_length == 3);
    get_interface(program, GL_PROGRAM_OUTPUT, GL_ACTIVE_RESOURCES, &active);
    get_interface(program, GL_PROGRAM_OUTPUT, GL_MAX_NAME_LENGTH, &max_length);
    assert(glGetError() == GL_NO_ERROR && active == 1 && max_length == 6);
    get_interface(program, GL_UNIFORM_BLOCK, GL_ACTIVE_RESOURCES, &active);
    get_interface(program, GL_UNIFORM_BLOCK, GL_MAX_NAME_LENGTH, &max_length);
    assert(glGetError() == GL_NO_ERROR && active == 1 && max_length == 12);
    get_interface(program, GL_UNIFORM_BLOCK, GL_MAX_NUM_ACTIVE_VARIABLES, &max_length);
    assert(glGetError() == GL_NO_ERROR && max_length == 2);
    get_interface(program, GL_UNIFORM, GL_ACTIVE_RESOURCES, &active);
    get_interface(program, GL_UNIFORM, GL_MAX_NAME_LENGTH, &max_length);
    assert(glGetError() == GL_NO_ERROR && active == 4 && max_length == 19);

    const char *input_names[] = {"a0", "a1", "a2"};
    const GLenum input_types[] = {GL_FLOAT_VEC4, GL_FLOAT_VEC3, GL_FLOAT};
    for (unsigned i = 0; i < ARRAY_SIZE(input_names); ++i) {
        const GLuint index = public_es31_find_program_resource(get_index, program,
                                                               GL_PROGRAM_INPUT, input_names[i], active);
        public_es31_check_resource_name(get_name, program, GL_PROGRAM_INPUT, index, input_names[i]);
        assert(get_location(program, GL_PROGRAM_INPUT, input_names[i]) == (GLint)i);
        const GLenum props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_LOCATION, GL_NAME_LENGTH};
        const GLint expected[] = {(GLint)input_types[i], 1, (GLint)i, 3};
        public_es31_check_resource_properties(get_properties, program, GL_PROGRAM_INPUT, index,
                                              props, expected, ARRAY_SIZE(props));
    }
    const GLuint output_index = public_es31_find_program_resource(get_index, program,
                                                                   GL_PROGRAM_OUTPUT, "color", 1);
    public_es31_check_resource_name(get_name, program, GL_PROGRAM_OUTPUT, output_index, "color");
    assert(get_location(program, GL_PROGRAM_OUTPUT, "color") == 0);
    {
        const GLenum output_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_LOCATION, GL_NAME_LENGTH};
        const GLint output_expected[] = {GL_FLOAT_VEC4, 1, 0, 6};
        public_es31_check_resource_properties(get_properties, program, GL_PROGRAM_OUTPUT, output_index,
                                              output_props, output_expected, ARRAY_SIZE(output_props));
    }
    {
        GLint value = -1;
        get_interface(program, 0xffffu, GL_ACTIVE_RESOURCES, &value);
        assert(glGetError() == GL_INVALID_OPERATION);
        get_interface(program, GL_PROGRAM_INPUT, 0xffffu, &value);
        assert(glGetError() == GL_INVALID_OPERATION);
        assert(get_index(program, 0xffffu, "a0") == GL_INVALID_INDEX);
        assert(glGetError() == GL_INVALID_ENUM);
        assert(get_location(program, 0xffffu, "a0") == -1);
        assert(glGetError() == GL_INVALID_ENUM);
        GLchar error_name[16] = {0};
        GLsizei error_length = -1;
        get_name(program, GL_PROGRAM_INPUT, 3, sizeof(error_name), &error_length, error_name);
        assert(glGetError() == GL_INVALID_VALUE);
        get_name(program, GL_PROGRAM_INPUT, 0, -1, &error_length, error_name);
        assert(glGetError() == GL_INVALID_VALUE);
        GLint error_values[2] = {0, 0};
        const GLenum error_prop = GL_TYPE;
        get_properties(program, GL_PROGRAM_INPUT, 3, 1, &error_prop, 1, &error_length, error_values);
        assert(glGetError() == GL_INVALID_VALUE);
        get_properties(program, GL_PROGRAM_INPUT, 0, 0, &error_prop, 1, &error_length, error_values);
        assert(glGetError() == GL_INVALID_VALUE);
        get_properties(program, GL_PROGRAM_INPUT, 0, 1, &error_prop, -1, &error_length, error_values);
        assert(glGetError() == GL_INVALID_VALUE);
        const GLenum invalid_prop = 0xffffu;
        get_properties(program, GL_PROGRAM_INPUT, 0, 1, &invalid_prop, 1, &error_length, error_values);
        assert(glGetError() == GL_INVALID_ENUM);
        GLuint unlinked = glCreateProgram();
        assert(unlinked && get_location(unlinked, GL_PROGRAM_INPUT, "a0") == -1);
        assert(glGetError() == GL_INVALID_OPERATION);
        glDeleteProgram(unlinked);
        assert(glGetError() == GL_NO_ERROR);
    }

    const GLuint vertex_block = get_block_index(program, "VertexBlock");
    assert(glGetError() == GL_NO_ERROR && vertex_block != GL_INVALID_INDEX && vertex_block < 1);
    {
        char block_name[32] = {0};
        GLsizei length = -1;
        get_block_name(program, vertex_block, sizeof(block_name), &length, block_name);
        assert(glGetError() == GL_NO_ERROR && length == 11 && !strcmp(block_name, "VertexBlock"));
    }
    set_block_binding(program, vertex_block, 5);
    assert(glGetError() == GL_NO_ERROR);
    GLint block_binding = -1, block_size = -1, block_uniforms = -1;
    get_block(program, vertex_block, GL_UNIFORM_BLOCK_BINDING, &block_binding);
    get_block(program, vertex_block, GL_UNIFORM_BLOCK_DATA_SIZE, &block_size);
    get_block(program, vertex_block, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &block_uniforms);
    assert(glGetError() == GL_NO_ERROR && block_binding == 5 && block_size == 32 && block_uniforms == 2);
    set_block_binding(program, vertex_block, 72);
    assert(glGetError() == GL_INVALID_VALUE);
    get_block(program, vertex_block, GL_UNIFORM_BLOCK_BINDING, &block_binding);
    assert(glGetError() == GL_NO_ERROR && block_binding == 5);

    const GLuint vertex_member_indices[2] = {
        public_es31_find_program_resource(get_index, program, GL_UNIFORM, "VertexBlock.offset", active),
        public_es31_find_program_resource(get_index, program, GL_UNIFORM, "VertexBlock.scale", active),
    };
    public_es31_check_resource_name(get_name, program, GL_UNIFORM, vertex_member_indices[0],
                                    "VertexBlock.offset");
    public_es31_check_resource_name(get_name, program, GL_UNIFORM, vertex_member_indices[1],
                                    "VertexBlock.scale");
    {
        const GLenum member_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_OFFSET,
                                       GL_ARRAY_STRIDE, GL_MATRIX_STRIDE, GL_IS_ROW_MAJOR, GL_LOCATION,
                                       GL_REFERENCED_BY_VERTEX_SHADER, GL_REFERENCED_BY_FRAGMENT_SHADER,
                                       GL_NAME_LENGTH};
        const GLint members[2][ARRAY_SIZE(member_props)] = {
            {GL_FLOAT_VEC4, 1, (GLint)vertex_block, 0, 0, 0, 0, -1, 1, 0, 19},
            {GL_FLOAT, 1, (GLint)vertex_block, 16, 0, 0, 0, -1, 1, 0, 18},
        };
        for (unsigned i = 0; i < 2; ++i) {
            public_es31_check_resource_properties(get_properties, program, GL_UNIFORM,
                                                  vertex_member_indices[i], member_props, members[i],
                                                  ARRAY_SIZE(member_props));
        }
    }
    {
        const GLuint uniform = public_es31_find_program_resource(get_index, program,
                                                                 GL_UNIFORM, "vertexDefault", active);
        public_es31_check_resource_name(get_name, program, GL_UNIFORM, uniform, "vertexDefault");
        const GLint location = glGetUniformLocation(program, "vertexDefault");
        assert(location >= 0 && get_location(program, GL_UNIFORM, "vertexDefault") == location);
        const GLenum uniform_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_LOCATION,
                                        GL_NAME_LENGTH, GL_REFERENCED_BY_VERTEX_SHADER,
                                        GL_REFERENCED_BY_FRAGMENT_SHADER};
        const GLint uniform_expected[] = {GL_FLOAT_VEC4, 1, -1, location, 14, 1, 0};
        public_es31_check_resource_properties(get_properties, program, GL_UNIFORM, uniform,
                                              uniform_props, uniform_expected, ARRAY_SIZE(uniform_props));
    }
    {
        const GLuint uniform = public_es31_find_program_resource(get_index, program,
                                                                 GL_UNIFORM, "tex", active);
        public_es31_check_resource_name(get_name, program, GL_UNIFORM, uniform, "tex");
        const GLint location = glGetUniformLocation(program, "tex");
        assert(location >= 0 && get_location(program, GL_UNIFORM, "tex") == location);
        const GLenum uniform_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_LOCATION,
                                        GL_NAME_LENGTH, GL_REFERENCED_BY_VERTEX_SHADER,
                                        GL_REFERENCED_BY_FRAGMENT_SHADER};
        const GLint uniform_expected[] = {GL_SAMPLER_2D, 1, -1, location, 4, 0, 1};
        public_es31_check_resource_properties(get_properties, program, GL_UNIFORM, uniform,
                                              uniform_props, uniform_expected, ARRAY_SIZE(uniform_props));
    }
    const GLuint vertex_block_index = public_es31_find_program_resource(
        get_index, program, GL_UNIFORM_BLOCK, "VertexBlock", 1);
    assert(vertex_block_index == vertex_block);
    {
        const GLenum block_props[] = {GL_NUM_ACTIVE_VARIABLES, GL_REFERENCED_BY_VERTEX_SHADER,
                                      GL_REFERENCED_BY_FRAGMENT_SHADER, GL_BUFFER_BINDING,
                                      GL_BUFFER_DATA_SIZE, GL_NAME_LENGTH};
        const GLint block_expected[] = {2, 1, 0, 5, 32, 12};
        public_es31_check_resource_properties(get_properties, program, GL_UNIFORM_BLOCK,
                                              vertex_block_index, block_props, block_expected,
                                              ARRAY_SIZE(block_props));
    }
    {
        const GLenum active_prop = GL_ACTIVE_VARIABLES;
        GLint variables[2] = {-1, -1};
        GLsizei length = -1;
        get_properties(program, GL_UNIFORM_BLOCK, vertex_block_index, 1, &active_prop, 2, &length, variables);
        assert(glGetError() == GL_NO_ERROR && length == 2);
        assert((variables[0] == (GLint)vertex_member_indices[0] &&
                variables[1] == (GLint)vertex_member_indices[1]) ||
               (variables[1] == (GLint)vertex_member_indices[0] &&
                variables[0] == (GLint)vertex_member_indices[1]));
    }
    {
        GLint active_indices[2] = {-1, -1}, offsets[2] = {-1, -1};
        get_block(program, vertex_block, GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES, active_indices);
        assert(glGetError() == GL_NO_ERROR && active_indices[0] >= 0 && active_indices[1] >= 0 &&
               active_indices[0] != active_indices[1]);
        const GLuint indices[2] = {(GLuint)active_indices[0], (GLuint)active_indices[1]};
        get_uniforms(program, 2, indices, GL_UNIFORM_OFFSET, offsets);
        assert(glGetError() == GL_NO_ERROR &&
               ((offsets[0] == 0 && offsets[1] == 16) || (offsets[0] == 16 && offsets[1] == 0)));
    }
    {
        GLint xfb_count = -1, xfb_size = -1, xfb_length = -1;
        GLenum xfb_type = 0;
        GLchar xfb_name[32] = {0};
        glGetProgramiv(program, GL_TRANSFORM_FEEDBACK_VARYINGS, &xfb_count);
        assert(glGetError() == GL_NO_ERROR && xfb_count == 1);
        glGetTransformFeedbackVarying(program, 0, sizeof(xfb_name), &xfb_length, &xfb_size,
                                      &xfb_type, xfb_name);
        assert(glGetError() == GL_NO_ERROR && xfb_length == 6 && xfb_size == 1 &&
               xfb_type == GL_FLOAT_VEC4 && !strcmp(xfb_name, "vColor"));
        get_interface(program, GL_TRANSFORM_FEEDBACK_VARYING, GL_ACTIVE_RESOURCES, &active);
        assert(glGetError() == GL_NO_ERROR && active == 1);
        const GLuint index = public_es31_find_program_resource(
            get_index, program, GL_TRANSFORM_FEEDBACK_VARYING, "vColor", 1);
        public_es31_check_resource_name(get_name, program, GL_TRANSFORM_FEEDBACK_VARYING, index, "vColor");
        const GLenum xfb_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_OFFSET, GL_NAME_LENGTH};
        const GLint xfb_expected[] = {GL_FLOAT_VEC4, 1, 0, 7};
        public_es31_check_resource_properties(get_properties, program, GL_TRANSFORM_FEEDBACK_VARYING,
                                              index, xfb_props, xfb_expected, ARRAY_SIZE(xfb_props));
    }
    assert(get_location(program, GL_PROGRAM_INPUT, "missing") == -1);
    assert(get_index(program, GL_PROGRAM_INPUT, "missing") == GL_INVALID_INDEX);
    assert(glGetError() == GL_NO_ERROR);
    glDeleteProgram(program);

    /* Separate fragment program so the uniform block is the single
     * CONST[0][0] column on the sample path. */
    GLuint fragment_program = glCreateProgram();
    GLuint fragment_vs = compile_gl_shader(GL_VERTEX_SHADER,
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}\n");
    GLuint fragment_fs = compile_gl_shader(GL_FRAGMENT_SHADER,
        "#version 310 es\n"
        "precision highp float;\n"
        "layout(std140, binding=0) uniform FragmentBlock { vec4 tint; } fb;\n"
        "uniform highp sampler2D tex;\n"
        "layout(location=0) out vec4 color;\n"
        "void main() {\n"
        "  color = texture(tex, vec2(0.5, 0.5)) * fb.tint;\n"
        "}\n");
    glAttachShader(fragment_program, fragment_vs);
    glAttachShader(fragment_program, fragment_fs);
    glBindAttribLocation(fragment_program, 0, "a0");
    glLinkProgram(fragment_program);
    glGetProgramiv(fragment_program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[4096];
        glGetProgramInfoLog(fragment_program, sizeof(message), NULL, message);
        fprintf(stderr, "%s\n", message);
    }
    assert(linked && glGetError() == GL_NO_ERROR);
    glDeleteShader(fragment_vs);
    glDeleteShader(fragment_fs);
    get_interface(fragment_program, GL_UNIFORM_BLOCK, GL_ACTIVE_RESOURCES, &active);
    get_interface(fragment_program, GL_UNIFORM_BLOCK, GL_MAX_NAME_LENGTH, &max_length);
    assert(glGetError() == GL_NO_ERROR && active == 1 && max_length == 14);
    get_interface(fragment_program, GL_UNIFORM, GL_ACTIVE_RESOURCES, &active);
    get_interface(fragment_program, GL_UNIFORM, GL_MAX_NAME_LENGTH, &max_length);
    assert(glGetError() == GL_NO_ERROR && active == 2 && max_length == 19);
    const GLuint fragment_block = get_block_index(fragment_program, "FragmentBlock");
    assert(glGetError() == GL_NO_ERROR && fragment_block != GL_INVALID_INDEX && fragment_block < 1);
    {
        char block_name[32] = {0};
        GLsizei length = -1;
        get_block_name(fragment_program, fragment_block, sizeof(block_name), &length, block_name);
        assert(glGetError() == GL_NO_ERROR && length == 13 && !strcmp(block_name, "FragmentBlock"));
    }
    set_block_binding(fragment_program, fragment_block, 71);
    assert(glGetError() == GL_NO_ERROR);
    get_block(fragment_program, fragment_block, GL_UNIFORM_BLOCK_BINDING, &block_binding);
    get_block(fragment_program, fragment_block, GL_UNIFORM_BLOCK_DATA_SIZE, &block_size);
    get_block(fragment_program, fragment_block, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &block_uniforms);
    assert(glGetError() == GL_NO_ERROR && block_binding == 71 && block_size == 16 && block_uniforms == 1);
    const GLuint fragment_member_index = public_es31_find_program_resource(
        get_index, fragment_program, GL_UNIFORM, "FragmentBlock.tint", active);
    public_es31_check_resource_name(get_name, fragment_program, GL_UNIFORM, fragment_member_index,
                                    "FragmentBlock.tint");
    {
        const GLenum member_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_OFFSET,
                                       GL_ARRAY_STRIDE, GL_MATRIX_STRIDE, GL_IS_ROW_MAJOR, GL_LOCATION,
                                       GL_REFERENCED_BY_VERTEX_SHADER, GL_REFERENCED_BY_FRAGMENT_SHADER,
                                       GL_NAME_LENGTH};
        const GLint member_expected[] = {GL_FLOAT_VEC4, 1, (GLint)fragment_block, 0, 0, 0, 0, -1, 0, 1, 19};
        public_es31_check_resource_properties(get_properties, fragment_program, GL_UNIFORM,
                                              fragment_member_index, member_props, member_expected,
                                              ARRAY_SIZE(member_props));
    }
    {
        const GLuint uniform = public_es31_find_program_resource(
            get_index, fragment_program, GL_UNIFORM, "tex", active);
        public_es31_check_resource_name(get_name, fragment_program, GL_UNIFORM, uniform, "tex");
        const GLint location = glGetUniformLocation(fragment_program, "tex");
        assert(location >= 0 && get_location(fragment_program, GL_UNIFORM, "tex") == location);
        const GLenum uniform_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_LOCATION,
                                        GL_NAME_LENGTH, GL_REFERENCED_BY_VERTEX_SHADER,
                                        GL_REFERENCED_BY_FRAGMENT_SHADER};
        const GLint uniform_expected[] = {GL_SAMPLER_2D, 1, -1, location, 4, 0, 1};
        public_es31_check_resource_properties(get_properties, fragment_program, GL_UNIFORM, uniform,
                                              uniform_props, uniform_expected, ARRAY_SIZE(uniform_props));
    }
    const GLuint fragment_block_index = public_es31_find_program_resource(
        get_index, fragment_program, GL_UNIFORM_BLOCK, "FragmentBlock", 1);
    assert(fragment_block_index == fragment_block);
    {
        const GLenum block_props[] = {GL_NUM_ACTIVE_VARIABLES, GL_REFERENCED_BY_VERTEX_SHADER,
                                      GL_REFERENCED_BY_FRAGMENT_SHADER, GL_BUFFER_BINDING,
                                      GL_BUFFER_DATA_SIZE, GL_NAME_LENGTH};
        const GLint block_expected[] = {1, 0, 1, 71, 16, 14};
        public_es31_check_resource_properties(get_properties, fragment_program, GL_UNIFORM_BLOCK,
                                              fragment_block_index, block_props, block_expected,
                                              ARRAY_SIZE(block_props));
    }
    {
        const GLenum active_prop = GL_ACTIVE_VARIABLES;
        GLint variable = -1;
        GLsizei length = -1;
        get_properties(fragment_program, GL_UNIFORM_BLOCK, fragment_block_index, 1, &active_prop, 1,
                       &length, &variable);
        assert(glGetError() == GL_NO_ERROR && length == 1 &&
               variable == (GLint)fragment_member_index);
    }
    assert(glGetError() == GL_NO_ERROR);
    glDeleteProgram(fragment_program);

    GLuint compute_program = glCreateProgram();
    GLuint cs = compile_gl_shader(GL_COMPUTE_SHADER,
        "#version 310 es\n"
        "layout(local_size_x=128) in;\n"
        "layout(std140, binding=1) uniform ComputeBlock { vec4 offset; } cb;\n"
        "layout(std430, binding=2) writeonly buffer ComputeData { uvec4 values[4]; } data;\n"
        "uniform highp sampler2D computeTex;\n"
        "void main() {\n"
        "  uint index = gl_GlobalInvocationID.x & 3u;\n"
        "  data.values[index] = uvec4(uint(cb.offset.x), uint(texture(computeTex, vec2(0.5)).r), 0u, 0u);\n"
        "}\n");
    glAttachShader(compute_program, cs);
    glLinkProgram(compute_program);
    glGetProgramiv(compute_program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[4096];
        glGetProgramInfoLog(compute_program, sizeof(message), NULL, message);
        fprintf(stderr, "%s\n", message);
    }
    assert(linked && glGetError() == GL_NO_ERROR);
    glDeleteShader(cs);

    get_interface(compute_program, GL_UNIFORM_BLOCK, GL_ACTIVE_RESOURCES, &active);
    assert(glGetError() == GL_NO_ERROR && active == 1);
    get_interface(compute_program, GL_SHADER_STORAGE_BLOCK, GL_ACTIVE_RESOURCES, &active);
    assert(glGetError() == GL_NO_ERROR && active == 1);
    get_interface(compute_program, GL_BUFFER_VARIABLE, GL_ACTIVE_RESOURCES, &active);
    assert(glGetError() == GL_NO_ERROR && active == 1);
    get_interface(compute_program, GL_UNIFORM, GL_ACTIVE_RESOURCES, &active);
    assert(glGetError() == GL_NO_ERROR && active == 2);
    {
        const GLuint index = public_es31_find_program_resource(
            get_index, compute_program, GL_UNIFORM_BLOCK, "ComputeBlock", 1);
        public_es31_check_resource_name(get_name, compute_program, GL_UNIFORM_BLOCK, index, "ComputeBlock");
        const GLenum props[] = {GL_NUM_ACTIVE_VARIABLES, GL_REFERENCED_BY_COMPUTE_SHADER,
                                GL_REFERENCED_BY_VERTEX_SHADER, GL_REFERENCED_BY_FRAGMENT_SHADER,
                                GL_BUFFER_BINDING, GL_BUFFER_DATA_SIZE, GL_NAME_LENGTH};
        const GLint expected[] = {1, 1, 0, 0, 1, 16, 13};
        public_es31_check_resource_properties(get_properties, compute_program, GL_UNIFORM_BLOCK,
                                              index, props, expected, ARRAY_SIZE(props));
    }
    {
        const GLuint index = public_es31_find_program_resource(
            get_index, compute_program, GL_UNIFORM, "ComputeBlock.offset", 2);
        public_es31_check_resource_name(get_name, compute_program, GL_UNIFORM, index,
                                        "ComputeBlock.offset");
        const GLenum props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_OFFSET, GL_LOCATION,
                                GL_REFERENCED_BY_COMPUTE_SHADER, GL_REFERENCED_BY_VERTEX_SHADER,
                                GL_REFERENCED_BY_FRAGMENT_SHADER, GL_NAME_LENGTH};
        const GLint expected[] = {GL_FLOAT_VEC4, 1, 0, 0, -1, 1, 0, 0, 20};
        public_es31_check_resource_properties(get_properties, compute_program, GL_UNIFORM, index,
                                              props, expected, ARRAY_SIZE(props));
    }
    {
        const GLuint index = public_es31_find_program_resource(
            get_index, compute_program, GL_UNIFORM, "computeTex", 2);
        public_es31_check_resource_name(get_name, compute_program, GL_UNIFORM, index, "computeTex");
        const GLint location = glGetUniformLocation(compute_program, "computeTex");
        assert(location >= 0 && get_location(compute_program, GL_UNIFORM, "computeTex") == location);
        const GLenum props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_LOCATION,
                                GL_REFERENCED_BY_COMPUTE_SHADER, GL_REFERENCED_BY_VERTEX_SHADER,
                                GL_REFERENCED_BY_FRAGMENT_SHADER, GL_NAME_LENGTH};
        const GLint expected[] = {GL_SAMPLER_2D, 1, -1, location, 1, 0, 0, 11};
        public_es31_check_resource_properties(get_properties, compute_program, GL_UNIFORM, index,
                                              props, expected, ARRAY_SIZE(props));
    }
    {
        const GLuint index = public_es31_find_program_resource(
            get_index, compute_program, GL_SHADER_STORAGE_BLOCK, "ComputeData", 1);
        public_es31_check_resource_name(get_name, compute_program, GL_SHADER_STORAGE_BLOCK, index,
                                        "ComputeData");
        const GLenum block_props[] = {GL_NUM_ACTIVE_VARIABLES, GL_REFERENCED_BY_COMPUTE_SHADER,
                                      GL_REFERENCED_BY_VERTEX_SHADER, GL_REFERENCED_BY_FRAGMENT_SHADER,
                                      GL_BUFFER_BINDING, GL_BUFFER_DATA_SIZE, GL_NAME_LENGTH};
        const GLint block_expected[] = {1, 1, 0, 0, 2, 64, 12};
        public_es31_check_resource_properties(get_properties, compute_program, GL_SHADER_STORAGE_BLOCK,
                                              index, block_props, block_expected, ARRAY_SIZE(block_props));
        const GLenum active_prop = GL_ACTIVE_VARIABLES;
        GLint variable = -1;
        GLsizei length = -1;
        get_properties(compute_program, GL_SHADER_STORAGE_BLOCK, index, 1, &active_prop, 1,
                       &length, &variable);
        assert(glGetError() == GL_NO_ERROR && length == 1 && variable >= 0);
        char buffer_name[64] = {0};
        get_name(compute_program, GL_BUFFER_VARIABLE, (GLuint)variable, sizeof(buffer_name), &length,
                 buffer_name);
        assert(glGetError() == GL_NO_ERROR && length == 21 && !strcmp(buffer_name, "ComputeData.values[0]"));
        const GLenum buffer_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_OFFSET,
                                       GL_ARRAY_STRIDE, GL_MATRIX_STRIDE, GL_IS_ROW_MAJOR,
                                       GL_REFERENCED_BY_COMPUTE_SHADER, GL_REFERENCED_BY_VERTEX_SHADER,
                                       GL_REFERENCED_BY_FRAGMENT_SHADER, GL_NAME_LENGTH};
        const GLint buffer_expected[] = {GL_UNSIGNED_INT_VEC4, 4, 0, 0, 16, 0, 0, 1, 0, 0, length + 1};
        public_es31_check_resource_properties(get_properties, compute_program, GL_BUFFER_VARIABLE,
                                              (GLuint)variable, buffer_props, buffer_expected,
                                              ARRAY_SIZE(buffer_props));
    }
    assert(glGetError() == GL_NO_ERROR);
    glDeleteProgram(compute_program);

    {
        GLuint five_program = glCreateProgram();
        GLuint five_vs = compile_gl_shader(GL_VERTEX_SHADER,
            "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}\n");
        GLuint five_tcs = compile_gl_shader(GL_TESS_CONTROL_SHADER,
            "#version 310 es\n #extension GL_OES_tessellation_shader : require\n"
            "layout(vertices=3) out;\n"
            "layout(std140, binding=2) uniform TessControlBlock { vec4 tc; } tcb;\n"
            "uniform vec4 tessControlDefault;\n"
            "void main(){\n"
            "  gl_out[gl_InvocationID].gl_Position =\n"
            "    gl_in[gl_InvocationID].gl_Position + tcb.tc + tessControlDefault;\n"
            "}\n");
        GLuint five_tes = compile_gl_shader(GL_TESS_EVALUATION_SHADER,
            "#version 310 es\n #extension GL_OES_tessellation_shader : require\n"
            "layout(triangles) in;\n"
            "layout(std140, binding=3) uniform TessEvalBlock { vec4 te; } teb;\n"
            "uniform vec4 tessEvalDefault;\n"
            "void main(){\n"
            "  gl_Position = gl_in[0].gl_Position * gl_TessCoord.x +\n"
            "    gl_in[1].gl_Position * gl_TessCoord.y +\n"
            "    gl_in[2].gl_Position * gl_TessCoord.z + teb.te + tessEvalDefault;\n"
            "}\n");
        GLuint five_gs = compile_gl_shader(GL_GEOMETRY_SHADER,
            "#version 310 es\n #extension GL_OES_geometry_shader : require\n"
            "layout(triangles) in; layout(triangle_strip, max_vertices=3) out;\n"
            "layout(std140, binding=4) uniform GeometryBlock { vec4 gb; } geom;\n"
            "uniform vec4 geometryDefault;\n"
            "void main(){\n"
            "  for (int i = 0; i < 3; i++) {\n"
            "    gl_Position = gl_in[i].gl_Position + geom.gb + geometryDefault;\n"
            "    EmitVertex();\n"
            "  }\n"
            "  EndPrimitive();\n"
            "}\n");
        GLuint five_fs = compile_gl_shader(GL_FRAGMENT_SHADER,
            "#version 310 es\n precision highp float;\n"
            "uniform vec4 fragmentDefault;\n"
            "layout(location=0) out vec4 color;\n"
            "void main(){color=fragmentDefault;}\n");
        glAttachShader(five_program, five_vs);
        glAttachShader(five_program, five_tcs);
        glAttachShader(five_program, five_tes);
        glAttachShader(five_program, five_gs);
        glAttachShader(five_program, five_fs);
        glBindAttribLocation(five_program, 0, "a0");
        glLinkProgram(five_program);
        glGetProgramiv(five_program, GL_LINK_STATUS, &linked);
        if (!linked) {
            char message[4096];
            glGetProgramInfoLog(five_program, sizeof(message), NULL, message);
            fprintf(stderr, "%s\n", message);
        }
        assert(linked && glGetError() == GL_NO_ERROR);
        glDeleteShader(five_vs);
        glDeleteShader(five_tcs);
        glDeleteShader(five_tes);
        glDeleteShader(five_gs);
        glDeleteShader(five_fs);

        get_interface(five_program, GL_PROGRAM_INPUT, GL_ACTIVE_RESOURCES, &active);
        get_interface(five_program, GL_PROGRAM_INPUT, GL_MAX_NAME_LENGTH, &max_length);
        assert(glGetError() == GL_NO_ERROR && active == 1 && max_length == 3);
        get_interface(five_program, GL_PROGRAM_OUTPUT, GL_ACTIVE_RESOURCES, &active);
        get_interface(five_program, GL_PROGRAM_OUTPUT, GL_MAX_NAME_LENGTH, &max_length);
        assert(glGetError() == GL_NO_ERROR && active == 1 && max_length == 6);
        get_interface(five_program, GL_UNIFORM_BLOCK, GL_ACTIVE_RESOURCES, &active);
        get_interface(five_program, GL_UNIFORM_BLOCK, GL_MAX_NAME_LENGTH, &max_length);
        assert(glGetError() == GL_NO_ERROR && active == 3 && max_length == 17);
        get_interface(five_program, GL_UNIFORM_BLOCK, GL_MAX_NUM_ACTIVE_VARIABLES, &max_length);
        assert(glGetError() == GL_NO_ERROR && max_length == 1);
        get_interface(five_program, GL_UNIFORM, GL_ACTIVE_RESOURCES, &active);
        get_interface(five_program, GL_UNIFORM, GL_MAX_NAME_LENGTH, &max_length);
        assert(glGetError() == GL_NO_ERROR && active == 7 && max_length == 20);

        const GLuint five_input = public_es31_find_program_resource(
            get_index, five_program, GL_PROGRAM_INPUT, "a0", 1);
        public_es31_check_resource_name(get_name, five_program, GL_PROGRAM_INPUT, five_input, "a0");
        assert(get_location(five_program, GL_PROGRAM_INPUT, "a0") == 0);
        const GLuint five_output = public_es31_find_program_resource(
            get_index, five_program, GL_PROGRAM_OUTPUT, "color", 1);
        public_es31_check_resource_name(get_name, five_program, GL_PROGRAM_OUTPUT, five_output, "color");
        assert(get_location(five_program, GL_PROGRAM_OUTPUT, "color") == 0);

        const GLuint tcs_block = get_block_index(five_program, "TessControlBlock");
        const GLuint tes_block = get_block_index(five_program, "TessEvalBlock");
        const GLuint gs_block = get_block_index(five_program, "GeometryBlock");
        assert(glGetError() == GL_NO_ERROR && tcs_block != GL_INVALID_INDEX &&
               tes_block != GL_INVALID_INDEX && gs_block != GL_INVALID_INDEX &&
               tcs_block < 3 && tes_block < 3 && gs_block < 3 &&
               tcs_block != tes_block && tcs_block != gs_block && tes_block != gs_block);
        const struct {
            const char *name;
            GLuint block;
            GLint binding;
            GLsizei name_length;
        } five_blocks[] = {
            {"TessControlBlock", tcs_block, 2, 16},
            {"TessEvalBlock", tes_block, 3, 13},
            {"GeometryBlock", gs_block, 4, 13},
        };
        for (unsigned i = 0; i < ARRAY_SIZE(five_blocks); ++i) {
            char block_name[32] = {0};
            GLsizei length = -1;
            get_block_name(five_program, five_blocks[i].block, sizeof(block_name), &length, block_name);
            assert(glGetError() == GL_NO_ERROR && length == five_blocks[i].name_length &&
                   !strcmp(block_name, five_blocks[i].name));
            get_block(five_program, five_blocks[i].block, GL_UNIFORM_BLOCK_BINDING, &block_binding);
            get_block(five_program, five_blocks[i].block, GL_UNIFORM_BLOCK_DATA_SIZE, &block_size);
            get_block(five_program, five_blocks[i].block, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS,
                      &block_uniforms);
            assert(glGetError() == GL_NO_ERROR && block_binding == five_blocks[i].binding &&
                   block_size == 16 && block_uniforms == 1);
        }
        const GLuint tcs_block_index = public_es31_find_program_resource(
            get_index, five_program, GL_UNIFORM_BLOCK, "TessControlBlock", 3);
        const GLuint tes_block_index = public_es31_find_program_resource(
            get_index, five_program, GL_UNIFORM_BLOCK, "TessEvalBlock", 3);
        const GLuint gs_block_index = public_es31_find_program_resource(
            get_index, five_program, GL_UNIFORM_BLOCK, "GeometryBlock", 3);
        assert(tcs_block_index == tcs_block && tes_block_index == tes_block &&
               gs_block_index == gs_block);
        const GLuint tcs_member = public_es31_find_program_resource(
            get_index, five_program, GL_UNIFORM, "TessControlBlock.tc", 7);
        const GLuint tes_member = public_es31_find_program_resource(
            get_index, five_program, GL_UNIFORM, "TessEvalBlock.te", 7);
        const GLuint gs_member = public_es31_find_program_resource(
            get_index, five_program, GL_UNIFORM, "GeometryBlock.gb", 7);
        public_es31_check_resource_name(get_name, five_program, GL_UNIFORM, tcs_member,
                                        "TessControlBlock.tc");
        public_es31_check_resource_name(get_name, five_program, GL_UNIFORM, tes_member,
                                        "TessEvalBlock.te");
        public_es31_check_resource_name(get_name, five_program, GL_UNIFORM, gs_member,
                                        "GeometryBlock.gb");
        {
            const GLenum block_props[] = {GL_NUM_ACTIVE_VARIABLES, GL_REFERENCED_BY_VERTEX_SHADER,
                                          GL_REFERENCED_BY_TESS_CONTROL_SHADER_OES,
                                          GL_REFERENCED_BY_TESS_EVALUATION_SHADER_OES,
                                          GL_REFERENCED_BY_GEOMETRY_SHADER_OES,
                                          GL_REFERENCED_BY_FRAGMENT_SHADER, GL_BUFFER_BINDING,
                                          GL_BUFFER_DATA_SIZE, GL_NAME_LENGTH};
            const GLint block_expected[3][ARRAY_SIZE(block_props)] = {
                {1, 0, 1, 0, 0, 0, 2, 16, 17},
                {1, 0, 0, 1, 0, 0, 3, 16, 14},
                {1, 0, 0, 0, 1, 0, 4, 16, 14},
            };
            const GLuint block_indices[3] = {tcs_block_index, tes_block_index, gs_block_index};
            for (unsigned i = 0; i < 3; ++i)
                public_es31_check_resource_properties(get_properties, five_program, GL_UNIFORM_BLOCK,
                                                      block_indices[i], block_props, block_expected[i],
                                                      ARRAY_SIZE(block_props));
        }
        {
            const GLenum member_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_OFFSET,
                                           GL_ARRAY_STRIDE, GL_MATRIX_STRIDE, GL_IS_ROW_MAJOR,
                                           GL_LOCATION, GL_REFERENCED_BY_VERTEX_SHADER,
                                           GL_REFERENCED_BY_TESS_CONTROL_SHADER_OES,
                                           GL_REFERENCED_BY_TESS_EVALUATION_SHADER_OES,
                                           GL_REFERENCED_BY_GEOMETRY_SHADER_OES,
                                           GL_REFERENCED_BY_FRAGMENT_SHADER, GL_NAME_LENGTH};
            const GLint tcs_expected[] = {GL_FLOAT_VEC4, 1, (GLint)tcs_block, 0, 0, 0, 0, -1,
                                          0, 1, 0, 0, 0, 20};
            const GLint tes_expected[] = {GL_FLOAT_VEC4, 1, (GLint)tes_block, 0, 0, 0, 0, -1,
                                          0, 0, 1, 0, 0, 17};
            const GLint gs_expected[] = {GL_FLOAT_VEC4, 1, (GLint)gs_block, 0, 0, 0, 0, -1,
                                         0, 0, 0, 1, 0, 17};
            public_es31_check_resource_properties(get_properties, five_program, GL_UNIFORM, tcs_member,
                                                  member_props, tcs_expected, ARRAY_SIZE(member_props));
            public_es31_check_resource_properties(get_properties, five_program, GL_UNIFORM, tes_member,
                                                  member_props, tes_expected, ARRAY_SIZE(member_props));
            public_es31_check_resource_properties(get_properties, five_program, GL_UNIFORM, gs_member,
                                                  member_props, gs_expected, ARRAY_SIZE(member_props));
        }
        {
            const GLenum active_props[] = {GL_ACTIVE_VARIABLES};
            const GLuint block_indices[3] = {tcs_block_index, tes_block_index, gs_block_index};
            const GLuint members[3] = {tcs_member, tes_member, gs_member};
            for (unsigned i = 0; i < 3; ++i) {
                GLint variable = -1;
                GLsizei length = -1;
                get_properties(five_program, GL_UNIFORM_BLOCK, block_indices[i], 1, active_props, 1,
                               &length, &variable);
                assert(glGetError() == GL_NO_ERROR && length == 1 &&
                       variable == (GLint)members[i]);
            }
        }
        {
            const char *names[] = {"tessControlDefault", "tessEvalDefault",
                                   "geometryDefault", "fragmentDefault"};
            const GLsizei name_lengths[] = {19, 16, 16, 16};
            const GLint stage_refs[4][5] = {
                {0, 1, 0, 0, 0},
                {0, 0, 1, 0, 0},
                {0, 0, 0, 1, 0},
                {0, 0, 0, 0, 1},
            };
            const GLenum uniform_props[] = {GL_TYPE, GL_ARRAY_SIZE, GL_BLOCK_INDEX, GL_LOCATION,
                                            GL_NAME_LENGTH, GL_REFERENCED_BY_VERTEX_SHADER,
                                            GL_REFERENCED_BY_TESS_CONTROL_SHADER_OES,
                                            GL_REFERENCED_BY_TESS_EVALUATION_SHADER_OES,
                                            GL_REFERENCED_BY_GEOMETRY_SHADER_OES,
                                            GL_REFERENCED_BY_FRAGMENT_SHADER};
            assert(ARRAY_SIZE(uniform_props) == 10);
            for (unsigned i = 0; i < ARRAY_SIZE(names); ++i) {
                const GLuint index = public_es31_find_program_resource(
                    get_index, five_program, GL_UNIFORM, names[i], 7);
                public_es31_check_resource_name(get_name, five_program, GL_UNIFORM, index, names[i]);
                const GLint location = glGetUniformLocation(five_program, names[i]);
                if (location < 0 || get_location(five_program, GL_UNIFORM, names[i]) != location)
                    fprintf(stderr, "uniform %s location %d resource %d\n", names[i], location,
                            get_location(five_program, GL_UNIFORM, names[i]));
                assert(location >= 0 &&
                       get_location(five_program, GL_UNIFORM, names[i]) == location);
                const GLint expected[] = {GL_FLOAT_VEC4, 1, -1, location, name_lengths[i],
                                          stage_refs[i][0], stage_refs[i][1], stage_refs[i][2],
                                          stage_refs[i][3], stage_refs[i][4]};
                public_es31_check_resource_properties(get_properties, five_program, GL_UNIFORM,
                                                      index, uniform_props, expected,
                                                      ARRAY_SIZE(uniform_props));
            }
        }
        assert(glGetError() == GL_NO_ERROR);
        glDeleteProgram(five_program);
    }

    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts("Default OpenGL ES 3.1 stage interfaces matched linked graphics, compute and five-stage resources.");
    return 0;
}

static int submit_public_es31_scissor(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_scissor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_scissor, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 1 && x < 3 && y >= 1 && y < 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 scissor draw completed with device readback." :
                     "Default OpenGL ES 3.1 scissor draw passed protected submission.");
    return 0;
}

static int public_es31_scissor_clamp(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_scissor, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(-3, -2, 10, 9);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 scissor-clamp draw completed with device readback." :
                     "Default OpenGL ES 3.1 scissor-clamp draw passed protected submission.");
    return 0;
}

static int public_es31_scissor_empty(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_scissor, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 0, 0);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] && !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 scissor-empty draw completed with device readback." :
                     "Default OpenGL ES 3.1 scissor-empty draw passed protected submission.");
    return 0;
}

static int public_es31_scissor_outside(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_scissor, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(4, 4, 1, 1);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] && !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 scissor-outside draw completed with device readback." :
                     "Default OpenGL ES 3.1 scissor-outside draw passed protected submission.");
    return 0;
}

static int public_es31_scissor_negative_origin(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_scissor, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(-1, -1, 2, 2);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 0 && y == 0;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 scissor-negative-origin draw completed with device readback." :
                     "Default OpenGL ES 3.1 scissor-negative-origin draw passed protected submission.");
    return 0;
}

static int submit_public_es31_viewport(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_viewport_negative(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_viewport, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(-1, -1, 2, 2);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 0 && y == 0;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 viewport-negative draw completed with device readback." :
                     "Default OpenGL ES 3.1 viewport-negative draw passed protected submission.");
    return 0;
}


static int public_es31_viewport_boundary(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_viewport, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(32767, 32767, 1, 1);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] && !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 viewport-boundary draw completed with device readback." :
                     "Default OpenGL ES 3.1 viewport-boundary draw passed protected submission.");
    return 0;
}


static int public_es31_viewport_min_origin(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_viewport, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(-32768, -32768, 1, 1);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] && !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 viewport-min-origin draw completed with device readback." :
                     "Default OpenGL ES 3.1 viewport-min-origin draw passed protected submission.");
    return 0;
}


static int public_es31_viewport_clamp(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_viewport, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(-3, -2, 10, 9);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 viewport-clamp draw completed with device readback." :
                     "Default OpenGL ES 3.1 viewport-clamp draw passed protected submission.");
    return 0;
}


static int public_es31_viewport(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_viewport, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(1, 1, 2, 2);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 1 && x < 3 && y >= 1 && y < 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 viewport draw completed with device readback." :
                     "Default OpenGL ES 3.1 viewport draw passed protected submission.");
    return 0;
}


static int submit_public_es31_line(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_line(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_line, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float line_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(line_positions, sizeof(line_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 && x < 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 line draw completed with device readback." :
                     "Default OpenGL ES 3.1 line draw passed protected submission.");
    return 0;
}



static int public_es31_line_endpoint_precision(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_line, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float line_positions[] = {
        -0.75f, -0.25f, 0.0f, 1.0f,  0.5f, -0.25f, 0.0f, 1.0f,
        -0.25f,  0.25f, 0.0f, 1.0f,  0.25f, 0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(line_positions, sizeof(line_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 4);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = (y == 1 && x < 2) || (y == 2 && x == 1);
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 line-endpoint-precision draw completed with device readback." :
                     "Default OpenGL ES 3.1 line-endpoint-precision draw passed protected submission.");
    return 0;
}



static int submit_public_es31_frontfacing(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_frontfacing(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_frontfacing, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float frontface_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(frontface_positions, sizeof(frontface_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){vec4 f=vec4(gl_FrontFacing); color=texture(tex,vec2(0.5,0.5))*vec4(f.x,0.0,1.0-f.x,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 frontfacing draw completed with device readback." :
                     "Default OpenGL ES 3.1 frontfacing draw passed protected submission.");
    return 0;
}




static int submit_public_es31_discard(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_discard(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_discard, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float discard_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(discard_positions, sizeof(discard_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){if(gl_FragCoord.x>2.5)discard; color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 discard draw completed with device readback." :
                     "Default OpenGL ES 3.1 discard draw passed protected submission.");
    return 0;
}




static int submit_public_es31_fragcoord(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_fragcoord(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_fragcoord, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float fragcoord_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(fragcoord_positions, sizeof(fragcoord_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(gl_FragCoord.x*0.25,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 && x < 3;
                const unsigned red = inside ? (unsigned[]){32, 96, 159, 223}[x] : 0;
                assert(pixels[y][x][0] == red && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 fragcoord draw completed with device readback." :
                     "Default OpenGL ES 3.1 fragcoord draw passed protected submission.");
    return 0;
}




static int submit_public_es31_edge_tie(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_edge_tie(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_edge_tie, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float edge_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(edge_positions, sizeof(edge_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 edge-tie draw completed with device readback." :
                     "Default OpenGL ES 3.1 edge-tie draw passed protected submission.");
    return 0;
}




static int submit_public_es31_mediump(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_mediump(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_mediump, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float mediump_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(mediump_positions, sizeof(mediump_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision mediump float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.5,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 && x < 3;
                assert(pixels[y][x][0] == (inside ? 128 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 mediump draw completed with device readback." :
                     "Default OpenGL ES 3.1 mediump draw passed protected submission.");
    return 0;
}




static int submit_public_es31_uniform_block(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* The protected plan carries the fragment std140 block as one stage-0 range
     * over the uploaded GEM; the vertex stage has no block and the range must
     * not alias the sampled texture. */
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    const struct drm_opengpu_native_uniform_stage *u = &plan->draw.fragment_uniforms;
    assert(u->active_mask == 1 && u->blocks[0].offset == 0 && u->blocks[0].bytes == 16 &&
           u->blocks[0].handle && u->blocks[0].handle < next_bo && bos[u->blocks[0].handle].data &&
           u->blocks[0].offset + u->blocks[0].bytes <= bos[u->blocks[0].handle].size &&
           u->blocks[0].handle != public_texture_views[0].handle);
    static const float tint_word[] = {0.0f, 1.0f, 0.0f, 1.0f};
    assert(!memcmp(bos[u->blocks[0].handle].data + u->blocks[0].offset, tint_word, sizeof(tint_word)));
    assert(!plan->draw.vertex_uniforms.active_mask);
    return submit_public_textured_draw(request);
}

static int public_es31_uniform_block(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_uniform_block, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float uniform_block_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                                    -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(uniform_block_positions, sizeof(uniform_block_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(std140, binding=0) uniform Tint { vec4 value; } tint;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*tint.value;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    static const float tint_value[] = {0.0f, 1.0f, 0.0f, 1.0f};
    GLuint tint_buffer;
    glGenBuffers(1, &tint_buffer);
    glBindBuffer(GL_UNIFORM_BUFFER, tint_buffer);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(tint_value), tint_value, GL_STATIC_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, tint_buffer);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                assert(!pixels[y][x][0] && pixels[y][x][1] == 255 && !pixels[y][x][2] &&
                       pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &tint_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 uniform-block draw completed with device readback." :
                     "Default OpenGL ES 3.1 uniform-block draw passed protected submission.");
    return 0;
}





static int submit_public_es31_vertex_uniform_block(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* The vertex std140 block is the mirror case: one stage-0 range with the
     * shift value, no fragment block, and no aliasing with the texture. */
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    const struct drm_opengpu_native_uniform_stage *u = &plan->draw.vertex_uniforms;
    assert(u->active_mask == 1 && u->blocks[0].offset == 0 && u->blocks[0].bytes == 16 &&
           u->blocks[0].handle && u->blocks[0].handle < next_bo && bos[u->blocks[0].handle].data &&
           u->blocks[0].offset + u->blocks[0].bytes <= bos[u->blocks[0].handle].size &&
           u->blocks[0].handle != public_texture_views[0].handle);
    static const float shift_word[] = {1.0f, 0.0f, 0.0f, 0.0f};
    assert(!memcmp(bos[u->blocks[0].handle].data + u->blocks[0].offset, shift_word, sizeof(shift_word)));
    assert(!plan->draw.fragment_uniforms.active_mask);
    return submit_public_textured_draw(request);
}

static int public_es31_vertex_uniform_block(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_vertex_uniform_block, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Left-half rectangle; the vertex uniform block shifts it one NDC unit right. */
    static const float vertex_uniform_block_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
        0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(vertex_uniform_block_positions, sizeof(vertex_uniform_block_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n layout(std140, binding=0) uniform Shift { vec4 offset; } shift;"
        "in vec4 a0; void main(){gl_Position=a0+vec4(shift.offset.x,0.0,0.0,0.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    static const float shift_value[] = {1.0f, 0.0f, 0.0f, 0.0f};
    GLuint shift_buffer;
    glGenBuffers(1, &shift_buffer);
    glBindBuffer(GL_UNIFORM_BUFFER, shift_buffer);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(shift_value), shift_value, GL_STATIC_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, shift_buffer);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool right = x >= 2;
                assert(!pixels[y][x][0] && pixels[y][x][1] == (right ? 255 : 0) && !pixels[y][x][2] &&
                       pixels[y][x][3] == (right ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &shift_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 vertex-uniform-block draw completed with device readback." :
                     "Default OpenGL ES 3.1 vertex-uniform-block draw passed protected submission.");
    return 0;
}

enum {
    PUBLIC_UBO_ALIAS_BLOCK_BYTES = 16384,
    PUBLIC_UBO_ALIAS_BINDING = 71,
    PUBLIC_UBO_ALIAS_TOTAL_BYTES = 2 * PUBLIC_UBO_ALIAS_BLOCK_BYTES,
    PUBLIC_UBO_ALIAS_VECTORS = PUBLIC_UBO_ALIAS_BLOCK_BYTES / 16,
};

static unsigned public_ubo_alias_block0, public_ubo_alias_block71;

static int submit_public_es31_ubo_alias_limit(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* st_bind_ubos maps linked fragment block order to stage constant slots
     * 1..12 after resolving each block's API binding point.  The captured
     * native stage record therefore holds one descriptor per active stage
     * block slot; the global binding numbers 0 and 71 are not encoded in it.
     * Both slots must resolve to disjoint 16 KiB ranges of one original GEM. */
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    const struct drm_opengpu_native_uniform_stage *u = &plan->draw.fragment_uniforms;
    assert(!plan->draw.vertex_uniforms.active_mask && !u->pad);
    assert(public_ubo_alias_block0 < ARRAY_SIZE(u->blocks) &&
           public_ubo_alias_block71 < ARRAY_SIZE(u->blocks) &&
           public_ubo_alias_block0 != public_ubo_alias_block71);
    assert(u->active_mask == ((1u << public_ubo_alias_block0) | (1u << public_ubo_alias_block71)));
    const struct drm_opengpu_compute_uniform_view *b0 = &u->blocks[public_ubo_alias_block0];
    const struct drm_opengpu_compute_uniform_view *b71 = &u->blocks[public_ubo_alias_block71];
    assert(b0->handle && b0->handle < next_bo && bos[b0->handle].data &&
           b0->handle == b71->handle &&
           bos[b0->handle].size >= PUBLIC_UBO_ALIAS_TOTAL_BYTES &&
           b0->offset == 0 && b0->bytes == PUBLIC_UBO_ALIAS_BLOCK_BYTES &&
           b71->offset == PUBLIC_UBO_ALIAS_BLOCK_BYTES &&
           b71->bytes == PUBLIC_UBO_ALIAS_BLOCK_BYTES &&
           b0->offset + b0->bytes <= bos[b0->handle].size &&
           b71->offset + b71->bytes <= bos[b71->handle].size &&
           b0->handle != public_texture_views[0].handle);
    float b0_last = 0.0f, b71_last = 0.0f;
    memcpy(&b0_last, bos[b0->handle].data + b0->offset + b0->bytes - sizeof(float), sizeof(float));
    memcpy(&b71_last, bos[b71->handle].data + b71->offset + b71->bytes - sizeof(float), sizeof(float));
    assert(b0_last == 1.0f && b71_last == 0.5f);
    for (unsigned i = 0; i < ARRAY_SIZE(u->blocks); ++i) {
        const bool active = i == public_ubo_alias_block0 || i == public_ubo_alias_block71;
        assert(active ? u->blocks[i].handle != 0 :
               (!u->blocks[i].handle && !u->blocks[i].offset && !u->blocks[i].bytes));
    }
    return submit_public_textured_draw(request);
}

static int public_es31_ubo_alias_limit(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_ubo_alias_limit, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    gl_require_integer(GL_MAX_UNIFORM_BUFFER_BINDINGS, 72);
    gl_require_integer(GL_MAX_UNIFORM_BLOCK_SIZE, PUBLIC_UBO_ALIAS_BLOCK_BYTES);
    gl_require_integer(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, 64);

    const PFNGLGETUNIFORMBLOCKINDEXPROC get_block_index =
        (PFNGLGETUNIFORMBLOCKINDEXPROC)_glapi_get_proc_address("glGetUniformBlockIndex");
    const PFNGLGETACTIVEUNIFORMBLOCKIVPROC get_block =
        (PFNGLGETACTIVEUNIFORMBLOCKIVPROC)_glapi_get_proc_address("glGetActiveUniformBlockiv");
    const PFNGLUNIFORMBLOCKBINDINGPROC set_block_binding =
        (PFNGLUNIFORMBLOCKBINDINGPROC)_glapi_get_proc_address("glUniformBlockBinding");
    const PFNGLBINDBUFFERBASEPROC bind_base =
        (PFNGLBINDBUFFERBASEPROC)_glapi_get_proc_address("glBindBufferBase");
    const PFNGLBINDBUFFERRANGEPROC bind_range =
        (PFNGLBINDBUFFERRANGEPROC)_glapi_get_proc_address("glBindBufferRange");
    assert(get_block_index && get_block && set_block_binding && bind_base && bind_range);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float ubo_alias_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                               -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(ubo_alias_positions, sizeof(ubo_alias_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(std140, binding=0) uniform Block0 { vec4 value[1024]; } block0;"
        "layout(std140, binding=71) uniform Block71 { vec4 value[1024]; } block71;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*"
        "vec4(block0.value[1023].w,block71.value[1023].w,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    GLint active_blocks = -1;
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &active_blocks);
    assert(glGetError() == GL_NO_ERROR && active_blocks == 2);
    const GLuint block0_index = get_block_index(program, "Block0");
    const GLuint block71_index = get_block_index(program, "Block71");
    assert(glGetError() == GL_NO_ERROR && block0_index != GL_INVALID_INDEX &&
           block71_index != GL_INVALID_INDEX && block0_index != block71_index &&
           block0_index < 2 && block71_index < 2);
    GLint block_binding = -1, block_bytes = -1, block_uniforms = -1;
    GLint referenced_vertex = -1, referenced_fragment = -1;
    get_block(program, block0_index, GL_UNIFORM_BLOCK_BINDING, &block_binding);
    get_block(program, block0_index, GL_UNIFORM_BLOCK_DATA_SIZE, &block_bytes);
    get_block(program, block0_index, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &block_uniforms);
    get_block(program, block0_index, GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER, &referenced_vertex);
    get_block(program, block0_index, GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER, &referenced_fragment);
    assert(glGetError() == GL_NO_ERROR && block_binding == 0 &&
           block_bytes == PUBLIC_UBO_ALIAS_BLOCK_BYTES && block_uniforms == 1 &&
           !referenced_vertex && referenced_fragment);
    get_block(program, block71_index, GL_UNIFORM_BLOCK_BINDING, &block_binding);
    get_block(program, block71_index, GL_UNIFORM_BLOCK_DATA_SIZE, &block_bytes);
    get_block(program, block71_index, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &block_uniforms);
    get_block(program, block71_index, GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER, &referenced_vertex);
    get_block(program, block71_index, GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER, &referenced_fragment);
    assert(glGetError() == GL_NO_ERROR && block_binding == PUBLIC_UBO_ALIAS_BINDING &&
           block_bytes == PUBLIC_UBO_ALIAS_BLOCK_BYTES && block_uniforms == 1 &&
           !referenced_vertex && referenced_fragment);
    public_ubo_alias_block0 = block0_index;
    public_ubo_alias_block71 = block71_index;

    float *ubo_data = calloc(PUBLIC_UBO_ALIAS_TOTAL_BYTES / sizeof(*ubo_data), sizeof(*ubo_data));
    assert(ubo_data);
    ubo_data[4 * PUBLIC_UBO_ALIAS_VECTORS - 1] = 1.0f;
    ubo_data[8 * PUBLIC_UBO_ALIAS_VECTORS - 1] = 0.5f;
    GLuint ubo;
    glGenBuffers(1, &ubo);
    glBindBuffer(GL_UNIFORM_BUFFER, ubo);
    glBufferData(GL_UNIFORM_BUFFER, PUBLIC_UBO_ALIAS_TOTAL_BYTES, ubo_data, GL_STATIC_DRAW);
    free(ubo_data);
    bind_range(GL_UNIFORM_BUFFER, 0, ubo, 0, PUBLIC_UBO_ALIAS_BLOCK_BYTES);
    bind_range(GL_UNIFORM_BUFFER, PUBLIC_UBO_ALIAS_BINDING, ubo,
               PUBLIC_UBO_ALIAS_BLOCK_BYTES, PUBLIC_UBO_ALIAS_BLOCK_BYTES);
    assert(glGetError() == GL_NO_ERROR);

    set_block_binding(program, block71_index, 72);
    assert(glGetError() == GL_INVALID_VALUE);
    get_block(program, block71_index, GL_UNIFORM_BLOCK_BINDING, &block_binding);
    assert(glGetError() == GL_NO_ERROR && block_binding == PUBLIC_UBO_ALIAS_BINDING);
    bind_base(GL_UNIFORM_BUFFER, 72, ubo);
    assert(glGetError() == GL_INVALID_VALUE);
    bind_range(GL_UNIFORM_BUFFER, 72, ubo, 0, PUBLIC_UBO_ALIAS_BLOCK_BYTES);
    assert(glGetError() == GL_INVALID_VALUE);
    bind_range(GL_UNIFORM_BUFFER, 0, ubo, 32, PUBLIC_UBO_ALIAS_BLOCK_BYTES);
    assert(glGetError() == GL_INVALID_VALUE);
    bind_range(GL_UNIFORM_BUFFER, PUBLIC_UBO_ALIAS_BINDING, ubo, 96, PUBLIC_UBO_ALIAS_BLOCK_BYTES);
    assert(glGetError() == GL_INVALID_VALUE);
    /* The profile reports 64-byte UBO alignment, so 128 is aligned; check it
     * on an unused binding and restore that slot without disturbing 0/71. */
    bind_range(GL_UNIFORM_BUFFER, 5, ubo, 128, 128);
    assert(glGetError() == GL_NO_ERROR);
    bind_base(GL_UNIFORM_BUFFER, 5, 0);
    assert(glGetError() == GL_NO_ERROR);
    bind_range(GL_UNIFORM_BUFFER, 0, ubo, 0, 0);
    assert(glGetError() == GL_INVALID_VALUE);
    bind_range(GL_UNIFORM_BUFFER, PUBLIC_UBO_ALIAS_BINDING, ubo, PUBLIC_UBO_ALIAS_BLOCK_BYTES, 0);
    assert(glGetError() == GL_INVALID_VALUE);
    GLint bound0 = -1, start0 = -1, size0 = -1, bound71 = -1, start71 = -1, size71 = -1;
    glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 0, &bound0);
    glGetIntegeri_v(GL_UNIFORM_BUFFER_START, 0, &start0);
    glGetIntegeri_v(GL_UNIFORM_BUFFER_SIZE, 0, &size0);
    glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, PUBLIC_UBO_ALIAS_BINDING, &bound71);
    glGetIntegeri_v(GL_UNIFORM_BUFFER_START, PUBLIC_UBO_ALIAS_BINDING, &start71);
    glGetIntegeri_v(GL_UNIFORM_BUFFER_SIZE, PUBLIC_UBO_ALIAS_BINDING, &size71);
    assert(glGetError() == GL_NO_ERROR &&
           bound0 == (GLint)ubo && start0 == 0 && size0 == PUBLIC_UBO_ALIAS_BLOCK_BYTES &&
           bound71 == (GLint)ubo && start71 == PUBLIC_UBO_ALIAS_BLOCK_BYTES &&
           size71 == PUBLIC_UBO_ALIAS_BLOCK_BYTES);

    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                assert(pixels[y][x][0] == 255 && pixels[y][x][1] == 128 &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &ubo);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 ubo-alias-limit draw completed with device readback." :
                     "Default OpenGL ES 3.1 ubo-alias-limit draw passed protected submission.");
    return 0;
}






/* One protected draw combines the ordinary GLES 3.1 resources that fit the
 * 512-word stage program together: sixteen vec4 attributes and smooth vec4
 * varyings, twelve fragment uniform blocks, a 256-vector default uniform
 * array, sixteen sampled textures via a dynamic sampler array, and four
 * RGBA8 color attachments. The vertex default/block/sampler interface and
 * fifteen additional sample instructions are omitted because the shared
 * fragment word limit cannot hold them together with all 64 varying reads. */
enum {
    PUBLIC_FULL_COMBO_ATTRIBUTES = 16,
    PUBLIC_FULL_COMBO_TEXTURES = 16,
    PUBLIC_FULL_COMBO_BLOCKS = 12,
    PUBLIC_FULL_COMBO_UBO_STRIDE = 64,
    PUBLIC_FULL_COMBO_UBO_BYTES = 16,
    PUBLIC_FULL_COMBO_UBO_TOTAL = PUBLIC_FULL_COMBO_BLOCKS * PUBLIC_FULL_COMBO_UBO_STRIDE,
    PUBLIC_FULL_COMBO_DEFAULTS = 256,
    PUBLIC_FULL_COMBO_DEFAULT_COMPONENTS = PUBLIC_FULL_COMBO_DEFAULTS * 4,
    PUBLIC_FULL_COMBO_COLORS = 4,
    PUBLIC_FULL_COMBO_SAMPLE_BYTE = 64,
};

static unsigned public_full_combo_default_word(unsigned index)
{
    return 1 + (5 * index + 3 * (index / 4)) % 31;
}

static unsigned public_full_combo_varying_numerator(unsigned index, unsigned component)
{
    if (index < PUBLIC_FULL_COMBO_ATTRIBUTES - 1)
        return 4 * index + component + 1;
    return ((component + 1) % 4) + 1;
}

static void public_full_combo_expected_pixel(unsigned slot, GLubyte pixel[4])
{
    for (unsigned component = 0; component < 4; component++) {
        unsigned numerator = 0;
        for (unsigned index = 4 * slot; index < 4 * slot + 4; index++)
            numerator += public_full_combo_varying_numerator(index, component);
        if (!slot && !component) {
            for (unsigned block = 1; block < PUBLIC_FULL_COMBO_BLOCKS; block++)
                numerator += 8 * block;
            numerator += public_full_combo_default_word(0) +
                         public_full_combo_default_word(PUBLIC_FULL_COMBO_DEFAULT_COMPONENTS - 1);
        }
        assert(numerator < 1024 && (255 * numerator) % 1024 != 512);
        unsigned pixel_byte = (255 * numerator + 512) / 1024;
        if (!slot && !component)
            pixel_byte += PUBLIC_FULL_COMBO_SAMPLE_BYTE;
        assert(pixel_byte <= 255);
        pixel[component] = (GLubyte)pixel_byte;
    }
}

static void public_full_combo_block_bytes(unsigned block, unsigned char bytes[16])
{
    if (!block) {
        const GLint values[4] = {15, 1, 2, 3};
        memcpy(bytes, values, sizeof(values));
    } else {
        float values[4];
        for (unsigned component = 0; component < 4; component++)
            values[component] = (float)(8 * block + component) / 1024.0f;
        memcpy(bytes, values, sizeof(values));
    }
}

static void public_full_combo_texel(unsigned slot, GLubyte texel[4])
{
    /* The red byte adds 64 UNORM output levels directly, without a shader scale. */
    texel[0] = slot == PUBLIC_FULL_COMBO_TEXTURES - 1 ? PUBLIC_FULL_COMBO_SAMPLE_BYTE : 0;
    texel[1] = (GLubyte)(8 * slot);
    texel[2] = (GLubyte)(16 * slot);
    texel[3] = 255;
}

static void public_full_combo_attribute_bytes(unsigned index, float values[12])
{
    if (index == PUBLIC_FULL_COMBO_ATTRIBUTES - 1) {
        const float positions[12] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                     -1.0f, 3.0f, 0.0f, 1.0f};
        memcpy(values, positions, sizeof(positions));
        return;
    }
    for (unsigned vertex = 0; vertex < 3; vertex++)
        for (unsigned component = 0; component < 4; component++)
            values[4 * vertex + component] =
                (float)public_full_combo_varying_numerator(index, component) / 1024.0f;
}

static size_t append_full_combo_source(char *source, size_t capacity, size_t at,
    const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int added = vsnprintf(source + at, capacity - at, format, args);
    va_end(args);
    assert(added >= 0 && (size_t)added < capacity - at);
    return at + (size_t)added;
}

static int submit_public_es31_full_resource_combo(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == PUBLIC_FULL_COMBO_TEXTURES &&
           list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    unsigned seen_units = 0;
    for (unsigned i = 0; i < list->count; ++i) {
        const struct drm_opengpu_joint_texture_binding *entry = &entries[i].binding;
        assert(entry->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT);
        const unsigned unit = entry->unit;
        assert(unit < PUBLIC_FULL_COMBO_TEXTURES && !(seen_units & (1u << unit)));
        assert(entry->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 &&
               entry->view.width == 1 && entry->view.height == 1 &&
               entry->view.level_count == 1 && !entries[i].border_flags);
        assert(entry->texels.handle && entry->texels.handle < next_bo &&
               bos[entry->texels.handle].data && entry->texels.bytes == 4 &&
               entry->texels.offset + 4 <= bos[entry->texels.handle].size);
        GLubyte texel[4];
        public_full_combo_texel(unit, texel);
        assert(!memcmp(bos[entry->texels.handle].data + entry->texels.offset, texel, sizeof(texel)));
        for (unsigned previous = 0; previous < unit; ++previous)
            if (seen_units & (1u << previous))
                assert(public_texture_views[previous].handle != entry->texels.handle);
        public_texture_views[unit] = entry->texels;
        seen_units |= 1u << unit;
    }
    assert(seen_units == 0xffffu);
    public_texture_count = PUBLIC_FULL_COMBO_TEXTURES;

    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    unsigned found = 0;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        const unsigned slot = images[i].index;
        assert(slot < PUBLIC_FULL_COMBO_COLORS && !(found & (1u << slot)) && images[i].access == 3);
        assert(images[i].gem_handle && images[i].gem_handle < next_bo && bos[images[i].gem_handle].data);
        for (unsigned previous = 0; previous < slot; ++previous)
            if (found & (1u << previous))
                assert(public_mrt_colors[previous] != images[i].gem_handle);
        for (unsigned unit = 0; unit < PUBLIC_FULL_COMBO_TEXTURES; ++unit)
            assert(public_texture_views[unit].handle != images[i].gem_handle);
        public_mrt_colors[slot] = images[i].gem_handle;
        found |= 1u << slot;
    }
    assert(found == 0xfu);

    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    assert(!plan->draw.vertex_uniforms.active_mask && !plan->draw.vertex_uniforms.defaults.handle &&
           !plan->draw.vertex_uniforms.pad);
    const struct drm_opengpu_native_uniform_stage *u = &plan->draw.fragment_uniforms;
    assert(!u->pad && u->active_mask == 0xfffu);
    const unsigned ubo_handle = u->blocks[0].handle;
    assert(ubo_handle && ubo_handle < next_bo && bos[ubo_handle].data &&
           bos[ubo_handle].size >= PUBLIC_FULL_COMBO_UBO_TOTAL);
    for (unsigned unit = 0; unit < PUBLIC_FULL_COMBO_TEXTURES; ++unit)
        assert(ubo_handle != public_texture_views[unit].handle);
    for (unsigned slot = 0; slot < PUBLIC_FULL_COMBO_COLORS; ++slot)
        assert(ubo_handle != public_mrt_colors[slot]);
    unsigned seen_blocks = 0;
    for (unsigned i = 0; i < PUBLIC_FULL_COMBO_BLOCKS; ++i) {
        const struct drm_opengpu_compute_uniform_view *view = &u->blocks[i];
        assert(view->handle == ubo_handle && view->bytes == PUBLIC_FULL_COMBO_UBO_BYTES &&
               view->offset % PUBLIC_FULL_COMBO_UBO_STRIDE == 0);
        const unsigned block = (unsigned)(view->offset / PUBLIC_FULL_COMBO_UBO_STRIDE);
        assert(block < PUBLIC_FULL_COMBO_BLOCKS && !(seen_blocks & (1u << block)) &&
               view->offset + view->bytes <= bos[ubo_handle].size);
        unsigned char bytes[16];
        public_full_combo_block_bytes(block, bytes);
        assert(!memcmp(bos[ubo_handle].data + view->offset, bytes, sizeof(bytes)));
        seen_blocks |= 1u << block;
    }
    assert(seen_blocks == 0xfffu);
    assert(u->defaults.handle && u->defaults.handle < next_bo && bos[u->defaults.handle].data &&
           !u->defaults.offset && u->defaults.bytes == 4096 &&
           u->defaults.handle != ubo_handle && bos[u->defaults.handle].size >= 4096);
    for (unsigned unit = 0; unit < PUBLIC_FULL_COMBO_TEXTURES; ++unit)
        assert(u->defaults.handle != public_texture_views[unit].handle);
    for (unsigned slot = 0; slot < PUBLIC_FULL_COMBO_COLORS; ++slot)
        assert(u->defaults.handle != public_mrt_colors[slot]);
    for (unsigned i = 0; i < PUBLIC_FULL_COMBO_DEFAULT_COMPONENTS; ++i) {
        const float expected = (float)public_full_combo_default_word(i) / 1024.0f;
        float actual;
        memcpy(&actual, bos[u->defaults.handle].data + i * sizeof(float), sizeof(actual));
        assert(actual == expected);
    }
    for (unsigned i = 0; i < PUBLIC_FULL_COMBO_ATTRIBUTES; ++i) {
        const struct drm_opengpu_compute_uniform_view *binding = &plan->draw.bindings[i];
        assert(binding->handle && binding->handle < next_bo && bos[binding->handle].data &&
               !binding->offset && binding->bytes == 3 * 4 * sizeof(float));
        assert(binding->handle != ubo_handle && binding->handle != u->defaults.handle);
        for (unsigned previous = 0; previous < i; ++previous)
            assert(plan->draw.bindings[previous].handle != binding->handle);
        for (unsigned unit = 0; unit < PUBLIC_FULL_COMBO_TEXTURES; ++unit)
            assert(public_texture_views[unit].handle != binding->handle);
        for (unsigned slot = 0; slot < PUBLIC_FULL_COMBO_COLORS; ++slot)
            assert(public_mrt_colors[slot] != binding->handle);
    }
    sample_live_plan = plan->draw;
    assert(!native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_full_resource_combo(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_full_resource_combo, false);
    native_sync_wait = wait_public_mrt_textures;
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    gl_require_integer(GL_MAX_VERTEX_ATTRIBS, PUBLIC_FULL_COMBO_ATTRIBUTES);
    gl_require_integer(GL_MAX_VARYING_VECTORS, 16);
    gl_require_integer(GL_MAX_VERTEX_UNIFORM_BLOCKS, PUBLIC_FULL_COMBO_BLOCKS);
    gl_require_integer(GL_MAX_FRAGMENT_UNIFORM_BLOCKS, PUBLIC_FULL_COMBO_BLOCKS);
    gl_require_integer(GL_MAX_FRAGMENT_UNIFORM_VECTORS, PUBLIC_FULL_COMBO_DEFAULTS);
    gl_require_integer(GL_MAX_TEXTURE_IMAGE_UNITS, PUBLIC_FULL_COMBO_TEXTURES);
    gl_require_integer(GL_MAX_DRAW_BUFFERS, PUBLIC_FULL_COMBO_COLORS);
    gl_require_integer(GL_MAX_COLOR_ATTACHMENTS, PUBLIC_FULL_COMBO_COLORS);
    gl_require_integer(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, PUBLIC_FULL_COMBO_UBO_STRIDE);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_EXT_gpu_shader5 "));
    glDisable(GL_DITHER);

    GLuint framebuffer, colors[PUBLIC_FULL_COMBO_COLORS];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    for (unsigned slot = 0; slot < PUBLIC_FULL_COMBO_COLORS; ++slot) {
        colors[slot] = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + slot, GL_RENDERBUFFER, colors[slot]);
    }
    static const GLenum draw_buffers[PUBLIC_FULL_COMBO_COLORS] = {
        GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1, GL_COLOR_ATTACHMENT0 + 2, GL_COLOR_ATTACHMENT0 + 3};
    glDrawBuffers(PUBLIC_FULL_COMBO_COLORS, draw_buffers);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    GLuint textures[PUBLIC_FULL_COMBO_TEXTURES];
    glGenTextures(PUBLIC_FULL_COMBO_TEXTURES, textures);
    for (unsigned slot = 0; slot < PUBLIC_FULL_COMBO_TEXTURES; ++slot) {
        GLubyte texel[4];
        public_full_combo_texel(slot, texel);
        glActiveTexture(GL_TEXTURE0 + slot);
        glBindTexture(GL_TEXTURE_2D, textures[slot]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glActiveTexture(GL_TEXTURE0);

    unsigned char ubo_data[PUBLIC_FULL_COMBO_UBO_TOTAL];
    memset(ubo_data, 0, sizeof(ubo_data));
    for (unsigned block = 0; block < PUBLIC_FULL_COMBO_BLOCKS; ++block) {
        unsigned char bytes[16];
        public_full_combo_block_bytes(block, bytes);
        memcpy(ubo_data + block * PUBLIC_FULL_COMBO_UBO_STRIDE, bytes, sizeof(bytes));
    }
    GLuint ubo;
    glGenBuffers(1, &ubo);
    glBindBuffer(GL_UNIFORM_BUFFER, ubo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(ubo_data), ubo_data, GL_STATIC_DRAW);
    const PFNGLBINDBUFFERRANGEPROC bind_range =
        (PFNGLBINDBUFFERRANGEPROC)_glapi_get_proc_address("glBindBufferRange");
    const PFNGLGETUNIFORMBLOCKINDEXPROC get_block_index =
        (PFNGLGETUNIFORMBLOCKINDEXPROC)_glapi_get_proc_address("glGetUniformBlockIndex");
    const PFNGLGETACTIVEUNIFORMBLOCKIVPROC get_block =
        (PFNGLGETACTIVEUNIFORMBLOCKIVPROC)_glapi_get_proc_address("glGetActiveUniformBlockiv");
    const PFNGLUNIFORMBLOCKBINDINGPROC set_block_binding =
        (PFNGLUNIFORMBLOCKBINDINGPROC)_glapi_get_proc_address("glUniformBlockBinding");
    assert(bind_range && get_block_index && get_block && set_block_binding);

    char vertex[2048], fragment[4096];
    size_t at = append_full_combo_source(vertex, sizeof(vertex), 0,
        "#version 310 es\n precision highp float;\n");
    for (unsigned i = 0; i < PUBLIC_FULL_COMBO_ATTRIBUTES; ++i)
        at = append_full_combo_source(vertex, sizeof(vertex), at, "in vec4 a%u;\n", i);
    at = append_full_combo_source(vertex, sizeof(vertex), at, "out vec4 v[16];\nvoid main(){\n");
    for (unsigned i = 0; i < PUBLIC_FULL_COMBO_ATTRIBUTES - 1; ++i)
        at = append_full_combo_source(vertex, sizeof(vertex), at, "v[%u]=a%u;\n", i, i);
    append_full_combo_source(vertex, sizeof(vertex), at,
        "v[15]=a0.yzwx;\n gl_Position=a15;\n}\n");

    at = append_full_combo_source(fragment, sizeof(fragment), 0,
        "#version 310 es\n #extension GL_EXT_gpu_shader5 : require\n"
        "precision highp float; precision highp int;\n"
        "in vec4 v[16];\n"
        "uniform highp vec4 defaults[256];\n"
        "uniform highp sampler2D textures[16];\n");
    for (unsigned block = 0; block < PUBLIC_FULL_COMBO_BLOCKS; ++block) {
        if (!block)
            at = append_full_combo_source(fragment, sizeof(fragment), at,
                "layout(std140, binding=0) uniform Block0 { ivec4 value; } block0;\n");
        else
            at = append_full_combo_source(fragment, sizeof(fragment), at,
                "layout(std140, binding=%u) uniform Block%u { vec4 value; } block%u;\n", block, block, block);
    }
    at = append_full_combo_source(fragment, sizeof(fragment), at,
        "layout(location=0) out vec4 color0; layout(location=1) out vec4 color1;\n"
        "layout(location=2) out vec4 color2; layout(location=3) out vec4 color3;\n"
        "void main(){\n"
        "vec4 sampled=texture(textures[block0.value.x], vec2(0.5, 0.5));\n"
        "float blocks=");
    for (unsigned block = 1; block < PUBLIC_FULL_COMBO_BLOCKS; ++block)
        at = append_full_combo_source(fragment, sizeof(fragment), at, "%sblock%u.value.x",
            block == 1 ? "" : "+", block);
    append_full_combo_source(fragment, sizeof(fragment), at,
        ";\n float adjustments=blocks+defaults[0].x+defaults[255].w+sampled.x;\n"
        "color0=v[0]+v[1]+v[2]+v[3];\n"
        "color0.x+=adjustments;\n"
        "color1=v[4]+v[5]+v[6]+v[7];\n"
        "color2=v[8]+v[9]+v[10]+v[11];\n"
        "color3=v[12]+v[13]+v[14]+v[15];\n}\n");

    const GLuint program = link_gl_program(vertex, fragment, PUBLIC_FULL_COMBO_ATTRIBUTES, NULL);
    glUseProgram(program);
    GLint active_blocks = -1;
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &active_blocks);
    assert(glGetError() == GL_NO_ERROR && active_blocks == PUBLIC_FULL_COMBO_BLOCKS);
    for (unsigned block = 0; block < PUBLIC_FULL_COMBO_BLOCKS; ++block) {
        char name[16];
        snprintf(name, sizeof(name), "Block%u", block);
        const GLuint index = get_block_index(program, name);
        assert(index != GL_INVALID_INDEX);
        GLint binding = -1, size = -1, members = -1, vertex_ref = -1, fragment_ref = -1;
        get_block(program, index, GL_UNIFORM_BLOCK_BINDING, &binding);
        get_block(program, index, GL_UNIFORM_BLOCK_DATA_SIZE, &size);
        get_block(program, index, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &members);
        get_block(program, index, GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER, &vertex_ref);
        get_block(program, index, GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER, &fragment_ref);
        assert(glGetError() == GL_NO_ERROR && binding == (GLint)block && size == 16 &&
               members == 1 && !vertex_ref && fragment_ref);
        set_block_binding(program, index, block);
        bind_range(GL_UNIFORM_BUFFER, block, ubo, (GLint)(block * PUBLIC_FULL_COMBO_UBO_STRIDE),
                   PUBLIC_FULL_COMBO_UBO_BYTES);
    }
    assert(glGetError() == GL_NO_ERROR);

    float default_values[PUBLIC_FULL_COMBO_DEFAULT_COMPONENTS];
    for (unsigned i = 0; i < PUBLIC_FULL_COMBO_DEFAULT_COMPONENTS; ++i)
        default_values[i] = (float)public_full_combo_default_word(i) / 1024.0f;
    const GLint defaults_first = glGetUniformLocation(program, "defaults[0]");
    const GLint defaults_last = glGetUniformLocation(program, "defaults[255]");
    const GLint textures_first = glGetUniformLocation(program, "textures[0]");
    assert(defaults_first >= 0 && defaults_last >= 0 && textures_first >= 0 &&
           glGetUniformLocation(program, "defaults[256]") == -1 &&
           glGetUniformLocation(program, "textures[16]") == -1);
    glUniform4fv(defaults_first, PUBLIC_FULL_COMBO_DEFAULTS, default_values);
    float queried[4];
    glGetUniformfv(program, defaults_last, queried);
    assert(!memcmp(queried, default_values + PUBLIC_FULL_COMBO_DEFAULT_COMPONENTS - 4, sizeof(queried)));
    GLint active_uniforms = -1;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &active_uniforms);
    assert(active_uniforms > 0);
    bool found_defaults = false, found_textures = false;
    for (GLuint i = 0; i < (GLuint)active_uniforms; ++i) {
        char name[128];
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(program, i, sizeof(name), NULL, &size, &type, name);
        if (!strcmp(name, "defaults[0]")) {
            assert(size == PUBLIC_FULL_COMBO_DEFAULTS && type == GL_FLOAT_VEC4);
            found_defaults = true;
        }
        if (!strcmp(name, "textures[0]")) {
            assert(size == PUBLIC_FULL_COMBO_TEXTURES && type == GL_SAMPLER_2D);
            found_textures = true;
        }
    }
    assert(found_defaults && found_textures && glGetError() == GL_NO_ERROR);
    GLint units[PUBLIC_FULL_COMBO_TEXTURES];
    for (unsigned i = 0; i < PUBLIC_FULL_COMBO_TEXTURES; ++i)
        units[i] = (GLint)i;
    glUniform1iv(textures_first, PUBLIC_FULL_COMBO_TEXTURES, units);

    GLuint buffers[PUBLIC_FULL_COMBO_ATTRIBUTES];
    glGenBuffers(PUBLIC_FULL_COMBO_ATTRIBUTES, buffers);
    for (unsigned i = 0; i < PUBLIC_FULL_COMBO_ATTRIBUTES; ++i) {
        char name[8];
        snprintf(name, sizeof(name), "a%u", i);
        assert(glGetAttribLocation(program, name) == (GLint)i);
        float values[12];
        public_full_combo_attribute_bytes(i, values);
        glBindBuffer(GL_ARRAY_BUFFER, buffers[i]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(values), values, GL_STATIC_DRAW);
        glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, 4 * sizeof(float), NULL);
        glEnableVertexAttribArray(i);
    }
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        for (unsigned slot = 0; slot < PUBLIC_FULL_COMBO_COLORS; ++slot) {
            GLubyte expected[4], pixels[4][WIDTH][4];
            public_full_combo_expected_pixel(slot, expected);
            glReadBuffer(GL_COLOR_ATTACHMENT0 + slot);
            glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            assert(glGetError() == GL_NO_ERROR);
            for (unsigned y = 0; y < 4; ++y)
                for (unsigned x = 0; x < WIDTH; ++x)
                    assert(!memcmp(pixels[y][x], expected, sizeof(expected)));
        }
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1, &ubo);
    glDeleteBuffers(PUBLIC_FULL_COMBO_ATTRIBUTES, buffers);
    glDeleteTextures(PUBLIC_FULL_COMBO_TEXTURES, textures);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(PUBLIC_FULL_COMBO_COLORS, colors);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 full-resource-combo draw completed with device readback." :
                     "Default OpenGL ES 3.1 full-resource-combo draw passed protected submission.");
    return 0;
}

static int submit_public_es31_lowp(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_lowp(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_lowp, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float lowp_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(lowp_positions, sizeof(lowp_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision lowp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.5,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 && x < 3;
                assert(pixels[y][x][0] == (inside ? 128 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 lowp draw completed with device readback." :
                     "Default OpenGL ES 3.1 lowp draw passed protected submission.");
    return 0;
}





static int submit_public_es31_fixed16(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_fixed16(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_fixed16, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const int fixed_positions[] = {-65536, -65536, 0, 65536, 196608, -65536, 0, 65536,
                                             -65536, 196608, 0, 65536};
    const GLuint vertex = bind_gl_positions(fixed_positions, sizeof(fixed_positions), 0, 4);
    /* Re-specify the same buffer as a 16.16 fixed-point vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_FIXED, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 fixed16 draw completed with device readback." :
                     "Default OpenGL ES 3.1 fixed16 draw passed protected submission.");
    return 0;
}




static int submit_public_es31_s8_normalized(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_s8_normalized(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_s8_normalized, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const signed char s8_positions[] = {-128, -128, 0, 127, 112, -128, 0, 127, -128, 112, 0, 127};
    const GLuint vertex = bind_gl_positions(s8_positions, sizeof(s8_positions), 0, 4);
    /* Re-specify the same buffer as a normalized signed-byte vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_BYTE, GL_TRUE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 s8-normalized draw completed with device readback." :
                     "Default OpenGL ES 3.1 s8-normalized draw passed protected submission.");
    return 0;
}




static int submit_public_es31_snorm32(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_snorm32(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_snorm32, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const int snorm32_positions[] = {(-2147483647 - 1), (-2147483647 - 1), 0, 2147483647,
                                             1610612736, (-2147483647 - 1), 0, 2147483647,
                                             (-2147483647 - 1), 1610612736, 0, 2147483647};
    const GLuint vertex = bind_gl_positions(snorm32_positions, sizeof(snorm32_positions), 0, 4);
    /* Re-specify the same buffer as a normalized signed-int vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_INT, GL_TRUE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 snorm32 draw completed with device readback." :
                     "Default OpenGL ES 3.1 snorm32 draw passed protected submission.");
    return 0;
}





static int submit_public_es31_unorm2101010(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_unorm2101010(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_unorm2101010, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned int packed_positions[] = {0xffc00000u, 0xffc00380u, 0xffce0000u};
    const GLuint vertex = bind_gl_positions(packed_positions, sizeof(packed_positions), 0, 4);
    /* Re-specify the same buffer as a packed normalized 2-10-10-10 vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_UNSIGNED_INT_2_10_10_10_REV, GL_TRUE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy+a0.xy-1.0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 unorm2101010 draw completed with device readback." :
                     "Default OpenGL ES 3.1 unorm2101010 draw passed protected submission.");
    return 0;
}






static int submit_public_es31_uint2101010(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_uint2101010(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_uint2101010, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned int packed_positions[] = {0xffc00000u, 0xffc00380u, 0xffce0000u};
    const GLuint vertex = bind_gl_positions(packed_positions, sizeof(packed_positions), 0, 4);
    /* Re-specify the same packed buffer as a non-normalized 2-10-10-10 vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_UNSIGNED_INT_2_10_10_10_REV, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy*0.0019569479-vec2(1.0),0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 uint2101010 draw completed with device readback." :
                     "Default OpenGL ES 3.1 uint2101010 draw passed protected submission.");
    return 0;
}







static int submit_public_es31_snorm16(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_snorm16(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_snorm16, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const short snorm16_positions[] = {-32768, -32768, 0, 32767, 24576, -32768, 0, 32767,
                                             -32768, 24576, 0, 32767};
    const GLuint vertex = bind_gl_positions(snorm16_positions, sizeof(snorm16_positions), 0, 4);
    /* Re-specify the same buffer as a normalized signed-short vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_SHORT, GL_TRUE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 snorm16 draw completed with device readback." :
                     "Default OpenGL ES 3.1 snorm16 draw passed protected submission.");
    return 0;
}





static int submit_public_es31_s16_raw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_s16_raw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_s16_raw, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const short s16raw_positions[] = {-32768, -32768, 0, 32767, 24576, -32768, 0, 32767,
                                             -32768, 24576, 0, 32767};
    const GLuint vertex = bind_gl_positions(s16raw_positions, sizeof(s16raw_positions), 0, 4);
    /* Re-specify the same buffer as a raw signed-short vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_SHORT, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy*0.000030517578125,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 s16-raw draw completed with device readback." :
                     "Default OpenGL ES 3.1 s16-raw draw passed protected submission.");
    return 0;
}






static int submit_public_es31_u16_raw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_u16_raw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_u16_raw, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned short u16raw_positions[] = {0, 0, 0, 65535, 45056, 0, 0, 65535,
                                             0, 45056, 0, 65535};
    const GLuint vertex = bind_gl_positions(u16raw_positions, sizeof(u16raw_positions), 0, 4);
    /* Re-specify the same buffer as a raw unsigned-short vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_UNSIGNED_SHORT, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy*0.000030517578125-1.0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 u16-raw draw completed with device readback." :
                     "Default OpenGL ES 3.1 u16-raw draw passed protected submission.");
    return 0;
}







static int submit_public_es31_u32_raw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_u32_raw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_u32_raw, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned int u32raw_positions[] = {0, 0, 0, 4294967295u, 2684354560u, 0, 0,
                                             4294967295u, 0, 2684354560u, 0, 4294967295u};
    const GLuint vertex = bind_gl_positions(u32raw_positions, sizeof(u32raw_positions), 0, 4);
    /* Re-specify the same buffer as a raw unsigned-int vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_UNSIGNED_INT, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy*4.656612873077393e-10-1.0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 u32-raw draw completed with device readback." :
                     "Default OpenGL ES 3.1 u32-raw draw passed protected submission.");
    return 0;
}








static int submit_public_es31_u32_pure(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_u32_pure(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_u32_pure, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned int u32pure_positions[] = {0, 0, 0, 4294967295u, 2684354560u, 0, 0,
                                             4294967295u, 0, 2684354560u, 0, 4294967295u};
    const GLuint vertex = bind_gl_positions(u32pure_positions, sizeof(u32pure_positions), 0, 4);
    /* Re-specify the same buffer as an unsigned-int vec4 attribute for a uvec4 input. */
    glVertexAttribIPointer(0, 4, GL_UNSIGNED_INT, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in uvec4 a0; void main(){gl_Position=vec4(float(a0.x)*4.656612873077393e-10-1.0,float(a0.y)*4.656612873077393e-10-1.0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 u32-pure draw completed with device readback." :
                     "Default OpenGL ES 3.1 u32-pure draw passed protected submission.");
    return 0;
}









static int submit_public_es31_u16_pure(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_u16_pure(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_u16_pure, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned short u16pure_positions[] = {0, 0, 0, 65535, 45056, 0, 0, 65535,
                                             0, 45056, 0, 65535};
    const GLuint vertex = bind_gl_positions(u16pure_positions, sizeof(u16pure_positions), 0, 4);
    /* Re-specify the same buffer as an unsigned-short vec4 attribute for a uvec4 input. */
    glVertexAttribIPointer(0, 4, GL_UNSIGNED_SHORT, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in uvec4 a0; void main(){gl_Position=vec4(float(a0.x)*0.000030517578125-1.0,float(a0.y)*0.000030517578125-1.0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 u16-pure draw completed with device readback." :
                     "Default OpenGL ES 3.1 u16-pure draw passed protected submission.");
    return 0;
}










static int submit_public_es31_s16_pure(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_s16_pure(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_s16_pure, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const short s16pure_positions[] = {-32768, -32768, 0, 32767, 24576, -32768, 0, 32767,
                                             -32768, 24576, 0, 32767};
    const GLuint vertex = bind_gl_positions(s16pure_positions, sizeof(s16pure_positions), 0, 4);
    /* Re-specify the same buffer as a signed-short vec4 attribute for an ivec4 input. */
    glVertexAttribIPointer(0, 4, GL_SHORT, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in ivec4 a0; void main(){gl_Position=vec4(float(a0.x)*0.000030517578125,float(a0.y)*0.000030517578125,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 s16-pure draw completed with device readback." :
                     "Default OpenGL ES 3.1 s16-pure draw passed protected submission.");
    return 0;
}











static int submit_public_es31_unorm32(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_unorm32(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_unorm32, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned int unorm32_positions[] = {0, 0, 0, 4294967295u, 2684354560u, 0, 0,
                                             4294967295u, 0, 2684354560u, 0, 4294967295u};
    const GLuint vertex = bind_gl_positions(unorm32_positions, sizeof(unorm32_positions), 0, 4);
    /* Re-specify the same buffer as a normalized unsigned-int vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_UNSIGNED_INT, GL_TRUE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy+a0.xy-1.0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 unorm32 draw completed with device readback." :
                     "Default OpenGL ES 3.1 unorm32 draw passed protected submission.");
    return 0;
}









static int submit_public_es31_s32_raw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_s32_raw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_s32_raw, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const int s32raw_positions[] = {(-2147483647 - 1), (-2147483647 - 1), 0, 2147483647,
                                             805306368, (-2147483647 - 1), 0, 2147483647,
                                             (-2147483647 - 1), 805306368, 0, 2147483647};
    const GLuint vertex = bind_gl_positions(s32raw_positions, sizeof(s32raw_positions), 0, 4);
    /* Re-specify the same buffer as a raw signed-int vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_INT, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy*4.656612873077393e-10,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 s32-raw draw completed with device readback." :
                     "Default OpenGL ES 3.1 s32-raw draw passed protected submission.");
    return 0;
}









static int submit_public_es31_s32_pure(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_s32_pure(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_s32_pure, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const int s32pure_positions[] = {(-2147483647 - 1), (-2147483647 - 1), 0, 2147483647,
                                             805306368, (-2147483647 - 1), 0, 2147483647,
                                             (-2147483647 - 1), 805306368, 0, 2147483647};
    const GLuint vertex = bind_gl_positions(s32pure_positions, sizeof(s32pure_positions), 0, 4);
    /* Re-specify the same buffer as a signed-int vec4 attribute for an ivec4 input. */
    glVertexAttribIPointer(0, 4, GL_INT, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in ivec4 a0; void main(){gl_Position=vec4(float(a0.x)*4.656612873077393e-10,float(a0.y)*4.656612873077393e-10,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 s32-pure draw completed with device readback." :
                     "Default OpenGL ES 3.1 s32-pure draw passed protected submission.");
    return 0;
}










static int submit_public_es31_s8_raw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_s8_raw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_s8_raw, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const signed char s8raw_positions[] = {-128, -128, 0, 127, 112, -128, 0, 127, -128, 112, 0, 127};
    const GLuint vertex = bind_gl_positions(s8raw_positions, sizeof(s8raw_positions), 0, 4);
    /* Re-specify the same buffer as a raw signed-byte vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_BYTE, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy*0.0078125,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 s8-raw draw completed with device readback." :
                     "Default OpenGL ES 3.1 s8-raw draw passed protected submission.");
    return 0;
}





static int submit_public_es31_s8_pure(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_s8_pure(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_s8_pure, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const signed char s8pure_positions[] = {-128, -128, 0, 127, 112, -128, 0, 127, -128, 112, 0, 127};
    const GLuint vertex = bind_gl_positions(s8pure_positions, sizeof(s8pure_positions), 0, 4);
    /* Re-specify the same buffer as a signed-byte vec4 attribute for an ivec4 input. */
    glVertexAttribIPointer(0, 4, GL_BYTE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in ivec4 a0; void main(){gl_Position=vec4(float(a0.x)*0.0078125,float(a0.y)*0.0078125,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 s8-pure draw completed with device readback." :
                     "Default OpenGL ES 3.1 s8-pure draw passed protected submission.");
    return 0;
}






static int submit_public_es31_u8_raw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_u8_raw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_u8_raw, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned char u8raw_positions[] = {0, 0, 0, 255, 224, 0, 0, 255, 0, 224, 0, 255};
    const GLuint vertex = bind_gl_positions(u8raw_positions, sizeof(u8raw_positions), 0, 4);
    /* Re-specify the same buffer as a raw unsigned-byte vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_UNSIGNED_BYTE, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy*0.0078431373-vec2(1.0),0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 u8-raw draw completed with device readback." :
                     "Default OpenGL ES 3.1 u8-raw draw passed protected submission.");
    return 0;
}






static int submit_public_es31_u8_pure(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_u8_pure(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_u8_pure, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned char u8pure_positions[] = {0, 0, 0, 255, 224, 0, 0, 255, 0, 224, 0, 255};
    const GLuint vertex = bind_gl_positions(u8pure_positions, sizeof(u8pure_positions), 0, 4);
    /* Re-specify the same buffer as an unsigned-byte vec4 attribute for a uvec4 input. */
    glVertexAttribIPointer(0, 4, GL_UNSIGNED_BYTE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in uvec4 a0; void main(){gl_Position=vec4(float(a0.x)*0.0078431373-1.0,float(a0.y)*0.0078431373-1.0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 u8-pure draw completed with device readback." :
                     "Default OpenGL ES 3.1 u8-pure draw passed protected submission.");
    return 0;
}







static int submit_public_es31_unorm16(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_unorm16(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_unorm16, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned short unorm16_positions[] = {0, 0, 0, 65535, 53248, 0, 0, 65535, 0, 53248, 0, 65535};
    const GLuint vertex = bind_gl_positions(unorm16_positions, sizeof(unorm16_positions), 0, 4);
    /* Re-specify the same buffer as a normalized unsigned-short vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_UNSIGNED_SHORT, GL_TRUE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xy+a0.xy-1.0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x + y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 unorm16 draw completed with device readback." :
                     "Default OpenGL ES 3.1 unorm16 draw passed protected submission.");
    return 0;
}







static int submit_public_es31_f16(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_f16(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_f16, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const unsigned short f16_positions[] = {0xbc00, 0xbc00, 0x0000, 0x3c00,
                                             0x4200, 0xbc00, 0x0000, 0x3c00,
                                             0xbc00, 0x4200, 0x0000, 0x3c00};
    const GLuint vertex = bind_gl_positions(f16_positions, sizeof(f16_positions), 0, 4);
    /* Re-specify the same buffer as a half-float vec4 attribute. */
    glVertexAttribPointer(0, 4, GL_HALF_FLOAT, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 f16 draw completed with device readback." :
                     "Default OpenGL ES 3.1 f16 draw passed protected submission.");
    return 0;
}





static int submit_public_es31_first_vertex(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_first_vertex(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_first_vertex, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float first_positions[] = {3.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
                                             3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(first_positions, sizeof(first_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 1, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 first-vertex draw completed with device readback." :
                     "Default OpenGL ES 3.1 first-vertex draw passed protected submission.");
    return 0;
}




static int submit_public_es31_line_strip(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_line_strip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_line, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float strip_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.25f, -0.25f, 0.0f, 1.0f,
                                             0.25f, 0.75f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(strip_positions, sizeof(strip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINE_STRIP, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = (y == 1 && x <= 2) || (x == 2 && y == 2);
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 line-strip draw completed with device readback." :
                     "Default OpenGL ES 3.1 line-strip draw passed protected submission.");
    return 0;
}




static int submit_public_es31_line_loop(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_line_loop(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_line_loop, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float loop_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f,
                                             0.75f, 0.75f, 0.0f, 1.0f, -0.75f, 0.75f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(loop_positions, sizeof(loop_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINE_LOOP, 0, 4);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 || y == 3 || ((x == 0 || x == 3) && y == 2);
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 line-loop draw completed with device readback." :
                     "Default OpenGL ES 3.1 line-loop draw passed protected submission.");
    return 0;
}




static int submit_public_es31_triangle_strip(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_triangle_strip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_triangle_strip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float strip_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f, 1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(strip_positions, sizeof(strip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 triangle-strip draw completed with device readback." :
                     "Default OpenGL ES 3.1 triangle-strip draw passed protected submission.");
    return 0;
}




static int submit_public_es31_offset_attribute(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_offset_attribute(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_offset_attribute, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float offset_positions[] = {9.0f, 9.0f, 9.0f, 9.0f, -1.0f, -1.0f, 0.0f, 1.0f,
                                             9.0f, 9.0f, 9.0f, 9.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                             9.0f, 9.0f, 9.0f, 9.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_positions, sizeof(offset_positions), 32, 4);
    /* Positions are the second vec4 of each 32-byte interleaved record. */
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (const void *)(uintptr_t)16);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 offset-attribute draw completed with device readback." :
                     "Default OpenGL ES 3.1 offset-attribute draw passed protected submission.");
    return 0;
}




static int submit_public_es31_triangle_fan(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_triangle_fan(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_triangle_fan, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float fan_positions[] = {0.125f, 0.0625f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
                                             1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 3.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(fan_positions, sizeof(fan_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 triangle-fan draw completed with device readback." :
                     "Default OpenGL ES 3.1 triangle-fan draw passed protected submission.");
    return 0;
}




static int submit_public_es31_vec3_attribute(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_vec3_attribute(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_vec3_attribute, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float vec3_positions[] = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f, 0.0f, -1.0f, 3.0f, 0.0f};
    const GLuint vertex = bind_gl_positions(vec3_positions, sizeof(vec3_positions), 0, 4);
    /* Re-specify the same buffer as a 3-component attribute (helper binds vec4). */
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec3 a0; void main(){gl_Position=vec4(a0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 vec3-attribute draw completed with device readback." :
                     "Default OpenGL ES 3.1 vec3-attribute draw passed protected submission.");
    return 0;
}




static int submit_public_es31_vec2_attribute(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_vec2_attribute(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_vec2_attribute, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float vec2_positions[] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
    const GLuint vertex = bind_gl_positions(vec2_positions, sizeof(vec2_positions), 0, 4);
    /* Re-specify the same buffer as a 3-component attribute (helper binds vec4). */
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec2 a0; void main(){gl_Position=vec4(a0,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 vec2-attribute draw completed with device readback." :
                     "Default OpenGL ES 3.1 vec2-attribute draw passed protected submission.");
    return 0;
}





static int submit_public_es31_instanced(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_instanced(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_instanced, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float instanced_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(instanced_positions, sizeof(instanced_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){vec4 p=a0;"
        "if(gl_InstanceID==0)p=vec4(3.0,3.0,0.0,1.0); gl_Position=p;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 instanced draw completed with device readback." :
                     "Default OpenGL ES 3.1 instanced draw passed protected submission.");
    return 0;
}




static int public_es31_first_vertex_instanced(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_instanced, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float first_instanced_positions[] = {
        3.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
        3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(first_instanced_positions, sizeof(first_instanced_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){vec4 p=a0;"
        "if(gl_InstanceID==0)p=vec4(3.0,3.0,0.0,1.0); gl_Position=p;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArraysInstanced(GL_TRIANGLES, 1, 3, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 first-vertex-instanced draw completed with device readback." :
                     "Default OpenGL ES 3.1 first-vertex-instanced draw passed protected submission.");
    return 0;
}




static int submit_public_es31_divisor(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_indexed_instanced(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_instanced, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float indexed_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                              -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(indexed_positions, sizeof(indexed_positions), 0, 4);
    static const unsigned short indexed_indices[] = {0, 1, 2};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indexed_indices), indexed_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){vec4 p=a0;"
        "if(gl_InstanceID==0)p=vec4(3.0,3.0,0.0,1.0); gl_Position=p;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElementsInstanced(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 indexed-instanced draw completed with device readback." :
                     "Default OpenGL ES 3.1 indexed-instanced draw passed protected submission.");
    return 0;
}

static int public_es31_divisor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_divisor, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float divisor_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(divisor_positions, sizeof(divisor_positions), 0, 4);
    static const float instance_offsets[] = {3.0f, 3.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    GLuint instance_buffer;
    glGenBuffers(1, &instance_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, instance_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(instance_offsets), instance_offsets, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; void main(){gl_Position=a0+a1;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 divisor draw completed with device readback." :
                     "Default OpenGL ES 3.1 divisor draw passed protected submission.");
    return 0;
}





static int submit_public_es31_divisor2(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_divisor2(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_divisor2, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float divisor2_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(divisor2_positions, sizeof(divisor2_positions), 0, 4);
    static const float divisor2_offsets[] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    GLuint divisor2_buffer;
    glGenBuffers(1, &divisor2_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, divisor2_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(divisor2_offsets), divisor2_offsets, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glVertexAttribDivisor(1, 2);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out float v; void main(){v=a1.z; gl_Position=vec4(a0.xy+a1.xy,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in float v; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(v,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 4);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 divisor-2 draw completed with device readback." :
                     "Default OpenGL ES 3.1 divisor-2 draw passed protected submission.");
    return 0;
}






static int submit_public_es31_normalized(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_normalized(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_normalized, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float norm_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(norm_positions, sizeof(norm_positions), 0, 4);
    static const unsigned char norm_colors[] = {128, 0, 0, 255, 128, 0, 0, 255, 128, 0, 0, 255};
    GLuint color_buffer;
    glGenBuffers(1, &color_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, color_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(norm_colors), norm_colors, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, NULL);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out vec4 v; void main(){v=a1; gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 v; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*v;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 128 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 normalized-attribute draw completed with device readback." :
                     "Default OpenGL ES 3.1 normalized-attribute draw passed protected submission.");
    return 0;
}

static int public_es31_offset_normalized(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_normalized, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float offset_norm_positions[] = {
        9.0f, 9.0f, 9.0f, 9.0f, -1.0f, -1.0f, 0.0f, 1.0f,
        9.0f, 9.0f, 9.0f, 9.0f,  3.0f, -1.0f, 0.0f, 1.0f,
        9.0f, 9.0f, 9.0f, 9.0f, -1.0f,  3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_norm_positions, sizeof(offset_norm_positions), 32, 4);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (const void *)(uintptr_t)16);
    static const unsigned char offset_norm_pad[16] = {
        9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
    static const unsigned char offset_norm_colors[] = {
        128, 0, 0, 255, 128, 0, 0, 255, 128, 0, 0, 255};
    GLuint color_buffer;
    glGenBuffers(1, &color_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, color_buffer);
    {
        unsigned char records[sizeof(offset_norm_pad) + sizeof(offset_norm_colors)];
        memcpy(records, offset_norm_pad, sizeof(offset_norm_pad));
        memcpy(records + sizeof(offset_norm_pad), offset_norm_colors, sizeof(offset_norm_colors));
        glBufferData(GL_ARRAY_BUFFER, sizeof(records), records, GL_STATIC_DRAW);
    }
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, (const void *)(uintptr_t)16);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out vec4 v; void main(){v=a1; gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 v; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*v;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 128 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &color_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 offset-normalized draw completed with device readback." :
                     "Default OpenGL ES 3.1 offset-normalized draw passed protected submission.");
    return 0;
}






static int public_es31_normalized_divisor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_normalized, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float normalized_divisor_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f, -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f,  1.0f,  1.0f, 0.0f, 1.0f, -1.0f,  1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(normalized_divisor_positions, sizeof(normalized_divisor_positions), 0, 4);
    static const unsigned char normalized_divisor_colors[] = {
        0, 255, 0, 255, 255, 0, 0, 255};
    GLuint color_buffer;
    glGenBuffers(1, &color_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, color_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(normalized_divisor_colors), normalized_divisor_colors, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4, NULL);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out vec4 v;"
        "void main(){vec4 p=a0; p.x=a0.x*0.5+(gl_InstanceID==0?-0.5:0.5);"
        "v=a1; gl_Position=p;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 v; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*v;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool left = x < 2;
                assert(pixels[y][x][0] == (left ? 0 : 255) && pixels[y][x][1] == (left ? 255 : 0) &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &color_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 normalized-divisor draw completed with device readback." :
                     "Default OpenGL ES 3.1 normalized-divisor draw passed protected submission.");
    return 0;
}






static int public_es31_mixed_attributes_divisor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_normalized, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float normalized_divisor_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f, -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f,  1.0f,  1.0f, 0.0f, 1.0f, -1.0f,  1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(normalized_divisor_positions, sizeof(normalized_divisor_positions), 0, 4);
    static const unsigned char normalized_divisor_colors[] = {
        0, 255, 0, 255, 255, 0, 0, 255};
    GLuint color_buffer;
    glGenBuffers(1, &color_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, color_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(normalized_divisor_colors), normalized_divisor_colors, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4, NULL);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(1);
    static const float mixed_attribute_values[] = {
        1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
        1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
        1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    GLuint mixed_attribute_buffer;
    glGenBuffers(1, &mixed_attribute_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, mixed_attribute_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(mixed_attribute_values), mixed_attribute_values, GL_STATIC_DRAW);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glVertexAttribDivisor(2, 0);
    glEnableVertexAttribArray(2);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; in vec4 a2; out vec4 v;"
        "void main(){vec4 p=a0; p.x=a0.x*0.5+(gl_InstanceID==0?-0.5:0.5);"
        "v=a1*a2; gl_Position=p;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 v; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*v;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool left = x < 2;
                assert(pixels[y][x][0] == (left ? 0 : 255) && pixels[y][x][1] == (left ? 255 : 0) &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &mixed_attribute_buffer);
    glDeleteBuffers(1, &color_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 mixed-attributes-divisor draw completed with device readback." :
                     "Default OpenGL ES 3.1 mixed-attributes-divisor draw passed protected submission.");
    return 0;
}






static int public_es31_offset_normalized_divisor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_normalized, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float offset_normalized_divisor_positions[] = {
        9.0f, 9.0f, 9.0f, 9.0f, -1.0f, -1.0f, 0.0f, 1.0f,
        9.0f, 9.0f, 9.0f, 9.0f,  1.0f, -1.0f, 0.0f, 1.0f,
        9.0f, 9.0f, 9.0f, 9.0f, -1.0f,  1.0f, 0.0f, 1.0f,
        9.0f, 9.0f, 9.0f, 9.0f,  1.0f, -1.0f, 0.0f, 1.0f,
        9.0f, 9.0f, 9.0f, 9.0f,  1.0f,  1.0f, 0.0f, 1.0f,
        9.0f, 9.0f, 9.0f, 9.0f, -1.0f,  1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_normalized_divisor_positions,
                                            sizeof(offset_normalized_divisor_positions), 32, 4);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (const void *)(uintptr_t)16);
    static const unsigned char offset_normalized_divisor_colors[] = {
        9, 9, 9, 9, 0, 255, 0, 255, 9, 9, 9, 9, 255, 0, 0, 255};
    GLuint color_buffer;
    glGenBuffers(1, &color_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, color_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(offset_normalized_divisor_colors),
                 offset_normalized_divisor_colors, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 8, (const void *)(uintptr_t)4);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out vec4 v;"
        "void main(){vec4 p=a0; p.x=a0.x*0.5+(gl_InstanceID==0?-0.5:0.5);"
        "v=a1; gl_Position=p;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 v; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*v;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool left = x < 2;
                assert(pixels[y][x][0] == (left ? 0 : 255) && pixels[y][x][1] == (left ? 255 : 0) &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &color_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 offset-normalized-divisor draw completed with device readback." :
                     "Default OpenGL ES 3.1 offset-normalized-divisor draw passed protected submission.");
    return 0;
}






static int submit_public_es31_base_vertex(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_base_vertex(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_base_vertex, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float base_positions[] = {3.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
                                             3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(base_positions, sizeof(base_positions), 0, 4);
    static const unsigned short base_indices[] = {0, 1, 2};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(base_indices), base_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 base-vertex draw completed with device readback." :
                     "Default OpenGL ES 3.1 base-vertex draw passed protected submission.");
    return 0;
}




static int submit_public_es31_index_offset(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_index_offset(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_index_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float offset_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_positions, sizeof(offset_positions), 0, 4);
    static const unsigned short offset_indices[] = {9, 9, 0, 1, 2};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(offset_indices), offset_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)4);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 index-offset draw completed with device readback." :
                     "Default OpenGL ES 3.1 index-offset draw passed protected submission.");
    return 0;
}

static int public_es31_uint_index_offset(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_index_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float uint_offset_positions[] = {
        3.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
        3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(uint_offset_positions, sizeof(uint_offset_positions), 0, 4);
    static const unsigned int uint_offset_indices[] = {9, 0, 1, 2};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(uint_offset_indices), uint_offset_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_INT, (const void *)(uintptr_t)4, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 uint-index-offset draw completed with device readback." :
                     "Default OpenGL ES 3.1 uint-index-offset draw passed protected submission.");
    return 0;
}





static int public_es31_indexed_strip_offset(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_index_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float indexed_strip_offset_positions[] = {
        3.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
        1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
        1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(indexed_strip_offset_positions,
                                            sizeof(indexed_strip_offset_positions), 0, 4);
    static const unsigned char indexed_strip_offset_indices[] = {9, 9, 9, 9, 0, 1, 2, 3};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indexed_strip_offset_indices), indexed_strip_offset_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElementsBaseVertex(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, (const void *)(uintptr_t)4, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 indexed-strip-offset draw completed with device readback." :
                     "Default OpenGL ES 3.1 indexed-strip-offset draw passed protected submission.");
    return 0;
}





static int submit_public_es31_uint_index(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_uint_index(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_uint_index, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float uint_positions[] = {3.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
                                             3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(uint_positions, sizeof(uint_positions), 0, 4);
    static const unsigned int uint_indices[] = {0, 1, 2};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(uint_indices), uint_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_INT, NULL, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 uint-index draw completed with device readback." :
                     "Default OpenGL ES 3.1 uint-index draw passed protected submission.");
    return 0;
}





static int submit_public_es31_ubyte_index(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_ubyte_index(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_ubyte_index, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float ubyte_positions[] = {3.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
                                             3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(ubyte_positions, sizeof(ubyte_positions), 0, 4);
    static const unsigned char ubyte_indices[] = {0, 1, 2};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ubyte_indices), ubyte_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElementsBaseVertex(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, NULL, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 ubyte-index draw completed with device readback." :
                     "Default OpenGL ES 3.1 ubyte-index draw passed protected submission.");
    return 0;
}






static int public_es31_invalid_index_draw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_ubyte_index, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float invalid_index_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(invalid_index_positions, sizeof(invalid_index_positions), 0, 4);
    static const unsigned char ubyte_indices[] = {0, 1, 2};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ubyte_indices), ubyte_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElements(GL_TRIANGLES, 3, GL_FLOAT, NULL);
    assert(glGetError() == GL_INVALID_ENUM && sample_expected.submits == 0);
    glDrawElements(GL_TRIANGLES, -1, GL_UNSIGNED_BYTE, NULL);
    assert(glGetError() == GL_INVALID_VALUE && sample_expected.submits == 0);
    glDrawArrays(GL_TRIANGLES, 0, -1);
    assert(glGetError() == GL_INVALID_VALUE && sample_expected.submits == 0);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, NULL);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-index-draw draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-index-draw draw passed protected submission.");
    return 0;
}






static int public_es31_invalid_instanced_draw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_ubyte_index, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float invalid_index_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(invalid_index_positions, sizeof(invalid_index_positions), 0, 4);
    static const unsigned char ubyte_indices[] = {0, 1, 2};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ubyte_indices), ubyte_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArraysInstanced(GL_TRIANGLES, 0, -1, 1);
    assert(glGetError() == GL_INVALID_VALUE && sample_expected.submits == 0);
    glDrawArraysInstanced(GL_TRIANGLES, 0, 3, -1);
    assert(glGetError() == GL_INVALID_VALUE && sample_expected.submits == 0);
    glDrawElementsInstanced(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, NULL, -1);
    assert(glGetError() == GL_INVALID_VALUE && sample_expected.submits == 0);
    glDrawElements(GL_TRIANGLES, 3, GL_FLOAT, NULL);
    assert(glGetError() == GL_INVALID_ENUM && sample_expected.submits == 0);
    glDrawElements(GL_TRIANGLES, -1, GL_UNSIGNED_BYTE, NULL);
    assert(glGetError() == GL_INVALID_VALUE && sample_expected.submits == 0);
    glDrawArrays(GL_TRIANGLES, 0, -1);
    assert(glGetError() == GL_INVALID_VALUE && sample_expected.submits == 0);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, NULL);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-instanced draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-instanced draw passed protected submission.");
    return 0;
}






static int submit_public_es31_restart(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_restart(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_restart, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float restart_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f,
                                             -1.0f, 3.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f,
                                             1.0f, 3.0f, 0.0f, 1.0f, 1.0f, -1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(restart_positions, sizeof(restart_positions), 0, 4);
    static const unsigned short restart_indices[] = {0, 1, 2, 0xffff, 3, 4, 5};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(restart_indices), restart_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDrawElements(GL_TRIANGLES, 7, GL_UNSIGNED_SHORT, NULL);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y < 2 || x == 0 || x == 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 restart draw completed with device readback." :
                     "Default OpenGL ES 3.1 restart draw passed protected submission.");
    return 0;
}





static int public_es31_ubyte_restart(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_restart, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float ubyte_restart_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(ubyte_restart_positions, sizeof(ubyte_restart_positions), 0, 4);
    static const unsigned char ubyte_restart_indices[] = {0, 1, 2, 0xff, 3, 4, 5};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ubyte_restart_indices), ubyte_restart_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDrawElements(GL_TRIANGLES, 7, GL_UNSIGNED_BYTE, NULL);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y < 2 || x == 0 || x == 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 ubyte-restart draw completed with device readback." :
                     "Default OpenGL ES 3.1 ubyte-restart draw passed protected submission.");
    return 0;
}

static int public_es31_ubyte_restart_offset(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_restart, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float ubyte_restart_offset_positions[] = {
         3.0f,  3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(ubyte_restart_offset_positions, sizeof(ubyte_restart_offset_positions), 0, 4);
    static const unsigned char ubyte_restart_offset_indices[] = {0, 0, 0, 0, 0, 1, 2, 0xff, 3, 4, 5};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ubyte_restart_offset_indices), ubyte_restart_offset_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDrawElementsBaseVertex(GL_TRIANGLES, 7, GL_UNSIGNED_BYTE, (const void *)(uintptr_t)4, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y < 2 || x == 0 || x == 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 ubyte-restart-offset draw completed with device readback." :
                     "Default OpenGL ES 3.1 ubyte-restart-offset draw passed protected submission.");
    return 0;
}

static int public_es31_instanced_restart(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_restart, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float instanced_restart_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(instanced_restart_positions, sizeof(instanced_restart_positions), 0, 4);
    static const unsigned char instanced_restart_indices[] = {0, 1, 2, 0xff, 3, 4, 5};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(instanced_restart_indices), instanced_restart_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){vec4 p=a0;"
        "if(gl_InstanceID==0)p=vec4(3.0,3.0,0.0,1.0); gl_Position=p;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDrawElementsInstanced(GL_TRIANGLES, 7, GL_UNSIGNED_BYTE, NULL, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y < 2 || x == 0 || x == 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 instanced-restart draw completed with device readback." :
                     "Default OpenGL ES 3.1 instanced-restart draw passed protected submission.");
    return 0;
}

static int public_es31_combined_input(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_restart, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float combined_input_positions[] = {
         3.0f,  3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(combined_input_positions, sizeof(combined_input_positions), 0, 4);
    static const unsigned char combined_input_indices[] = {
        9, 9, 9, 9, 0, 1, 2, 0xff, 3, 4, 5};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(combined_input_indices),
                 combined_input_indices, GL_STATIC_DRAW);
    static const unsigned char combined_input_instance_colors[] = {
        0, 255, 0, 255, 128, 0, 0, 255};
    GLuint instance_buffer;
    glGenBuffers(1, &instance_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, instance_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(combined_input_instance_colors),
                 combined_input_instance_colors, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4, NULL);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out vec4 v;"
        "void main(){vec4 p=a0; if(gl_InstanceID==0)p=vec4(3.0,3.0,0.0,1.0);"
        "v=a1; gl_Position=p;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 v; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*v;}", 2, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDrawElementsInstancedBaseVertex(GL_TRIANGLES, 7, GL_UNSIGNED_BYTE,
                                     (const void *)(uintptr_t)4, 2, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y < 2 || x == 0 || x == 3;
                assert(pixels[y][x][0] == (inside ? 128 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &instance_buffer);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 combined-input draw completed with device readback." :
                     "Default OpenGL ES 3.1 combined-input draw passed protected submission.");
    return 0;
}

static int public_es31_uint_restart(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_restart, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float uint_restart_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(uint_restart_positions, sizeof(uint_restart_positions), 0, 4);
    static const unsigned int uint_restart_indices[] = {0, 1, 2, 0xffffffffu, 3, 4, 5};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(uint_restart_indices), uint_restart_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDrawElements(GL_TRIANGLES, 7, GL_UNSIGNED_INT, NULL);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y < 2 || x == 0 || x == 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 uint-restart draw completed with device readback." :
                     "Default OpenGL ES 3.1 uint-restart draw passed protected submission.");
    return 0;
}

static int submit_public_es31_facing_cull(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_facing_cull(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_facing_cull, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float facing_positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f,
                                             0.0f, 3.0f, 0.0f, 1.0f, -1.0f, -1.0f, 0.0f, 1.0f,
                                             0.0f, 3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
                                             0.0f, -1.0f, 0.0f, 1.0f, 1.0f, 3.0f, 0.0f, 1.0f,
                                             1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f,
                                             0.0f, 3.0f, 0.0f, 1.0f, 1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(facing_positions, sizeof(facing_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFrontFace(GL_CW);
    glEnable(GL_CULL_FACE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 facing-cull draw completed with device readback." :
                     "Default OpenGL ES 3.1 facing-cull draw passed protected submission.");
    return 0;
}




static int submit_public_es31_polygon_offset(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_polygon_offset(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float offset_positions[] = {-1.0f, -1.0f, -0.5f, 1.0f, 3.0f, -1.0f, -0.5f, 1.0f,
                                             -1.0f, 3.0f, -0.5f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_positions, sizeof(offset_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.4f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.0f, -1.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_equal(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The triangle writes NDC z=0 (window depth 0.5), exactly matching the
     * depth clear. LESS rejects equal depth unless the negative polygon offset
     * lowers the fragment depth first. */
    static const float offset_equal_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_equal_positions, sizeof(offset_equal_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.0f, -1.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-equal draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-equal draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_subunit(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The triangle writes NDC z=0 (window depth 0.5), exactly matching the
     * depth clear. LESS rejects equal depth unless the negative polygon offset
     * lowers the fragment depth first. */
    static const float offset_equal_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_equal_positions, sizeof(offset_equal_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0.0f, -0.25f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-subunit draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-subunit draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_units(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The triangle writes NDC z=0 (window depth 0.5), exactly matching the
     * depth clear. LESS rejects equal depth unless the negative polygon offset
     * lowers the fragment depth first. */
    static const float offset_equal_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_equal_positions, sizeof(offset_equal_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0.0f, -1.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-units draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-units draw passed protected submission.");
    return 0;
}

static int public_es31_d32f_polygon_offset(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT32F, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Clear the D32F depth attachment to 0.5. NDC z=0 maps exactly to window
     * depth 0.5 and LESS rejects it unless units=-1 applies the one-ULP
     * resolution at 0.5 (2^-24) downward (0.5 - 2^-24 -> 0x3efffffe) before
     * the depth test and write. */
    static const float d32f_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(d32f_positions, sizeof(d32f_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0.0f, -1.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 d32f-polygon-offset draw completed with device readback." :
                     "Default OpenGL ES 3.1 d32f-polygon-offset draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_point_bypass(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The point writes window depth 0.5 below the 0.75 clear. A huge positive
     * polygon offset would clamp a biased fragment above the clear and reject
     * it under LESS; point rasterization bypasses the bias and draws red. */
    static const float point_positions[] = {0.25f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_positions, sizeof(point_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.75f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0.0f, 16777216.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0; gl_PointSize=3.0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 1 && x <= 3 && y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-point-bypass draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-point-bypass draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_line_bypass(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The line passes LESS at window depth 0.5 against the 0.75 clear only
     * when the positive polygon offset is bypassed by line rasterization. */
    static const float line_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(line_positions, sizeof(line_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.75f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0.0f, 16777216.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 && x < 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-line-bypass draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-line-bypass draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_no_depth_bypass(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* With no depth attachment the bound depth resolution is unavailable, so
     * triangle polygon offset has no effect and the full frame draws red. */
    static const float positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                      -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(positions, sizeof(positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0.0f, 16777216.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-no-depth-bypass draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-no-depth-bypass draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_frag_depth_bypass(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The shader writes gl_FragDepth 0.5 on the left half and 0.9 on the right
     * against a 0.75 clear. LESS retains only the left half. A huge positive
     * polygon offset would clamp a biased override above the clear; shader
     * depth overrides replace the biased default and bypass the offset. */
    static const float positions[] = {-1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f,
                                      -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(positions, sizeof(positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.75f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0.0f, 16777216.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){gl_FragDepth=(gl_FragCoord.x<2.0)?0.5:0.9;"
        "color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-frag-depth-bypass draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-frag-depth-bypass draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_positive(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Equal clear/draw depth plus a positive polygon offset must raise the
     * fragment depth above the clear value and fail LESS on every pixel. */
    static const float offset_positive_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_positive_positions, sizeof(offset_positive_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1.0f, 1.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = false;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-positive draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-positive draw passed protected submission.");
    return 0;
}




static int submit_public_es31_depth_range(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_polygon_offset_factor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The triangle writes NDC z=0 (window depth 0.5), exactly matching the
     * depth clear. LESS rejects equal depth unless the negative polygon offset
     * lowers the fragment depth first. */
    static const float offset_equal_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(offset_equal_positions, sizeof(offset_equal_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.0f, 0.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = false;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-factor draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-factor draw passed protected submission.");
    return 0;
}

static int public_es31_polygon_offset_slope(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_polygon_offset, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Two triangles cover the 4x4 frame with window depth linear in y: 0.5 at
     * the bottom edge and 0.75 at the top edge, giving a window-depth slope of
     * 0.0625 per pixel. Pixel-center depths 0.53125, 0.59375, 0.65625 and
     * 0.71875 all exceed the clear depth 0.5, so every pixel fails LESS with
     * no bias. With factor -4 and units 0, glPolygonOffset lowers every depth
     * by 0.25 to 0.28125, 0.34375, 0.40625 and 0.46875, so all 16 pass. */
    static const float offset_slope_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f,
        -1.0f,  1.0f, 0.5f, 1.0f,
        -1.0f,  1.0f, 0.5f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 0.5f, 1.0f,
    };
    const GLuint vertex = bind_gl_positions(offset_slope_positions, sizeof(offset_slope_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-4.0f, 0.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 polygon-offset-slope draw completed with device readback." :
                     "Default OpenGL ES 3.1 polygon-offset-slope draw passed protected submission.");
    return 0;
}



static int public_es31_depth_range(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_range, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float range_positions[] = {-1.0f, -1.0f, 0.9f, 1.0f, 3.0f, -1.0f, 0.9f, 1.0f,
                                             -1.0f, 3.0f, 0.9f, 1.0f};
    const GLuint vertex = bind_gl_positions(range_positions, sizeof(range_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.9f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthRangef(0.0f, 0.5f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-range draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-range draw passed protected submission.");
    return 0;
}





static int public_es31_depth_range_reversed(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_range, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float range_positions[] = {-1.0f, -1.0f, 0.9f, 1.0f, 3.0f, -1.0f, 0.9f, 1.0f,
                                             -1.0f, 3.0f, 0.9f, 1.0f};
    const GLuint vertex = bind_gl_positions(range_positions, sizeof(range_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.9f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthRangef(1.0f, 0.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-range-reversed draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-range-reversed draw passed protected submission.");
    return 0;
}

static int public_es31_depth_range_clamp(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_range, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float range_positions[] = {-1.0f, -1.0f, 0.9f, 1.0f, 3.0f, -1.0f, 0.9f, 1.0f,
                                             -1.0f, 3.0f, 0.9f, 1.0f};
    const GLuint vertex = bind_gl_positions(range_positions, sizeof(range_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.99f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    /* GLES clamps the depth range to [0,1], so NDC z=0.9 maps to window
     * depth 0.95, below the 0.99 clear and passing LESS on every pixel. */
    glDepthRangef(-0.25f, 1.5f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-range-clamp draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-range-clamp draw passed protected submission.");
    return 0;
}





static int submit_public_es31_depth_greater(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_depth_greater(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_greater, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float greater_positions[] = {-1.0f, -1.0f, 0.9f, 1.0f, 3.0f, -1.0f, 0.9f, 1.0f,
                                             -1.0f, 3.0f, 0.9f, 1.0f};
    const GLuint vertex = bind_gl_positions(greater_positions, sizeof(greater_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GREATER);
    glDepthRangef(0.0f, 0.5f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-greater draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-greater draw passed protected submission.");
    return 0;
}






static int public_es31_invalid_depth_state(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_greater, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float greater_positions[] = {-1.0f, -1.0f, 0.9f, 1.0f, 3.0f, -1.0f, 0.9f, 1.0f,
                                             -1.0f, 3.0f, 0.9f, 1.0f};
    const GLuint vertex = bind_gl_positions(greater_positions, sizeof(greater_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GREATER);
    glDepthFunc(0x1234);
    assert(glGetError() == GL_INVALID_ENUM);
    glDepthRangef(0.0f, 0.5f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-depth-state draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-depth-state draw passed protected submission.");
    return 0;
}






static int submit_public_es31_depth_write_mask(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_depth_write_mask(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_write_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Depth clear is 0.9 and depth writes are masked off. Triangle A covers the
     * frame at window depth 0.25, then B covers the left half at 0.75. B must
     * still pass LESS because A could not update depth; if the write mask were
     * ignored B would be rejected and the left half would stay red. */
    static const float mask_positions[] = {
        -1.0f, -1.0f, -0.5f, 1.0f, 3.0f, -1.0f, -0.5f, 1.0f, -1.0f, 3.0f, -0.5f, 1.0f,
        -1.0f, -1.0f, 0.5f, 1.0f, 0.0f, -1.0f, 0.5f, 1.0f, -1.0f, 3.0f, 0.5f, 1.0f,
        0.0f, -1.0f, 0.5f, 1.0f, 0.0f, 3.0f, 0.5f, 1.0f, -1.0f, 3.0f, 0.5f, 1.0f};
    const GLuint vertex = bind_gl_positions(mask_positions, sizeof(mask_positions), 0, 4);
    static const float mask_ids[] = {
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    GLuint id_buffer;
    glGenBuffers(1, &id_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, id_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(mask_ids), mask_ids, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.9f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_FALSE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; flat out float id;"
        "void main(){id=a1.x; gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "flat in float id; layout(location=0) out vec4 color;"
        "void main(){float g=float(id>=0.5);"
        "vec3 c=vec3(1.0,0.0,0.0)+g*vec3(-1.0,1.0,0.0);"
        "color=texture(tex,vec2(0.5,0.5))*vec4(c,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 9);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool left = x < 2;
                assert(pixels[y][x][0] == (left ? 0 : 255) && pixels[y][x][1] == (left ? 255 : 0) &&
                       pixels[y][x][2] == 0 && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteBuffers(1, &id_buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-write-mask draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-write-mask draw passed protected submission.");
    return 0;
}

static int public_es31_d24_depth_quantization(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_write_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Clear D24 depth to 0.375+2^-25, which encodes to code 0x600000, with
     * depth writes masked off. Blue at NDC z=-0.25-2^-24 maps to window depth
     * 0.375-2^-25 and encodes to 0x5fffff, passing LESS over the clear code.
     * Red at NDC z=-0.25 maps to 0.375 and encodes to the same 0x600000 as the
     * clear depth, so LESS rejects it and blue remains. If red were accepted
     * it would replace blue; if blue failed, clear black would remain. */
    static const float mask_positions[] = {
        -1.0f, -1.0f, -0.25000005960464478f, 1.0f,
        3.0f, -1.0f, -0.25000005960464478f, 1.0f,
        -1.0f, 3.0f, -0.25000005960464478f, 1.0f,
        -1.0f, -1.0f, -0.25f, 1.0f,
        3.0f, -1.0f, -0.25f, 1.0f,
        -1.0f, 3.0f, -0.25f, 1.0f,
    };
    const GLuint vertex = bind_gl_positions(mask_positions, sizeof(mask_positions), 0, 4);
    static const float mask_ids[] = {
        0.0f, 0.0f, 1.0f, 1.0f,
        0.0f, 0.0f, 1.0f, 1.0f,
        0.0f, 0.0f, 1.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
    };
    GLuint id_buffer;
    glGenBuffers(1, &id_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, id_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(mask_ids), mask_ids, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.3750000298023224f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_FALSE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out vec4 vColor;"
        "void main(){gl_Position=a0; vColor=a1;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 vColor; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vColor;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] && pixels[y][x][2] == 255 &&
                       pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteBuffers(1, &id_buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 d24-depth-quantization draw completed with device readback." :
                     "Default OpenGL ES 3.1 d24-depth-quantization draw passed protected submission.");
    return 0;
}
static int submit_public_es31_color_mask(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_color_mask(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Disable green and alpha writes; the white full-frame draw must update
     * only red and blue while green and alpha stay at the cleared zero. */
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5));}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] &&
                       pixels[y][x][2] == 255 && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 color-mask draw completed with device readback." :
                     "Default OpenGL ES 3.1 color-mask draw passed protected submission.");
    return 0;
}

static int public_es31_color_mask_zero(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Enable additive blending, then mask off every color channel. The red
     * full-frame source must leave the blue clear untouched on every pixel. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] &&
                       pixels[y][x][2] == 255 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 color-mask-zero draw completed with device readback." :
                     "Default OpenGL ES 3.1 color-mask-zero draw passed protected submission.");
    return 0;
}

static int public_es31_blend_minmax(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(192.0f / 255.0f, 96.0f / 255.0f, 48.0f / 255.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Separate MIN RGB and MAX alpha equations with ONE/ONE factors:
     * RGB takes min((192,96,48),(128,64,32)) and alpha takes max(0,255). */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquationSeparate(GL_MIN, GL_MAX);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 128 && pixels[y][x][1] == 64 &&
                       pixels[y][x][2] == 32 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-minmax draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-minmax draw passed protected submission.");
    return 0;
}

static int public_es31_blend_dst_color(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(1.0f, 1.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* DST_COLOR scales the red source by the cleared destination (1,1,0,0):
     * RGB becomes (255,0,0) and alpha becomes 0. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_DST_COLOR, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] &&
                       !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-dst-color draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-dst-color draw passed protected submission.");
    return 0;
}

static int public_es31_blend_src_color(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* SRC_COLOR scales the red destination by the white RGB / zero alpha
     * source (1,1,1,0): RGB remains (255,0,0) and alpha becomes 0. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ZERO, GL_SRC_COLOR);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,1.0,1.0,0.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] &&
                       !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-src-color draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-src-color draw passed protected submission.");
    return 0;
}

static int public_es31_blend_inv_src_color(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* ONE_MINUS_SRC_COLOR uses the white RGB / zero alpha source
     * (1,1,1,0) as inverse factor: RGB becomes 0 and alpha becomes 0. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE_MINUS_SRC_COLOR, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,1.0,1.0,0.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] &&
                       !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-inv-src-color draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-inv-src-color draw passed protected submission.");
    return 0;
}

static int public_es31_blend_inv_dst_color(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* ONE_MINUS_DST_COLOR uses the opaque white destination (1,1,1,1) as
     * inverse factor: RGB becomes 0 and alpha becomes 0. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE_MINUS_DST_COLOR, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] &&
                       !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-inv-dst-color draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-inv-dst-color draw passed protected submission.");
    return 0;
}

static int public_es31_blend_src_alpha_saturate(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* SRC_ALPHA_SATURATE uses min(src alpha = 1, 1 - dst alpha = 0) = 0
     * for RGB while its alpha factor is ONE: the red source over opaque blue
     * leaves RGB 0 and alpha 255. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA_SATURATE, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-src-alpha-saturate draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-src-alpha-saturate draw passed protected submission.");
    return 0;
}

static int public_es31_blend_dst_alpha(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 1.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* DST_ALPHA uses the cleared destination alpha 0 as the source factor:
     * red opaque source (1,0,0,1) scales to transparent black. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_DST_ALPHA, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] &&
                       !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-dst-alpha draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-dst-alpha draw passed protected submission.");
    return 0;
}

static int public_es31_blend_inv_dst_alpha(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* ONE_MINUS_DST_ALPHA uses the cleared destination alpha 1 as the source
     * factor: 1 - 1 = 0 scales the opaque red source (1,0,0,1) to transparent black. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE_MINUS_DST_ALPHA, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] &&
                       !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-inv-dst-alpha draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-inv-dst-alpha draw passed protected submission.");
    return 0;
}

static int public_es31_blend_src_alpha_fract(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* SRC_ALPHA scales the red source by its 128/255 alpha:
     * RGB becomes 255 * 128 / 255 = 128, while alpha uses ONE and stays 128. */
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ZERO, GL_ONE, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,128.0/255.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 128 && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == 128);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-src-alpha-fract draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-src-alpha-fract draw passed protected submission.");
    return 0;
}


static int public_es31_blend_cull(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_facing_cull, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Default CCW front faces with the default GL_BACK cull mode retain the
     * CCW left half and cull the CW right half. */
    static const float blend_cull_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f,  0.0f, 3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(blend_cull_positions, sizeof(blend_cull_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Additive blending of the full-frame red source over the transparent-black
     * clear leaves retained front faces opaque red and culled back faces clear. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    glEnable(GL_CULL_FACE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-cull draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-cull draw passed protected submission.");
    return 0;
}


static int public_es31_blend_alpha_subtract(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 64.0f / 255.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* ADD RGB and SUBTRACT alpha equations with ONE/ONE factors:
     * RGB adds (64,32,16)+(128,64,32) and alpha computes 192-64. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_SUBTRACT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,192.0/255.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 192 && pixels[y][x][1] == 96 &&
                       pixels[y][x][2] == 48 && pixels[y][x][3] == 128);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-alpha-subtract draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-alpha-subtract draw passed protected submission.");
    return 0;
}

static int public_es31_blend_reverse_subtract(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(192.0f / 255.0f, 96.0f / 255.0f, 48.0f / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Reverse-subtract RGB blending computes destination minus source:
     * (192,96,48) - (64,32,16) = (128,64,32) while alpha adds to 255. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(64.0/255.0,32.0/255.0,16.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 128 && pixels[y][x][1] == 64 &&
                       pixels[y][x][2] == 32 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-reverse-subtract draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-reverse-subtract draw passed protected submission.");
    return 0;
}

static int public_es31_blend_reverse_alpha(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 192.0f / 255.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* ADD RGB and REVERSE_SUBTRACT alpha equations with ONE/ONE factors:
     * RGB adds (64,32,16)+(128,64,32) and alpha computes 192-64. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_REVERSE_SUBTRACT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,64.0/255.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 192 && pixels[y][x][1] == 96 &&
                       pixels[y][x][2] == 48 && pixels[y][x][3] == 128);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-reverse-alpha draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-reverse-alpha draw passed protected submission.");
    return 0;
}

static int public_es31_invalid_vertex_binding(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    GLuint vertex_array;
    glGenVertexArrays(1, &vertex_array);
    glBindVertexArray(vertex_array);
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Invalid vertex-buffer binding stride and offset must be rejected
     * without changing the existing attribute binding used by the draw. */
    glBindVertexBuffer(0, vertex, 0, 2052);
    assert(glGetError() == GL_INVALID_VALUE);
    glBindVertexBuffer(0, vertex, 0, -16);
    assert(glGetError() == GL_INVALID_VALUE);
    glBindVertexBuffer(0, vertex, -4, 16);
    assert(glGetError() == GL_INVALID_VALUE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5));}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && pixels[y][x][1] == 255 &&
                       pixels[y][x][2] == 255 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteVertexArrays(1, &vertex_array);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-vertex-binding draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-vertex-binding draw passed protected submission.");
    return 0;
}

static int public_es31_invalid_attribute_binding(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    GLuint vertex_array;
    glGenVertexArrays(1, &vertex_array);
    glBindVertexArray(vertex_array);
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Invalid binding indices and attribute-format sizes must be rejected
     * without changing the existing attribute 0 binding used by the draw. */
    glBindVertexBuffer(16, vertex, 0, 16);
    assert(glGetError() == GL_INVALID_VALUE);
    glVertexAttribBinding(0, 16);
    assert(glGetError() == GL_INVALID_VALUE);
    glVertexAttribFormat(0, 5, GL_FLOAT, GL_FALSE, 0);
    assert(glGetError() == GL_INVALID_VALUE);
    glVertexAttribFormat(16, 4, GL_FLOAT, GL_FALSE, 0);
    assert(glGetError() == GL_INVALID_VALUE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5));}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && pixels[y][x][1] == 255 &&
                       pixels[y][x][2] == 255 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteVertexArrays(1, &vertex_array);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-attribute-binding draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-attribute-binding draw passed protected submission.");
    return 0;
}

static int public_es31_invalid_attribute_state(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Invalid attribute descriptor values must raise the matching GL error
     * without corrupting the bound attribute used by the draw. */
    glVertexAttribPointer(0, 5, GL_FLOAT, GL_FALSE, 0, NULL);
    assert(glGetError() == GL_INVALID_VALUE);
    glVertexAttribPointer(0, 4, 0x1234, GL_FALSE, 0, NULL);
    assert(glGetError() == GL_INVALID_ENUM);
    glEnableVertexAttribArray(16);
    assert(glGetError() == GL_INVALID_VALUE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5));}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && pixels[y][x][1] == 255 &&
                       pixels[y][x][2] == 255 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-attribute-state draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-attribute-state draw passed protected submission.");
    return 0;
}

static int public_es31_blend_subtract(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Separate blend equations subtract the cleared RGB destination from
     * the source while alpha adds: (192,96,48) - (64,32,16) = (128,64,32). */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquationSeparate(GL_FUNC_SUBTRACT, GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(192.0/255.0,96.0/255.0,48.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 128 && pixels[y][x][1] == 64 &&
                       pixels[y][x][2] == 32 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-subtract draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-subtract draw passed protected submission.");
    return 0;
}

static int public_es31_blend_constant(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Constant-colour blending multiplies the white full-frame source by
     * glBlendColor(0.25, 0.5, 1.0, 1.0) with a zero destination factor. */
    glBlendColor(0.25f, 0.5f, 1.0f, 1.0f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_CONSTANT_COLOR, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5));}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 64 && pixels[y][x][1] == 128 &&
                       pixels[y][x][2] == 255 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-constant draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-constant draw passed protected submission.");
    return 0;
}

static int public_es31_blend_color_clamp(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Out-of-range blend color components must clamp to (0, 1, 0, 1)
     * before scaling the full-frame source (128,64,32,255): every pixel
     * becomes (0,64,0,255). Mesa forwards the raw FP32 words to the driver
     * and the normalized blend path clamps them. */
    glBlendColor(-0.25f, 1.5f, -2.0f, 2.0f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_CONSTANT_COLOR, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 0 && pixels[y][x][1] == 64 &&
                       pixels[y][x][2] == 0 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-color-clamp draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-color-clamp draw passed protected submission.");
    return 0;
}

static int public_es31_blend_constant_alpha(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Constant-alpha blending scales all source channels by glBlendColor's
     * alpha 0.5 with a zero destination factor:
     * (128,64,32,254) becomes (64,32,16,127). */
    glBlendColor(0.25f, 0.5f, 0.75f, 0.5f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_CONSTANT_ALPHA, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,254.0/255.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 64 && pixels[y][x][1] == 32 &&
                       pixels[y][x][2] == 16 && pixels[y][x][3] == 127);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-constant-alpha draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-constant-alpha draw passed protected submission.");
    return 0;
}

static int public_es31_blend_inv_constant_color(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* One-minus-constant-colour blending scales all source channels by
     * 1 - 0.5 = 0.5 with a zero destination factor:
     * (128,64,32,254) becomes (64,32,16,127). */
    glBlendColor(0.5f, 0.5f, 0.5f, 0.5f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE_MINUS_CONSTANT_COLOR, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,254.0/255.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 64 && pixels[y][x][1] == 32 &&
                       pixels[y][x][2] == 16 && pixels[y][x][3] == 127);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-inv-constant-color draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-inv-constant-color draw passed protected submission.");
    return 0;
}

static int public_es31_blend_inv_constant_alpha(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* One-minus-constant-alpha blending scales all source channels by
     * 1 - 0.5 = 0.5 with a zero destination factor:
     * (128,64,32,254) becomes (64,32,16,127). */
    glBlendColor(0.5f, 0.5f, 0.5f, 0.5f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE_MINUS_CONSTANT_ALPHA, GL_ZERO);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,254.0/255.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 64 && pixels[y][x][1] == 32 &&
                       pixels[y][x][2] == 16 && pixels[y][x][3] == 127);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-inv-constant-alpha draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-inv-constant-alpha draw passed protected submission.");
    return 0;
}

static int public_es31_additive_blend(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Additive blending of the full-frame white draw with a colored clear:
     * source (128,64,32,255) plus destination (64,32,16,255) yields
     * (192,96,48,255) on every pixel. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 192 && pixels[y][x][1] == 96 &&
                       pixels[y][x][2] == 48 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 additive-blend draw completed with device readback." :
                     "Default OpenGL ES 3.1 additive-blend draw passed protected submission.");
    return 0;
}

static int public_es31_invalid_blend_state(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Additive blending of the full-frame white draw with a colored clear:
     * source (128,64,32,255) plus destination (64,32,16,255) yields
     * (192,96,48,255) on every pixel. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(0x1234, GL_ONE);
    assert(glGetError() == GL_INVALID_ENUM);
    glBlendFuncSeparate(GL_ONE, 0x1234, GL_ONE, GL_ONE);
    assert(glGetError() == GL_INVALID_ENUM);
    glBlendEquation(0x1234);
    assert(glGetError() == GL_INVALID_ENUM);
    glBlendEquationSeparate(0x1234, GL_FUNC_ADD);
    assert(glGetError() == GL_INVALID_ENUM);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 192 && pixels[y][x][1] == 96 &&
                       pixels[y][x][2] == 48 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-blend-state draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-blend-state draw passed protected submission.");
    return 0;
}

static int public_es31_blend_separate(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Separate additive RGB blending preserves the cleared alpha:
     * source (128,64,32,255) plus destination (64,32,16,0) yields
     * (192,96,48,0) on every pixel because alpha uses ZERO/ONE factors. */
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 192 && pixels[y][x][1] == 96 &&
                       pixels[y][x][2] == 48 && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-separate draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-separate draw passed protected submission.");
    return 0;
}



static int public_es31_blend_mask(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Additive blending combined with green/alpha write masking:
     * clear (64,32,16,255) plus source (128,64,32,255) blends to
     * (192,96,48,255), but only red and blue may be written. */
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 192 && pixels[y][x][1] == 32 &&
                       pixels[y][x][2] == 48 && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-mask draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-mask draw passed protected submission.");
    return 0;
}



static int public_es31_blend_alpha(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_color_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float color_mask_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(color_mask_positions, sizeof(color_mask_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    /* Source-alpha blending with fully opaque red source over blue clear:
     * SRC_ALPHA=1 and ONE_MINUS_SRC_ALPHA=0 must discard the destination. */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-alpha draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-alpha draw passed protected submission.");
    return 0;
}



static int submit_public_es31_four_attachments(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    unsigned found = 0;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        const unsigned slot = images[i].index;
        assert(slot < ARRAY_SIZE(public_mrt_colors) && !(found & (1u << slot)) && images[i].access == 3);
        public_mrt_colors[slot] = images[i].gem_handle;
        found |= 1u << slot;
    }
    assert(found == 15);
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(!native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_four_attachments(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_four_attachments, false);
    native_sync_wait = wait_public_mrt_textures;
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLuint colors[4];
    for (unsigned slot = 0; slot < ARRAY_SIZE(colors); ++slot) {
        colors[slot] = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + slot, GL_RENDERBUFFER, colors[slot]);
    }
    static const GLenum draw_buffers[4] = {
        GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1,
        GL_COLOR_ATTACHMENT0 + 2, GL_COLOR_ATTACHMENT0 + 3};
    glDrawBuffers(ARRAY_SIZE(draw_buffers), draw_buffers);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float attachment_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(attachment_positions, sizeof(attachment_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color0;layout(location=1) out vec4 color1;"
        "layout(location=2) out vec4 color2;layout(location=3) out vec4 color3;"
        "void main(){vec4 base=texture(tex,vec2(0.5,0.5));"
        "color0=base*vec4(1.0,0.0,0.0,1.0);color1=base*vec4(0.0,1.0,0.0,1.0);"
        "color2=base*vec4(0.0,0.0,1.0,1.0);"
        "color3=base*vec4(64.0/255.0,128.0/255.0,192.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        static const GLubyte expected[4][4] = {
            {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {64, 128, 192, 255}};
        for (unsigned slot = 0; slot < ARRAY_SIZE(colors); ++slot) {
            glReadBuffer(GL_COLOR_ATTACHMENT0 + slot);
            GLubyte pixels[4][WIDTH][4];
            glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            assert(glGetError() == GL_NO_ERROR);
            for (unsigned y = 0; y < 4; ++y)
                for (unsigned x = 0; x < WIDTH; ++x)
                    assert(!memcmp(pixels[y][x], expected[slot], 4));
        }
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(ARRAY_SIZE(colors), colors);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 four-attachments draw completed with device readback." :
                     "Default OpenGL ES 3.1 four-attachments draw passed protected submission.");
    return 0;
}

static int submit_public_es31_four_attachments_depth(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    unsigned found = 0;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index == 4)
            continue;
        const unsigned slot = images[i].index;
        assert(slot < ARRAY_SIZE(public_mrt_colors) && !(found & (1u << slot)) && images[i].access == 3);
        public_mrt_colors[slot] = images[i].gem_handle;
        found |= 1u << slot;
    }
    assert(found == 15);
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(!native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_four_attachments_blend_depth(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_four_attachments_depth, false);
    native_sync_wait = wait_public_mrt_textures;
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLuint colors[4];
    for (unsigned slot = 0; slot < ARRAY_SIZE(colors); ++slot) {
        colors[slot] = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + slot, GL_RENDERBUFFER, colors[slot]);
    }
    static const GLenum draw_buffers[4] = {
        GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1,
        GL_COLOR_ATTACHMENT0 + 2, GL_COLOR_ATTACHMENT0 + 3};
    glDrawBuffers(ARRAY_SIZE(draw_buffers), draw_buffers);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The left half writes window depth 0.375 and passes LESS against the 0.5
     * clear; the right half writes 0.625 and is rejected. Additive indexed
     * blending applies to all four attachments while the green channel mask
     * preserves the cleared green value. */
    static const float positions[] = {
        -1.0f, -1.0f, -0.25f, 1.0f,  0.0f, -1.0f, -0.25f, 1.0f, -1.0f, 1.0f, -0.25f, 1.0f,
         0.0f, -1.0f, -0.25f, 1.0f,  0.0f,  1.0f, -0.25f, 1.0f, -1.0f, 1.0f, -0.25f, 1.0f,
         0.0f, -1.0f,  0.25f, 1.0f,  1.0f, -1.0f,  0.25f, 1.0f,  0.0f, 1.0f,  0.25f, 1.0f,
         1.0f, -1.0f,  0.25f, 1.0f,  1.0f,  1.0f,  0.25f, 1.0f,  0.0f, 1.0f,  0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(positions, sizeof(positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color0;layout(location=1) out vec4 color1;"
        "layout(location=2) out vec4 color2;layout(location=3) out vec4 color3;"
        "void main(){vec4 base=texture(tex,vec2(0.5,0.5));"
        "color0=base*vec4(128.0/255.0,64.0/255.0,32.0/255.0,128.0/255.0);"
        "color1=base*vec4(0.0,128.0/255.0,64.0/255.0,0.0);"
        "color2=base*vec4(32.0/255.0,0.0,128.0/255.0,64.0/255.0);"
        "color3=base*vec4(192.0/255.0,128.0/255.0,0.0,192.0/255.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        static const GLubyte expected[4][4] = {
            {192, 32, 48, 255}, {64, 32, 80, 255},
            {96, 32, 144, 255}, {255, 32, 16, 255}};
        static const GLubyte clear[4] = {64, 32, 16, 255};
        for (unsigned slot = 0; slot < ARRAY_SIZE(colors); ++slot) {
            glReadBuffer(GL_COLOR_ATTACHMENT0 + slot);
            GLubyte pixels[4][WIDTH][4];
            glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            assert(glGetError() == GL_NO_ERROR);
            for (unsigned y = 0; y < 4; ++y)
                for (unsigned x = 0; x < WIDTH; ++x)
                    assert(!memcmp(pixels[y][x], x < 2 ? expected[slot] : clear, 4));
        }
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(ARRAY_SIZE(colors), colors);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 four-attachments-blend-depth draw completed with device readback." :
                     "Default OpenGL ES 3.1 four-attachments-blend-depth draw passed protected submission.");
    return 0;
}

static int public_es31_viewport_scissor_clip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_scissor, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The quad crosses all four side clip planes and must fill the offset
     * viewport; the scissor contains that viewport, so only its 2x2
     * intersection may turn green. */
    static const float combined_positions[] = {
        -3.0f, -3.0f, 0.0f, 1.0f, 3.0f, -3.0f, 0.0f, 1.0f, -3.0f, 3.0f, 0.0f, 1.0f,
         3.0f, -3.0f, 0.0f, 1.0f, 3.0f,  3.0f, 0.0f, 1.0f, -3.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(combined_positions, sizeof(combined_positions), 0, 4);
    glViewport(1, 1, 2, 2);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 3, 3);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = (x == 1 || x == 2) && (y == 1 || y == 2);
                assert(!pixels[y][x][0] && pixels[y][x][1] == (inside ? 255 : 0) &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 viewport-scissor-clip draw completed with device readback." :
                     "Default OpenGL ES 3.1 viewport-scissor-clip draw passed protected submission.");
    return 0;
}

static int public_es31_invalid_viewport_scissor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_scissor, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Invalid negative viewport and scissor extents must raise
     * GL_INVALID_VALUE without changing the previously programmed state.
     * The valid full viewport and centered 2x2 scissor must still draw. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    GLint viewport[4], scissor[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    assert(viewport[0] == 0 && viewport[1] == 0 && viewport[2] == WIDTH && viewport[3] == 4);
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    assert(scissor[0] == 1 && scissor[1] == 1 && scissor[2] == 2 && scissor[3] == 2);
    glViewport(0, 0, -1, 4);
    assert(glGetError() == GL_INVALID_VALUE);
    glViewport(0, 0, WIDTH, -1);
    assert(glGetError() == GL_INVALID_VALUE);
    glGetIntegerv(GL_VIEWPORT, viewport);
    assert(viewport[0] == 0 && viewport[1] == 0 && viewport[2] == WIDTH && viewport[3] == 4);
    glScissor(0, 0, -1, 4);
    assert(glGetError() == GL_INVALID_VALUE);
    glScissor(0, 0, WIDTH, -1);
    assert(glGetError() == GL_INVALID_VALUE);
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    assert(scissor[0] == 1 && scissor[1] == 1 && scissor[2] == 2 && scissor[3] == 2);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = (x == 1 || x == 2) && (y == 1 || y == 2);
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-viewport-scissor draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-viewport-scissor draw passed protected submission.");
    return 0;
}

static int public_es31_clip_state_combo(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_write_mask, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The quad crosses all four side clip planes and must fill the offset
     * viewport; the scissor contains that viewport, so only its 2x2
     * intersection may turn green. Depth test LESS against clear depth 0.5
     * requires the units-only polygon offset to lower the flat z=0 triangle,
     * while default CCW front-face culling must retain both triangles. */
    static const float combined_positions[] = {
        -3.0f, -3.0f, 0.0f, 1.0f, 3.0f, -3.0f, 0.0f, 1.0f, -3.0f, 3.0f, 0.0f, 1.0f,
         3.0f, -3.0f, 0.0f, 1.0f, 3.0f,  3.0f, 0.0f, 1.0f, -3.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(combined_positions, sizeof(combined_positions), 0, 4);
    glViewport(1, 1, 2, 2);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(0.0f, -1.0f);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 3, 3);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = (x == 1 || x == 2) && (y == 1 || y == 2);
                assert(!pixels[y][x][0] && pixels[y][x][1] == (inside ? 255 : 0) &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 clip-state-combo draw completed with device readback." :
                     "Default OpenGL ES 3.1 clip-state-combo draw passed protected submission.");
    return 0;
}

static int public_es31_uint_restart_offset(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_restart, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float combined_positions[] = {
          3.0f,  3.0f, 0.0f, 1.0f,
         -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
          0.0f, -1.0f, 0.0f, 1.0f, 1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(combined_positions, sizeof(combined_positions), 0, 4);
    static const unsigned int combined_indices[] = {9u, 0u, 1u, 2u, 0xffffffffu, 3u, 4u, 5u};
    GLuint indices;
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(combined_indices), combined_indices, GL_STATIC_DRAW);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDrawElementsBaseVertex(GL_TRIANGLES, 7, GL_UNSIGNED_INT, (const void *)(uintptr_t)4, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y < 2 || x == 0 || x == 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &indices);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 uint-restart-offset draw completed with device readback." :
                     "Default OpenGL ES 3.1 uint-restart-offset draw passed protected submission.");
    return 0;
}

static int public_es31_four_attachments_scissor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_four_attachments, false);
    native_sync_wait = wait_public_mrt_textures;
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLuint colors[4];
    for (unsigned slot = 0; slot < ARRAY_SIZE(colors); ++slot) {
        colors[slot] = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + slot, GL_RENDERBUFFER, colors[slot]);
    }
    static const GLenum draw_buffers[4] = {
        GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1,
        GL_COLOR_ATTACHMENT0 + 2, GL_COLOR_ATTACHMENT0 + 3};
    glDrawBuffers(ARRAY_SIZE(draw_buffers), draw_buffers);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float attachment_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(attachment_positions, sizeof(attachment_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color0;layout(location=1) out vec4 color1;"
        "layout(location=2) out vec4 color2;layout(location=3) out vec4 color3;"
        "void main(){vec4 base=texture(tex,vec2(0.5,0.5));"
        "color0=base*vec4(1.0,0.0,0.0,1.0);color1=base*vec4(0.0,1.0,0.0,1.0);"
        "color2=base*vec4(0.0,0.0,1.0,1.0);"
        "color3=base*vec4(64.0/255.0,128.0/255.0,192.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        static const GLubyte expected[4][4] = {
            {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {64, 128, 192, 255}};
        static const GLubyte black[4] = {0, 0, 0, 0};
        for (unsigned slot = 0; slot < ARRAY_SIZE(colors); ++slot) {
            glReadBuffer(GL_COLOR_ATTACHMENT0 + slot);
            GLubyte pixels[4][WIDTH][4];
            glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            assert(glGetError() == GL_NO_ERROR);
            for (unsigned y = 0; y < 4; ++y)
                for (unsigned x = 0; x < WIDTH; ++x) {
                    const bool inside = (x == 1 || x == 2) && (y == 1 || y == 2);
                    const GLubyte *value = inside ? expected[slot] : black;
                    assert(!memcmp(pixels[y][x], value, 4));
                }
        }
        glReadBuffer(GL_COLOR_ATTACHMENT0);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(ARRAY_SIZE(colors), colors);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 four-attachments-scissor draw completed with device readback." :
                     "Default OpenGL ES 3.1 four-attachments-scissor draw passed protected submission.");
    return 0;
}

static int submit_public_es31_depth_always(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_depth_always(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_always, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float always_positions[] = {-1.0f, -1.0f, 0.9f, 1.0f, 3.0f, -1.0f, 0.9f, 1.0f,
                                             -1.0f, 3.0f, 0.9f, 1.0f};
    const GLuint vertex = bind_gl_positions(always_positions, sizeof(always_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-always draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-always draw passed protected submission.");
    return 0;
}







static int submit_public_es31_depth_never(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_depth_never(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_never, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float never_positions[] = {-1.0f, -1.0f, 0.1f, 1.0f, 3.0f, -1.0f, 0.1f, 1.0f,
                                             -1.0f, 3.0f, 0.1f, 1.0f};
    const GLuint vertex = bind_gl_positions(never_positions, sizeof(never_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.9f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_NEVER);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = false;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-never draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-never draw passed protected submission.");
    return 0;
}








static int submit_public_es31_depth_notequal(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_depth_notequal(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_notequal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Two full-height stripes with different depths against the 0.5 clear:
     * left z=0.75 and right z=0.25. NOTEQUAL draws both; the default LESS would
     * reject the left stripe. */
    static const float notequal_positions[] = {
        -1.0f, -1.0f, 0.75f, 1.0f, 0.0f, -1.0f, 0.75f, 1.0f, -1.0f, 1.0f, 0.75f, 1.0f,
        0.0f, -1.0f, 0.75f, 1.0f, 0.0f, 1.0f, 0.75f, 1.0f, -1.0f, 1.0f, 0.75f, 1.0f,
        0.0f, -1.0f, 0.25f, 1.0f, 1.0f, -1.0f, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f,
        1.0f, -1.0f, 0.25f, 1.0f, 1.0f, 1.0f, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(notequal_positions, sizeof(notequal_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_NOTEQUAL);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-notequal draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-notequal draw passed protected submission.");
    return 0;
}









static int submit_public_es31_depth_gequal(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_depth_gequal(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_gequal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* One draw writes its own comparison baseline: triangle A covers the frame at
     * z=0.75 and writes depth, then B (left half, z=0.25) must be rejected by
     * GEQUAL while C (right half, z=0.9) passes. The frame buffer depth clear is
     * irrelevant because every pixel is first written by A. */
    static const float gequal_positions[] = {
        -1.0f, -1.0f, 0.75f, 1.0f, 3.0f, -1.0f, 0.75f, 1.0f, -1.0f, 3.0f, 0.75f, 1.0f,
        -1.0f, -1.0f, 0.25f, 1.0f, 0.0f, -1.0f, 0.25f, 1.0f, -1.0f, 1.0f, 0.25f, 1.0f,
        0.0f, -1.0f, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f, -1.0f, 1.0f, 0.25f, 1.0f,
        0.0f, -1.0f, 0.9f, 1.0f, 1.0f, -1.0f, 0.9f, 1.0f, 0.0f, 1.0f, 0.9f, 1.0f,
        1.0f, -1.0f, 0.9f, 1.0f, 1.0f, 1.0f, 0.9f, 1.0f, 0.0f, 1.0f, 0.9f, 1.0f};
    const GLuint vertex = bind_gl_positions(gequal_positions, sizeof(gequal_positions), 0, 4);
    static const float gequal_ids[] = {
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
        2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f,
        2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f};
    GLuint id_buffer;
    glGenBuffers(1, &id_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, id_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(gequal_ids), gequal_ids, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; flat out float id;"
        "void main(){id=a1.x; gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "flat in float id; layout(location=0) out vec4 color;"
        "void main(){float g=float(id>=0.5); float b=float(id>=1.5);"
        "vec3 c=vec3(1.0,0.0,0.0)+g*vec3(-1.0,1.0,0.0)+b*vec3(0.0,-1.0,1.0);"
        "color=texture(tex,vec2(0.5,0.5))*vec4(c,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 15);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool left = x < 2;
                assert(pixels[y][x][0] == (left ? 255 : 0) && !pixels[y][x][1] &&
                       pixels[y][x][2] == (left ? 0 : 255) && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteBuffers(1, &id_buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-gequal draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-gequal draw passed protected submission.");
    return 0;
}

static int submit_public_es31_depth_lequal(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_depth_lequal(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_lequal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* One draw writes its own comparison baseline at z=0.0, which is at most any
     * stored depth and quantizes exactly. B (left half, z=0.0) exercises the
     * equal case that LEQUAL admits but LESS rejects; C (right half, z=0.25)
     * must be rejected. The frame buffer depth clear value is irrelevant. */
    static const float lequal_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 3.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
        0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
        0.0f, -1.0f, 0.25f, 1.0f, 1.0f, -1.0f, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f,
        1.0f, -1.0f, 0.25f, 1.0f, 1.0f, 1.0f, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(lequal_positions, sizeof(lequal_positions), 0, 4);
    static const float lequal_ids[] = {
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,
        2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f,
        2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f};
    GLuint id_buffer;
    glGenBuffers(1, &id_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, id_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(lequal_ids), lequal_ids, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; flat out float id;"
        "void main(){id=a1.x; gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "flat in float id; layout(location=0) out vec4 color;"
        "void main(){float g=float(id>=0.5); float b=float(id>=1.5);"
        "vec3 c=vec3(1.0,0.0,0.0)+g*vec3(-1.0,1.0,0.0)+b*vec3(0.0,-1.0,1.0);"
        "color=texture(tex,vec2(0.5,0.5))*vec4(c,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 15);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool left = x < 2;
                assert(pixels[y][x][0] == (left ? 0 : 255) &&
                       pixels[y][x][1] == (left ? 255 : 0) && !pixels[y][x][2] && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteBuffers(1, &id_buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-lequal draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-lequal draw passed protected submission.");
    return 0;
}


static int submit_public_es31_depth_equal(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    /* Capture only the color image; the depth attachment is not read back. */
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE || images[i].index)
            continue;
        assert(!public_texture_color && images[i].access == 3);
        public_texture_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_texture_color && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int public_es31_depth_equal(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The left triangle has NDC z=0, which maps to window depth 0.5 and must
     * match the 0.5 depth clear; the right triangle has z=0.25 and must fail
     * EQUAL and retain the red clear color. */
    static const float equal_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
        0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
        0.0f, -1.0f, 0.25f, 1.0f, 1.0f, -1.0f, 0.25f, 1.0f, 0.0f, 3.0f, 0.25f, 1.0f,
        1.0f, -1.0f, 0.25f, 1.0f, 1.0f, 3.0f, 0.25f, 1.0f, 0.0f, 3.0f, 0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(equal_positions, sizeof(equal_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_EQUAL);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool left = x < 2;
                assert(pixels[y][x][0] == 0 && pixels[y][x][1] == (left ? 255 : 0) &&
                       pixels[y][x][2] == 0 && pixels[y][x][3] == (left ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-equal draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-equal draw passed protected submission.");
    return 0;
}

static int public_es31_blend_depth(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Left half has NDC z=0 (window depth 0.5) and fails LESS against the
     * 0.5 clear so its blend is suppressed. Right half has z=-0.25 (window
     * depth 0.375), passes LESS, and additive-blends the source over clear. */
    static const float blend_depth_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, -0.25f, 1.0f, 1.0f, -1.0f, -0.25f, 1.0f, 0.0f, 3.0f, -0.25f, 1.0f,
         1.0f, -1.0f, -0.25f, 1.0f, 1.0f, 3.0f, -0.25f, 1.0f, 0.0f, 3.0f, -0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(blend_depth_positions, sizeof(blend_depth_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool left = x < 2;
                assert(pixels[y][x][0] == (left ? 64 : 192) &&
                       pixels[y][x][1] == (left ? 32 : 96) &&
                       pixels[y][x][2] == (left ? 16 : 48) &&
                       pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-depth draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-depth draw passed protected submission.");
    return 0;
}

static int public_es31_blend_depth_scissor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH_COMPONENT24, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The full-frame triangle at NDC z=-0.25 maps to window depth 0.375,
     * passes LESS against the 0.5 clear and additive-blends the source over
     * clear only inside the centered 2x2 scissor region. */
    static const float blend_depth_scissor_positions[] = {
        -1.0f, -1.0f, -0.25f, 1.0f, 3.0f, -1.0f, -0.25f, 1.0f, -1.0f, 3.0f, -0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(blend_depth_scissor_positions, sizeof(blend_depth_scissor_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClearDepthf(0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = (x == 1 || x == 2) && (y == 1 || y == 2);
                assert(pixels[y][x][0] == (inside ? 192 : 64) &&
                       pixels[y][x][1] == (inside ? 96 : 32) &&
                       pixels[y][x][2] == (inside ? 48 : 16) &&
                       pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-depth-scissor draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-depth-scissor draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_test(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; EQUAL ref 1 must pass only the left half and keep KEEP writes. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-test draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-test draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_always(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; ALWAYS ref 0 accepts both halves and keeps KEEP writes, so all pixels
     * become red. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 0, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-always draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-always draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_scissor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; EQUAL ref 1 passes stencil column 1 and the draw scissor (1,1,2,2)
     * restricts coverage to the single surviving center-left column. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 1 && (y == 1 || y == 2);
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-scissor draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-scissor draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_lequal(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; LEQUAL ref 2 (2<=2) passes only the right half and keeps KEEP writes. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_LEQUAL, 2, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-lequal draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-lequal draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_gequal(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; GEQUAL ref 1 (1>=1) passes only the left half and keeps KEEP writes. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_GEQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-gequal draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-gequal draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_greater(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; GREATER ref 2 (2>1) passes only the left half and keeps KEEP writes. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_GREATER, 2, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-greater draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-greater draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_less(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 2 and columns 2..3 with
     * 1; the reference 1 LESS comparison 1<2 passes only the left half. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(2);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(1);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_LESS, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-less draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-less draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_notequal(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; NOTEQUAL ref 1 passes only the right half and keeps KEEP writes. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_NOTEQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-notequal draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-notequal draw passed protected submission.");
    return 0;
}

static int public_es31_invalid_stencil_state(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; EQUAL ref 1 must pass only the left half and keep KEEP writes. */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    /* Invalid stencil enums must be rejected without changing EQUAL/KEEP. */
    glStencilFunc(0x1234, 1, 0xff);
    assert(glGetError() == GL_INVALID_ENUM);
    glStencilOp(0x1234, GL_KEEP, GL_KEEP);
    assert(glGetError() == GL_INVALID_ENUM);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-stencil-state draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-stencil-state draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_two_sided(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Left half is two CCW front-face triangles and the right half is two CW
     * back-face triangles. The left stencil half is cleared to 1 and the right
     * to 0. Front EQUAL ref 1 passes the left half; back NEVER rejects the
     * right half. Separate masks and KEEP/INCR/REPLACE vs ZERO/DECR/INVERT ops
     * must be captured for both faces. */
    static const float stencil_two_sided_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(stencil_two_sided_positions,
                                            sizeof(stencil_two_sided_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFuncSeparate(GL_FRONT, GL_EQUAL, 1, 0xff);
    glStencilFuncSeparate(GL_BACK, GL_NEVER, 0, 0x0f);
    glStencilMaskSeparate(GL_FRONT, 0x3f);
    glStencilMaskSeparate(GL_BACK, 0xc0);
    glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_INCR, GL_REPLACE);
    glStencilOpSeparate(GL_BACK, GL_ZERO, GL_DECR, GL_INVERT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-two-sided draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-two-sided draw passed protected submission.");
    return 0;
}

static int public_es31_stencil_ops_wrap(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Left half is two CCW front-face triangles and the right half is two CW
     * back-face triangles. The left stencil half is cleared to 1 and the right
     * to 2. Front EQUAL ref 1 passes the left half while capturing INCR_WRAP,
     * DECR_WRAP and REPLACE ops; back NEVER ref 0 rejects the right half while
     * capturing ZERO, INCR and KEEP ops with separate masks for both faces. */
    static const float stencil_ops_wrap_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(stencil_ops_wrap_positions,
                                            sizeof(stencil_ops_wrap_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFuncSeparate(GL_FRONT, GL_EQUAL, 1, 0xff);
    glStencilFuncSeparate(GL_BACK, GL_NEVER, 0, 0x0f);
    glStencilMaskSeparate(GL_FRONT, 0x3f);
    glStencilMaskSeparate(GL_BACK, 0xc0);
    glStencilOpSeparate(GL_FRONT, GL_INCR_WRAP, GL_DECR_WRAP, GL_REPLACE);
    glStencilOpSeparate(GL_BACK, GL_ZERO, GL_INCR, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 stencil-ops-wrap draw completed with device readback." :
                     "Default OpenGL ES 3.1 stencil-ops-wrap draw passed protected submission.");
    return 0;
}

static int public_es31_blend_stencil(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Scissored stencil clears seed columns 0..1 with 1 and columns 2..3 with
     * 2; EQUAL ref 1 passes only the left half where additive blending turns
     * clear (64,32,16,255) plus source (128,64,32,255) into (192,96,48,255). */
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClearDepthf(1.0f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 192 : 64) &&
                       pixels[y][x][1] == (inside ? 96 : 32) &&
                       pixels[y][x][2] == (inside ? 48 : 16) &&
                       pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-stencil draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-stencil draw passed protected submission.");
    return 0;
}

static int public_es31_depth_stencil_combo(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Four one-pixel columns cover the 4x4 target: column 0 passes both
     * stencil (1==ref 1) and LESS depth (0.375<0.5); column 1 fails depth
     * (0.625>0.5); column 2 fails stencil (2!=ref 1); column 3 fails both. */
    static const float depth_stencil_combo_positions[] = {
        -1.0f, -1.0f, -0.25f, 1.0f, -0.5f, -1.0f, -0.25f, 1.0f, -1.0f, 1.0f, -0.25f, 1.0f,
        -0.5f, -1.0f, -0.25f, 1.0f, -0.5f, 1.0f, -0.25f, 1.0f, -1.0f, 1.0f, -0.25f, 1.0f,
        -0.5f, -1.0f, 0.25f, 1.0f, 0.0f, -1.0f, 0.25f, 1.0f, -0.5f, 1.0f, 0.25f, 1.0f,
        0.0f, -1.0f, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f, -0.5f, 1.0f, 0.25f, 1.0f,
        0.0f, -1.0f, -0.25f, 1.0f, 0.5f, -1.0f, -0.25f, 1.0f, 0.0f, 1.0f, -0.25f, 1.0f,
        0.5f, -1.0f, -0.25f, 1.0f, 0.5f, 1.0f, -0.25f, 1.0f, 0.0f, 1.0f, -0.25f, 1.0f,
        0.5f, -1.0f, 0.25f, 1.0f, 1.0f, -1.0f, 0.25f, 1.0f, 0.5f, 1.0f, 0.25f, 1.0f,
        1.0f, -1.0f, 0.25f, 1.0f, 1.0f, 1.0f, 0.25f, 1.0f, 0.5f, 1.0f, 0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(depth_stencil_combo_positions,
                                            sizeof(depth_stencil_combo_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 24);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 0;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-stencil-combo draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-stencil-combo draw passed protected submission.");
    return 0;
}

static int public_es31_blend_depth_stencil(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Four one-pixel columns cover the 4x4 target: column 0 passes both
     * stencil (1==ref 1) and LESS depth (0.375<0.5) and additive blending
     * turns clear (64,32,16,255) plus source (128,64,32,255) into
     * (192,96,48,255); column 1 fails depth (0.625>0.5); column 2 fails
     * stencil (2!=ref 1); column 3 fails both. */
    static const float blend_depth_stencil_positions[] = {
        -1.0f, -1.0f, -0.25f, 1.0f, -0.5f, -1.0f, -0.25f, 1.0f, -1.0f, 1.0f, -0.25f, 1.0f,
        -0.5f, -1.0f, -0.25f, 1.0f, -0.5f, 1.0f, -0.25f, 1.0f, -1.0f, 1.0f, -0.25f, 1.0f,
        -0.5f, -1.0f, 0.25f, 1.0f, 0.0f, -1.0f, 0.25f, 1.0f, -0.5f, 1.0f, 0.25f, 1.0f,
        0.0f, -1.0f, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f, -0.5f, 1.0f, 0.25f, 1.0f,
        0.0f, -1.0f, -0.25f, 1.0f, 0.5f, -1.0f, -0.25f, 1.0f, 0.0f, 1.0f, -0.25f, 1.0f,
        0.5f, -1.0f, -0.25f, 1.0f, 0.5f, 1.0f, -0.25f, 1.0f, 0.0f, 1.0f, -0.25f, 1.0f,
        0.5f, -1.0f, 0.25f, 1.0f, 1.0f, -1.0f, 0.25f, 1.0f, 0.5f, 1.0f, 0.25f, 1.0f,
        1.0f, -1.0f, 0.25f, 1.0f, 1.0f, 1.0f, 0.25f, 1.0f, 0.5f, 1.0f, 0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(blend_depth_stencil_positions,
                                            sizeof(blend_depth_stencil_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(64.0f / 255.0f, 32.0f / 255.0f, 16.0f / 255.0f, 1.0f);
    glClearDepthf(0.5f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBlendEquation(GL_FUNC_ADD);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(128.0/255.0,64.0/255.0,32.0/255.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 24);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 0;
                assert(pixels[y][x][0] == (inside ? 192 : 64) &&
                       pixels[y][x][1] == (inside ? 96 : 32) &&
                       pixels[y][x][2] == (inside ? 48 : 16) &&
                       pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 blend-depth-stencil draw completed with device readback." :
                     "Default OpenGL ES 3.1 blend-depth-stencil draw passed protected submission.");
    return 0;
}

static int public_es31_depth_stencil_scissor(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_depth_equal, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    const GLuint depth = new_sample_renderbuffer(NULL, GL_DEPTH24_STENCIL8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Four one-pixel columns cover the 4x4 target: column 0 passes both
     * stencil (1==ref 1) and LESS depth (0.375<0.5); column 1 fails depth
     * (0.625>0.5); column 2 fails stencil (2!=ref 1); column 3 fails both.
     * The draw scissor (0,1,2,2) keeps only columns 0..1 and rows 1..2. */
    static const float depth_stencil_scissor_positions[] = {
        -1.0f, -1.0f, -0.25f, 1.0f, -0.5f, -1.0f, -0.25f, 1.0f, -1.0f, 1.0f, -0.25f, 1.0f,
        -0.5f, -1.0f, -0.25f, 1.0f, -0.5f, 1.0f, -0.25f, 1.0f, -1.0f, 1.0f, -0.25f, 1.0f,
        -0.5f, -1.0f, 0.25f, 1.0f, 0.0f, -1.0f, 0.25f, 1.0f, -0.5f, 1.0f, 0.25f, 1.0f,
        0.0f, -1.0f, 0.25f, 1.0f, 0.0f, 1.0f, 0.25f, 1.0f, -0.5f, 1.0f, 0.25f, 1.0f,
        0.0f, -1.0f, -0.25f, 1.0f, 0.5f, -1.0f, -0.25f, 1.0f, 0.0f, 1.0f, -0.25f, 1.0f,
        0.5f, -1.0f, -0.25f, 1.0f, 0.5f, 1.0f, -0.25f, 1.0f, 0.0f, 1.0f, -0.25f, 1.0f,
        0.5f, -1.0f, 0.25f, 1.0f, 1.0f, -1.0f, 0.25f, 1.0f, 0.5f, 1.0f, 0.25f, 1.0f,
        1.0f, -1.0f, 0.25f, 1.0f, 1.0f, 1.0f, 0.25f, 1.0f, 0.5f, 1.0f, 0.25f, 1.0f};
    const GLuint vertex = bind_gl_positions(depth_stencil_scissor_positions,
                                            sizeof(depth_stencil_scissor_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepthf(0.5f);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glClearStencil(1);
    glScissor(0, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glClearStencil(2);
    glScissor(2, 0, 2, 4);
    glClear(GL_STENCIL_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xff);
    glStencilMask(0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 1, 2, 2);
    glDrawArrays(GL_TRIANGLES, 0, 24);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 0 && (y == 1 || y == 2);
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    glDeleteRenderbuffers(1, &depth);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 depth-stencil-scissor draw completed with device readback." :
                     "Default OpenGL ES 3.1 depth-stencil-scissor draw passed protected submission.");
    return 0;
}

static int submit_public_es31_clip(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_clip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The full rectangle maps z from -2 at y=-1 to +2 at y=+1, so the
     * homogeneous near/far planes retain only the central band y=-0.5..0.5
     * (window rows 1 and 2). Two additional full-frame triangles lie wholly
     * behind the near or far plane and must be rejected. */
    static const float clip_positions[] = {
        -1.0f, -1.0f, -2.0f, 1.0f,  1.0f, -1.0f, -2.0f, 1.0f, -1.0f,  1.0f, 2.0f, 1.0f,
         1.0f, -1.0f, -2.0f, 1.0f,  1.0f,  1.0f,  2.0f, 1.0f, -1.0f,  1.0f, 2.0f, 1.0f,
        -1.0f, -1.0f, -2.0f, 1.0f,  3.0f, -1.0f, -2.0f, 1.0f, -1.0f,  3.0f, -2.0f, 1.0f,
        -1.0f, -1.0f,  2.0f, 1.0f,  3.0f, -1.0f,  2.0f, 1.0f, -1.0f,  3.0f,  2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(clip_positions, sizeof(clip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 || y == 2;
                assert(pixels[y][x][0] == 0 && pixels[y][x][1] == (inside ? 255 : 0) &&
                       pixels[y][x][2] == 0 && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 clip draw completed with device readback." :
                     "Default OpenGL ES 3.1 clip draw passed protected submission.");
    return 0;
}

static int public_es31_line_clip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Two GL_LINES segments cross the near and far planes and retain only the
     * clipped halves; diamond-exit coverage yields columns 1 and 2 on row 1
     * and column 0 on row 3. Two additional segments lie wholly behind the
     * near or far plane and must be rejected. */
    static const float line_clip_positions[] = {
        -1.0f, -0.25f, -2.0f, 1.0f,  1.0f, -0.25f, 0.0f, 1.0f,
        -1.0f,  0.75f,  0.0f, 1.0f,  1.0f,  0.75f, 2.0f, 1.0f,
        -1.0f, -0.25f, -2.0f, 1.0f,  1.0f, -0.25f, -2.0f, 1.0f,
        -1.0f,  0.25f,  2.0f, 1.0f,  1.0f,  0.25f,  2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(line_clip_positions, sizeof(line_clip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 8);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = (y == 1 && (x == 1 || x == 2)) || (y == 3 && x == 0);
                assert(pixels[y][x][0] == 0 && pixels[y][x][1] == (inside ? 255 : 0) &&
                       pixels[y][x][2] == 0 && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 line-clip draw completed with device readback." :
                     "Default OpenGL ES 3.1 line-clip draw passed protected submission.");
    return 0;
}

static int public_es31_line_clip_varying(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Two GL_LINES segments cross the near and far planes and retain only the
     * clipped halves; diamond-exit coverage yields columns 1 and 2 on row 1
     * and column 0 on row 3. Two additional segments lie wholly behind the
     * near or far plane and must be rejected. */
    static const float line_clip_positions[] = {
        -1.0f, -0.25f, -2.0f, 1.0f,  1.0f, -0.25f, 0.0f, 1.0f,
        -1.0f,  0.75f,  0.0f, 1.0f,  1.0f,  0.75f, 2.0f, 1.0f,
        -1.0f, -0.25f, -2.0f, 1.0f,  1.0f, -0.25f, -2.0f, 1.0f,
        -1.0f,  0.25f,  2.0f, 1.0f,  1.0f,  0.25f,  2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(line_clip_positions, sizeof(line_clip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; out vec4 vColor;"
        "void main(){gl_Position=a0;"
        "vColor=vec4(0.4*a0.x+0.5,0.4*a0.y+0.5,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 vColor; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vColor;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 8);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                unsigned expected_r = 0, expected_g = 0;
                if (y == 1 && (x == 1 || x == 2)) {
                    expected_r = x == 1 ? 102 : 153;
                    expected_g = 102;
                } else if (y == 3 && x == 0) {
                    expected_r = 51;
                    expected_g = 204;
                }
                assert(pixels[y][x][0] == expected_r && pixels[y][x][1] == expected_g &&
                       !pixels[y][x][2] && pixels[y][x][3] == (expected_r ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 line-clip-varying draw completed with device readback." :
                     "Default OpenGL ES 3.1 line-clip-varying draw passed protected submission.");
    return 0;
}

static int public_es31_invalid_clip_state(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Two GL_LINES segments cross the near and far planes and retain only the
     * clipped halves; diamond-exit coverage yields columns 1 and 2 on row 1
     * and column 0 on row 3. Two additional segments lie wholly behind the
     * near or far plane and must be rejected. */
    static const float line_clip_positions[] = {
        -1.0f, -0.25f, -2.0f, 1.0f,  1.0f, -0.25f, 0.0f, 1.0f,
        -1.0f,  0.75f,  0.0f, 1.0f,  1.0f,  0.75f, 2.0f, 1.0f,
        -1.0f, -0.25f, -2.0f, 1.0f,  1.0f, -0.25f, -2.0f, 1.0f,
        -1.0f,  0.25f,  2.0f, 1.0f,  1.0f,  0.25f,  2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(line_clip_positions, sizeof(line_clip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; out vec4 vColor;"
        "void main(){gl_Position=a0;"
        "vColor=vec4(0.4*a0.x+0.5,0.4*a0.y+0.5,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 vColor; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vColor;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glEnable(0x3008); /* GL_CLIP_DISTANCE8: out of ES 3.1 clip range */
    assert(glGetError() == GL_INVALID_ENUM);
    glDisable(0x3008);
    assert(glGetError() == GL_INVALID_ENUM);
    assert(glIsEnabled(0x3008) == GL_FALSE);
    assert(glGetError() == GL_INVALID_ENUM);
    glDrawArrays(GL_LINES, 0, 8);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                unsigned expected_r = 0, expected_g = 0;
                if (y == 1 && (x == 1 || x == 2)) {
                    expected_r = x == 1 ? 102 : 153;
                    expected_g = 102;
                } else if (y == 3 && x == 0) {
                    expected_r = 51;
                    expected_g = 204;
                }
                assert(pixels[y][x][0] == expected_r && pixels[y][x][1] == expected_g &&
                       !pixels[y][x][2] && pixels[y][x][3] == (expected_r ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-clip-state draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-clip-state draw passed protected submission.");
    return 0;
}

static int public_es31_clip_boundary(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Left half at z=-w and right half at z=+w occupy the exact near/far clip
     * planes and must be accepted; two full-frame triangles just outside
     * z=±w are drawn last in red and must be rejected. */
    static const float clip_boundary_positions[] = {
        -1.0f, -1.0f, -1.0f, 1.0f,
        0.0f, -1.0f, -1.0f, 1.0f,
        -1.0f, 3.0f, -1.0f, 1.0f,
        0.0f, -1.0f, -1.0f, 1.0f,
        0.0f, 3.0f, -1.0f, 1.0f,
        -1.0f, 3.0f, -1.0f, 1.0f,
        0.0f, -1.0f, 1.0f, 1.0f,
        1.0f, -1.0f, 1.0f, 1.0f,
        0.0f, 3.0f, 1.0f, 1.0f,
        1.0f, -1.0f, 1.0f, 1.0f,
        1.0f, 3.0f, 1.0f, 1.0f,
        0.0f, 3.0f, 1.0f, 1.0f,
        -1.0f, -1.0f, -1.000976562f, 1.0f,
        3.0f, -1.0f, -1.000976562f, 1.0f,
        -1.0f, 3.0f, -1.000976562f, 1.0f,
        -1.0f, -1.0f, 1.000976562f, 1.0f,
        3.0f, -1.0f, 1.000976562f, 1.0f,
        -1.0f, 3.0f, 1.000976562f, 1.0f,
    };
    const GLuint vertex = bind_gl_positions(clip_boundary_positions, sizeof(clip_boundary_positions), 0, 4);
    static const float clip_boundary_colors[] = {
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
        1.0f, 0.0f, 0.0f, 1.0f,
    };
    GLuint color_buffer;
    glGenBuffers(1, &color_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, color_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(clip_boundary_colors), clip_boundary_colors, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out vec4 vColor;"
        "void main(){gl_Position=a0; vColor=a1;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 vColor; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vColor;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 18);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && pixels[y][x][1] == 255 && !pixels[y][x][2] &&
                       pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &color_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 clip-boundary draw completed with device readback." :
                     "Default OpenGL ES 3.1 clip-boundary draw passed protected submission.");
    return 0;
}




static int public_es31_side_clip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* A quad spanning x,y = -3..+3 at w=1 crosses all four side clip planes,
     * which retain the full viewport. The varying encodes clip-space x/y so
     * clipped smooth interpolation yields 0.2/0.4/0.6/0.8 across columns and
     * rows (51/102/153/204). */
    static const float side_clip_positions[] = {
        -3.0f, -3.0f, 0.0f, 1.0f,  3.0f, -3.0f, 0.0f, 1.0f, -3.0f, 3.0f, 0.0f, 1.0f,
         3.0f, -3.0f, 0.0f, 1.0f,  3.0f,  3.0f, 0.0f, 1.0f, -3.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(side_clip_positions, sizeof(side_clip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; out vec4 vColor;"
        "void main(){gl_Position=a0;"
        "vColor=vec4(0.4*a0.x+0.5,0.4*a0.y+0.5,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 vColor; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vColor;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                assert(pixels[y][x][0] == 51 + 51 * x && pixels[y][x][1] == 51 + 51 * y &&
                       pixels[y][x][2] == 0 && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 side-clip draw completed with device readback." :
                     "Default OpenGL ES 3.1 side-clip draw passed protected submission.");
    return 0;
}

static int public_es31_point_clip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The inside point draws its 3x3 footprint; the points behind the near
     * plane (z=-2) and beyond the far plane (z=+2) must both be rejected. */
    static const float point_clip_positions[] = {
        0.25f, -0.25f, 0.0f, 1.0f,
       -0.75f,  0.75f, -2.0f, 1.0f,
        0.75f,  0.75f,  2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_clip_positions, sizeof(point_clip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0; gl_PointSize=3.0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 1 && x <= 3 && y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 point-clip draw completed with device readback." :
                     "Default OpenGL ES 3.1 point-clip draw passed protected submission.");
    return 0;
}

static int public_es31_flat_varying(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* A full-frame triangle carries a flat varying with distinct per-vertex
     * values. The provoking (last) vertex's 1.0 must reach every fragment,
     * producing red 255 across the frame rather than an interpolated ramp. */
    static const float flat_varying_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  3.0f, -1.0f, 0.0f, 1.0f,  -1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(flat_varying_positions, sizeof(flat_varying_positions), 0, 4);
    static const float flat_varying_ids[] = {
        0.0f, 0.0f, 0.0f, 0.0f,  0.5f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f};
    GLuint id_buffer;
    glGenBuffers(1, &id_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, id_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(flat_varying_ids), flat_varying_ids, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; flat out float id;"
        "void main(){id=a1.x; gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "flat in float id; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(id,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(pixels[y][x][0] == 255 && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == 255);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteBuffers(1, &id_buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 flat-varying draw completed with device readback." :
                     "Default OpenGL ES 3.1 flat-varying draw passed protected submission.");
    return 0;
}

static int public_es31_flat_multi(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Two quads form left and right halves from four triangles. Each triangle
     * carries distinct per-vertex flat values; the provoking last vertex gives
     * 0.25 on the left (red 64) and 1.0 on the right (red 255). */
    static const float flat_multi_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f,  0.0f, 3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f,  1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(flat_multi_positions, sizeof(flat_multi_positions), 0, 4);
    static const float flat_multi_ids[] = {
        0.0f, 0.0f, 0.0f, 0.0f,  0.5f, 0.0f, 0.0f, 0.0f,  0.25f, 0.0f, 0.0f, 0.0f,
        0.75f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f,  0.25f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f,  0.25f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f,
        0.5f, 0.0f, 0.0f, 0.0f,  0.75f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f};
    GLuint id_buffer;
    glGenBuffers(1, &id_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, id_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(flat_multi_ids), flat_multi_ids, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; flat out float id;"
        "void main(){id=a1.x; gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "flat in float id; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(id,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const unsigned expected = x < 2 ? 64 : 255;
                assert(pixels[y][x][0] == expected && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteBuffers(1, &id_buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 flat-multi draw completed with device readback." :
                     "Default OpenGL ES 3.1 flat-multi draw passed protected submission.");
    return 0;
}

static int public_es31_flat_clip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* A z-crossing rectangle is clipped to window rows 1 and 2. Distinct
     * per-vertex flat values keep the provoking last vertex 1.0 (red 255)
     * across the retained band after clipping. */
    static const float flat_clip_positions[] = {
        -1.0f, -1.0f, -2.0f, 1.0f,  1.0f, -1.0f, -2.0f, 1.0f, -1.0f,  1.0f, 2.0f, 1.0f,
         1.0f, -1.0f, -2.0f, 1.0f,  1.0f,  1.0f,  2.0f, 1.0f, -1.0f,  1.0f, 2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(flat_clip_positions, sizeof(flat_clip_positions), 0, 4);
    static const float flat_clip_ids[] = {
        0.0f, 0.0f, 0.0f, 0.0f,  0.25f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f,
        0.25f, 0.0f, 0.0f, 0.0f, 0.5f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f};
    GLuint id_buffer;
    glGenBuffers(1, &id_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, id_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(flat_clip_ids), flat_clip_ids, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; flat out float id;"
        "void main(){id=a1.x; gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "flat in float id; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(id,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 || y == 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteBuffers(1, &id_buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 flat-clip draw completed with device readback." :
                     "Default OpenGL ES 3.1 flat-clip draw passed protected submission.");
    return 0;
}

static int public_es31_perspective_clip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The quad spans NDC x,y = -2..+2 with w=1 on the left and w=3 on the
     * right, so the side planes clip homogeneous vertices with non-unit w to
     * the full viewport. FragCoord supplies a per-column red gradient
     * (32/96/159/223) across every row. */
    static const float perspective_clip_positions[] = {
        -2.0f, -2.0f, 0.0f, 1.0f,  6.0f, -6.0f, 0.0f, 3.0f, -2.0f, 2.0f, 0.0f, 1.0f,
         6.0f, -6.0f, 0.0f, 3.0f,  6.0f,  6.0f, 0.0f, 3.0f, -2.0f, 2.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(perspective_clip_positions, sizeof(perspective_clip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(gl_FragCoord.x*0.25,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const unsigned red = (unsigned[]){32, 96, 159, 223}[x];
                assert(pixels[y][x][0] == red && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 perspective-clip draw completed with device readback." :
                     "Default OpenGL ES 3.1 perspective-clip draw passed protected submission.");
    return 0;
}

static int public_es31_perspective_extreme_clip(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The same non-unit-w perspective quad is scaled by 65536 in homogeneous
     * clip space, exercising extreme clip coordinates (up to ±393216) and
     * large non-unit w values while the side planes still map the quad to the
     * full viewport. FragCoord supplies the per-column red gradient
     * (32/96/159/223) across every row. */
    static const float perspective_clip_positions[] = {
        -131072.0f, -131072.0f, 0.0f, 65536.0f,  393216.0f, -393216.0f, 0.0f, 196608.0f,
        -131072.0f,  131072.0f, 0.0f, 65536.0f,
         393216.0f, -393216.0f, 0.0f, 196608.0f, 393216.0f,  393216.0f, 0.0f, 196608.0f,
        -131072.0f,  131072.0f, 0.0f, 65536.0f};
    const GLuint vertex = bind_gl_positions(perspective_clip_positions, sizeof(perspective_clip_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(gl_FragCoord.x*0.25,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const unsigned red = (unsigned[]){32, 96, 159, 223}[x];
                assert(pixels[y][x][0] == red && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 perspective-extreme-clip draw completed with device readback." :
                     "Default OpenGL ES 3.1 perspective-extreme-clip draw passed protected submission.");
    return 0;
}

static int public_es31_cull_front(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_facing_cull, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Default CCW front faces with glCullFace(GL_FRONT) cull the CCW left
     * half and retain the CW right half. */
    static const float cull_front_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f,  0.0f, 3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f,  1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(cull_front_positions, sizeof(cull_front_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glCullFace(GL_FRONT);
    glEnable(GL_CULL_FACE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 cull-front draw completed with device readback." :
                     "Default OpenGL ES 3.1 cull-front draw passed protected submission.");
    return 0;
}


static int public_es31_cull_front_cw(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_facing_cull, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Clockwise front faces with glCullFace(GL_FRONT) cull the CW right
     * half and retain the CCW left half. */
    static const float cull_front_cw_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f,  0.0f, 3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f,  1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(cull_front_cw_positions, sizeof(cull_front_cw_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFrontFace(GL_CW);
    glCullFace(GL_FRONT);
    glEnable(GL_CULL_FACE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 cull-front-cw draw completed with device readback." :
                     "Default OpenGL ES 3.1 cull-front-cw draw passed protected submission.");
    return 0;
}


static int public_es31_invalid_cull_state(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_facing_cull, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Clockwise front faces with glCullFace(GL_FRONT) cull the CW right
     * half and retain the CCW left half. */
    static const float cull_front_cw_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f,  0.0f, 3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f,  1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(cull_front_cw_positions, sizeof(cull_front_cw_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFrontFace(GL_CW);
    glCullFace(GL_FRONT);
    glEnable(GL_CULL_FACE);
    glFrontFace(0x1234);
    assert(glGetError() == GL_INVALID_ENUM);
    glCullFace(0x1234);
    assert(glGetError() == GL_INVALID_ENUM);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-cull-state draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-cull-state draw passed protected submission.");
    return 0;
}


static int public_es31_cull_back(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_facing_cull, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Default CCW front faces with the default GL_BACK cull mode retain the
     * CCW left half and cull the CW right half. */
    static const float cull_back_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f,  0.0f, 3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f,  1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(cull_back_positions, sizeof(cull_back_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_CULL_FACE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 cull-back draw completed with device readback." :
                     "Default OpenGL ES 3.1 cull-back draw passed protected submission.");
    return 0;
}


static int public_es31_cull_front_back(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_facing_cull, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* Default CCW front faces with glCullFace(GL_FRONT_AND_BACK) cull both
     * front and back faces, leaving all pixels transparent black. */
    static const float cull_front_back_positions[] = {
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f, 1.0f,  0.0f, 3.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f, -1.0f, 3.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  1.0f,  3.0f, 0.0f, 1.0f,  1.0f, -1.0f, 0.0f, 1.0f,
         0.0f, -1.0f, 0.0f, 1.0f,  0.0f,  3.0f, 0.0f, 1.0f,  1.0f, 3.0f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(cull_front_back_positions, sizeof(cull_front_back_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glCullFace(GL_FRONT_AND_BACK);
    glEnable(GL_CULL_FACE);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] && !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 cull-front-back draw completed with device readback." :
                     "Default OpenGL ES 3.1 cull-front-back draw passed protected submission.");
    return 0;
}


static int public_es31_perspective_extreme_varying(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The non-unit-w perspective quad is scaled by 65536 in homogeneous clip
     * space (x,y up to ±393216, w up to 196608). Side clipping maps it to the
     * full viewport while perspective-correct varying interpolation yields
     * red columns 24/38/55/78 and per-pixel green values. */
    static const float perspective_clip_positions[] = {
        -131072.0f, -131072.0f, 0.0f, 65536.0f,  393216.0f, -393216.0f, 0.0f, 196608.0f,
        -131072.0f,  131072.0f, 0.0f, 65536.0f,
         393216.0f, -393216.0f, 0.0f, 196608.0f, 393216.0f,  393216.0f, 0.0f, 196608.0f,
        -131072.0f,  131072.0f, 0.0f, 65536.0f};
    const GLuint vertex = bind_gl_positions(perspective_clip_positions, sizeof(perspective_clip_positions), 0, 4);
    static const float perspective_clip_colors[] = {
        0.0f, 0.0f, 0.0f, 1.0f,
        184.0f / 255.0f, 0.0f, 0.0f, 1.0f,
        0.0f, 108.0f / 255.0f, 0.0f, 1.0f,
        184.0f / 255.0f, 0.0f, 0.0f, 1.0f,
        184.0f / 255.0f, 108.0f / 255.0f, 0.0f, 1.0f,
        0.0f, 108.0f / 255.0f, 0.0f, 1.0f};
    GLuint color_buffer;
    glGenBuffers(1, &color_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, color_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(perspective_clip_colors), perspective_clip_colors, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; out vec4 vColor;"
        "void main(){gl_Position=a0; vColor=a1;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 vColor; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vColor;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        static const unsigned green_rows[4][WIDTH] = {
            {43, 48, 54, 62}, {60, 67, 76, 71}, {77, 86, 83, 79}, {94, 92, 90, 87}};
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const unsigned red = (unsigned[]){24, 38, 55, 78}[x];
                assert(pixels[y][x][0] == red && pixels[y][x][1] == green_rows[y][x] &&
                       !pixels[y][x][2] && pixels[y][x][3] == 255);
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &color_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 perspective-extreme-varying draw completed with device readback." :
                     "Default OpenGL ES 3.1 perspective-extreme-varying draw passed protected submission.");
    return 0;
}



static int public_es31_clip_varying(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    /* The rectangle maps z from -2 at y=-1 to +2 at y=+1, so near/far
     * clipping retains rows 1 and 2. The smooth varying encodes clip-space
     * x/y and must interpolate to 51/102/153/204 columns and 102/153 rows. */
    static const float clip_varying_positions[] = {
        -1.0f, -1.0f, -2.0f, 1.0f,  1.0f, -1.0f, -2.0f, 1.0f, -1.0f,  1.0f, 2.0f, 1.0f,
         1.0f, -1.0f, -2.0f, 1.0f,  1.0f,  1.0f,  2.0f, 1.0f, -1.0f,  1.0f, 2.0f, 1.0f,
        -1.0f, -1.0f, -2.0f, 1.0f,  3.0f, -1.0f, -2.0f, 1.0f, -1.0f,  3.0f, -2.0f, 1.0f,
        -1.0f, -1.0f,  2.0f, 1.0f,  3.0f, -1.0f,  2.0f, 1.0f, -1.0f,  3.0f,  2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(clip_varying_positions, sizeof(clip_varying_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; out vec4 vColor;"
        "void main(){gl_Position=a0;"
        "vColor=vec4(0.4*a0.x+0.5,0.4*a0.y+0.5,0.0,1.0);}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "in vec4 vColor; layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vColor;}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 12);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y == 1 || y == 2;
                assert(pixels[y][x][0] == (inside ? 51 + 51 * x : 0) &&
                       pixels[y][x][1] == (inside ? 51 + 51 * y : 0) &&
                       !pixels[y][x][2] && pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 clip-varying draw completed with device readback." :
                     "Default OpenGL ES 3.1 clip-varying draw passed protected submission.");
    return 0;
}


static int public_es31_scissor_clear(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float scissor_clear_positions[] = {
        -1.0f, -1.0f, 2.0f, 1.0f, 3.0f, -1.0f, 2.0f, 1.0f, -1.0f, 3.0f, 2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(scissor_clear_positions, sizeof(scissor_clear_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 1 && x <= 2 && y >= 1 && y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 scissor-clear draw completed with device readback." :
                     "Default OpenGL ES 3.1 scissor-clear draw passed protected submission.");
    return 0;
}


static int public_es31_scissor_clear_empty(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float scissor_clear_positions[] = {
        -1.0f, -1.0f, 2.0f, 1.0f, 3.0f, -1.0f, 2.0f, 1.0f, -1.0f, 3.0f, 2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(scissor_clear_positions, sizeof(scissor_clear_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(1, 1, 2, 2);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glScissor(1, 1, 0, 0);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 1 && x <= 2 && y >= 1 && y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 scissor-clear-empty draw completed with device readback." :
                     "Default OpenGL ES 3.1 scissor-clear-empty draw passed protected submission.");
    return 0;
}


static int public_es31_scissor_outside_clear(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_clip, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float scissor_outside_clear_positions[] = {
        -1.0f, -1.0f, 2.0f, 1.0f, 3.0f, -1.0f, 2.0f, 1.0f, -1.0f, 3.0f, 2.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(scissor_outside_clear_positions,
                                            sizeof(scissor_outside_clear_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(4, 4, 1, 1);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(0.0,1.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                assert(!pixels[y][x][0] && !pixels[y][x][1] && !pixels[y][x][2] && !pixels[y][x][3]);
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 scissor-outside-clear draw completed with device readback." :
                     "Default OpenGL ES 3.1 scissor-outside-clear draw passed protected submission.");
    return 0;
}


static int submit_public_es31_wide_line(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_wide_line(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_wide_line, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float wide_line_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(wide_line_positions, sizeof(wide_line_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glLineWidth(3.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y <= 2 && x < 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 wide-line draw completed with device readback." :
                     "Default OpenGL ES 3.1 wide-line draw passed protected submission.");
    return 0;
}




static int public_es31_invalid_line_width(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_wide_line, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float wide_line_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(wide_line_positions, sizeof(wide_line_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glLineWidth(3.0f);
    assert(glGetError() == GL_NO_ERROR);
    glLineWidth(0.0f);
    assert(glGetError() == GL_INVALID_VALUE);
    glLineWidth(-2.0f);
    assert(glGetError() == GL_INVALID_VALUE);
    GLfloat line_width = 0.0f;
    glGetFloatv(GL_LINE_WIDTH, &line_width);
    assert(glGetError() == GL_NO_ERROR && line_width == 3.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = y <= 2 && x < 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 invalid-line-width draw completed with device readback." :
                     "Default OpenGL ES 3.1 invalid-line-width draw passed protected submission.");
    return 0;
}




static int public_es31_wide_line_max(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_wide_line, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float wide_line_positions[] = {-0.75f, -0.25f, 0.0f, 1.0f, 0.75f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(wide_line_positions, sizeof(wide_line_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glLineWidth(64.0f);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_LINES, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x < 3;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 wide-line-max draw completed with device readback." :
                     "Default OpenGL ES 3.1 wide-line-max draw passed protected submission.");
    return 0;
}




static int submit_public_es31_point(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_point(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_point, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float point_positions[] = {0.25f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_positions, sizeof(point_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0; gl_PointSize=3.0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 1 && x <= 3 && y <= 2;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 point draw completed with device readback." :
                     "Default OpenGL ES 3.1 point draw passed protected submission.");
    return 0;
}




static int public_es31_point_subpixel_boundary(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_point, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float point_positions[] = {0.0f, -0.5f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_positions, sizeof(point_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0; gl_PointSize=1.0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 1 && y == 0;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 point-subpixel-boundary draw completed with device readback." :
                     "Default OpenGL ES 3.1 point-subpixel-boundary draw passed protected submission.");
    return 0;
}




static int public_es31_point_size_clamp(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_point, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float point_positions[] = {0.25f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_positions, sizeof(point_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0; gl_PointSize=-4.0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 2 && y == 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 point-size-clamp draw completed with device readback." :
                     "Default OpenGL ES 3.1 point-size-clamp draw passed protected submission.");
    return 0;
}




static int public_es31_zero_point_size(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_point, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float point_positions[] = {0.25f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_positions, sizeof(point_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0; gl_PointSize=0.0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 2 && y == 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 zero-point-size draw completed with device readback." :
                     "Default OpenGL ES 3.1 zero-point-size draw passed protected submission.");
    return 0;
}




static int public_es31_point_sizes(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_point, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float point_size_positions[] = {-0.75f, -0.75f, 0.0f, 1.0f, 0.25f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_size_positions, sizeof(point_size_positions), 0, 4);
    static const float point_size_values[] = {
        1.0f, 0.0f, 0.0f, 0.0f,  3.0f, 0.0f, 0.0f, 0.0f};
    GLuint size_buffer;
    glGenBuffers(1, &size_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, size_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(point_size_values), point_size_values, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(1);
    glVertexAttribDivisor(1, 0);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; void main(){gl_Position=a0; gl_PointSize=a1.x;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 2);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = (x == 0 && y == 0) || (x >= 1 && x <= 3 && y <= 2);
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &size_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 point-sizes draw completed with device readback." :
                     "Default OpenGL ES 3.1 point-sizes draw passed protected submission.");
    return 0;
}




static int public_es31_nan_point_size(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_point, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float point_positions[] = {0.25f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_positions, sizeof(point_positions), 0, 4);
    static const float nan_point_sizes[] = {__builtin_nanf(""), 0.0f, 0.0f, 0.0f};
    GLuint size_buffer;
    glGenBuffers(1, &size_buffer);
    glBindBuffer(GL_ARRAY_BUFFER, size_buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(nan_point_sizes), nan_point_sizes, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glVertexAttribDivisor(1, 0);
    glEnableVertexAttribArray(1);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; in vec4 a1; void main(){gl_Position=a0; gl_PointSize=a1.x;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x == 2 && y == 1;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &size_buffer);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 nan-point-size draw completed with device readback." :
                     "Default OpenGL ES 3.1 nan-point-size draw passed protected submission.");
    return 0;
}






static int public_es31_point_max(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_point, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float point_positions[] = {0.25f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(point_positions, sizeof(point_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0; gl_PointSize=64.0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(1.0,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = true;
                assert(pixels[y][x][0] == (inside ? 255 : 0) && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 point-max draw completed with device readback." :
                     "Default OpenGL ES 3.1 point-max draw passed protected submission.");
    return 0;
}




static int submit_public_es31_pointcoord(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    public_texture_count = 1;
    public_texture_views[0] = ((const struct drm_opengpu_joint_texture_binding_v2 *)(uintptr_t)list->bindings)[0].binding.texels;
    return submit_public_textured_draw(request);
}

static int public_es31_pointcoord(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_pointcoord, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    static const float pointcoord_positions[] = {0.25f, -0.25f, 0.0f, 1.0f};
    const GLuint vertex = bind_gl_positions(pointcoord_positions, sizeof(pointcoord_positions), 0, 4);
    glViewport(0, 0, WIDTH, 4);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    assert(glGetError() == GL_NO_ERROR);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0; gl_PointSize=3.0;}",
        "#version 310 es\n precision highp float; uniform highp sampler2D tex;"
        "layout(location=0) out vec4 color;"
        "void main(){color=texture(tex,vec2(0.5,0.5))*vec4(gl_PointCoord.x*0.5,0.0,0.0,1.0);}", 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_POINTS, 0, 1);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLubyte pixels[4][WIDTH][4];
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x) {
                const bool inside = x >= 1 && x <= 3 && y <= 2;
                const unsigned red = inside ? (unsigned[]){0, 21, 64, 106}[x] : 0;
                assert(pixels[y][x][0] == red && !pixels[y][x][1] && !pixels[y][x][2] &&
                       pixels[y][x][3] == (inside ? 255 : 0));
            }
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 pointcoord draw completed with device readback." :
                     "Default OpenGL ES 3.1 pointcoord draw passed protected submission.");
    return 0;
}





static int submit_public_es31_runtime_gather(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *binding = &entries[0].binding;
    assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && !binding->unit &&
           binding->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8UI && binding->view.width == 2 &&
           binding->view.height == 2 && binding->view.level_count == 1 &&
           binding->view.wrap_s == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_EDGE &&
           binding->view.wrap_t == OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_EDGE && binding->texels.handle);
    public_texture_views[0] = binding->texels;
    public_texture_count = 1;
    return submit_public_textured_draw(request);
}

static int public_es31_runtime_gather(const char *graphics_profile, const char *compute_profile,
    const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_runtime_gather, false);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_EXT_gpu_shader5 "));

    const char *source =
        "#version 310 es\n #extension GL_EXT_gpu_shader5 : require\n"
        "precision highp float; precision highp int; precision highp usampler2D;"
        "uniform usampler2D gatherImage; uniform ivec2 runtimeOffset; layout(location=0) out vec4 color;"
        "void main(){uvec4 g=textureGatherOffset(gatherImage,vec2(0.5),runtimeOffset);"
        "const ivec2 offsets[4]=ivec2[4](ivec2(0),ivec2(1,0),ivec2(0,1),ivec2(-1,0));"
        "uvec4 o=textureGatherOffsets(gatherImage,vec2(0.5),offsets);"
        "color=vec4(g+o)*(1.0/255.0);}";

    GLuint framebuffer, texture;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, WIDTH, 1);
    glGenTextures(1, &texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte pixels[2][2][4] = {{{13, 0, 0, 255}, {19, 0, 0, 255}},
                                     {{27, 0, 0, 255}, {43, 0, 0, 255}}};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, 2, 2, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}", source, 1, NULL);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "gatherImage"), 0);
    glUniform2i(glGetUniformLocation(program, "runtimeOffset"), -1, 0);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        /* runtime gather (27,27,13,13) plus per-offset gather (13,19,27,13). */
        const GLubyte expected[] = {40, 46, 40, 26};
        GLubyte result[WIDTH][4];
        glReadPixels(0, 0, WIDTH, 1, GL_RGBA, GL_UNSIGNED_BYTE, result);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned x = 0; x < WIDTH; ++x)
            assert(!memcmp(result[x], expected, sizeof(expected)));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default OpenGL ES 3.1 runtime gather offsets completed with device readback." :
                     "Default OpenGL ES 3.1 runtime gather offsets passed protected submission.");
    return 0;
}
#endif
