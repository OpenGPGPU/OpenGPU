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
    struct st_context_iface *context = public_texture_context(&manager, path, NULL, reject_public_debug_draw);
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
    assert(log(capacity - 1, 0, NULL, NULL, NULL, NULL, NULL, NULL) == (GLuint)capacity - 1);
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
