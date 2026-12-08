/* SPDX-License-Identifier: MIT */

#include "opengpu_native_advanced_blend_abi.h"

typedef void (GL_APIENTRYP gl_blend_barrier_fn)(void);

static unsigned advanced_blend_image;
static bool advanced_blend_srgb;

static int submit_public_advanced_blend(unsigned long ioctl, void *argument)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(sample_expected.submits < 2 && request->plan_count == 1 &&
           request->version == OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION);
    const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
    const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)request->states;
    const unsigned mask = sample_expected.submits ? 13 : 15;
    assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE_WORD] == 0 &&
           frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT_WORD] ==
               (advanced_blend_srgb ? OPENGPU_TEXTURE_FORMAT_SRGB8_ALPHA8 : OPENGPU_TEXTURE_FORMAT_RGBA32F) &&
           frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_CHANNELMASK_WORD] == mask &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_VERSION_WORD] ==
               OPENGPU_NATIVE_ADVANCED_BLEND_FRAGMENT_STATE_PAYLOAD_VERSION &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_BLEND_VERSION_WORD] ==
               OPENGPU_NATIVE_ADVANCED_BLEND_BLEND_STATE_VERSION &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_BLEND_BUFFERS0_WORD] == ((mask << 23) | (1u << 27) | 1u));
    const struct opengpu_native_frame_resource *resources = (const void *)(uintptr_t)request->resources;
    unsigned image = 0;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (resources[i].role == OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE) {
            assert(!image && resources[i].index == 0 && resources[i].access == 3);
            image = resources[i].gem_handle;
        }
    }
    assert(image && (!sample_expected.submits || advanced_blend_image == image));
    advanced_blend_image = image;
    assert(!native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    sample_live_plan = plan->draw;
    assert(request->fence_seqno);
    sample_expected.syncobj = request->out_syncobj;
    ++sample_expected.submits;
    return 0;
}

static int wait_public_advanced_blend(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    if (!sample_expected.waits) {
        native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, 1,
            &advanced_blend_image, 1, true);
    } else {
        assert(sample_expected.waits == 1);
        native_sample_gl_continue_draw_live(session, sample_live_directory, &sample_live_plan, NULL, NULL,
            &advanced_blend_image, 1);
    }
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static void draw_public_advanced_blend(struct pipe_context *pipe)
{
    const gl_blend_barrier_fn barrier = (gl_blend_barrier_fn)_glapi_get_proc_address("glBlendBarrierKHR");
    assert(barrier);
    session = sample_preflight_open_session(opengpu_gallium_context_id(pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_public_advanced_blend;
    native_sync_wait = wait_public_advanced_blend;

    GLuint framebuffer, buffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLenum format = advanced_blend_srgb ? GL_SRGB8_ALPHA8 : GL_RGBA32F;
    const GLuint image = new_sample_renderbuffer(NULL, format, 1, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, image);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glDisable(GL_DITHER);
    glClearColor(0.125f, 0.25f, 0.0625f, advanced_blend_srgb ? 0.625f : 0.5f);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(0, 0, WIDTH, HEIGHT);

    const GLuint program = link_gl_program("#version 300 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 300 es\n#extension GL_KHR_blend_equation_advanced : require\n"
        "precision highp float; layout(blend_support_multiply) out; out vec4 color;"
        "void main(){color=vec4(0.5,0.125,0.25,0.5);}", 1, NULL);
    glUseProgram(program);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(gl_positions), gl_positions, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, NULL);
    glEnableVertexAttribArray(0);
    glEnable(GL_BLEND);

    glBlendEquation(GL_SCREEN_KHR);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    assert(glGetError() == GL_INVALID_OPERATION && !sample_expected.submits);
    glBlendEquation(GL_MULTIPLY_KHR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1);
    barrier();
    assert(glGetError() == GL_NO_ERROR && sample_expected.waits == 1);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 2 && sample_expected.waits == 2);

    if (sample_live_directory) {
        const GLfloat expected_float[] = {0.5f, 0.21875f, 0.19140625f, 0.875f};
        const GLubyte expected_srgb[] = {171, 125, 109, 231};
        _Alignas(GLfloat) GLubyte pixels[WIDTH * HEIGHT * sizeof(expected_float)];
        const void *expected = advanced_blend_srgb ? (const void *)expected_srgb : (const void *)expected_float;
        const size_t bytes = advanced_blend_srgb ? sizeof(expected_srgb) : sizeof(expected_float);
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, advanced_blend_srgb ? GL_UNSIGNED_BYTE : GL_FLOAT, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned i = 0; i < WIDTH * HEIGHT; ++i)
            assert(!memcmp(pixels + i * bytes, expected, bytes));
    }
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(1, &buffer);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &image);
    assert(glGetError() == GL_NO_ERROR);
}

static int public_advanced_blend(const char *format, const char *path, const char *directory)
{
    assert(!getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_GLSL_VERSION_OVERRIDE") &&
           !getenv("MESA_EXTENSION_OVERRIDE"));
    advanced_blend_srgb = !strcmp(format, "srgb");
    assert(advanced_blend_srgb || !strcmp(format, "rgba32f"));
    sample_preflight_load(path);
    struct pipe_screen *screen = sample_preflight_screen();
    assert(screen && opengpu_screen_sample_runtime(screen));
    const bool advanced = opengpu_screen_joint_advanced_blend(screen);
    assert(!!screen->get_param(screen, PIPE_CAP_BLEND_EQUATION_ADVANCED) == advanced && (!directory || advanced));
    sample_live_directory = directory;
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_OPENGL_ES2, .major = 2};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && !!strstr(extensions, "GL_KHR_blend_equation_advanced ") == advanced);
    if (advanced)
        draw_public_advanced_blend(context->pipe);
    assert(st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    manager.destroy(&manager);
    screen->destroy(screen);
    if (advanced) {
        for (unsigned h = 1; h < next_bo; ++h)
            if (bos[h].native_owned)
                maybe_free(h);
        assert(!native_kernel_session_destroy(session));
    }
    native_kernel_profile_destroy(profile);
    no_leaks();
    const char *name = advanced_blend_srgb ? "sRGB" : "RGBA32F";
    if (directory)
        printf("Default OpenGL ES advanced blend Multiply with %s completed with device readback.\n", name);
    else if (advanced)
        printf("Default OpenGL ES advanced blend Multiply with %s passed barrier and modeled retirement.\n", name);
    else
        puts("Default OpenGL ES without GAB1 withheld advanced blending.");
    return 0;
}
