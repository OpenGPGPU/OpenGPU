/* SPDX-License-Identifier: MIT */

static struct {
    uint64_t features, pending;
    uint32_t context, active;
    unsigned begins, ends;
    bool fail_end;
    struct {
        uint32_t target;
        bool ready;
        uint64_t result;
    } objects[4];
} visibility_fixture;

static int visibility_fixture_parameter(unsigned param, uint64_t *value)
{
    int ret = sample_preflight_parameter(param, value);
    if (!ret && param == OPENGPU_PARAM_DRIVER_FEATURES)
        *value |= visibility_fixture.features;
    return ret;
}

static int visibility_fixture_ioctl(unsigned long ioctl, void *argument)
{
    if (ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED) {
        struct drm_opengpu_submit_native_binned *request = argument;
        assert(request->context_id == visibility_fixture.context && request->plan_count == 1);
        const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
        const unsigned mode = frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE_WORD];
        assert(mode == 0 || mode == 2);
        if (visibility_fixture.active)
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

static int public_visibility_preflight(const char *path)
{
    assert(!getenv("MESA_GL_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE") &&
           !getenv("MESA_GLSL_VERSION_OVERRIDE") && !getenv("MESA_GLES_VERSION_OVERRIDE"));
    sample_preflight_load(path);
    native_parameter_query = visibility_fixture_parameter;
    visibility_fixture.features = OPENGPU_DRIVER_FEATURE_NATIVE_VISIBILITY_QUERY;
    struct pipe_screen *screen = sample_preflight_screen();
    assert(!screen->get_param(screen, PIPE_CAP_OCCLUSION_QUERY));
    screen->destroy(screen);
    visibility_fixture.features |= OPENGPU_DRIVER_FEATURE_NATIVE_COUNTED_VISIBILITY_QUERY;
    screen = sample_preflight_screen();
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_DEFAULT, .major = 1};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && strstr(extensions, "GL_ARB_occlusion_query ") &&
           strstr(extensions, "GL_ARB_occlusion_query2 "));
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
    const GLuint program = link_gl_program("attribute vec4 a0; void main(){gl_Position=a0;}",
        "void main(){gl_FragColor=vec4(0.25,0.5,0.75,1.0);}", 1, NULL);
    glUseProgram(program);
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(gl_positions), gl_positions, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, WIDTH, HEIGHT);
    glDisable(GL_DITHER);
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
    pipe->destroy_query(pipe, saturated);

    struct pipe_query *conservative = pipe->create_query(pipe, PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE, 0);
    assert(conservative && pipe->begin_query(pipe, conservative));
    visibility_fixture.pending = 2;
    assert(pipe->end_query(pipe, conservative));
    assert(pipe->get_query_result(pipe, conservative, true, &exact) && exact.b);
    pipe->destroy_query(pipe, conservative);

    glDeleteQueries(ARRAY_SIZE(queries), queries);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(ARRAY_SIZE(color), color);
    assert(st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    manager.destroy(&manager);
    screen->destroy(screen);
    for (unsigned h = 1; h < next_bo; h++)
        if (bos[h].native_owned)
            maybe_free(h);
    assert(!native_kernel_session_destroy(session));
    native_kernel_profile_destroy(profile);
    no_leaks();
    puts("Public OpenGL occlusion and Gallium query preflight: original 1x/4x draws, pause, saturation and error recovery passed with modeled query retirement.");
    return 0;
}
