/* SPDX-License-Identifier: MIT */
/* The two independently arbitrated atomics may return different orders.
 * Correlate each pixel's pair with its counter-indexed SSBO store. */
static struct drm_opengpu_native_fragment_buffers public_fragment_views;

static int submit_public_fragment_buffers(unsigned long request, void *argument)
{
    assert(request == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    const struct drm_opengpu_submit_native_binned *draw = argument;
    assert(draw->version == OPENGPU_NATIVE_LAYERED_BUFFER_SUBMIT_VERSION && !draw->flags &&
           draw->plan_count == 1 && draw->reserved[1]);
    const struct drm_opengpu_native_fragment_buffers *views = (const void *)(uintptr_t)draw->reserved[1];
    assert(views->readable == 3 && views->writable == 2);
    assert(views->storage[0].offset == 256 && views->storage[0].bytes == 16);
    assert(views->storage[1].offset == 256 && views->storage[1].bytes == 32);
    assert(views->counter.offset == 16 && views->counter.bytes == 32);
    assert(views->storage[0].handle && views->storage[1].handle && views->counter.handle &&
           views->storage[0].handle != views->storage[1].handle &&
           views->storage[0].handle != views->counter.handle && views->storage[1].handle != views->counter.handle);
    public_fragment_views = *views;
    return submit_public_textured_draw(argument);
}

static int wait_public_fragment_buffers(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    native_sample_gl_buffers_live(session, sample_live_directory, &sample_live_plan, public_texture_color,
                                  &public_fragment_views);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static int public_es31_fragment_buffers(const char *graphics_profile, const char *compute_profile,
                                        const char *directory)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_fragment_buffers, false);
    native_sync_wait = wait_public_fragment_buffers;
    check_default_es31_version(&manager);
    check_graphics_storage_limits(&manager, true);
    gl_require_integer(GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS, 4);
    gl_require_integer(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, 4);
    gl_require_integer(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, 256);
    gl_require_integer(GL_MAX_COMBINED_ATOMIC_COUNTERS, 8);
    gl_require_integer(GL_MAX_COMBINED_ATOMIC_COUNTER_BUFFERS, 1);
    gl_require_integer(GL_MAX_ATOMIC_COUNTER_BUFFER_SIZE, 32);

    GLuint framebuffer, buffers[3];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA32UI, 1, 2, 2);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearBufferuiv(GL_COLOR, 0, (GLuint[4]){0});
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, 2, 2);

    const GLenum targets[] = {GL_SHADER_STORAGE_BUFFER, GL_SHADER_STORAGE_BUFFER, GL_ATOMIC_COUNTER_BUFFER};
    const GLuint bindings[] = {3, 1, 0};
    const GLintptr offsets[] = {256, 256, 16};
    const GLsizeiptr sizes[] = {16, 32, 32};
    GLuint words[3][80];
    memset(words, 0xa5, sizeof(words));
    words[0][64] = 7;
    words[1][64] = 11;
    words[2][7] = 0;
    glGenBuffers(3, buffers);
    for (unsigned i = 0; i < ARRAY_SIZE(buffers); ++i) {
        glBindBuffer(targets[i], buffers[i]);
        glBufferData(targets[i], sizeof(words[i]), words[i], GL_DYNAMIC_COPY);
        glBindBufferRange(targets[i], bindings[i], buffers[i], offsets[i], sizes[i]);
    }
    assert(glGetError() == GL_NO_ERROR);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, buffers[0]);
    assert(glGetError() == GL_INVALID_VALUE);
    glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, buffers[2]);
    assert(glGetError() == GL_INVALID_VALUE);

    const GLuint program = link_gl_program(
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}",
        "#version 310 es\nprecision highp int;"
        "layout(std430,binding=3) readonly buffer InputBlock {uint x;} src;"
        "layout(std430,binding=1) buffer ResultBlock {uint sum; uint old[4];} dst;"
        "layout(binding=0,offset=12) uniform highp atomic_uint counter;"
        "layout(location=0) out uvec4 color;"
        "void main(){uint value=src.x; uint old=atomicAdd(dst.sum,value);"
        "uint prior=atomicCounterIncrement(counter); dst.old[prior]=old;"
        "color=uvec4(value,old,prior,1u);}", 1, NULL);
    glUseProgram(program);
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    const PFNGLMEMORYBARRIERPROC barrier = (PFNGLMEMORYBARRIERPROC)_glapi_get_proc_address("glMemoryBarrier");
    assert(barrier);
    barrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLuint pixels[4][4];
        glReadPixels(0, 0, 2, 2, GL_RGBA_INTEGER, GL_UNSIGNED_INT, pixels);
        assert(glGetError() == GL_NO_ERROR);
        unsigned counters = 0, sums = 0;
        for (unsigned i = 0; i < ARRAY_SIZE(pixels); ++i) {
            const GLuint old = pixels[i][1], prior = pixels[i][2];
            assert(pixels[i][0] == 7 && pixels[i][3] == 1 && prior < 4);
            assert(old >= 11 && old <= 32 && (old - 11) % 7 == 0);
            counters |= 1u << prior;
            sums |= 1u << ((old - 11) / 7);
            words[1][65 + prior] = old;
        }
        assert(counters == 15 && sums == 15);
        words[1][64] = 39;
        words[2][7] = 4;
        for (unsigned i = 0; i < ARRAY_SIZE(buffers); ++i) {
            glBindBuffer(targets[i], buffers[i]);
            const void *mapped = glMapBufferRange(targets[i], 0, sizeof(words[i]), GL_MAP_READ_BIT);
            assert(mapped && !memcmp(mapped, words[i], sizeof(words[i])));
            assert(glUnmapBuffer(targets[i]) && glGetError() == GL_NO_ERROR);
        }
    }

    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(3, buffers);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    puts(directory ? "Default GLES 3.1 fragment SSBO and counter readback passed." :
                     "Default GLES 3.1 fragment SSBO and counter submission passed CPU preflight.");
    return 0;
}
