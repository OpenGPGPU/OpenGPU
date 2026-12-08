/* SPDX-License-Identifier: MIT */

static const GLfloat public_border_float[4] = {0, 1, 1, 0};
static const GLuint public_border_uint[4] = {73, 11, 207, 199};
static struct drm_opengpu_compute_uniform_view public_border_views[2];
static unsigned public_border_color;

static int submit_public_border_textures(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == ARRAY_SIZE(public_border_views) &&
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
        public_border_views[i] = entry->texels;
    }
    assert(public_border_views[0].handle != public_border_views[1].handle &&
           entries[0].binding.view.format != entries[1].binding.view.format);
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        assert(!public_border_color && !images[i].index && images[i].access == 3);
        public_border_color = images[i].gem_handle;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(public_border_color && !native_kernel_syncobj_register(session, request->out_syncobj));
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

static int wait_public_border_textures(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    native_sample_gl_textures_live(session, sample_live_directory, public_border_views,
                                   ARRAY_SIZE(public_border_views));
    native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, 1,
                                 &public_border_color, 1, false);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static int public_border_textures(const char *path, const char *directory)
{
    assert(!getenv("MESA_GL_VERSION_OVERRIDE") && !getenv("MESA_GLES_VERSION_OVERRIDE") &&
           !getenv("MESA_GLSL_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE"));
    sample_preflight_load(path);
    sample_live_directory = directory;
    struct pipe_screen *screen = sample_preflight_screen();
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_OPENGL_ES2, .major = 2};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    assert(!strncmp((const char *)glGetString(GL_VERSION), "OpenGL ES 3.", 12));
    assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_EXT_texture_border_clamp "));
    const PFNGLTEXPARAMETERIUIVEXTPROC set_uint =
        (PFNGLTEXPARAMETERIUIVEXTPROC)_glapi_get_proc_address("glTexParameterIuivEXT");
    const PFNGLGETTEXPARAMETERIUIVEXTPROC get_uint =
        (PFNGLGETTEXPARAMETERIUIVEXTPROC)_glapi_get_proc_address("glGetTexParameterIuivEXT");
    assert(set_uint && get_uint);
    session = sample_preflight_open_session(opengpu_gallium_context_id(context->pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_public_border_textures;
    native_sync_wait = wait_public_border_textures;

    GLuint framebuffer, textures[2];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint buffer = bind_gl_triangle();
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
        GLubyte pixels[HEIGHT][WIDTH][4];
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned row = 0; row < HEIGHT; ++row)
            assert(!memcmp(pixels[row], expected, sizeof(expected)));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(ARRAY_SIZE(textures), textures);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    assert(glGetError() == GL_NO_ERROR && st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    close_sample_preflight_session();
    manager.destroy(&manager);
    screen->destroy(screen);
    native_kernel_profile_destroy(profile);
    no_leaks();
    puts(directory ? "Default OpenGL ES border textures completed with device readback." :
                     "Default OpenGL ES border textures passed original normalized and integer submission.");
    return 0;
}
