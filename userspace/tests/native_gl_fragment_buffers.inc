/* SPDX-License-Identifier: MIT */
/* The two independently arbitrated atomics may return different orders.
 * Correlate each pixel's pair with its counter-indexed SSBO store. */
static struct drm_opengpu_native_fragment_buffers public_fragment_views;
static unsigned public_fragment_bindings[4];
static bool short_fragment_output;

static int submit_public_fragment_buffers(unsigned long request, void *argument)
{
    assert(request == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    const struct drm_opengpu_submit_native_binned *draw = argument;
    const unsigned flags = short_fragment_output ? OPENGPU_GRAPHICS_UNIFORM_BOUNDS |
        OPENGPU_VERTEX_ATTRIBUTE_BOUNDS | OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS | OPENGPU_FRAGMENT_BUFFER_BOUNDS : 0;
    assert(draw->version == OPENGPU_NATIVE_LAYERED_BUFFER_SUBMIT_VERSION && draw->flags == flags &&
           draw->plan_count == 1 && draw->reserved[1]);
    const struct drm_opengpu_native_fragment_buffers *views = (const void *)(uintptr_t)draw->reserved[1];
    assert(views->readable == 15);
    assert(views->counter.handle && views->counter.offset == 16 && views->counter.bytes == (short_fragment_output ? 28 : 32));
    for (unsigned i = 0; i < 4; ++i) {
        const struct drm_opengpu_compute_uniform_view *view = &views->storage[i];
        const bool output = public_fragment_bindings[i] == 1;
        assert(!!(views->writable & (1u << i)) == output);
        assert(view->handle && view->handle != views->counter.handle &&
               view->offset == 256 && view->bytes == (output && !short_fragment_output ? 32 : 16));
        for (unsigned j = 0; j < i; ++j)
            assert(view->handle != views->storage[j].handle);
    }
    if (short_fragment_output) {
        const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)draw->plans;
        const struct drm_opengpu_native_uniform_stage *u = &plan->draw.fragment_uniforms;
        assert(u->active_mask == 1 && u->blocks[0].bytes == 4 && u->blocks[0].offset == 256);
        for (unsigned i = 0; i < 4; ++i)
            if (public_fragment_bindings[i] == 3)
                assert(u->blocks[0].handle == views->storage[i].handle);
    }
    public_fragment_views = *views;
    return submit_public_textured_draw(argument);
}

static int wait_public_fragment_buffers(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    native_sample_gl_buffers_live(session, sample_live_directory, &sample_live_plan, public_texture_color,
                                  &public_fragment_views, public_fragment_bindings);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static int missing_fragment_buffer_parameter(unsigned param, uint64_t *value)
{
    return param == OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS ? -EINVAL : sample_preflight_parameter(param, value);
}

static int missing_fragment_image_parameter(unsigned param, uint64_t *value)
{
    return param == OPENGPU_PARAM_NATIVE_FRAGMENT_IMAGES ? -EINVAL : sample_preflight_parameter(param, value);
}

static void check_fragment_buffer_boundaries(struct pipe_screen *screen)
{
    /* A legacy kernel cannot supply the protected task even if the hardware
     * reports GNP1 support. Keep independent compute resources available. */
    native_parameter_query = missing_fragment_buffer_parameter;
    const enum pipe_shader_cap caps[] = {PIPE_SHADER_CAP_MAX_SHADER_BUFFERS, PIPE_SHADER_CAP_MAX_SHADER_IMAGES,
        PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTERS, PIPE_SHADER_CAP_MAX_HW_ATOMIC_COUNTER_BUFFERS};
    const unsigned limits[] = {4, 4, 8, 1};
    for (unsigned i = 0; i < ARRAY_SIZE(caps); ++i) {
        assert(!screen->get_shader_param(screen, PIPE_SHADER_FRAGMENT, caps[i]));
        assert(screen->get_shader_param(screen, PIPE_SHADER_COMPUTE, caps[i]) == (int)limits[i]);
    }
    native_parameter_query = missing_fragment_image_parameter;
    assert(!screen->get_shader_param(screen, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_SHADER_IMAGES));
    assert(screen->get_shader_param(screen, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_SHADER_BUFFERS) == 4);
    assert(screen->get_shader_param(screen, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_MAX_SHADER_IMAGES) == 4);
    native_parameter_query = sample_preflight_parameter;

    /* Sharing the last binding keeps all five SSBOs individually legal
     * while exceeding the active block limit at link time. */
    const struct { const char *source, *diagnostic; } invalid[] = {
        {"layout(std430,binding=0) readonly buffer A {uint a;};"
         "layout(std430,binding=1) readonly buffer B {uint b;};"
         "layout(std430,binding=2) readonly buffer C {uint c;};"
         "layout(std430,binding=3) readonly buffer D {uint d;};"
         "layout(std430,binding=3) readonly buffer E {uint e;};"
         "void main(){result=a+b+c+d+e;}", "fragment shader storage blocks"},
        {"layout(r32ui,binding=0) readonly uniform highp uimage2D a[4];"
         "layout(r32ui,binding=0) readonly uniform highp uimage2D b;"
         "void main(){result=imageLoad(a[0],ivec2(0)).x+imageLoad(a[1],ivec2(0)).x+"
         "imageLoad(a[2],ivec2(0)).x+imageLoad(a[3],ivec2(0)).x+imageLoad(b,ivec2(0)).x;}",
         "fragment shader image uniforms"},
        {"layout(binding=0,offset=0) uniform highp atomic_uint c[9];"
         "void main(){result=atomicCounter(c[8]);}", "fragment shader atomic counters"},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(invalid); ++i) {
        char text[GL_BLOCK_SHADER_BYTES];
        append_block_source(text, 0, "#version 310 es\nprecision highp int; layout(location=0) out uint result; %s",
                            invalid[i].source);
        const GLuint pair[] = {
            compile_gl_shader(GL_VERTEX_SHADER, "#version 310 es\nvoid main(){gl_Position=vec4(0.0);}"),
            compile_gl_shader(GL_FRAGMENT_SHADER, text),
        };
        check_stage_output_program(pair, ARRAY_SIZE(pair), invalid[i].diagnostic);
    }
}

static int public_fragment_buffers(const char *graphics_profile, const char *compute_profile,
                                        const char *directory, bool robust)
{
    short_fragment_output = robust;
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context_ex(&manager, graphics_profile, directory,
        submit_public_fragment_buffers, false, robust, false, robust);
    native_sync_wait = wait_public_fragment_buffers;
    if (robust) {
        gl_require_integer(GL_MAJOR_VERSION, 3);
        gl_require_integer(GL_MINOR_VERSION, 2);
        GLboolean enabled = GL_FALSE;
        glGetBooleanv(GL_CONTEXT_ROBUST_ACCESS_KHR, &enabled);
        assert(glGetError() == GL_NO_ERROR && enabled);
    } else {
        check_default_es31_version(&manager);
        check_fragment_buffer_boundaries(manager.screen);
    }
    check_graphics_storage_limits(&manager, true);
    gl_require_integer(GL_MAX_COMBINED_SHADER_STORAGE_BLOCKS, 4);
    gl_require_integer(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, 4);
    gl_require_integer(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, 256);
    gl_require_integer(GL_MAX_COMBINED_ATOMIC_COUNTERS, 8);
    gl_require_integer(GL_MAX_COMBINED_ATOMIC_COUNTER_BUFFERS, 1);
    gl_require_integer(GL_MAX_ATOMIC_COUNTER_BUFFER_SIZE, 32);

    GLuint framebuffer, buffers[5];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLuint color = new_sample_renderbuffer(NULL, GL_RGBA32UI, 1, 2, 2);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glClearBufferuiv(GL_COLOR, 0, (GLuint[4]){0});
    /* A partial integer Z must decode to zero as a whole. Consuming its
     * three low bytes instead would clip the top of the triangle. */
    const GLint positions[] = {-1, -1, 0, 0, 3, -1, 0, 0, -1, 3, 0x010101, 0};
    const GLuint vertex = robust ? bind_gl_positions(positions, 43, 16, 2) : bind_gl_triangle();
    if (robust)
        glVertexAttribPointer(0, 4, GL_INT, GL_FALSE, 16, NULL);
    glViewport(0, 0, 2, 2);

    const GLenum targets[] = {GL_SHADER_STORAGE_BUFFER, GL_SHADER_STORAGE_BUFFER, GL_SHADER_STORAGE_BUFFER,
                              GL_SHADER_STORAGE_BUFFER, GL_ATOMIC_COUNTER_BUFFER};
    const GLuint bindings[] = {3, 1, 0, 2, 0};
    const GLintptr offsets[] = {256, 256, 256, 256, 16};
    const GLsizeiptr sizes[] = {16, 32, 16, 16, 32};
    GLuint words[5][80];
    memset(words, 0xa5, sizeof(words));
    words[0][64] = 7;
    words[1][64] = 11;
    words[2][64] = 5;
    words[3][64] = 2;
    /* Keep the ticket in range and seed the excluded increment with 12. */
    const GLuint initial[] = {1, 9, 11, 3, 14, 6, robust ? 0 : 12, robust ? 12 : 0};
    memcpy(&words[4][4], initial, sizeof(initial));
    glGenBuffers(ARRAY_SIZE(buffers), buffers);
    for (unsigned i = 0; i < ARRAY_SIZE(buffers); ++i) {
        glBindBuffer(targets[i], buffers[i]);
        glBufferData(targets[i], sizeof(words[i]), words[i], GL_DYNAMIC_COPY);
        /* Reflection still describes the complete block, even with a short binding. */
        const GLsizeiptr range = robust && i == 1 ? 16 : robust && i == 4 ? 28 : sizes[i];
        glBindBufferRange(targets[i], bindings[i], buffers[i], offsets[i], range);
    }
    assert(glGetError() == GL_NO_ERROR);
    glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 3, buffers[0], 4, 16);
    assert(glGetError() == GL_INVALID_VALUE);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, buffers[0]);
    assert(glGetError() == GL_INVALID_VALUE);
    glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, buffers[4]);
    assert(glGetError() == GL_INVALID_VALUE);

    /* Same GEM and offset as InputBlock. Only X is visible through the
     * UBO, while W in the original allocation contains 0xa5a5a5a5. */
    if (robust)
        glBindBufferRange(GL_UNIFORM_BUFFER, 5, buffers[0], 256, 4);
    assert(glGetError() == GL_NO_ERROR);
    char fragment[2048];
    const int length = snprintf(fragment, sizeof(fragment),
        "#version 310 es\nprecision highp int;%s"
        "layout(std430,binding=3) readonly buffer InputBlock {uint x;} src;"
        "layout(std430,binding=1) buffer ResultBlock {uint sum; uint old[4];} dst;"
        "layout(std430,binding=0) readonly buffer ExtraBlock {uint y;} extra;"
        "layout(std430,binding=2) readonly buffer ScaleBlock {uint z;} scale;"
        "layout(binding=0,offset=0) uniform highp atomic_uint c[8];"
        "layout(location=0) out uvec4 color;"
        "void main(){uint stamp=atomicCounterIncrement(c[0]);"
        "stamp|=atomicCounterDecrement(c[1])<<4; stamp|=atomicCounter(c[2])<<8;"
        "stamp|=atomicCounterIncrement(c[3])<<12; stamp|=atomicCounterDecrement(c[4])<<16;"
        "stamp|=atomicCounter(c[5])<<20; stamp|=atomicCounterIncrement(c[%u])<<24;"
        "uint value=src.x|(extra.y<<4)|(scale.z<<8);%s uint old=atomicAdd(dst.sum,value);"
        "uint prior=atomicCounterIncrement(c[%u]); dst.old[prior]=old;"
        "color=uvec4(value,old,prior,stamp);}",
        robust ? "layout(std140,binding=5) uniform ShortBlock {uvec4 data;} blockData;" : "",
        robust ? 7u : 6u, robust ? "value+=blockData.data.x+blockData.data.w;" : "", robust ? 6u : 7u);
    assert(length > 0 && (size_t)length < sizeof(fragment));
    const GLuint program = link_gl_program(
        robust ? "#version 310 es\n in vec4 a0; void main(){gl_Position=vec4(a0.xyz,1.0);}" :
                 "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}", fragment, 1, NULL);
    const PFNGLGETPROGRAMRESOURCEINDEXPROC get_index =
        (PFNGLGETPROGRAMRESOURCEINDEXPROC)_glapi_get_proc_address("glGetProgramResourceIndex");
    const PFNGLGETPROGRAMRESOURCEIVPROC get_properties =
        (PFNGLGETPROGRAMRESOURCEIVPROC)_glapi_get_proc_address("glGetProgramResourceiv");
    assert(get_index && get_properties);
    const char *blocks[] = {"InputBlock", "ResultBlock", "ExtraBlock", "ScaleBlock"};
    const GLenum props[] = {GL_BUFFER_BINDING, GL_BUFFER_DATA_SIZE, GL_REFERENCED_BY_FRAGMENT_SHADER};
    unsigned mask = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(blocks); ++i) {
        const GLuint slot = public_es31_find_program_resource(get_index, program, GL_SHADER_STORAGE_BLOCK,
                                                             blocks[i], ARRAY_SIZE(blocks));
        const GLint expected[] = {(GLint)bindings[i], (GLint)sizes[i], GL_TRUE};
        public_es31_check_resource_properties(get_properties, program, GL_SHADER_STORAGE_BLOCK, slot,
                                               props, expected, ARRAY_SIZE(props));
        public_fragment_bindings[slot] = bindings[i];
        mask |= 1u << slot;
    }
    assert(mask == 15);
    public_es31_check_resource_properties(get_properties, program, GL_ATOMIC_COUNTER_BUFFER, 0, props,
                                           (GLint[]){0, 32, GL_TRUE}, ARRAY_SIZE(props));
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
        const GLuint delta = robust ? 606 : 599;
        unsigned counters = 0, sums = 0, stamps[7] = {0};
        for (unsigned i = 0; i < ARRAY_SIZE(pixels); ++i) {
            const GLuint old = pixels[i][1], prior = pixels[i][2];
            assert(pixels[i][0] == delta && prior < 4 && !(pixels[i][3] >> 28));
            assert(old >= 11 && old <= 11 + 3 * delta && (old - 11) % delta == 0);
            counters |= 1u << prior;
            sums |= 1u << ((old - 11) / delta);
            for (unsigned j = 0; j < ARRAY_SIZE(stamps); ++j)
                stamps[j] |= 1u << ((pixels[i][3] >> (4 * j)) & 15);
            /* The fourth indexed store starts at byte 16, outside the short view. */
            if (!robust || prior < 3) words[1][65 + prior] = old;
        }
        /* Increment returns old, decrement returns new. Each counter may
         * independently assign its four results to the four pixels. */
        const unsigned expected[] = {15u << 1, 15u << 5, 1u << 11, 15u << 3, 15u << 10, 1u << 6, robust ? 1u : 15u << 12};
        assert(counters == 15 && sums == 15 && !memcmp(stamps, expected, sizeof(expected)));
        words[1][64] = 11 + 4 * delta;
        const GLuint final[] = {5, 5, 11, 7, 10, 6, robust ? 4 : 16, robust ? 12 : 4};
        memcpy(&words[4][4], final, sizeof(final));
        for (unsigned i = 0; i < ARRAY_SIZE(buffers); ++i) {
            glBindBuffer(targets[i], buffers[i]);
            const void *mapped = glMapBufferRange(targets[i], 0, sizeof(words[i]), GL_MAP_READ_BIT);
            assert(mapped && !memcmp(mapped, words[i], sizeof(words[i])));
            assert(glUnmapBuffer(targets[i]) && glGetError() == GL_NO_ERROR);
        }
    }

    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteBuffers(ARRAY_SIZE(buffers), buffers);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &color);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    if (robust) puts(directory ? "Robust GLES 3.2 short SSBO readback passed." :
                                 "Robust GLES 3.2 short SSBO submission passed CPU preflight.");
    else puts(directory ? "Default GLES 3.1 fragment SSBO and counter readback passed." :
                     "Default GLES 3.1 fragment SSBO and counter submission passed CPU preflight.");
    return 0;
}
