/* SPDX-License-Identifier: MIT */
/* Offscreen GLES 3.1 indirect dispatch across a 4 KiB page boundary. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <gbm.h>

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void fail(const char *where)
{
    fprintf(stderr, "gl_compute_indirect: %s (GL 0x%x, EGL 0x%x)\n",
            where, glGetError(), eglGetError());
    exit(EXIT_FAILURE);
}

static GLuint make_program(void)
{
    const char *source =
        "#version 310 es\n"
        "precision highp int;\n"
        "layout(local_size_x=2) in;\n"
        "layout(std430, binding=0) buffer Output { uvec4 values[]; };\n"
        "void main() {\n"
        "  uint group = gl_WorkGroupID.x + gl_NumWorkGroups.x *\n"
        "      (gl_WorkGroupID.y + gl_NumWorkGroups.y * gl_WorkGroupID.z);\n"
        "  uint index = group * 2u + gl_LocalInvocationIndex;\n"
        "  values[1u + index] = uvec4(gl_NumWorkGroups, gl_WorkGroupID.z * 100u + gl_GlobalInvocationID.x);\n"
        "}\n";
    GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
    GLint ok = 0;
    char log[1024] = {0};

    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        fprintf(stderr, "%s\n", log);
        fail("compile");
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, shader);
    glDeleteShader(shader);
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        glGetProgramInfoLog(program, sizeof(log), NULL, log);
        fprintf(stderr, "%s\n", log);
        fail("link");
    }
    return program;
}

static void check_buffer(GLenum target, const void *expected, size_t bytes)
{
    const uint8_t *got = glMapBufferRange(target, 0, bytes, GL_MAP_READ_BIT);
    if (!got)
        fail("map");
    for (size_t i = 0; i < bytes; ++i) {
        uint8_t want = ((const uint8_t *)expected)[i];
        if (got[i] != want) {
            fprintf(stderr, "gl_compute_indirect: target 0x%x byte %zu got 0x%02x expected 0x%02x\n",
                    target, i, got[i], want);
            exit(EXIT_FAILURE);
        }
    }
    if (glUnmapBuffer(target) != GL_TRUE || glGetError() != GL_NO_ERROR)
        fail("unmap");
}

static void dispatch(void)
{
    GLuint program = make_program(), buffers[2];
    uint32_t counts[2048], records[14][4];
    memset(counts, 0x6b, sizeof(counts));
    counts[1023] = 2;
    counts[1024] = 1;
    counts[1025] = 3;
    memset(records, 0x5a, sizeof(records));

    glUseProgram(program);
    glGenBuffers(2, buffers);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, buffers[0]);
    glBufferData(GL_DISPATCH_INDIRECT_BUFFER, sizeof(counts), counts, GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[1]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(records), records, GL_DYNAMIC_READ);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[1]);
    if (glGetError() != GL_NO_ERROR)
        fail("setup");

    glDispatchComputeIndirect(4093);
    if (glGetError() != GL_INVALID_VALUE || glGetError() != GL_NO_ERROR)
        fail("unaligned argument offset");
    glDispatchComputeIndirect(sizeof(counts) - 8);
    if (glGetError() != GL_INVALID_OPERATION || glGetError() != GL_NO_ERROR)
        fail("truncated argument record");
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    check_buffer(GL_SHADER_STORAGE_BUFFER, records, sizeof(records));
    check_buffer(GL_DISPATCH_INDIRECT_BUFFER, counts, sizeof(counts));
    puts("gl_compute_indirect: unaligned and truncated arguments rejected PASS");

    glDispatchComputeIndirect(4092);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glFinish();
    if (glGetError() != GL_NO_ERROR)
        fail("dispatch or barrier");

    /* Four global X coordinates in each of three Z planes. Leave the
     * first and last 16 bytes as guards. */
    for (unsigned z = 0; z < 3; ++z)
        for (unsigned x = 0; x < 4; ++x) {
            uint32_t *record = records[1 + z * 4 + x];
            record[0] = 2;
            record[1] = 1;
            record[2] = 3;
            record[3] = z * 100 + x;
        }
    check_buffer(GL_SHADER_STORAGE_BUFFER, records, sizeof(records));
    puts("gl_compute_indirect: 12 invocations and guards PASS");
    check_buffer(GL_DISPATCH_INDIRECT_BUFFER, counts, sizeof(counts));
    puts("gl_compute_indirect: cross-page arguments unchanged PASS");
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(2, buffers);
    if (glGetError() != GL_NO_ERROR)
        fail("cleanup");
}

int main(void)
{
    const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE};
    const EGLint version[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE};
    EGLConfig config;
    EGLint n = 0;
    GLint major = 0, minor = 0;

    if (getenv("MESA_GLES_VERSION_OVERRIDE") || getenv("MESA_GL_VERSION_OVERRIDE") ||
        getenv("MESA_EXTENSION_OVERRIDE"))
        fail("default capabilities required");
    int fd = open("/dev/dri/renderD128", O_RDWR);
    if (fd < 0)
        fail("open render node");
    struct gbm_device *gbm = gbm_create_device(fd);
    if (!gbm)
        fail("GBM device");
    EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, NULL);
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, NULL, NULL) ||
        !eglBindAPI(EGL_OPENGL_ES_API) || !eglChooseConfig(display, attrs, &config, 1, &n) || n != 1)
        fail("EGL display");
    EGLContext ctx = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
        fail("surfaceless context");
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *reported = (const char *)glGetString(GL_VERSION);
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (!renderer || strcmp(renderer, "opengpu") || !reported || major != 3 || minor < 1 ||
        glGetError() != GL_NO_ERROR)
        fail("expected OpenGPU GLES 3.1 or later");
    puts("gl_compute_indirect: requested OpenGL ES 3.1");
    printf("gl_compute_indirect: renderer %s, version %s\n", renderer, reported);
    fflush(stdout);
    dispatch();
    if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) ||
        !eglDestroyContext(display, ctx) || !eglTerminate(display))
        fail("EGL teardown");
    gbm_device_destroy(gbm);
    close(fd);
    return EXIT_SUCCESS;
}
