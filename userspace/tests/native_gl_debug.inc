struct public_debug_messages {
    unsigned count, driver_errors;
    GLuint id;
};

static void GLAPIENTRY public_debug_message(GLenum source, GLenum type, GLuint id, GLenum severity,
    GLsizei length, const GLchar *message, const void *data)
{
    struct public_debug_messages *seen = (void *)data;
    if (type == GL_DEBUG_TYPE_ERROR &&
        strstr(message, "opengpu: native sample submission or retirement failed")) {
        assert(source == GL_DEBUG_SOURCE_API && severity == GL_DEBUG_SEVERITY_MEDIUM);
        ++seen->driver_errors;
        return;
    }
    if (type != GL_DEBUG_TYPE_MARKER)
        return;
    assert(source == GL_DEBUG_SOURCE_APPLICATION && severity == GL_DEBUG_SEVERITY_NOTIFICATION);
    assert(length == 6 && !memcmp(message, "marker", length));
    ++seen->count;
    seen->id = id;
}

static unsigned public_debug_rejected_draws;

static int reject_public_debug_draw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && argument);
    ++public_debug_rejected_draws;
    errno = EIO;
    return -1;
}

static void public_debug_draw_errors(struct public_debug_messages *seen)
{
    const PFNGLDRAWARRAYSINSTANCEDPROC draw_instanced =
        (PFNGLDRAWARRAYSINSTANCEDPROC)_glapi_get_proc_address("glDrawArraysInstanced");
    assert(draw_instanced);
    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    const GLuint program = link_gl_program(
        "#version 300 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 300 es\n precision highp float; out vec4 color; void main(){color=vec4(1.0);}", 1, NULL);
    const GLuint vertices = bind_gl_triangle();
    glUseProgram(program);
    glViewport(0, 0, WIDTH, HEIGHT);
    draw_instanced(GL_TRIANGLES, 0, 3, 2);
    assert(public_debug_rejected_draws == 1 && seen->driver_errors == 1);
    glDisable(GL_DEBUG_OUTPUT);
    draw_instanced(GL_TRIANGLES, 0, 3, 2);
    assert(public_debug_rejected_draws == 2 && seen->driver_errors == 1 && glGetError() == GL_NO_ERROR);
    glEnable(GL_DEBUG_OUTPUT);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1, &vertices);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
}

static int public_debug_object_preflight(const char *path)
{
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, NULL, reject_public_debug_draw, false);
    assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_KHR_debug "));

    const PFNGLDEBUGMESSAGECALLBACKPROC callback =
        (PFNGLDEBUGMESSAGECALLBACKPROC)_glapi_get_proc_address("glDebugMessageCallbackKHR");
    const PFNGLDEBUGMESSAGECONTROLPROC control =
        (PFNGLDEBUGMESSAGECONTROLPROC)_glapi_get_proc_address("glDebugMessageControlKHR");
    const PFNGLDEBUGMESSAGEINSERTPROC insert =
        (PFNGLDEBUGMESSAGEINSERTPROC)_glapi_get_proc_address("glDebugMessageInsertKHR");
    const PFNGLPUSHDEBUGGROUPPROC push =
        (PFNGLPUSHDEBUGGROUPPROC)_glapi_get_proc_address("glPushDebugGroupKHR");
    const PFNGLPOPDEBUGGROUPPROC pop =
        (PFNGLPOPDEBUGGROUPPROC)_glapi_get_proc_address("glPopDebugGroupKHR");
    const PFNGLGETDEBUGMESSAGELOGPROC log =
        (PFNGLGETDEBUGMESSAGELOGPROC)_glapi_get_proc_address("glGetDebugMessageLogKHR");
    const PFNGLOBJECTLABELPROC label =
        (PFNGLOBJECTLABELPROC)_glapi_get_proc_address("glObjectLabelKHR");
    const PFNGLGETOBJECTLABELPROC read_label =
        (PFNGLGETOBJECTLABELPROC)_glapi_get_proc_address("glGetObjectLabelKHR");
    assert(callback && control && insert && push && pop && log && label && read_label);

    struct public_debug_messages seen = {0};
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    callback(public_debug_message, &seen);
    control(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
    const GLuint marker = 71;
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, marker,
           GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
    assert(seen.count == 1 && seen.id == marker);

    GLint depth;
    glGetIntegerv(GL_DEBUG_GROUP_STACK_DEPTH, &depth);
    assert(depth == 1);
    push(GL_DEBUG_SOURCE_APPLICATION, 72, -1, "local filter");
    glGetIntegerv(GL_DEBUG_GROUP_STACK_DEPTH, &depth);
    assert(depth == 2);
    control(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, GL_DONT_CARE, 1, &marker, GL_FALSE);
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, marker,
           GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
    assert(seen.count == 1);
    pop();
    glGetIntegerv(GL_DEBUG_GROUP_STACK_DEPTH, &depth);
    assert(depth == 1);
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, marker,
           GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
    assert(seen.count == 2 && seen.id == marker && glGetError() == GL_NO_ERROR);
    public_debug_draw_errors(&seen);
    callback(NULL, NULL);

    GLint capacity, queued;
    glGetIntegerv(GL_MAX_DEBUG_LOGGED_MESSAGES, &capacity);
    assert(capacity > 0);
    for (GLint i = 0; i < capacity + 2; ++i)
        insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, 100 + i,
               GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
    glGetIntegerv(GL_DEBUG_LOGGED_MESSAGES, &queued);
    assert(queued == capacity);
    char message[7];
    assert(!log(1, sizeof(message) - 1, NULL, NULL, NULL, NULL, NULL, message));
    GLuint id;
    GLsizei bytes;
    assert(log(1, sizeof(message), NULL, NULL, &id, NULL, &bytes, message) == 1);
    assert(id == 100 && bytes == sizeof(message) && !strcmp(message, "marker"));
    for (GLint i = 1; i < capacity; ++i) {
        assert(log(1, sizeof(message), NULL, NULL, &id, NULL, &bytes, message) == 1);
        assert(id == (GLuint)(100 + i) && bytes == sizeof(message) && !strcmp(message, "marker"));
    }
    glGetIntegerv(GL_DEBUG_LOGGED_MESSAGES, &queued);
    assert(!queued);
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, 99,
           GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
    assert(log(1, sizeof(message), NULL, NULL, &id, NULL, &bytes, message) == 1 && id == 99);
    glDisable(GL_DEBUG_OUTPUT);

    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    const float vertices[4] = {0, 0, 0, 1};
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    label(GL_BUFFER, buffer, -1, "vertices");
    char object_name[16];
    read_label(GL_BUFFER, buffer, sizeof(object_name), &bytes, object_name);
    assert(bytes == 8 && !strcmp(object_name, "vertices"));
    read_label(GL_BUFFER, buffer, 5, &bytes, object_name);
    assert(bytes == 4 && !strcmp(object_name, "vert"));
    label(GL_BUFFER, buffer, 0, NULL);
    read_label(GL_BUFFER, buffer, sizeof(object_name), &bytes, object_name);
    assert(!bytes && !object_name[0] && glGetError() == GL_NO_ERROR);
    glDeleteBuffers(1, &buffer);
    read_label(GL_BUFFER, buffer, sizeof(object_name), &bytes, object_name);
    assert(glGetError() == GL_INVALID_VALUE);

    close_public_texture_context(&manager, context);
    puts("Default OpenGL ES KHR_debug driver callback, scoped filters, bounded log and buffer labels: PASS");
    return 0;
}

#include "opengpu_compute_host_fixture.h"

static struct compute_host_session *reset_host;
static uint32_t reset_target, reset_host_context;
static uint32_t reset_peer_id, reset_peer_host;
static unsigned reset_queries, reset_peer_queries;
static uint32_t reset_private_id, reset_private_host, reset_dispatch_owner;

static bool omit_vertex_bounds;
static unsigned reset_support_interrupts;

static int public_reset_parameter(unsigned param, uint64_t *value)
{
    if (omit_vertex_bounds && param == OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS)
        return -EINVAL;
    if (param == OPENGPU_PARAM_CONTEXT_RESET_SUPPORT) {
        if (reset_support_interrupts) {
            --reset_support_interrupts;
            return -EINTR;
        }
        return reset_host ? compute_host_query(reset_host, param, value) : -EINVAL;
    }
    const int result = sample_preflight_parameter(param, value);
    if (!result && param == OPENGPU_PARAM_CAPABILITIES)
        *value |= OPENGPU_CAP_UNIFIED_RESET;
    return result;
}

static int public_reset_ioctl(unsigned long request, void *argument)
{
    if (request == DRM_IOCTL_OPENGPU_COMPUTE_STORAGE) {
        const struct drm_opengpu_compute_storage *command = argument;
        assert(reset_private_host && !reset_private_id);
        reset_private_id = command->launch.context_id;
        assert(reset_private_id && reset_private_id != reset_target && contexts[reset_private_id].live);
        compute_host_notify_reset(reset_host, reset_dispatch_owner);
        errno = ECANCELED;
        return -1;
    }
    struct drm_opengpu_context_reset *reset = argument;
    const bool peer = reset_peer_id && reset->context_id == reset_peer_id;
    assert(request == DRM_IOCTL_OPENGPU_CONTEXT_RESET && reset_host &&
           (peer || reset->context_id == reset_target || (reset_private_id && reset->context_id == reset_private_id)) &&
           !reset->status);
    struct drm_opengpu_context_reset host_request = {
        .context_id = peer ? reset_peer_host : reset->context_id == reset_target ? reset_host_context : reset_private_host,
    };
    const int error = compute_host_reset_ioctl(reset_host, &host_request);
    if (error) {
        errno = -error;
        return -1;
    }
    reset->status = host_request.status;
    if (peer)
        ++reset_peer_queries;
    else
        ++reset_queries;
    return 0;
}

static void public_gles_bounded_readback(void)
{
    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLuint color = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    public_bounded_pixel_read(true);
    public_bounded_uniform_read(true);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    assert(glGetError() == GL_NO_ERROR);
}

#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
static int omit_image_dimensions(unsigned param, uint64_t *value)
{
    return param == OPENGPU_PARAM_IMAGE_DIMENSIONS ? -EINVAL : sample_preflight_parameter(param, value);
}

static int (*original_screen_param)(struct pipe_screen *, enum pipe_cap);
static enum pipe_cap limited_es32_cap;

static int limited_es32_value;

static int limit_es32_cap(struct pipe_screen *screen, enum pipe_cap param)
{
    return param == limited_es32_cap ? limited_es32_value : original_screen_param(screen, param);
}

static int (*original_shader_param)(struct pipe_screen *, enum pipe_shader_type, enum pipe_shader_cap);
static enum pipe_shader_type limited_stage;
static const struct {
    enum pipe_shader_cap cap;
    int minimum;
} es32_limits[] = {
    {PIPE_SHADER_CAP_MAX_SHADER_BUFFERS, 4},
    {PIPE_SHADER_CAP_MAX_SHADER_IMAGES, 4},
    {PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTERS, 8},
    {PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTER_BUFFERS, 1},
};
static unsigned limited_resource;
static const struct {
    enum pipe_shader_cap cap;
    int value;
} reduced_joint_caps[] = {
    {PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS, 15},
    {PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS, 15},
    {PIPE_SHADER_CAP_MAX_INPUTS, 15},
    {PIPE_SHADER_CAP_MAX_OUTPUTS, 15},
    {PIPE_SHADER_CAP_MAX_CONST_BUFFER0_SIZE, 4092},
    {PIPE_SHADER_CAP_MAX_INSTRUCTIONS, 0},
    {PIPE_SHADER_CAP_MAX_CONST_BUFFERS, 0},
    {PIPE_SHADER_CAP_SUPPORTED_IRS, 0},
    /* Slot zero holds default uniforms, leaving only eleven UBOs. */
    {PIPE_SHADER_CAP_MAX_CONST_BUFFERS, 12},
    {PIPE_SHADER_CAP_SUPPORTED_IRS, 1 << PIPE_SHADER_IR_TGSI},
};
static unsigned joint_limit;

static int reduce_es32_limit(struct pipe_screen *screen, enum pipe_shader_type stage, enum pipe_shader_cap cap)
{
    if (stage == limited_stage) {
        if (stage == PIPE_SHADER_GEOMETRY || stage == PIPE_SHADER_TESS_CTRL || stage == PIPE_SHADER_TESS_EVAL)
            return cap == reduced_joint_caps[joint_limit].cap ? reduced_joint_caps[joint_limit].value
                                                             : original_shader_param(screen, stage, cap);
        for (unsigned i = 0; i < ARRAY_SIZE(es32_limits); ++i) {
            if (cap != es32_limits[i].cap)
                continue;
            if (limited_resource == ARRAY_SIZE(es32_limits))
                return 0;
            if (limited_resource == i)
                return es32_limits[i].minimum - 1;
        }
    }
    return original_shader_param(screen, stage, cap);
}

static void require_version_rejection(struct st_manager *manager, const struct st_context_attribs *request)
{
    const struct gl_context *current = _mesa_get_current_context();
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    assert(!st_api_create_context(manager, request, &error, NULL) && error == ST_CONTEXT_ERROR_BAD_VERSION);
    assert(_mesa_get_current_context() == current);
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 2);
}

static enum pipe_shader_cap base_cap;
static int base_limit;

static int reduce_base_limit(struct pipe_screen *screen, enum pipe_shader_type stage, enum pipe_shader_cap cap)
{
    return stage == limited_stage && cap == base_cap ? base_limit : original_shader_param(screen, stage, cap);
}

static void require_base_rejection(struct st_manager *manager, const struct st_context_attribs *request)
{
    struct st_context_attribs attrs = *request;
    attrs.minor = 1;
    assert(!unsetenv("OPENGPU_ES32_VERSION"));
    require_version_rejection(manager, &attrs);
    require_version_rejection(manager, request);
}

static int (*original_compute_param)(struct pipe_screen *, enum pipe_shader_ir, enum pipe_compute_cap, void *);
static enum pipe_shader_ir limited_ir;
static const struct {
    enum pipe_compute_cap cap;
    unsigned axis;
    uint64_t minimum;
} compute_limits[] = {
    {PIPE_COMPUTE_CAP_GRID_DIMENSION, 0, 3},
    {PIPE_COMPUTE_CAP_MAX_GRID_SIZE, 0, 65535},
    {PIPE_COMPUTE_CAP_MAX_GRID_SIZE, 1, 65535},
    {PIPE_COMPUTE_CAP_MAX_GRID_SIZE, 2, 65535},
    {PIPE_COMPUTE_CAP_MAX_BLOCK_SIZE, 0, 128},
    {PIPE_COMPUTE_CAP_MAX_BLOCK_SIZE, 1, 128},
    {PIPE_COMPUTE_CAP_MAX_BLOCK_SIZE, 2, 64},
    {PIPE_COMPUTE_CAP_MAX_THREADS_PER_BLOCK, 0, 128},
    {PIPE_COMPUTE_CAP_MAX_LOCAL_SIZE, 0, 16384},
};
static unsigned compute_limit;
static bool short_compute_reply;

static int reduce_compute_limit(struct pipe_screen *screen, enum pipe_shader_ir ir,
                                enum pipe_compute_cap cap, void *result)
{
    int bytes = original_compute_param(screen, ir, cap, result);
    if (!result)
        return bytes;
    const bool exact = compute_limit == ARRAY_SIZE(compute_limits);
    for (unsigned i = 0; i < ARRAY_SIZE(compute_limits); ++i) {
        if (cap != compute_limits[i].cap || (!exact && (ir != limited_ir || i != compute_limit)))
            continue;
        unsigned axis = compute_limits[i].axis;
        assert(bytes >= (int)((axis + 1) * sizeof(uint64_t)));
        uint64_t *values = result;
        assert(values[axis] >= compute_limits[i].minimum);
        /* Keep the destination intact so a caller that ignores the byte
         * count still sees the full native limits. */
        if (short_compute_reply)
            return bytes - 1;
        values[axis] = exact ? compute_limits[i].minimum : compute_limits[i].minimum - 1;
    }
    return bytes;
}

/* Check compiler and linker admission against the limits of this context. */
static void check_local_size_admission(unsigned minor, unsigned max_z)
{
    const unsigned sizes[][3] = {
        {128, 1, 1}, {1, 128, 1}, {1, 1, max_z}, {4, 4, 8},
        {129, 1, 1}, {1, 129, 1}, {1, 1, max_z + 1}, {3, 43, 1},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(sizes); ++i) {
        char source[256];
        const int n = snprintf(source, sizeof(source),
            "#version 3%u0 es\nlayout(local_size_x=%u,local_size_y=%u,local_size_z=%u) in;"
            "void main(){}", minor, sizes[i][0], sizes[i][1], sizes[i][2]);
        assert(n > 0 && (size_t)n < sizeof(source));
        const GLchar *text = source;
        GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
        glShaderSource(shader, 1, &text, NULL);
        glCompileShader(shader);
        GLint compiled = 0, linked = 0;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        if (compiled) {
            GLuint program = glCreateProgram();
            glAttachShader(program, shader);
            glLinkProgram(program);
            glGetProgramiv(program, GL_LINK_STATUS, &linked);
            if (linked) {
                GLint actual[3];
                glGetProgramiv(program, GL_COMPUTE_WORK_GROUP_SIZE, actual);
                for (unsigned axis = 0; axis < 3; ++axis)
                    assert(actual[axis] == (GLint)sizes[i][axis]);
            }
            glDeleteProgram(program);
        }
        glDeleteShader(shader);
        assert(glGetError() == GL_NO_ERROR && !!linked == (i < 4));
    }
}

static void check_compute_limits(struct st_manager *manager, const struct st_context_attribs *request,
                                 struct st_context_iface *original)
{
    struct pipe_screen *screen = manager->screen;
    const enum pipe_shader_ir paths[] = {PIPE_SHADER_IR_TGSI, PIPE_SHADER_IR_NIR};
    original_compute_param = screen->get_compute_param;
    screen->get_compute_param = reduce_compute_limit;
    for (unsigned i = 0; i < ARRAY_SIZE(paths); ++i) {
        limited_ir = paths[i];
        for (compute_limit = 0; compute_limit < ARRAY_SIZE(compute_limits); ++compute_limit) {
            require_base_rejection(manager, request);
            /* One short reply per capability, independent of vector length. */
            if (!compute_limits[compute_limit].axis) {
                short_compute_reply = true;
                require_base_rejection(manager, request);
                short_compute_reply = false;
            }
        }
    }
    /* At the exact minima, both versions must expose all three axes. */
    for (unsigned minor = 1; minor <= 2; ++minor) {
        struct st_context_attribs attrs = *request;
        attrs.minor = minor;
        native_parameter_query = minor == 1 ? omit_image_dimensions : sample_preflight_parameter;
        enum st_context_error error = ST_CONTEXT_SUCCESS;
        struct st_context_iface *ctx = st_api_create_context(manager, &attrs, &error, NULL);
        assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
        gl_require_integer(GL_MINOR_VERSION, minor);
        gl_require_integer(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, 128);
        gl_require_integer(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, 16384);
        check_local_size_admission(minor, 64);
        for (GLuint axis = 0; axis < 3; ++axis) {
            GLint count = 0, size = 0;
            glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, axis, &count);
            glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, axis, &size);
            assert(glGetError() == GL_NO_ERROR && count == 65535 && size == (axis == 2 ? 64 : 128));
        }
        assert(st_api_make_current(original, NULL, NULL));
        ctx->destroy(ctx);
    }
    screen->get_compute_param = original_compute_param;
    original_compute_param = NULL;
}

static void check_base_texture_limits(struct st_manager *manager, const struct st_context_attribs *request,
                                      struct st_context_iface *original)
{
    const enum pipe_shader_type stages[] = {PIPE_SHADER_VERTEX, PIPE_SHADER_FRAGMENT, PIPE_SHADER_COMPUTE};
    const enum pipe_shader_cap caps[] = {PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS, PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS};
    struct pipe_screen *screen = manager->screen;
    original_shader_param = screen->get_shader_param;
    screen->get_shader_param = reduce_base_limit;
    for (unsigned i = 0; i < ARRAY_SIZE(stages); ++i) {
        limited_stage = stages[i];
        for (unsigned j = 0; j < ARRAY_SIZE(caps); ++j) {
            base_cap = caps[j];
            assert(original_shader_param(screen, limited_stage, base_cap) ==
                   (limited_stage == PIPE_SHADER_COMPUTE ? 32 : 16));
            struct st_context_attribs attrs = *request;
            for (unsigned minor = 1; minor <= 2; ++minor) {
                attrs.minor = minor;
                native_parameter_query = minor == 1 ? omit_image_dimensions : sample_preflight_parameter;
                base_limit = 15;
                require_version_rejection(manager, &attrs);
                if (limited_stage != PIPE_SHADER_COMPUTE)
                    continue;
                base_limit = 16;
                enum st_context_error error = ST_CONTEXT_SUCCESS;
                struct st_context_iface *ctx = st_api_create_context(manager, &attrs, &error, NULL);
                assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
                gl_require_integer(GL_MAJOR_VERSION, 3);
                gl_require_integer(GL_MINOR_VERSION, minor);
                gl_require_integer(GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS, 16);
                gl_require_integer(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, 96);
                assert(st_api_make_current(original, NULL, NULL));
                ctx->destroy(ctx);
                gl_require_integer(GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS, 32);
                gl_require_integer(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, 112);
            }
        }
    }
    screen->get_shader_param = original_shader_param;
    original_shader_param = NULL;
}

struct es_extension_list {
    const char *names;
    GLint count;
};

static struct es_extension_list es_extension_list(void)
{
    struct es_extension_list list = {.names = (const char *)glGetString(GL_EXTENSIONS)};
    glGetIntegerv(GL_NUM_EXTENSIONS, &list.count);
    assert(list.names && list.count > 0 && glGetError() == GL_NO_ERROR);
    return list;
}

static void require_es_extension(const char *list, const char *name, bool expected)
{
    const size_t n = strlen(name);
    const char *p = list;
    while ((p = strstr(p, name))) {
        if ((p == list || p[-1] == ' ') && (!p[n] || p[n] == ' '))
            break;
        p += n;
    }
    if (!!p != expected)
        fprintf(stderr, "%s should be %s\n", name, expected ? "present" : "absent");
    assert(!!p == expected);
}

/* The string is sorted by year. The indexed API uses Mesa's table order. */
static void check_extension_lists(struct es_extension_list current, const struct es_extension_list *full)
{
    const PFNGLGETSTRINGIPROC get_string = (PFNGLGETSTRINGIPROC)_glapi_get_proc_address("glGetStringi");
    const char *list = current.names;
    const GLint count = current.count;
    assert(get_string);
    const char **names = calloc(count, sizeof(*names));
    assert(names);
    for (GLint i = 0; i < count; ++i) {
        names[i] = (const char *)get_string(GL_EXTENSIONS, i);
        assert(names[i] && !strncmp(names[i], "GL_", 3) && !strchr(names[i], ' '));
        if (full)
            require_es_extension(full->names, names[i], true);
        for (GLint j = 0; j < i; ++j)
            assert(strcmp(names[i], names[j]));
    }
    assert(glGetError() == GL_NO_ERROR);
    assert(!get_string(GL_EXTENSIONS, count) && glGetError() == GL_INVALID_VALUE);
    GLint matched = 0;
    while (*list) {
        const size_t n = strcspn(list, " ");
        GLint i = 0;
        while (i < count && (!names[i] || strlen(names[i]) != n || memcmp(names[i], list, n)))
            ++i;
        assert(i < count);
        names[i] = NULL;
        ++matched;
        list += n;
        list += strspn(list, " ");
    }
    assert(matched == count);
    free(names);
}

enum es_missing_feature {
    ES_FULL, ES_INDEXED_BLEND, ES_COPY, ES_RESET, ES_ADVANCED_BLEND, ES_SAMPLES,
    ES_CUBE_ARRAY, ES_BUFFER_TEXTURE, ES_FRAGMENT_STORAGE, ES_GEOMETRY, ES_TESSELLATION,
};

static void check_extension_program(const char *extension, const char *body, bool supported)
{
    char source[384];
    int n = snprintf(source, sizeof(source),
        "#version 310 es\n#extension %s : require\n"
        "layout(local_size_x=1) in;"
        "layout(std430,binding=0) buffer Result {highp uint word;};%s", extension, body);
    assert(n > 0 && (size_t)n < sizeof(source));
    GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
    const GLchar *text = source;
    glShaderSource(shader, 1, &text, NULL);
    glCompileShader(shader);
    GLint compiled = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        char log[1024];
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        if (supported)
            fprintf(stderr, "%s\n", log);
        assert(!supported && strstr(log, extension));
    } else {
        assert(supported);
        GLuint program = glCreateProgram();
        glAttachShader(program, shader);
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        assert(linked);
        glDeleteProgram(program);
    }
    glDeleteShader(shader);
    assert(glGetError() == GL_NO_ERROR);
}

static void check_es_stage(GLenum type, bool present)
{
    const GLuint shader = glCreateShader(type);
    if (present) {
        assert(shader && glGetError() == GL_NO_ERROR);
        glDeleteShader(shader);
    } else {
        assert(!shader && glGetError() == GL_INVALID_ENUM);
    }
}

static void check_es_extensions(enum es_missing_feature missing, const struct es_extension_list *full)
{
    /* All 20 Android pack dependencies and the related ES entry points.
     * Only one capability is reduced per context. */
    static const char *const common[] = {
        "GL_KHR_debug", "GL_KHR_texture_compression_astc_ldr", "GL_OES_shader_image_atomic",
        "GL_OES_texture_stencil8", "GL_OES_texture_storage_multisample_2d_array",
        "GL_EXT_texture_sRGB_decode", "GL_EXT_separate_shader_objects",
        "GL_EXT_gpu_shader5", "GL_OES_gpu_shader5",
        "GL_EXT_primitive_bounding_box", "GL_OES_primitive_bounding_box",
        "GL_EXT_shader_io_blocks", "GL_OES_shader_io_blocks",
        "GL_EXT_texture_border_clamp", "GL_OES_texture_border_clamp",
        "GL_EXT_draw_elements_base_vertex", "GL_OES_draw_elements_base_vertex",
    };
    static const struct {
        const char *name;
        enum es_missing_feature feature;
    } optional[] = {
        {"GL_EXT_copy_image", ES_COPY}, {"GL_OES_copy_image", ES_COPY},
        {"GL_EXT_draw_buffers_indexed", ES_INDEXED_BLEND}, {"GL_OES_draw_buffers_indexed", ES_INDEXED_BLEND},
        {"GL_EXT_geometry_shader", ES_GEOMETRY}, {"GL_OES_geometry_shader", ES_GEOMETRY},
        {"GL_EXT_geometry_point_size", ES_GEOMETRY}, {"GL_OES_geometry_point_size", ES_GEOMETRY},
        {"GL_EXT_tessellation_shader", ES_TESSELLATION}, {"GL_OES_tessellation_shader", ES_TESSELLATION},
        {"GL_EXT_tessellation_point_size", ES_TESSELLATION}, {"GL_OES_tessellation_point_size", ES_TESSELLATION},
        {"GL_EXT_texture_buffer", ES_BUFFER_TEXTURE}, {"GL_OES_texture_buffer", ES_BUFFER_TEXTURE},
        {"GL_EXT_texture_cube_map_array", ES_CUBE_ARRAY}, {"GL_OES_texture_cube_map_array", ES_CUBE_ARRAY},
        {"GL_OES_sample_shading", ES_SAMPLES}, {"GL_OES_sample_variables", ES_SAMPLES},
        {"GL_OES_shader_multisample_interpolation", ES_SAMPLES},
        {"GL_KHR_blend_equation_advanced", ES_ADVANCED_BLEND},
        {"GL_KHR_robustness", ES_RESET}, {"GL_EXT_robustness", ES_RESET},
    };
    const struct es_extension_list current = es_extension_list();
    check_extension_lists(current, full);
    for (unsigned i = 0; i < ARRAY_SIZE(common); ++i)
        require_es_extension(current.names, common[i], true);
    const bool pack = missing == ES_FULL || missing == ES_RESET;
    GLint removed = !pack;
    for (unsigned i = 0; i < ARRAY_SIZE(optional); ++i) {
        const enum es_missing_feature feature = optional[i].feature;
        const bool needs_geometry = feature == ES_CUBE_ARRAY || feature == ES_TESSELLATION;
        const bool present = missing != feature && !(needs_geometry && missing == ES_GEOMETRY);
        require_es_extension(current.names, optional[i].name, present);
        removed += !present;
    }
    require_es_extension(current.names, "GL_KHR_robust_buffer_access_behavior", false);
    require_es_extension(current.names, "GL_ANDROID_extension_pack_es31a", pack);
    /* A subset of the original list with exactly these omissions leaves
     * every unrelated extension intact, independent of table ordering. */
    if (full)
        assert(current.count + removed == full->count);
    const char *buffer = "uniform highp usamplerBuffer src;void main(){word=texelFetch(src,0).x;}";
    check_extension_program("GL_ANDROID_extension_pack_es31a", buffer, pack);
    if (missing == ES_FULL || missing == ES_BUFFER_TEXTURE) {
        check_extension_program("GL_OES_texture_buffer", buffer, missing == ES_FULL);
        check_extension_program("GL_EXT_texture_buffer", buffer, missing == ES_FULL);
    }
    if (missing == ES_FULL || missing == ES_GEOMETRY || missing == ES_TESSELLATION || missing == ES_CUBE_ARRAY) {
        const bool geometry = missing != ES_GEOMETRY;
        const bool tess = geometry && missing != ES_TESSELLATION;
        const bool cubes = geometry && missing != ES_CUBE_ARRAY;
        check_es_stage(GL_GEOMETRY_SHADER, geometry);
        check_es_stage(GL_TESS_CONTROL_SHADER, tess);
        check_es_stage(GL_TESS_EVALUATION_SHADER, tess);
        const char *cube = "uniform highp usamplerCubeArray src;void main(){word=uint(textureSize(src,0).z);}";
        check_extension_program("GL_OES_texture_cube_map_array", cube, cubes);
        check_extension_program("GL_EXT_texture_cube_map_array", cube, cubes);
        GLint binding = -1;
        glGetIntegerv(GL_TEXTURE_BINDING_CUBE_MAP_ARRAY_OES, &binding);
        assert(glGetError() == (cubes ? GL_NO_ERROR : GL_INVALID_ENUM) && binding == (cubes ? 0 : -1));
    }
    if (missing == ES_BUFFER_TEXTURE) {
        GLint value = -1;
        glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE_OES, &value);
        assert(glGetError() == GL_INVALID_ENUM && value == -1);
        glGetIntegerv(GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT_OES, &value);
        assert(glGetError() == GL_INVALID_ENUM && value == -1);
    }
    if (missing == ES_INDEXED_BLEND) {
        GLint value[4] = {-1, -1, -1, -1};
        glGetIntegeri_v(GL_COLOR_WRITEMASK, 0, value);
        assert(glGetError() == GL_INVALID_ENUM && value[0] == -1 && value[3] == -1);
        glGetIntegeri_v(GL_BLEND_SRC_RGB, 0, value);
        assert(glGetError() == GL_INVALID_ENUM && value[0] == -1);
    }
}

static int minimum_buffer_texture(struct pipe_screen *screen, enum pipe_cap cap)
{
    if (cap == PIPE_CAP_MAX_TEXEL_BUFFER_ELEMENTS_UINT)
        return 65536;
    if (cap == PIPE_CAP_TEXTURE_BUFFER_OFFSET_ALIGNMENT)
        return 256;
    return original_screen_param(screen, cap);
}

static void check_buffer_texture_minima(struct st_manager *manager, struct st_context_iface *original)
{
    const struct es_extension_list full = es_extension_list();
    struct pipe_screen *screen = manager->screen;
    screen->get_param = minimum_buffer_texture;
    const struct st_context_attribs automatic = {.profile = ST_PROFILE_OPENGL_ES2, .major = 2};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *ctx = st_api_create_context(manager, &automatic, &error, NULL);
    assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
    gl_require_integer(GL_MINOR_VERSION, 2);
    gl_require_integer(GL_MAX_TEXTURE_BUFFER_SIZE_OES, 65536);
    gl_require_integer(GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT_OES, 256);
    check_es_extensions(ES_FULL, &full);
    const PFNGLTEXBUFFERRANGEOESPROC range =
        (PFNGLTEXBUFFERRANGEOESPROC)_glapi_get_proc_address("glTexBufferRangeOES");
    const PFNGLTEXBUFFERRANGEEXTPROC ext =
        (PFNGLTEXBUFFERRANGEEXTPROC)_glapi_get_proc_address("glTexBufferRangeEXT");
    assert(range && ext);
    GLuint texture, buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_TEXTURE_BUFFER_OES, buffer);
    glBufferData(GL_TEXTURE_BUFFER_OES, 256 + 65536 * 4, NULL, GL_STATIC_DRAW);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_BUFFER_OES, texture);
    range(GL_TEXTURE_BUFFER_OES, GL_R32UI, buffer, 256, 65536 * 4);
    assert(glGetError() == GL_NO_ERROR);
    ext(GL_TEXTURE_BUFFER_EXT, GL_R32UI, buffer, 252, 4);
    assert(glGetError() == GL_INVALID_VALUE);
    GLint offset = -1, size = -1;
    glGetTexLevelParameteriv(GL_TEXTURE_BUFFER_OES, 0, GL_TEXTURE_BUFFER_OFFSET_OES, &offset);
    glGetTexLevelParameteriv(GL_TEXTURE_BUFFER_OES, 0, GL_TEXTURE_BUFFER_SIZE_OES, &size);
    assert(glGetError() == GL_NO_ERROR && offset == 256 && size == 65536 * 4);
    ext(GL_TEXTURE_BUFFER_EXT, GL_R32UI, buffer, 512, 4);
    glGetTexLevelParameteriv(GL_TEXTURE_BUFFER_EXT, 0, GL_TEXTURE_BUFFER_OFFSET_EXT, &offset);
    glGetTexLevelParameteriv(GL_TEXTURE_BUFFER_EXT, 0, GL_TEXTURE_BUFFER_SIZE_EXT, &size);
    assert(glGetError() == GL_NO_ERROR && offset == 512 && size == 4);
    glDeleteTextures(1, &texture);
    glDeleteBuffers(1, &buffer);
    assert(st_api_make_current(original, NULL, NULL));
    ctx->destroy(ctx);
    screen->get_param = original_screen_param;
    gl_require_integer(GL_MAX_TEXTURE_BUFFER_SIZE_OES, OPENGPU_TEXTURE_BUFFER_MAX_TEXELS);
    gl_require_integer(GL_TEXTURE_BUFFER_OFFSET_ALIGNMENT_OES, 4);
}

static void check_texture_fallback(struct st_manager *manager, const struct st_context_attribs *request,
                                   struct st_context_iface *original)
{
    const struct es_extension_list full = es_extension_list();
    struct st_context_attribs attrs = *request;
    attrs.minor = 1;
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *ctx = st_api_create_context(manager, &attrs, &error, NULL);
    assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    gl_require_integer(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, 111);
    check_es_extensions(limited_stage == PIPE_SHADER_GEOMETRY ? ES_GEOMETRY : ES_TESSELLATION, &full);
    assert(st_api_make_current(original, NULL, NULL));
    ctx->destroy(ctx);
    gl_require_integer(GL_MINOR_VERSION, 2);
    gl_require_integer(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, 112);
}

static void check_automatic_es31_fallback(struct st_manager *manager, struct st_context_iface *original,
                                          enum es_missing_feature missing)
{
    const struct es_extension_list full = es_extension_list();
    assert(!getenv("OPENGPU_ES32_VERSION"));
    const struct st_context_attribs automatic = {.profile = ST_PROFILE_OPENGL_ES2, .major = 2};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *ctx = st_api_create_context(manager, &automatic, &error, NULL);
    assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    gl_require_integer(GL_MAX_COMPUTE_IMAGE_UNIFORMS, 4);
    check_es_extensions(missing, &full);
    unsigned major, minor;
    assert(sscanf((const char *)glGetString(GL_SHADING_LANGUAGE_VERSION), "OpenGL ES GLSL ES %u.%u",
                  &major, &minor) == 2 && major == 3 && minor == 10);
    assert(st_api_make_current(original, NULL, NULL));
    ctx->destroy(ctx);
    gl_require_integer(GL_MINOR_VERSION, 2);
}

/* Keep the first context current across failed requests. Each negative
 * case removes just one discovery result from the same combined screen. */
static void check_es32_discovery(struct st_manager *manager, const struct st_context_attribs *request,
                                 struct st_context_iface *original)
{
    const struct es_extension_list full = es_extension_list();
    static const struct {
        enum pipe_cap cap;
        int value;
        enum es_missing_feature missing;
    } required[] = {
        {PIPE_CAP_INDEP_BLEND_ENABLE, 0, ES_INDEXED_BLEND},
        {PIPE_CAP_INDEP_BLEND_FUNC, 0, ES_INDEXED_BLEND},
        {PIPE_CAP_COPY_BETWEEN_COMPRESSED_AND_PLAIN_FORMATS, 0, ES_COPY},
        {PIPE_CAP_DEVICE_RESET_STATUS_QUERY, 0, ES_RESET},
        {PIPE_CAP_BLEND_EQUATION_ADVANCED, 0, ES_ADVANCED_BLEND},
        {PIPE_CAP_SAMPLE_SHADING, 0, ES_SAMPLES},
        {PIPE_CAP_CUBE_MAP_ARRAY, 0, ES_CUBE_ARRAY},
        {PIPE_CAP_TEXTURE_BUFFER_OBJECTS, 0, ES_BUFFER_TEXTURE},
        {PIPE_CAP_MAX_TEXEL_BUFFER_ELEMENTS_UINT, 65535, ES_BUFFER_TEXTURE},
        {PIPE_CAP_TEXTURE_BUFFER_OFFSET_ALIGNMENT, 0, ES_BUFFER_TEXTURE},
        {PIPE_CAP_TEXTURE_BUFFER_OFFSET_ALIGNMENT, 512, ES_BUFFER_TEXTURE},
    };
    struct pipe_screen *screen = manager->screen;
    original_screen_param = screen->get_param;
    check_buffer_texture_minima(manager, original);
    for (unsigned i = 0; i < ARRAY_SIZE(required); ++i) {
        limited_es32_cap = required[i].cap;
        assert(original_screen_param(screen, limited_es32_cap));
        limited_es32_value = required[i].value;
        screen->get_param = limit_es32_cap;
        require_version_rejection(manager, request);
        check_automatic_es31_fallback(manager, original, required[i].missing);
        screen->get_param = original_screen_param;
    }
    /* Keep per-stage counts intact while restricting the shared limits. */
    static const struct {
        enum pipe_cap cap;
        int value;
    } limits[] = {
        {PIPE_CAP_MAX_GEOMETRY_OUTPUT_VERTICES, 255},
        {PIPE_CAP_MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS, 1023},
        {PIPE_CAP_MAX_GS_INVOCATIONS, 31},
        {PIPE_CAP_MAX_SHADER_PATCH_VARYINGS, 29},
        {PIPE_CAP_SHADER_BUFFER_OFFSET_ALIGNMENT, 0},
        {PIPE_CAP_MAX_COMBINED_HW_ATOMIC_COUNTERS, 7},
        {PIPE_CAP_MAX_COMBINED_SHADER_BUFFERS, 3},
        {PIPE_CAP_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, 3},
        {PIPE_CAP_MAX_SHADER_BUFFER_SIZE_UINT, (1 << 27) - 1},
        {PIPE_CAP_SHADER_BUFFER_OFFSET_ALIGNMENT, 512},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(limits); ++i) {
        limited_es32_cap = limits[i].cap;
        limited_es32_value = limits[i].value;
        screen->get_param = limit_es32_cap;
        switch (limited_es32_cap) {
        case PIPE_CAP_MAX_GEOMETRY_OUTPUT_VERTICES:
        case PIPE_CAP_MAX_GEOMETRY_TOTAL_OUTPUT_COMPONENTS:
        case PIPE_CAP_MAX_GS_INVOCATIONS:
        case PIPE_CAP_MAX_SHADER_PATCH_VARYINGS:
            require_version_rejection(manager, request);
            check_automatic_es31_fallback(manager, original,
                limited_es32_cap == PIPE_CAP_MAX_SHADER_PATCH_VARYINGS ? ES_TESSELLATION : ES_GEOMETRY);
            break;
        default:
            require_base_rejection(manager, request);
        }
        screen->get_param = original_screen_param;
    }
    original_screen_param = NULL;
    uint32_t images = 0;
    assert(screen->get_compute_param(screen, PIPE_SHADER_IR_TGSI, PIPE_COMPUTE_CAP_IMAGES_SUPPORTED,
                                     &images) == sizeof(images) && images == 1);
    native_parameter_query = omit_image_dimensions;
    require_version_rejection(manager, request);
    check_automatic_es31_fallback(manager, original, ES_FULL);
    /* The historical selector cannot override a missing dimension query. */
    assert(!setenv("OPENGPU_ES32_VERSION", "1", 1));
    require_version_rejection(manager, request);
    assert(!unsetenv("OPENGPU_ES32_VERSION"));
    native_parameter_query = sample_preflight_parameter;

    const enum pipe_shader_type stages[] = {PIPE_SHADER_COMPUTE, PIPE_SHADER_FRAGMENT};
    original_shader_param = screen->get_shader_param;
    screen->get_shader_param = reduce_base_limit;
    limited_stage = PIPE_SHADER_COMPUTE;
    base_cap = PIPE_SHADER_CAP_MAX_CONST_BUFFER0_SIZE;
    base_limit = 4092;
    require_base_rejection(manager, request);
    base_cap = PIPE_SHADER_CAP_MAX_CONST_BUFFERS;
    base_limit = 12;
    require_base_rejection(manager, request);
    screen->get_shader_param = reduce_es32_limit;
    for (unsigned i = 0; i < ARRAY_SIZE(stages); ++i) {
        limited_stage = stages[i];
        for (limited_resource = 0; limited_resource < ARRAY_SIZE(es32_limits); ++limited_resource) {
            assert(original_shader_param(screen, limited_stage, es32_limits[limited_resource].cap) ==
                   es32_limits[limited_resource].minimum);
            if (limited_stage == PIPE_SHADER_COMPUTE)
                require_base_rejection(manager, request);
            else {
                require_version_rejection(manager, request);
                check_automatic_es31_fallback(manager, original, ES_FRAGMENT_STORAGE);
            }
        }
    }
    const enum pipe_shader_type joint[] = {PIPE_SHADER_GEOMETRY, PIPE_SHADER_TESS_CTRL, PIPE_SHADER_TESS_EVAL};
    for (unsigned i = 0; i < ARRAY_SIZE(joint); ++i) {
        limited_stage = joint[i];
        assert(original_shader_param(screen, limited_stage, PIPE_SHADER_CAP_MAX_INSTRUCTIONS) == 512);
        assert(original_shader_param(screen, limited_stage, PIPE_SHADER_CAP_MAX_ALU_INSTRUCTIONS) == 512);
        assert(original_shader_param(screen, limited_stage, PIPE_SHADER_CAP_MAX_CONST_BUFFERS) == 13);
        assert(original_shader_param(screen, limited_stage, PIPE_SHADER_CAP_SUPPORTED_IRS) &
               (1 << PIPE_SHADER_IR_NIR));
        for (joint_limit = 0; joint_limit < ARRAY_SIZE(reduced_joint_caps); ++joint_limit) {
            enum pipe_shader_cap cap = reduced_joint_caps[joint_limit].cap;
            if (cap == PIPE_SHADER_CAP_MAX_CONST_BUFFERS || cap == PIPE_SHADER_CAP_SUPPORTED_IRS) {
                /* An active stage without 12 blocks or NIR loses UBO support. */
                require_base_rejection(manager, request);
                continue;
            }
            require_version_rejection(manager, request);
            if (cap == PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS || cap == PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS) {
                assert(original_shader_param(screen, limited_stage, cap) == 16);
                check_texture_fallback(manager, request, original);
            } else {
                check_automatic_es31_fallback(manager, original,
                    limited_stage == PIPE_SHADER_GEOMETRY ? ES_GEOMETRY : ES_TESSELLATION);
            }
        }
    }
    /* A completely absent fragment ABI must fail strict discovery too.
     * Only the explicit legacy fixture may run on that profile. */
    limited_stage = PIPE_SHADER_FRAGMENT;
    limited_resource = ARRAY_SIZE(es32_limits);
    require_version_rejection(manager, request);
    struct st_context_attribs base = *request;
    base.minor = 1;
    assert(!unsetenv("OPENGPU_ES32_VERSION"));
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *compute = st_api_create_context(manager, &base, &error, NULL);
    assert(compute && error == ST_CONTEXT_SUCCESS && st_api_make_current(compute, NULL, NULL));
    gl_require_integer(GL_MINOR_VERSION, 1);
    gl_require_integer(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS, 0);
    gl_require_integer(GL_MAX_FRAGMENT_IMAGE_UNIFORMS, 0);
    gl_require_integer(GL_MAX_FRAGMENT_ATOMIC_COUNTERS, 0);
    gl_require_integer(GL_MAX_FRAGMENT_ATOMIC_COUNTER_BUFFERS, 0);
    check_es_extensions(ES_FRAGMENT_STORAGE, &full);
    gl_require_integer(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, 4);
    gl_require_integer(GL_MAX_COMPUTE_IMAGE_UNIFORMS, 4);
    gl_require_integer(GL_MAX_COMPUTE_ATOMIC_COUNTERS, 8);
    gl_require_integer(GL_MAX_COMPUTE_ATOMIC_COUNTER_BUFFERS, 1);
    assert(st_api_make_current(original, NULL, NULL));
    compute->destroy(compute);
    assert(!setenv("OPENGPU_ES32_VERSION", "test-gss6", 1));
    error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *legacy = st_api_create_context(manager, request, &error, NULL);
    assert(legacy && error == ST_CONTEXT_SUCCESS);
    legacy->destroy(legacy);
    screen->get_shader_param = original_shader_param;
    original_shader_param = NULL;
    require_version_rejection(manager, request);
    assert(!setenv("OPENGPU_ES32_VERSION", "0", 1));
    require_version_rejection(manager, request);
    assert(!unsetenv("OPENGPU_ES32_VERSION"));
    error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *restored = st_api_create_context(manager, request, &error, NULL);
    assert(restored && error == ST_CONTEXT_SUCCESS);
    restored->destroy(restored);
}

static void require_es2_fallback(struct st_manager *manager, const struct st_context_attribs *request,
                                 struct st_context_iface *original)
{
    struct st_context_attribs attrs = *request;
    for (unsigned minor = 0; minor <= 2; ++minor) {
        attrs.minor = minor;
        require_version_rejection(manager, &attrs);
    }
    attrs.major = 2;
    attrs.minor = 0;
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *fallback = st_api_create_context(manager, &attrs, &error, NULL);
    assert(fallback && error == ST_CONTEXT_SUCCESS && st_api_make_current(fallback, NULL, NULL));
    const char *version = (const char *)glGetString(GL_VERSION);
    assert(version && !strncmp(version, "OpenGL ES 2.0", 13) && glGetError() == GL_NO_ERROR);
    assert(st_api_make_current(original, NULL, NULL));
    fallback->destroy(fallback);
    gl_require_integer(GL_MINOR_VERSION, 2);
}

static bool (*original_format_support)(struct pipe_screen *, enum pipe_format,
                                       enum pipe_texture_target, unsigned, unsigned, unsigned);

static bool limit_framebuffer_samples(struct pipe_screen *screen, enum pipe_format format,
                                      enum pipe_texture_target target, unsigned samples,
                                      unsigned storage_samples, unsigned bindings)
{
    return samples < 4 && storage_samples < 4 &&
           original_format_support(screen, format, target, samples, storage_samples, bindings);
}

static void check_framebuffer_limits(struct st_manager *manager, const struct st_context_attribs *request,
                                     struct st_context_iface *original)
{
    struct pipe_screen *screen = manager->screen;
    original_screen_param = screen->get_param;
    limited_es32_cap = PIPE_CAP_MAX_TEXTURE_2D_SIZE;
    limited_es32_value = 2047;
    screen->get_param = limit_es32_cap;
    require_es2_fallback(manager, request, original);
    screen->get_param = original_screen_param;
    original_screen_param = NULL;

    original_format_support = screen->is_format_supported;
    screen->is_format_supported = limit_framebuffer_samples;
    require_es2_fallback(manager, request, original);
    screen->is_format_supported = original_format_support;
    original_format_support = NULL;

    gl_require_integer(GL_MAX_RENDERBUFFER_SIZE, 2048);
    gl_require_integer(GL_MAX_SAMPLES, 4);
    GLint dims[2], viewport[4], scissor[4], actual[4];
    glGetIntegerv(GL_MAX_VIEWPORT_DIMS, dims);
    assert(dims[0] == 2048 && dims[1] == 2048);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    for (unsigned axis = 0; axis < 2; ++axis) {
        GLint box[] = {-1, -2, 1, 1};
        box[2 + axis] = 2049;
        glViewport(box[0], box[1], box[2], box[3]);
        glScissor(box[0], box[1], box[2], box[3]);
        glGetIntegerv(GL_SCISSOR_BOX, actual);
        assert(!memcmp(actual, box, sizeof(box)));
        box[2 + axis] = 2048;
        glGetIntegerv(GL_VIEWPORT, actual);
        assert(!memcmp(actual, box, sizeof(box)) && glGetError() == GL_NO_ERROR);
    }
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
    assert(glGetError() == GL_NO_ERROR);
}

static void check_varying_limits(struct st_manager *manager, const struct st_context_attribs *request,
                                 struct st_context_iface *original)
{
    struct pipe_screen *screen = manager->screen;
    original_screen_param = screen->get_param;
    original_shader_param = screen->get_shader_param;
    limited_es32_cap = PIPE_CAP_MAX_VARYINGS;
    screen->get_param = limit_es32_cap;
    limited_es32_value = 14;
    require_es2_fallback(manager, request, original);

    /* A full shared limit cannot compensate for either short endpoint. */
    limited_es32_value = 16;
    screen->get_shader_param = reduce_base_limit;
    limited_stage = PIPE_SHADER_VERTEX;
    base_cap = PIPE_SHADER_CAP_MAX_OUTPUTS;
    base_limit = 15;
    require_es2_fallback(manager, request, original);
    limited_stage = PIPE_SHADER_FRAGMENT;
    base_cap = PIPE_SHADER_CAP_MAX_INPUTS;
    base_limit = 14;
    require_es2_fallback(manager, request, original);
    screen->get_param = original_screen_param;
    original_screen_param = NULL;

    /* Leave all 16 vertex outputs available with only 15 fragment inputs. */
    base_limit = 15;
    for (unsigned minor = 1; minor <= 2; ++minor) {
        native_parameter_query = minor == 1 ? omit_image_dimensions : sample_preflight_parameter;
        struct st_context_attribs attrs = *request;
        attrs.minor = minor;
        enum st_context_error error = ST_CONTEXT_SUCCESS;
        struct st_context_iface *ctx = st_api_create_context(manager, &attrs, &error, NULL);
        assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
        gl_require_integer(GL_MINOR_VERSION, minor);
        gl_require_integer(GL_MAX_VERTEX_OUTPUT_COMPONENTS, 64);
        gl_require_integer(GL_MAX_FRAGMENT_INPUT_COMPONENTS, 60);
        gl_require_integer(GL_MAX_VARYING_COMPONENTS, 60);
        gl_require_integer(GL_MAX_VARYING_VECTORS, 15);
        for (unsigned extra = 0; extra <= 1; ++extra) {
            char vs[512], fs[512];
            int n = snprintf(vs, sizeof(vs),
                "#version 3%u0 es\n in vec4 a0;out highp vec4 p[%u];"
                "void main(){gl_Position=a0;for(int i=0;i<%u;i++)p[i]=a0*float(i+1);}",
                minor, 15 + extra, 15 + extra);
            assert(n > 0 && (size_t)n < sizeof(vs));
            n = snprintf(fs, sizeof(fs),
                "#version 3%u0 es\n precision highp float;in highp vec4 p[%u];out vec4 color;"
                "void main(){color=vec4(0);for(int i=0;i<%u;i++)color+=p[i];}",
                minor, 15 + extra, 15 + extra);
            assert(n > 0 && (size_t)n < sizeof(fs));
            glDeleteProgram(link_gl_program(vs, fs, 1, extra ? "too many input vectors (16 > 15)" : NULL));
        }
        assert(st_api_make_current(original, NULL, NULL));
        ctx->destroy(ctx);
        gl_require_integer(GL_MAX_FRAGMENT_INPUT_COMPONENTS, 64);
        gl_require_integer(GL_MAX_VARYING_VECTORS, 16);
    }
    screen->get_shader_param = original_shader_param;
    original_shader_param = NULL;
}

static void check_default_uniform_link(unsigned minor)
{
    const GLenum stages[] = {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER};
    const char *errors[] = {"Too many vertex shader default uniform", "Too many fragment shader default uniform"};
    /* Both arrays are active through their last vector. Add one scalar to
     * exactly one stage for each negative link. */
    for (unsigned extra = 0; extra <= ARRAY_SIZE(stages); ++extra) {
        GLuint program = glCreateProgram();
        for (unsigned i = 0; i < ARRAY_SIZE(stages); ++i) {
            const bool overflow = extra == i + 1;
            char source[512];
            int n = snprintf(source, sizeof(source),
                "#version 3%u0 es\nprecision highp float;%s%svoid main(){%s%s;}",
                minor, i ? "out vec4 color;uniform vec4 f[224];" : "uniform vec4 v[256];",
                overflow ? "uniform float excess;" : "",
                i ? "color=f[223]" : "gl_Position=v[255]", overflow ? "+excess" : "");
            assert(n > 0 && (size_t)n < sizeof(source));
            GLuint shader = compile_gl_shader(stages[i], source);
            glAttachShader(program, shader);
            glDeleteShader(shader);
        }
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (extra) {
            char log[1024];
            glGetProgramInfoLog(program, sizeof(log), NULL, log);
            assert(!linked && strstr(log, errors[extra - 1]));
        } else {
            assert(linked);
            const GLint vertex = glGetUniformLocation(program, "v[255]");
            const GLint fragment = glGetUniformLocation(program, "f[223]");
            assert(vertex >= 0 && fragment >= 0 && vertex != fragment);
            assert(glGetUniformLocation(program, "v[256]") == -1);
            assert(glGetUniformLocation(program, "f[224]") == -1);
            const GLfloat v[] = {1, 2, 3, 4}, f[] = {5, 6, 7, 8};
            GLfloat result[4] = {0};
            glUseProgram(program);
            glUniform4fv(vertex, 1, v);
            glUniform4fv(fragment, 1, f);
            glGetUniformfv(program, vertex, result);
            assert(!memcmp(result, v, sizeof(v)));
            glGetUniformfv(program, fragment, result);
            assert(!memcmp(result, f, sizeof(f)));
            glUseProgram(0);
        }
        glDeleteProgram(program);
        assert(glGetError() == GL_NO_ERROR);
    }
}

static void check_default_uniform_limits(struct st_manager *manager, const struct st_context_attribs *request,
                                         struct st_context_iface *original)
{
    struct pipe_screen *screen = manager->screen;
    const struct {
        enum pipe_shader_type stage;
        unsigned components;
    } limits[] = {{PIPE_SHADER_VERTEX, 1024}, {PIPE_SHADER_FRAGMENT, 896}};
    original_shader_param = screen->get_shader_param;
    screen->get_shader_param = reduce_base_limit;
    base_cap = PIPE_SHADER_CAP_MAX_CONST_BUFFER0_SIZE;
    for (unsigned i = 0; i < ARRAY_SIZE(limits); ++i) {
        limited_stage = limits[i].stage;
        base_limit = 4 * (limits[i].components - 1);
        require_es2_fallback(manager, request, original);
    }
    /* Vertex is already at its minimum. Reduce fragment to the exact floor. */
    limited_stage = PIPE_SHADER_FRAGMENT;
    base_limit = 4 * 896;
    for (unsigned minor = 1; minor <= 2; ++minor) {
        native_parameter_query = minor == 1 ? omit_image_dimensions : sample_preflight_parameter;
        struct st_context_attribs attrs = *request;
        attrs.minor = minor;
        enum st_context_error error = ST_CONTEXT_SUCCESS;
        struct st_context_iface *ctx = st_api_create_context(manager, &attrs, &error, NULL);
        assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
        gl_require_integer(GL_MINOR_VERSION, minor);
        gl_require_integer(GL_MAX_VERTEX_UNIFORM_COMPONENTS, 1024);
        gl_require_integer(GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, 896);
        gl_require_integer(GL_MAX_VERTEX_UNIFORM_VECTORS, 256);
        gl_require_integer(GL_MAX_FRAGMENT_UNIFORM_VECTORS, 224);
        gl_require_integer(GL_MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS, 896 + 12 * 4096);
        check_default_uniform_link(minor);
        assert(st_api_make_current(original, NULL, NULL));
        ctx->destroy(ctx);
        gl_require_integer(GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, 1024);
    }
    screen->get_shader_param = original_shader_param;
    original_shader_param = NULL;
}

static void check_uniform_block_limits(struct st_manager *manager, const struct st_context_attribs *request,
                                       struct st_context_iface *original)
{
    struct pipe_screen *screen = manager->screen;
    original_screen_param = screen->get_param;
    screen->get_param = limit_es32_cap;
    static const struct {
        enum pipe_cap cap;
        int value;
    } invalid[] = {
        {PIPE_CAP_CONSTANT_BUFFER_OFFSET_ALIGNMENT, 0},
        {PIPE_CAP_CONSTANT_BUFFER_OFFSET_ALIGNMENT, 2},
        {PIPE_CAP_CONSTANT_BUFFER_OFFSET_ALIGNMENT, 96},
        {PIPE_CAP_CONSTANT_BUFFER_OFFSET_ALIGNMENT, 512},
        {PIPE_CAP_MAX_CONSTANT_BUFFER_SIZE_UINT, 16383},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(invalid); ++i) {
        limited_es32_cap = invalid[i].cap;
        limited_es32_value = invalid[i].value;
        require_es2_fallback(manager, request, original);
    }
    limited_es32_cap = PIPE_CAP_CONSTANT_BUFFER_OFFSET_ALIGNMENT;
    limited_es32_value = 256;
    for (unsigned minor = 1; minor <= 2; ++minor) {
        native_parameter_query = minor == 1 ? omit_image_dimensions : sample_preflight_parameter;
        struct st_context_attribs attrs = *request;
        attrs.minor = minor;
        enum st_context_error error = ST_CONTEXT_SUCCESS;
        struct st_context_iface *ctx = st_api_create_context(manager, &attrs, &error, NULL);
        assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
        gl_require_integer(GL_MINOR_VERSION, minor);
        gl_require_integer(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, 256);
        gl_require_integer(GL_MAX_UNIFORM_BLOCK_SIZE, 16384);
        gl_require_integer(GL_MAX_UNIFORM_BUFFER_BINDINGS, 72);
        GLuint buffer;
        glGenBuffers(1, &buffer);
        glBindBuffer(GL_UNIFORM_BUFFER, buffer);
        glBufferData(GL_UNIFORM_BUFFER, 16384 + 256, NULL, GL_STATIC_DRAW);
        glBindBufferRange(GL_UNIFORM_BUFFER, 71, buffer, 256, 16384);
        assert(glGetError() == GL_NO_ERROR);
        glBindBufferRange(GL_UNIFORM_BUFFER, 71, buffer, 64, 16);
        assert(glGetError() == GL_INVALID_VALUE);
        GLint start = 0, bytes = 0;
        glGetIntegeri_v(GL_UNIFORM_BUFFER_START, 71, &start);
        glGetIntegeri_v(GL_UNIFORM_BUFFER_SIZE, 71, &bytes);
        assert(glGetError() == GL_NO_ERROR && start == 256 && bytes == 16384);
        glDeleteBuffers(1, &buffer);
        assert(st_api_make_current(original, NULL, NULL));
        ctx->destroy(ctx);
        gl_require_integer(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, 64);
    }
    screen->get_param = original_screen_param;
    original_screen_param = NULL;
}

static void check_output_limits(struct st_manager *manager, const struct st_context_attribs *attrs,
                                struct st_context_iface *original)
{
    struct pipe_screen *screen = manager->screen;
    check_combined_outputs(320, 12);
    original_screen_param = screen->get_param;
    limited_es32_cap = PIPE_CAP_MAX_COMBINED_SHADER_OUTPUT_RESOURCES;
    screen->get_param = limit_es32_cap;
    const int limits[] = {11, 4};
    for (unsigned i = 0; i < ARRAY_SIZE(limits); ++i) {
        limited_es32_value = limits[i];
        enum st_context_error error = ST_CONTEXT_SUCCESS;
        struct st_context_iface *ctx = st_api_create_context(manager, attrs, &error, NULL);
        assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
        check_combined_outputs(320, limits[i]);
        assert(st_api_make_current(original, NULL, NULL));
        ctx->destroy(ctx);
    }
    screen->get_param = original_screen_param;
    original_screen_param = NULL;
    gl_require_integer(GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, 12);
}

static void check_image_atomic_program(unsigned minor)
{
    const char *version = minor == 1 ?
        "#version 310 es\n#extension GL_OES_shader_image_atomic : require\n" :
        "#version 320 es\n";
    const char *body =
        "layout(local_size_x=1) in;"
        "layout(binding=0,r32ui) uniform highp uimage2D counter;"
        "layout(binding=1,r32f) uniform highp image2D valueImage;"
        "void main(){highp uint old=imageAtomicAdd(counter,ivec2(0),1u);"
        "imageAtomicExchange(valueImage,ivec2(0),uintBitsToFloat(old));}";
    if (minor == 1) {
        const char *unextended[] = {"#version 310 es\n", body};
        GLuint plain = glCreateShader(GL_COMPUTE_SHADER);
        glShaderSource(plain, ARRAY_SIZE(unextended), unextended, NULL);
        glCompileShader(plain);
        GLint compiled = GL_TRUE;
        glGetShaderiv(plain, GL_COMPILE_STATUS, &compiled);
        assert(compiled == GL_FALSE && glGetError() == GL_NO_ERROR);
        glDeleteShader(plain);
    }
    char source[512];
    int n = snprintf(source, sizeof(source), "%s%s", version, body);
    assert(n > 0 && (size_t)n < sizeof(source));
    GLuint shader = compile_gl_shader(GL_COMPUTE_SHADER, source);
    GLuint program = glCreateProgram();
    glAttachShader(program, shader);
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    assert(linked && glGetError() == GL_NO_ERROR);
    glDeleteProgram(program);
    glDeleteShader(shader);
}

static void check_compute_features(const struct st_context_attribs *request, struct st_context_iface *original)
{
    static const uint64_t features[] = {
        OPENGPU_DRIVER_FEATURE_COMPUTE_SHARED_ATOMICS,
        OPENGPU_DRIVER_FEATURE_COMPUTE_STORAGE_ATOMICS,
        OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_ATOMICS,
        OPENGPU_DRIVER_FEATURE_COMPUTE_IMAGE_FLOAT_EXCHANGE,
        OPENGPU_DRIVER_FEATURE_COMPUTE_INDIRECT_RESOURCES_V2,
        OPENGPU_DRIVER_FEATURE_COMPUTE_GATHER,
        OPENGPU_DRIVER_FEATURE_COMPUTE_MULTISAMPLE_TEXTURES,
    };
    for (unsigned i = 0; i < sizeof(features) / sizeof(features[0]); ++i) {
        /* Each screen caches the driver's feature mask at creation. */
        rendered_compute.disabled_feature = features[i];
        struct st_manager reduced = {.screen = sample_preflight_screen(), .get_param = gl_manager_param};
        rendered_compute.disabled_feature = 0;
        assert(reduced.screen->get_param(reduced.screen, PIPE_CAP_COMPUTE));
        assert(reduced.screen->get_param(reduced.screen, PIPE_CAP_ESSL_FEATURE_LEVEL) == 300);
        require_base_rejection(&reduced, request);

        struct st_context_attribs fallback = *request;
        fallback.minor = 0;
        assert(!unsetenv("OPENGPU_ES32_VERSION"));
        enum st_context_error error = ST_CONTEXT_SUCCESS;
        struct st_context_iface *ctx = st_api_create_context(&reduced, &fallback, &error, NULL);
        assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
        gl_require_integer(GL_MAJOR_VERSION, 3);
        gl_require_integer(GL_MINOR_VERSION, 0);
        assert(!strstr((const char *)glGetString(GL_EXTENSIONS), "GL_OES_shader_image_atomic"));
        assert(st_api_make_current(original, NULL, NULL));
        ctx->destroy(ctx);
        reduced.screen->destroy(reduced.screen);
    }
}

static void check_default_es32_version(void)
{
    assert(!getenv("OPENGPU_ES32_VERSION"));
    unsigned major, minor;
    assert(sscanf((const char *)glGetString(GL_VERSION), "OpenGL ES %u.%u", &major, &minor) == 2 &&
           major == 3 && minor == 2);
    assert(sscanf((const char *)glGetString(GL_SHADING_LANGUAGE_VERSION), "OpenGL ES GLSL ES %u.%u",
                  &major, &minor) == 2 && major == 3 && minor == 20);
    check_es_extensions(ES_FULL, NULL);
}

static void check_shared_debug_state(struct st_manager *manager, const struct st_context_attribs *attrs,
                                     struct st_context_iface *owner)
{
    const PFNGLOBJECTLABELPROC label = (PFNGLOBJECTLABELPROC)_glapi_get_proc_address("glObjectLabel");
    const PFNGLGETOBJECTLABELPROC read_label =
        (PFNGLGETOBJECTLABELPROC)_glapi_get_proc_address("glGetObjectLabelKHR");
    const PFNGLPUSHDEBUGGROUPPROC push = (PFNGLPUSHDEBUGGROUPPROC)_glapi_get_proc_address("glPushDebugGroup");
    const PFNGLPOPDEBUGGROUPPROC pop = (PFNGLPOPDEBUGGROUPPROC)_glapi_get_proc_address("glPopDebugGroup");
    const PFNGLOBJECTPTRLABELPROC label_ptr =
        (PFNGLOBJECTPTRLABELPROC)_glapi_get_proc_address("glObjectPtrLabelKHR");
    const PFNGLGETOBJECTPTRLABELPROC read_ptr =
        (PFNGLGETOBJECTPTRLABELPROC)_glapi_get_proc_address("glGetObjectPtrLabel");
    const PFNGLDEBUGMESSAGECALLBACKPROC callback =
        (PFNGLDEBUGMESSAGECALLBACKPROC)_glapi_get_proc_address("glDebugMessageCallback");
    const PFNGLDEBUGMESSAGECONTROLPROC control =
        (PFNGLDEBUGMESSAGECONTROLPROC)_glapi_get_proc_address("glDebugMessageControl");
    const PFNGLDEBUGMESSAGEINSERTPROC insert =
        (PFNGLDEBUGMESSAGEINSERTPROC)_glapi_get_proc_address("glDebugMessageInsert");
    assert(label && read_label && push && pop && label_ptr && read_ptr && callback && control && insert);
    GLint limit = 0, depth = 0;
    glGetIntegerv(GL_MAX_LABEL_LENGTH, &limit);
    glGetIntegerv(GL_MAX_DEBUG_GROUP_STACK_DEPTH, &depth);
    assert(glGetError() == GL_NO_ERROR && limit >= 256 && depth >= 64);
    char *text = malloc(limit + 1), *copy = malloc(limit + 1);
    assert(text && copy);
    memset(text, 'L', limit);
    text[limit] = 0;
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    label(GL_BUFFER, buffer, limit - 1, text);
    GLsizei bytes = 0;
    read_label(GL_BUFFER, buffer, limit, &bytes, copy);
    assert(glGetError() == GL_NO_ERROR && bytes == limit - 1 && !memcmp(text, copy, bytes) && !copy[bytes]);
    label(GL_BUFFER, buffer, -1, "owner");
    GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    assert(fence && glGetError() == GL_NO_ERROR);
    label_ptr(fence, -1, "completion");
    const GLuint shader = glCreateShader(GL_VERTEX_SHADER);
    const GLuint program = glCreateProgram();
    glAttachShader(program, shader);
    label(GL_SHADER, shader, -1, "attached");
    glDeleteShader(shader);
    assert(glIsShader(shader) && glGetError() == GL_NO_ERROR);
    struct public_debug_messages owner_seen = {0}, peer_seen = {0};
    const GLuint marker = 73;
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    callback(public_debug_message, &owner_seen);
    control(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
    push(GL_DEBUG_SOURCE_APPLICATION, 1, -1, "owner group");
    control(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, GL_DONT_CARE, 1, &marker, GL_FALSE);
    gl_require_integer(GL_DEBUG_GROUP_STACK_DEPTH, 2);

    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *peer = st_api_create_context(manager, attrs, &error, owner);
    assert(peer && error == ST_CONTEXT_SUCCESS && st_api_make_current(peer, NULL, NULL));
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    callback(public_debug_message, &peer_seen);
    control(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, marker,
           GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
    assert(peer_seen.count == 1 && peer_seen.id == marker && !owner_seen.count);
    gl_require_integer(GL_DEBUG_GROUP_STACK_DEPTH, 1);
    read_label(GL_BUFFER, buffer, limit, &bytes, copy);
    assert(glGetError() == GL_NO_ERROR && bytes == 5 && !strcmp(copy, "owner"));
    for (unsigned i = 0; i < 2; ++i) {
        label(GL_BUFFER, buffer, i ? -1 : limit, text);
        assert(glGetError() == GL_INVALID_VALUE);
        read_label(GL_BUFFER, buffer, limit, &bytes, copy);
        assert(glGetError() == GL_NO_ERROR && bytes == 5 && !strcmp(copy, "owner"));
    }
    label_ptr(fence, limit, text);
    assert(glGetError() == GL_INVALID_VALUE);
    read_ptr(fence, limit, &bytes, copy);
    assert(glGetError() == GL_NO_ERROR && bytes == 10 && !strcmp(copy, "completion"));
    label_ptr(fence, 4, "peer suffix");
    read_label(GL_SHADER, shader, limit, &bytes, copy);
    assert(glGetError() == GL_NO_ERROR && bytes == 8 && !strcmp(copy, "attached"));
    glDetachShader(program, shader);
    assert(!glIsShader(shader) && glGetError() == GL_NO_ERROR);
    label(GL_BUFFER, buffer, 4, "peer suffix");
    for (GLint i = 1; i < depth; ++i)
        push(GL_DEBUG_SOURCE_APPLICATION, i, -1, "peer group");
    gl_require_integer(GL_DEBUG_GROUP_STACK_DEPTH, depth);
    push(GL_DEBUG_SOURCE_APPLICATION, depth, -1, "overflow");
    assert(glGetError() == GL_STACK_OVERFLOW);
    gl_require_integer(GL_DEBUG_GROUP_STACK_DEPTH, depth);
    for (GLint i = 1; i < depth; ++i)
        pop();
    gl_require_integer(GL_DEBUG_GROUP_STACK_DEPTH, 1);
    pop();
    assert(glGetError() == GL_STACK_UNDERFLOW);
    gl_require_integer(GL_DEBUG_GROUP_STACK_DEPTH, 1);
    assert(st_api_make_current(owner, NULL, NULL));
    peer->destroy(peer);
    gl_require_integer(GL_DEBUG_GROUP_STACK_DEPTH, 2);
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, marker,
           GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
    assert(!owner_seen.count && peer_seen.count == 1);
    pop();
    gl_require_integer(GL_DEBUG_GROUP_STACK_DEPTH, 1);
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, marker,
           GL_DEBUG_SEVERITY_NOTIFICATION, -1, "marker");
    assert(owner_seen.count == 1 && owner_seen.id == marker && peer_seen.count == 1);
    callback(NULL, NULL);
    glDisable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDisable(GL_DEBUG_OUTPUT);
    read_label(GL_BUFFER, buffer, limit, &bytes, copy);
    assert(glGetError() == GL_NO_ERROR && bytes == 4 && !strcmp(copy, "peer"));
    read_ptr(fence, limit, &bytes, copy);
    assert(glGetError() == GL_NO_ERROR && bytes == 4 && !strcmp(copy, "peer"));
    glDeleteSync(fence);
    read_ptr(fence, limit, &bytes, copy);
    assert(glGetError() == GL_INVALID_VALUE);
    read_label(GL_SHADER, shader, limit, &bytes, copy);
    assert(glGetError() == GL_INVALID_VALUE);
    glDeleteProgram(program);
    glDeleteBuffers(1, &buffer);
    free(copy);
    free(text);
}

static int public_resource_bounds_preflight(const char *path)
{
    assert(!getenv("MESA_GL_VERSION_OVERRIDE") && !getenv("MESA_GLSL_VERSION_OVERRIDE") &&
           !getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE"));
    sample_preflight_load(path);
    assert(profile);
    struct pipe_screen *screen = sample_preflight_screen();
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    assert(!screen->get_param(screen, PIPE_CAP_ROBUST_BUFFER_ACCESS_BEHAVIOR));
    for (unsigned i = 0; i < 3; ++i) {
        const bool robust = i == 1;
        const struct st_context_attribs attrs = {
            .profile = ST_PROFILE_OPENGL_ES2, .major = 3, .minor = 2,
            .flags = robust ? ST_CONTEXT_FLAG_ROBUST_ACCESS : 0,
        };
        enum st_context_error error = ST_CONTEXT_SUCCESS;
        struct st_context_attribs automatic = attrs;
        automatic.major = 2;
        automatic.minor = 0;
        struct st_context_iface *ctx = st_api_create_context(&manager, &automatic, &error, NULL);
        assert(ctx && error == ST_CONTEXT_SUCCESS && st_api_make_current(ctx, NULL, NULL));
        gl_require_integer(GL_MAJOR_VERSION, 3);
        gl_require_integer(GL_MINOR_VERSION, 2);
        check_default_es32_version();
        if (!i) {
            check_shared_debug_state(&manager, &automatic, ctx);
            check_framebuffer_limits(&manager, &attrs, ctx);
            check_varying_limits(&manager, &attrs, ctx);
            check_default_uniform_limits(&manager, &attrs, ctx);
            check_uniform_block_limits(&manager, &attrs, ctx);
            check_output_limits(&manager, &attrs, ctx);
            check_base_texture_limits(&manager, &attrs, ctx);
            check_compute_limits(&manager, &attrs, ctx);
            check_compute_features(&attrs, ctx);
            check_local_size_admission(2, 128);
            check_image_atomic_program(2);
            struct st_context_attribs base = attrs;
            base.minor = 1;
            native_parameter_query = omit_image_dimensions;
            struct st_context_iface *es31 = st_api_create_context(&manager, &base, &error, NULL);
            assert(es31 && error == ST_CONTEXT_SUCCESS && st_api_make_current(es31, NULL, NULL));
            gl_require_integer(GL_MINOR_VERSION, 1);
            assert(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_OES_shader_image_atomic"));
            check_local_size_admission(1, 128);
            check_image_atomic_program(1);
            assert(st_api_make_current(ctx, NULL, NULL));
            es31->destroy(es31);
            native_parameter_query = sample_preflight_parameter;
            check_es32_discovery(&manager, &attrs, ctx);
        }
        GLint flags = -1;
        GLboolean access = !robust;
        glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
        glGetBooleanv(GL_CONTEXT_ROBUST_ACCESS_KHR, &access);
        assert(glGetError() == GL_NO_ERROR && access == robust);
        assert(!!(flags & GL_CONTEXT_FLAG_ROBUST_ACCESS_BIT) == robust);
        assert(!strstr((const char *)glGetString(GL_EXTENSIONS), "GL_KHR_robust_buffer_access_behavior"));
        uint32_t selected = 0;
        assert(!opengpu_native_graphics_flags(ctx->pipe, &selected));
        assert(!opengpu_native_fragment_buffer_flags(ctx->pipe, false, &selected));
        assert(selected == (robust ? OPENGPU_GRAPHICS_UNIFORM_BOUNDS | OPENGPU_VERTEX_ATTRIBUTE_BOUNDS |
            OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS | OPENGPU_FRAGMENT_BUFFER_BOUNDS : 0));
        assert(st_api_make_current(NULL, NULL, NULL));
        ctx->destroy(ctx);
    }
    native_parameter_query = NULL;
    screen->destroy(screen);
    native_kernel_profile_destroy(profile);
    no_leaks();
    puts("GLES 3.2 ordinary, robust and ordinary contexts from joint and compute discovery: PASS");
    return 0;
}
#endif

static void public_compute_reset_dispatch(struct st_context_iface *context)
{
    const GLuint shader = compile_gl_shader(GL_COMPUTE_SHADER,
        "#version 320 es\nlayout(local_size_x=1) in;"
        "layout(std430,binding=0) buffer Output { highp uint value; };"
        "void main(){value=42u;}");
    const GLuint program = glCreateProgram();
    glAttachShader(program, shader);
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    assert(linked);
    glUseProgram(program);
    glDeleteShader(shader);
    glDeleteProgram(program);
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 4096, NULL, GL_DYNAMIC_COPY);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffer);
    const PFNGLDISPATCHCOMPUTEPROC dispatch =
        (PFNGLDISPATCHCOMPUTEPROC)_glapi_get_proc_address("glDispatchCompute");
    assert(dispatch && glGetError() == GL_NO_ERROR);
    dispatch(1, 1, 1);
    context->thread_finish(context);
    assert(reset_private_id && !contexts[reset_private_id].live);
}

static int public_reset_status_preflight(const char *path, bool es)
{
    assert(!getenv("MESA_GL_VERSION_OVERRIDE") && !getenv("MESA_GLSL_VERSION_OVERRIDE") &&
           !getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE"));
    sample_preflight_load(path);
    if (es)
        sample_es32_fixture();
    native_parameter_query = public_reset_parameter;
    struct pipe_screen *screen = sample_preflight_screen();
    assert(!screen->get_param(screen, PIPE_CAP_DEVICE_RESET_STATUS_QUERY));
    struct st_manager legacy = {.screen = screen, .get_param = gl_manager_param};
    const struct st_context_attribs notify_only = {
        .profile = es ? ST_PROFILE_OPENGL_ES2 : ST_PROFILE_DEFAULT,
        .major = es ? 2 : 1, .minor = 0,
        .flags = ST_CONTEXT_FLAG_RESET_NOTIFICATION_ENABLED,
    };
    enum st_context_error unsupported = ST_CONTEXT_SUCCESS;
    assert(!st_api_create_context(&legacy, &notify_only, &unsupported, NULL));
    assert(unsupported == ST_CONTEXT_ERROR_BAD_FLAG);
    struct pipe_context *ordinary = screen->context_create(screen, NULL, 0);
    assert(ordinary && !ordinary->get_device_reset_status);
    ordinary->destroy(ordinary);
    screen->destroy(screen);

    reset_host = compute_host_open_reset_preflight();
    assert(reset_host);
    reset_support_interrupts = 2;
    screen = sample_preflight_screen();
    assert(!reset_support_interrupts && screen->get_param(screen, PIPE_CAP_DEVICE_RESET_STATUS_QUERY));
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param,
                                 .set_background_context = reset_background_context};
    const bool capable = es && opengpu_has_vertex_attribute_bounds(pipe_opengpu_screen_fd(opengpu_screen_gpu(screen)));
    omit_vertex_bounds = true;
    assert(!screen->get_param(screen, PIPE_CAP_ROBUST_BUFFER_ACCESS_BEHAVIOR));
    errno = 0;
    assert(!screen->context_create(screen, NULL, PIPE_CONTEXT_ROBUST_BUFFER_ACCESS) && errno == EOPNOTSUPP);
    const struct st_context_attribs robust = {
        .profile = es ? ST_PROFILE_OPENGL_ES2 : ST_PROFILE_DEFAULT,
        .major = es ? 3 : 1, .minor = es ? 2 : 0,
        .flags = ST_CONTEXT_FLAG_ROBUST_ACCESS | ST_CONTEXT_FLAG_RESET_NOTIFICATION_ENABLED,
    };
    enum st_context_error rejected = ST_CONTEXT_SUCCESS;
    assert(!st_api_create_context(&manager, &robust, &rejected, NULL) && rejected == ST_CONTEXT_ERROR_BAD_FLAG);
    const PFNGLGETGRAPHICSRESETSTATUSARBPROC get_status =
        (PFNGLGETGRAPHICSRESETSTATUSARBPROC)_glapi_get_proc_address(
            es ? "glGetGraphicsResetStatus" : "glGetGraphicsResetStatusARB");
    assert(get_status);
    omit_vertex_bounds = false;
    resource_ioctl = public_reset_ioctl;
    const struct {
        unsigned flags;
        uint32_t status;
        GLenum expected;
        bool compute;
    } cases[] = {
        {0, OPENGPU_CONTEXT_RESET_GUILTY, GL_NO_ERROR, false},
        {ST_CONTEXT_FLAG_RESET_NOTIFICATION_ENABLED, OPENGPU_CONTEXT_RESET_GUILTY, GL_GUILTY_CONTEXT_RESET_ARB, false},
        {ST_CONTEXT_FLAG_RESET_NOTIFICATION_ENABLED, OPENGPU_CONTEXT_RESET_INNOCENT, GL_INNOCENT_CONTEXT_RESET_ARB, false},
        {ST_CONTEXT_FLAG_RESET_NOTIFICATION_ENABLED, OPENGPU_CONTEXT_RESET_UNKNOWN, GL_UNKNOWN_CONTEXT_RESET_ARB, false},
        {0, OPENGPU_CONTEXT_RESET_GUILTY, GL_NO_ERROR, true},
        {ST_CONTEXT_FLAG_RESET_NOTIFICATION_ENABLED, OPENGPU_CONTEXT_RESET_GUILTY, GL_GUILTY_CONTEXT_RESET_ARB, true},
        {ST_CONTEXT_FLAG_RESET_NOTIFICATION_ENABLED, OPENGPU_CONTEXT_RESET_INNOCENT, GL_INNOCENT_CONTEXT_RESET_ARB, true},
        {ST_CONTEXT_FLAG_RESET_NOTIFICATION_ENABLED, OPENGPU_CONTEXT_RESET_UNKNOWN, GL_UNKNOWN_CONTEXT_RESET_ARB, true},
    };
    for (unsigned pass = 0; pass < 2 * ARRAY_SIZE(cases); ++pass) {
        const unsigned i = pass % ARRAY_SIZE(cases);
        const bool threaded = pass >= ARRAY_SIZE(cases);
        const bool compute = cases[i].compute;
        if (compute && !es)
            continue;
        const bool protected_access = capable && cases[i].status != OPENGPU_CONTEXT_RESET_GUILTY;
        const struct st_context_attribs attributes = {
            .profile = es ? ST_PROFILE_OPENGL_ES2 : ST_PROFILE_DEFAULT,
            .major = es ? 3 : 1, .minor = es ? 2 : 0, .flags = cases[i].flags | (protected_access ? ST_CONTEXT_FLAG_ROBUST_ACCESS : 0),
        };
        enum st_context_error error = ST_CONTEXT_SUCCESS;
        struct st_context_iface *context = st_api_create_context(&manager, &attributes, &error, NULL);
        assert(context && error == ST_CONTEXT_SUCCESS);
        bind_reset_context(context, threaded);
        assert(strstr((const char *)glGetString(GL_EXTENSIONS), es ? "GL_KHR_robustness " : "GL_ARB_robustness "));
        gl_require_integer(GL_RESET_NOTIFICATION_STRATEGY,
                           cases[i].flags ? GL_LOSE_CONTEXT_ON_RESET : GL_NO_RESET_NOTIFICATION);
        if (es) {
            gl_require_integer(GL_MAJOR_VERSION, 3);
            gl_require_integer(GL_MINOR_VERSION, 2);
            assert(!strstr((const char *)glGetString(GL_EXTENSIONS), "GL_KHR_robust_buffer_access_behavior"));
            GLint flags = -1;
            glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
            assert(glGetError() == GL_NO_ERROR && !!(flags & GL_CONTEXT_FLAG_ROBUST_ACCESS_BIT) == protected_access);
            GLboolean robust_access = !protected_access;
            glGetBooleanv(GL_CONTEXT_ROBUST_ACCESS_KHR, &robust_access);
            assert(glGetError() == GL_NO_ERROR && robust_access == protected_access);
        }
        reset_target = opengpu_gallium_context_id(context->pipe);
        if (es && !compute && !cases[i].flags) {
            session = sample_preflight_open_session(reset_target);
            assert(session);
            native_original_allocate = allocate;
            native_original_close = close_original;
            native_original_refcount = references;
            public_gles_bounded_readback();
        }
        uint32_t other_context;
        assert(!compute_host_context_create(reset_host, &other_context));
        assert(!compute_host_context_create(reset_host, &reset_host_context));
        struct st_context_iface *shared = NULL;
        if (cases[i].flags) {
            GLuint texture;
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D, texture);
            assert(texture && glGetError() == GL_NO_ERROR);
            shared = st_api_create_context(&manager, &attributes, &error, context);
            assert(shared && error == ST_CONTEXT_SUCCESS);
            reset_peer_id = opengpu_gallium_context_id(shared->pipe);
            assert(reset_peer_id && reset_peer_id != reset_target);
            reset_peer_host = other_context;
            reset_peer_queries = 0;
            bind_reset_context(shared, threaded);
            assert(glIsTexture(texture) && glGetError() == GL_NO_ERROR);
            assert(get_status() == GL_NO_ERROR && reset_peer_queries == 1);
            assert(st_api_make_current(context, NULL, NULL));
        }
        reset_queries = 0;
        assert(get_status() == GL_NO_ERROR);
        assert(reset_queries == !!cases[i].flags);
        GLuint query;
        glGenQueries(1, &query);
        GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        assert(sync && query && glGetError() == GL_NO_ERROR);

        if (compute)
            assert(!compute_host_context_create(reset_host, &reset_private_host));
        const uint32_t issuer = compute ? reset_private_host : reset_host_context;
        const uint32_t owner = cases[i].status == OPENGPU_CONTEXT_RESET_GUILTY ? issuer :
            cases[i].status == OPENGPU_CONTEXT_RESET_INNOCENT ? other_context : 0;
        if (compute) {
            reset_dispatch_owner = owner;
            public_compute_reset_dispatch(context);
            /* Primary at VM creation, then primary and private at retirement. */
            assert(reset_queries == (!cases[i].flags ? 0 : owner ? 4 : 3));
            struct drm_opengpu_context_reset child = {.context_id = reset_private_host};
            assert(!compute_host_reset_ioctl(reset_host, &child));
            assert(child.status == (!cases[i].flags ? OPENGPU_CONTEXT_RESET_GUILTY :
                                    owner ? OPENGPU_CONTEXT_RESET_NONE : OPENGPU_CONTEXT_RESET_UNKNOWN));
            assert(!compute_host_context_destroy(reset_host, reset_private_host));
            reset_private_id = reset_private_host = reset_dispatch_owner = 0;
        } else {
            compute_host_notify_reset(reset_host, owner);
        }
        assert(get_status() == cases[i].expected);
        const unsigned expected_queries = !cases[i].flags ? 0 : !compute ? 2 : owner ? 4 : 3;
        assert(reset_queries == expected_queries);
        assert(get_status() == GL_NO_ERROR && reset_queries == expected_queries + !!cases[i].flags);
        if (cases[i].flags) {
            GLuint available = GL_FALSE;
            GLint value = GL_UNSIGNALED;
            glGetQueryObjectuiv(query, GL_QUERY_RESULT_AVAILABLE, &available);
            assert(glGetError() == GL_CONTEXT_LOST && available == GL_TRUE);
            glGetSynciv(sync, GL_SYNC_STATUS, 1, NULL, &value);
            assert(glGetError() == GL_CONTEXT_LOST && value == GL_SIGNALED);
        } else {
            glDeleteSync(sync);
            glDeleteQueries(1, &query);
            assert(glGetError() == GL_NO_ERROR);
        }
        struct drm_opengpu_context_reset remaining = {.context_id = reset_host_context};
        assert(!compute_host_reset_ioctl(reset_host, &remaining));
        assert(remaining.status == (cases[i].flags ? OPENGPU_CONTEXT_RESET_NONE :
                                    compute ? OPENGPU_CONTEXT_RESET_INNOCENT : cases[i].status));
        if (shared) {
            /* The share-group fallback must not hide a guilty or unknown peer. */
            const GLenum cause = owner == other_context ? GL_GUILTY_CONTEXT_RESET_ARB :
                                 owner ? GL_INNOCENT_CONTEXT_RESET_ARB : GL_UNKNOWN_CONTEXT_RESET_ARB;
            assert(reset_peer_queries == 1 && st_api_make_current(shared, NULL, NULL));
            assert(get_status() == cause && reset_peer_queries == 2);
            assert(get_status() == GL_NO_ERROR && reset_peer_queries == 3);
            check_lost_reset_dispatch();
            assert(st_api_make_current(context, NULL, NULL));
            assert(get_status() == GL_NO_ERROR && reset_queries == expected_queries + 2);
            check_lost_reset_dispatch();
            shared->destroy(shared);
            reset_peer_id = reset_peer_host = 0;
        }
        struct drm_opengpu_context_reset peer = {.context_id = other_context};
        assert(!compute_host_reset_ioctl(reset_host, &peer));
        assert(peer.status == (cases[i].flags ? OPENGPU_CONTEXT_RESET_NONE :
                              owner == other_context ? OPENGPU_CONTEXT_RESET_GUILTY :
                              owner ? OPENGPU_CONTEXT_RESET_INNOCENT : OPENGPU_CONTEXT_RESET_UNKNOWN));
        assert(!compute_host_context_destroy(reset_host, reset_host_context));
        assert(!compute_host_context_destroy(reset_host, other_context));
        assert(st_api_make_current(NULL, NULL, NULL));
        context->destroy(context);
        if (es && !compute && !cases[i].flags) {
            close_sample_preflight_session();
            native_original_allocate = NULL;
            native_original_close = NULL;
            native_original_refcount = NULL;
        }
    }
    assert(!compute_host_destroy(reset_host));
    reset_host = NULL;
    resource_ioctl = NULL;
    native_parameter_query = NULL;
    screen->destroy(screen);
    native_kernel_profile_destroy(profile);
    no_leaks();
    printf("%s reset status honored notification strategy, all three DRM causes and lost-context polling: PASS\n",
           es ? "OpenGL ES 3.2" : "Default OpenGL");
    return 0;
}
