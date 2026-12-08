/* SPDX-License-Identifier: MIT */

typedef void (GL_APIENTRYP gl_toggle_indexed_fn)(GLenum, GLuint);
typedef void (GL_APIENTRYP gl_color_mask_indexed_fn)(GLuint, GLboolean, GLboolean, GLboolean, GLboolean);
typedef GLboolean (GL_APIENTRYP gl_is_enabled_indexed_fn)(GLenum, GLuint);
typedef void (GL_APIENTRYP gl_blend_func_indexed_fn)(GLuint, GLenum, GLenum, GLenum, GLenum);
typedef void (GL_APIENTRYP gl_blend_equation_indexed_fn)(GLuint, GLenum, GLenum);

static unsigned indexed_blend_samples, indexed_blend_depth;
static unsigned indexed_blend_images[5];

static int submit_public_indexed_blend(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED);
    struct drm_opengpu_submit_native_binned *request = argument;
    const unsigned pass = sample_expected.submits;
    assert(pass < 2 && request->plan_count == 1 && request->version == OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION);
    const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
    assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE_WORD] ==
           (indexed_blend_samples == 4 ? 2 : indexed_blend_samples - 1));
    assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_DEPTH_FORMAT_WORD] == indexed_blend_depth);
    const unsigned masks[2][4] = {{15, 5, 10, 11}, {15, 5, 10, 13}};
    const unsigned control[2][4] = {
        {0x078002a9, 0x0295db97, 0x05000000, 0x05800000},
        {0x07800000, 0x0295db97, 0x05462223, 0x06800000},
    };
    const unsigned constants[2][4] = {
        {0x3e800000, 0x3f000000, 0x3f400000, 0x3f000000},
        {0x3f400000, 0x3e800000, 0x3e000000, 0x3f800000},
    };
    const unsigned channel_words[] = {
        OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_CHANNELMASK_WORD,
        OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS1_CHANNELMASK_WORD,
        OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS2_CHANNELMASK_WORD,
        OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS3_CHANNELMASK_WORD,
    };
    const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)request->states;
    assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_VERSION_WORD] == 2 &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_BLEND_VERSION_WORD] == 2 &&
           !state->words[OPENGPU_TYPED_FRAGMENT_STATE_BLEND_ENABLE_WORD] &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_DEPTHENABLE_WORD] &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_DEPTHWRITE_WORD] &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_STENCILENABLE_WORD]);
    for (unsigned slot = 0; slot < ARRAY_SIZE(channel_words); ++slot) {
        assert(frame->words[channel_words[slot]] == masks[pass][slot]);
        assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_BLEND_BUFFERS0_WORD + slot] == control[pass][slot]);
        assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_BLEND_CONSTANT0_WORD + slot] == constants[pass][slot]);
    }
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    unsigned found = 0;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        const unsigned slot = images[i].index;
        assert(slot < ARRAY_SIZE(indexed_blend_images) && !(found & (1u << slot)));
        assert(images[i].gem_handle && images[i].access == 3);
        if (pass)
            assert(indexed_blend_images[slot] == images[i].gem_handle);
        indexed_blend_images[slot] = images[i].gem_handle;
        found |= 1u << slot;
    }
    assert(found == 31 && !native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int wait_public_indexed_blend(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    if (!sample_expected.waits) {
        native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, 1,
            indexed_blend_images, ARRAY_SIZE(indexed_blend_images), true);
    } else {
        assert(sample_expected.waits == 1);
        native_sample_gl_continue_draw_live(session, sample_live_directory, &sample_live_plan, NULL, NULL,
            indexed_blend_images, ARRAY_SIZE(indexed_blend_images));
    }
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static void draw_public_indexed_blend(struct pipe_context *pipe, unsigned samples, bool float_depth)
{
    gl_toggle_indexed_fn enable = (gl_toggle_indexed_fn)_glapi_get_proc_address("glEnableIndexedEXT");
    gl_toggle_indexed_fn disable = (gl_toggle_indexed_fn)_glapi_get_proc_address("glDisableIndexedEXT");
    gl_color_mask_indexed_fn color_mask = (gl_color_mask_indexed_fn)_glapi_get_proc_address("glColorMaskIndexedEXT");
    gl_is_enabled_indexed_fn enabled = (gl_is_enabled_indexed_fn)_glapi_get_proc_address("glIsEnabledIndexedEXT");
    gl_blend_func_indexed_fn blend_func = (gl_blend_func_indexed_fn)_glapi_get_proc_address("glBlendFuncSeparateiARB");
    gl_blend_equation_indexed_fn equation =
        (gl_blend_equation_indexed_fn)_glapi_get_proc_address("glBlendEquationSeparateiARB");
    const gl_multisample_storage_fn storage =
        (gl_multisample_storage_fn)_glapi_get_proc_address("glRenderbufferStorageMultisampleEXT");
    assert(enable && disable && color_mask && enabled && blend_func && equation && storage);
    session = sample_preflight_open_session(opengpu_gallium_context_id(pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_public_indexed_blend;
    native_sync_wait = wait_public_indexed_blend;

    GLuint framebuffer, images[5], buffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLenum targets[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
    for (unsigned slot = 0; slot < ARRAY_SIZE(targets); ++slot) {
        images[slot] = new_sample_renderbuffer(storage, GL_RGBA8, samples, WIDTH, HEIGHT);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, targets[slot], GL_RENDERBUFFER, images[slot]);
    }
    images[4] = new_sample_renderbuffer(storage, float_depth ? GL_DEPTH32F_STENCIL8 : GL_DEPTH24_STENCIL8,
        samples, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, images[4]);
    glDrawBuffers(ARRAY_SIZE(targets), targets);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearColor(0.125f, 0.25f, 0.375f, 0.5f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 37, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glDisable(GL_DITHER);
    glViewport(0, 0, WIDTH, HEIGHT);
    const char *vertex = "attribute vec4 a0; void main(){gl_Position=a0;}";
    const char *fragments[] = {
        "void main(){gl_FragData[0]=vec4(0.5,0.25,0.75,0.5);gl_FragData[1]=vec4(0.25,0.75,0.5,0.25);"
        "gl_FragData[2]=vec4(0.5,0.75,0.125,1.0);gl_FragData[3]=vec4(0.75,0.125,0.5,1.0);}",
        "void main(){gl_FragData[0]=vec4(0.5,0.25,0.75,0.5);gl_FragData[1]=vec4(0.25,0.75,0.5,0.25);"
        "gl_FragData[2]=vec4(0.5,0.875,0.125,0.25);gl_FragData[3]=vec4(0.75,0.125,0.5,1.0);}",
    };
    GLuint programs[ARRAY_SIZE(fragments)];
    for (unsigned p = 0; p < ARRAY_SIZE(programs); ++p)
        programs[p] = link_gl_program(vertex, fragments[p], 1, NULL);
    glUseProgram(programs[0]);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(gl_positions), gl_positions, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(0);

    indexed_blend_samples = samples;
    indexed_blend_depth = float_depth ? 5 : 4;
    glBlendColor(0.25f, 0.5f, 0.75f, 0.5f);
    enable(GL_BLEND, 0);
    enable(GL_BLEND, 1);
    blend_func(0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    blend_func(1, GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR, GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
    equation(1, GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_SUBTRACT);
    color_mask(1, GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
    color_mask(2, GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
    color_mask(3, GL_TRUE, GL_TRUE, GL_FALSE, GL_TRUE);
    assert(enabled(GL_BLEND, 0) && enabled(GL_BLEND, 1) && !enabled(GL_BLEND, 2) && !enabled(GL_BLEND, 3));
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);

    glBlendColor(0.75f, 0.25f, 0.125f, 1.0f);
    disable(GL_BLEND, 0);
    enable(GL_BLEND, 2);
    equation(2, GL_MIN, GL_MAX);
    color_mask(3, GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
    assert(!enabled(GL_BLEND, 0) && enabled(GL_BLEND, 2) && glGetError() == GL_NO_ERROR);
    glUseProgram(programs[1]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 2 && sample_expected.waits == 2);

    if (sample_live_directory && samples == 1) {
        const GLubyte expected[][4] = {
            {128, 64, 191, 128}, {0, 64, 0, 128}, {32, 191, 96, 255}, {191, 32, 128, 255},
        };
        GLubyte pixels[WIDTH * HEIGHT][4];
        for (unsigned slot = 0; slot < ARRAY_SIZE(targets); ++slot) {
            glReadBuffer(targets[slot]);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            assert(glGetError() == GL_NO_ERROR);
            for (unsigned pixel = 0; pixel < ARRAY_SIZE(pixels); ++pixel)
                assert(!memcmp(pixels[pixel], expected[slot], sizeof(pixels[pixel])));
        }
    }
    glUseProgram(0);
    for (unsigned p = 0; p < ARRAY_SIZE(programs); ++p)
        glDeleteProgram(programs[p]);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(ARRAY_SIZE(images), images);
    assert(glGetError() == GL_NO_ERROR);
}

static int public_indexed_blend(const char *path, unsigned samples, const char *directory)
{
    assert((samples == 1 || samples == 2 || samples == 4) && !getenv("MESA_GL_VERSION_OVERRIDE") &&
           !getenv("MESA_GLSL_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE"));
    sample_preflight_load(path);
    struct pipe_screen *screen = sample_preflight_screen();
    assert(screen && opengpu_screen_sample_runtime(screen));
    struct pipe_opengpu_screen *gpu = opengpu_screen_gpu(screen);
    const bool indexed = pipe_opengpu_screen_native_indexed_blend(gpu);
    const bool float_depth = pipe_opengpu_screen_native_fp32_filtering(gpu);
    assert(!directory || indexed);
    sample_live_directory = directory;
    assert(!!screen->get_param(screen, PIPE_CAP_INDEP_BLEND_ENABLE) == indexed);
    assert(!!screen->get_param(screen, PIPE_CAP_INDEP_BLEND_FUNC) == indexed);
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_DEFAULT, .major = 1};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && !!strstr(extensions, "GL_EXT_draw_buffers2 ") == indexed &&
           !!strstr(extensions, "GL_ARB_draw_buffers_blend ") == indexed);
    if (indexed)
        draw_public_indexed_blend(context->pipe, samples, float_depth);
    assert(st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    manager.destroy(&manager);
    screen->destroy(screen);
    if (indexed) {
        for (unsigned h = 1; h < next_bo; ++h)
            if (bos[h].native_owned)
                maybe_free(h);
        assert(!native_kernel_session_destroy(session));
    }
    native_kernel_profile_destroy(profile);
    no_leaks();
    if (directory)
        printf("Default OpenGL %ux indexed blending with %s completed with device replay.\n",
            samples, float_depth ? "D32FS8" : "D24S8");
    else if (indexed)
        printf("Default OpenGL %ux indexed blending with %s passed original submission and modeled retirement.\n",
            samples, float_depth ? "D32FS8" : "D24S8");
    else
        puts("Default OpenGL without GDB1 withheld the indexed blend extensions.");
    return 0;
}
