/* SPDX-License-Identifier: MIT */
#include "GLES2/gl2.h"
#include "GLES2/gl2ext.h"
#include "frontend/api.h"

enum { GL_ATTRIBUTES = 16, GL_ATTRIBUTE_OFFSET = 64 };

static const float gl_positions[] = {
    -1.0f, -1.0f, 0.0f, 1.0f,
     3.0f, -1.0f, 0.0f, 1.0f,
    -1.0f,  3.0f, 0.0f, 1.0f,
};
static unsigned gl_color_handle;

static int gl_manager_param(struct st_manager *manager, enum st_manager_param param)
{
    return 0;
}

static int submit_gl_vertex_draw(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_native_layered_draw_plan *plans = (const void *)(uintptr_t)request->plans;
    const struct drm_opengpu_native_draw_plan *plan = &plans->draw;
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)request->states;
    assert(!plan->indices.handle && state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_COLORMASK_WORD] == 15);
    for (unsigned i = 0; i < GL_ATTRIBUTES; i++) {
        const struct drm_opengpu_compute_uniform_view *binding = &plan->bindings[i];
        const float value = (float)(i + 1) / 256.0f;
        const float values[] = {value, value, value};
        const bool position = i + 1 == GL_ATTRIBUTES;
        const size_t bytes = position ? sizeof(gl_positions) : sizeof(values);
        assert(binding->handle > 0 && binding->handle < next_bo && bos[binding->handle].data);
        assert(binding->offset == GL_ATTRIBUTE_OFFSET && binding->bytes == bytes);
        assert(binding->offset + bytes <= bos[binding->handle].size);
        assert(!memcmp(bos[binding->handle].data + binding->offset,
                       position ? gl_positions : values, bytes));
        for (unsigned j = 0; j < i; j++)
            assert(plan->bindings[j].handle != binding->handle);
    }
    assert(!gl_color_handle);
    for (unsigned i = 0; i < request->resource_count; i++) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        assert(!gl_color_handle && !images[i].index && images[i].access == 3);
        gl_color_handle = images[i].gem_handle;
    }
    assert(gl_color_handle && !native_kernel_syncobj_register(session, request->out_syncobj));
    int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno && native_kernel_syncobj_status(session, request->out_syncobj) == 0);
    sample_live_plan = *plan;
    sample_expected.syncobj = request->out_syncobj;
    sample_expected.submits++;
    return 0;
}

static int wait_gl_vertex_draw(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, gl_color_handle);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    sample_expected.waits++;
    return 0;
}

static GLuint compile_gl_shader(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    assert(shader);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint status;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        char message[4096];
        glGetShaderInfoLog(shader, sizeof(message), NULL, message);
        fprintf(stderr, "%s\n", message);
    }
    assert(status && glGetError() == GL_NO_ERROR);
    return shader;
}

static void draw_gl_vertex_capacity(struct pipe_context *pipe)
{
    session = native_sample_preflight_session(opengpu_gallium_context_id(pipe), &sample_profile);
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_gl_vertex_draw;
    native_sync_wait = wait_gl_vertex_draw;

    const char *vertex =
        "attribute float a0,a1,a2,a3,a4,a5,a6,a7,a8,a9,a10,a11,a12,a13,a14;"
        "attribute vec4 a15; varying vec4 p0,p1,p2,p3;"
        "void main(){gl_Position=a15;p0=vec4(a0,a1,a2,a3);p1=vec4(a4,a5,a6,a7);"
        "p2=vec4(a8,a9,a10,a11);p3=vec4(a12,a13,a14,0.0);}";
    const char *fragment = "precision highp float;varying vec4 p0,p1,p2,p3;"
        "void main(){gl_FragColor=p0+p1+p2+p3;}";
    GLuint program = glCreateProgram();
    GLuint vs = compile_gl_shader(GL_VERTEX_SHADER, vertex);
    GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER, fragment);
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    for (unsigned i = 0; i < GL_ATTRIBUTES; i++) {
        char name[8];
        snprintf(name, sizeof(name), "a%u", i);
        glBindAttribLocation(program, i, name);
    }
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

    GLuint framebuffer, color;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glGenRenderbuffers(1, &color);
    glBindRenderbuffer(GL_RENDERBUFFER, color);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glGetError() == GL_NO_ERROR);

    GLuint buffers[GL_ATTRIBUTES];
    glGenBuffers(GL_ATTRIBUTES, buffers);
    for (unsigned i = 0; i < GL_ATTRIBUTES; i++) {
        char name[8];
        snprintf(name, sizeof(name), "a%u", i);
        assert(glGetAttribLocation(program, name) == (GLint)i);
        glBindBuffer(GL_ARRAY_BUFFER, buffers[i]);
        float data[GL_ATTRIBUTE_OFFSET / sizeof(float) + ARRAY_SIZE(gl_positions)] = {0};
        const bool position = i + 1 == GL_ATTRIBUTES;
        const unsigned count = position ? ARRAY_SIZE(gl_positions) : 3u;
        for (unsigned n = 0; n < count; n++)
            data[GL_ATTRIBUTE_OFFSET / sizeof(float) + n] = position ? gl_positions[n] : (float)(i + 1) / 256.0f;
        glBufferData(GL_ARRAY_BUFFER, GL_ATTRIBUTE_OFFSET + sizeof(float) * count, data, GL_STATIC_DRAW);
        glVertexAttribPointer(i, position ? 4 : 1, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)GL_ATTRIBUTE_OFFSET);
        glEnableVertexAttribArray(i);
    }
    assert(glGetError() == GL_NO_ERROR);
    glEnableVertexAttribArray(GL_ATTRIBUTES);
    assert(glGetError() == GL_INVALID_VALUE);
    glViewport(0, 0, WIDTH, HEIGHT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(sample_expected.submits == 1 && sample_expected.waits == 1 && glGetError() == GL_NO_ERROR);
    if (sample_live_directory) {
        GLubyte pixels[WIDTH * HEIGHT * 4];
        const GLubyte expected[] = {28, 32, 36, 24};
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned i = 0; i < WIDTH * HEIGHT; i++) {
            const GLubyte *color = pixels + 4 * i;
            if (memcmp(color, expected, sizeof(expected))) {
                fprintf(stderr, "GLES pixel (%u, %u) returned %u %u %u %u\n",
                        i % WIDTH, i / WIDTH, color[0], color[1], color[2], color[3]);
                assert(!"GLES readback differs from original vertex contributions");
            }
        }
    }

    glDeleteBuffers(GL_ATTRIBUTES, buffers);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    assert(glGetError() == GL_NO_ERROR);
}

int main(int argc, char **argv)
{
    assert(argc >= 1 && argc <= 3);
    assert(!getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_GL_VERSION_OVERRIDE"));
    if (argc >= 2) {
        assert(!native_sample_preflight_profile(argv[1], &sample_profile));
        native_parameter_query = sample_preflight_parameter;
    }
    if (argc == 3)
        sample_live_directory = argv[2];

    struct pipe_screen *screen = opengpu_drm_screen_create(7, NULL);
    assert(screen && (!!opengpu_screen_sample_runtime(screen) == (argc >= 2)));
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_OPENGL_ES2, .major = 2};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));

    GLint limit = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &limit);
    assert(glGetError() == GL_NO_ERROR && limit == (argc >= 2 ? GL_ATTRIBUTES : 8));
    printf("%s reports GL_MAX_VERTEX_ATTRIBS = %d\n", (const char *)glGetString(GL_VERSION), limit);
    if (argc >= 2)
        draw_gl_vertex_capacity(context->pipe);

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
    no_leaks();
    if (sample_live_directory)
        puts("Public GLES draw matched sixteen vertex bindings, image readback and observed context cleanup.");
    else if (argc >= 2)
        puts("Public GLES draw checked sixteen vertex bindings and modeled retirement.");
    return 0;
}
