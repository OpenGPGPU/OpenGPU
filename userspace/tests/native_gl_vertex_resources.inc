/* SPDX-License-Identifier: MIT */
#include "GLES2/gl2.h"
#include "GLES2/gl2ext.h"
#include "frontend/api.h"
#include "mapi/glapi/glapi.h"

enum { GL_ATTRIBUTES = 16, GL_ATTRIBUTE_OFFSET = 64, GL_COLOR_TARGETS = 4 };
enum gl_draw_case { GL_VERTEX_CAPACITY, GL_DRAW_BUFFERS, GL_SPARSE_DRAW_BUFFERS };

static const float gl_positions[] = {
    -1.0f, -1.0f, 0.0f, 1.0f,
     3.0f, -1.0f, 0.0f, 1.0f,
    -1.0f,  3.0f, 0.0f, 1.0f,
};
static unsigned gl_color_handles[GL_COLOR_TARGETS];
static enum gl_draw_case gl_case;

static unsigned active_gl_colors(void)
{
    switch (gl_case) {
    case GL_DRAW_BUFFERS: return 0xf;
    case GL_SPARSE_DRAW_BUFFERS: return 0xa;
    default: return 1;
    }
}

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
    const unsigned attributes = gl_case == GL_SPARSE_DRAW_BUFFERS ? 1 : GL_ATTRIBUTES;
    for (unsigned i = 0; i < attributes; i++) {
        const struct drm_opengpu_compute_uniform_view *binding = &plan->bindings[i];
        const float value = (float)(i + 1) / 256.0f;
        const float values[] = {value, value, value};
        const bool position = i + 1 == attributes;
        const size_t bytes = position ? sizeof(gl_positions) : sizeof(values);
        assert(binding->handle > 0 && binding->handle < next_bo && bos[binding->handle].data);
        assert(binding->offset == GL_ATTRIBUTE_OFFSET && binding->bytes == bytes);
        assert(binding->offset + bytes <= bos[binding->handle].size);
        assert(!memcmp(bos[binding->handle].data + binding->offset,
                       position ? gl_positions : values, bytes));
        for (unsigned j = 0; j < i; j++)
            assert(plan->bindings[j].handle != binding->handle);
    }
    unsigned color_mask = 0;
    for (unsigned i = 0; i < request->resource_count; i++) {
        if (images[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        const unsigned slot = images[i].index, handle = images[i].gem_handle;
        assert(slot < GL_COLOR_TARGETS && !gl_color_handles[slot] && images[i].access == 3);
        assert(handle > 0 && handle < next_bo && bos[handle].data);
        for (unsigned j = 0; j < GL_COLOR_TARGETS; j++)
            assert(gl_color_handles[j] != handle);
        gl_color_handles[slot] = handle;
        color_mask |= 1u << slot;
        if (gl_case == GL_SPARSE_DRAW_BUFFERS) {
            const GLubyte clear[] = {255, 255, 0, 255};
            assert(!memcmp(bos[handle].data, clear, sizeof(clear)));
            assert(memcmp(bos[handle].data + (HEIGHT - 1) * WIDTH * 4, clear, sizeof(clear)));
        }
    }
    assert(color_mask == active_gl_colors() && !native_kernel_syncobj_register(session, request->out_syncobj));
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
    native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, gl_color_handles,
        gl_case == GL_DRAW_BUFFERS ? GL_COLOR_TARGETS : 1);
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

    const bool sparse = gl_case == GL_SPARSE_DRAW_BUFFERS;
    const unsigned attributes = sparse ? 1 : GL_ATTRIBUTES;
    const unsigned targets = gl_case == GL_VERTEX_CAPACITY ? 1 : GL_COLOR_TARGETS;
    const char *vertex = sparse ? "attribute vec4 a0; void main(){gl_Position=a0;}" :
        "attribute float a0,a1,a2,a3,a4,a5,a6,a7,a8,a9,a10,a11,a12,a13,a14;"
        "attribute vec4 a15; varying vec4 p0,p1,p2,p3;"
        "void main(){gl_Position=a15;p0=vec4(a0,a1,a2,a3);p1=vec4(a4,a5,a6,a7);"
        "p2=vec4(a8,a9,a10,a11);p3=vec4(a12,a13,a14,0.0);}";
    const char *fragment;
    if (sparse) {
        fragment = "precision highp float;void main(){gl_FragColor=vec4(0.125,0.25,0.5,1.0);}";
    } else if (gl_case == GL_DRAW_BUFFERS) {
        fragment = "#extension GL_EXT_draw_buffers : require\n"
            "precision highp float;varying vec4 p0,p1,p2,p3;"
            "void main(){vec4 sum=p0+p1+p2+p3;"
            "gl_FragData[0]=sum;gl_FragData[1]=sum.yxwz;"
            "gl_FragData[2]=sum.zxwy;gl_FragData[3]=sum.wxyz;}";
    } else {
        fragment = "precision highp float;varying vec4 p0,p1,p2,p3;"
            "void main(){gl_FragColor=p0+p1+p2+p3;}";
    }
    GLuint program = glCreateProgram();
    GLuint vs = compile_gl_shader(GL_VERTEX_SHADER, vertex);
    GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER, fragment);
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    for (unsigned i = 0; i < attributes; i++) {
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

    GLuint framebuffer, colors[GL_COLOR_TARGETS];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glGenRenderbuffers(targets, colors);
    for (unsigned i = 0; i < targets; i++) {
        glBindRenderbuffer(GL_RENDERBUFFER, colors[i]);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES, WIDTH, HEIGHT);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_RENDERBUFFER, colors[i]);
    }
    if (targets > 1) {
        PFNGLDRAWBUFFERSEXTPROC draw_buffers = (PFNGLDRAWBUFFERSEXTPROC)_glapi_get_proc_address("glDrawBuffersEXT");
        assert(draw_buffers && glGetError() == GL_NO_ERROR);
        GLenum attachments[GL_COLOR_TARGETS + 1] = {GL_NONE};
        for (unsigned i = 0; i < targets; i++)
            if (active_gl_colors() & (1u << i))
                attachments[i] = GL_COLOR_ATTACHMENT0 + i;
        draw_buffers(targets, attachments);
        assert(glGetError() == GL_NO_ERROR);
        draw_buffers(targets + 1, attachments);
        assert(glGetError() == GL_INVALID_VALUE);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + targets, GL_RENDERBUFFER, colors[0]);
        assert(glGetError() == GL_INVALID_OPERATION);
    }
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glGetError() == GL_NO_ERROR);
    if (sparse) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, WIDTH, HEIGHT - 1);
        glClearColor(1, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
        assert(glGetError() == GL_NO_ERROR);
    }

    GLuint buffers[GL_ATTRIBUTES];
    glGenBuffers(attributes, buffers);
    for (unsigned i = 0; i < attributes; i++) {
        char name[8];
        snprintf(name, sizeof(name), "a%u", i);
        assert(glGetAttribLocation(program, name) == (GLint)i);
        glBindBuffer(GL_ARRAY_BUFFER, buffers[i]);
        float data[GL_ATTRIBUTE_OFFSET / sizeof(float) + ARRAY_SIZE(gl_positions)] = {0};
        const bool position = i + 1 == attributes;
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
        const GLubyte expected[GL_COLOR_TARGETS][4] = {
            {28, 32, 36, 24}, {32, 28, 24, 36}, {36, 28, 24, 32}, {24, 28, 32, 36},
        };
        GLuint read_framebuffer;
        glGenFramebuffers(1, &read_framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, read_framebuffer);
        for (unsigned slot = 0; slot < targets; slot++) {
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colors[slot]);
            assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            assert(glGetError() == GL_NO_ERROR);
            for (unsigned i = 0; i < WIDTH * HEIGHT; i++) {
                const GLubyte *color = pixels + 4 * i;
                if (memcmp(color, expected[slot], sizeof(expected[slot]))) {
                    fprintf(stderr, "GLES attachment %u pixel (%u, %u) returned %u %u %u %u\n",
                            slot, i % WIDTH, i / WIDTH, color[0], color[1], color[2], color[3]);
                    assert(!"GLES readback differs from original fragment outputs");
                }
            }
        }
        glDeleteFramebuffers(1, &read_framebuffer);
    }

    glDeleteBuffers(attributes, buffers);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(targets, colors);
    assert(glGetError() == GL_NO_ERROR);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "--draw-buffers"))
        gl_case = GL_DRAW_BUFFERS;
    else if (argc >= 2 && !strcmp(argv[1], "--sparse-draw-buffers"))
        gl_case = GL_SPARSE_DRAW_BUFFERS;
    if (gl_case != GL_VERTEX_CAPACITY) {
        argc--;
        argv++;
        assert(argc >= 2);
    }
    assert(argc >= 1 && argc <= 3);
    assert(gl_case != GL_SPARSE_DRAW_BUFFERS || argc == 2);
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
    GLint draw_buffers = 0, color_attachments = 0;
    glGetIntegerv(GL_MAX_DRAW_BUFFERS_EXT, &draw_buffers);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS_EXT, &color_attachments);
    assert(glGetError() == GL_NO_ERROR && draw_buffers == (argc >= 2 ? GL_COLOR_TARGETS : 1));
    assert(color_attachments == draw_buffers);
    printf("%s reports GL_MAX_VERTEX_ATTRIBS=%d, GL_MAX_DRAW_BUFFERS=%d, GL_MAX_COLOR_ATTACHMENTS=%d\n",
           (const char *)glGetString(GL_VERSION), limit, draw_buffers, color_attachments);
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
        printf("Public GLES draw matched sixteen vertex bindings, %d image readbacks and observed context cleanup.\n",
               gl_case == GL_DRAW_BUFFERS ? draw_buffers : 1);
    else if (gl_case == GL_SPARSE_DRAW_BUFFERS)
        puts("Public GLES sparse draw buffers matched color slots 1 and 3, scissored clear and modeled retirement.");
    else if (argc >= 2)
        printf("Public GLES draw checked sixteen vertex bindings, %d color targets and modeled retirement.\n",
               gl_case == GL_DRAW_BUFFERS ? draw_buffers : 1);
    return 0;
}
