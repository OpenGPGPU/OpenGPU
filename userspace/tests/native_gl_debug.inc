struct public_debug_messages {
    unsigned count;
    GLuint id;
};

static void GLAPIENTRY public_debug_message(GLenum source, GLenum type, GLuint id, GLenum severity,
    GLsizei length, const GLchar *message, const void *data)
{
    if (type != GL_DEBUG_TYPE_MARKER)
        return;
    struct public_debug_messages *seen = (void *)data;
    assert(source == GL_DEBUG_SOURCE_APPLICATION && severity == GL_DEBUG_SEVERITY_NOTIFICATION);
    assert(length == 6 && !memcmp(message, "marker", length));
    ++seen->count;
    seen->id = id;
}

static int public_debug_object_preflight(const char *path)
{
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, path, NULL, NULL);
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
    puts("Default OpenGL ES KHR_debug callback, scoped filters, bounded log and buffer labels: PASS");
    return 0;
}
