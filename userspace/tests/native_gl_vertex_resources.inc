/* SPDX-License-Identifier: MIT */
#include "GLES3/gl3.h"
#include "GLES3/gl31.h"
#include "GLES2/gl2ext.h"
#include "frontend/api.h"
#include "mapi/glapi/glapi.h"
#include "main/context.h"
#include "main/mtypes.h"
#include "state_tracker/st_extensions.h"
#include "opengpu_native_layered_abi.h"
#include "native_gl_uniform_blocks.inc"

enum { GL_ATTRIBUTES = 16, GL_ATTRIBUTE_OFFSET = 64, GL_COLOR_TARGETS = 4,
       GL_VARYING_SLOTS = 16, GL_EXTENDED_VIEWPORT = 8, GL_DEFAULT_VECTORS = 256 };
enum gl_draw_case { GL_VERTEX_CAPACITY, GL_DRAW_BUFFERS, GL_SPARSE_DRAW_BUFFERS, GL_VARYING_CAPACITY,
                    GL_DEFAULT_UNIFORM_CAPACITY, GL_UNIFORM_BLOCK_CAPACITY, GL_INSTANCED_ARRAYS,
                    GL_INSTANCED_ELEMENTS, GL_INSTANCED_CLIENT_ELEMENTS, GL_MIXED_FRAMEBUFFER, GL_TYPED_FRAMEBUFFER };

static const unsigned gl_mixed_widths[GL_COLOR_TARGETS] = {20, 4, 36, 52};
static const unsigned gl_mixed_heights[GL_COLOR_TARGETS] = {4, 7, 6, 5};
static const GLubyte gl_mixed_background[] = {255, 255, 0, 255};

static const float gl_positions[] = {
    -1.0f, -1.0f, 0.0f, 1.0f,
     3.0f, -1.0f, 0.0f, 1.0f,
    -1.0f,  3.0f, 0.0f, 1.0f,
};
static const float gl_varying_positions[] = {
    -1.0f, -1.0f, 0.0f, 1.0f,
     2.0f, -2.0f, 1.0f, 2.0f,
    -4.0f,  4.0f, -1.0f, 4.0f,
};
static unsigned gl_color_handles[GL_COLOR_TARGETS];
static enum gl_draw_case gl_case;

#ifdef OPENGPU_TEST_GPU_INDIRECT_DRAW
#include "native_gpu_indirect_draw.inc"
#endif
#include "native_gl_instancing.inc"

static unsigned gl_color_targets(void)
{
    return gl_case == GL_VERTEX_CAPACITY || gl_is_instanced_case() ? 1 : GL_COLOR_TARGETS;
}

static unsigned active_gl_colors(void)
{
    switch (gl_case) {
    case GL_UNIFORM_BLOCK_CAPACITY:
    case GL_DEFAULT_UNIFORM_CAPACITY:
    case GL_VARYING_CAPACITY:
    case GL_MIXED_FRAMEBUFFER:
    case GL_TYPED_FRAMEBUFFER:
    case GL_DRAW_BUFFERS: return 0xf;
    case GL_SPARSE_DRAW_BUFFERS: return 0xa;
    default: return 1;
    }
}

static unsigned default_uniform_word(unsigned stage, unsigned index)
{
    return 9 + (53 * stage + 7 * index + 3 * (index / 4)) % 109;
}

static unsigned varying_component(unsigned slot, unsigned vertex, unsigned channel)
{
    if (slot < GL_VARYING_SLOTS - 1)
        return 9 + (5 * slot + 3 * channel) % 37 + vertex * (3 + (slot + 2 * channel) % 7);
    const int base[] = {25, 34, 47, 55};
    return base[channel] + (int)gl_varying_positions[4 * vertex + channel];
}

static unsigned gl_attribute_values(unsigned binding, unsigned attributes, float values[12])
{
    if (binding + 1 == attributes) {
        const float *position = gl_case == GL_VARYING_CAPACITY ? gl_varying_positions : gl_positions;
        memcpy(values, position, sizeof(gl_positions));
        return 4;
    }
    if (gl_case == GL_VARYING_CAPACITY) {
        for (unsigned vertex = 0; vertex < 3; vertex++)
            for (unsigned channel = 0; channel < 4; channel++)
                values[4 * vertex + channel] =
                    varying_component(binding, vertex, channel) * (1u << (binding % 4)) / 1024.0f;
        return 4;
    }
    for (unsigned vertex = 0; vertex < 3; vertex++)
        values[vertex] = (float)(binding + 1) / 256.0f;
    return 1;
}

static int gl_manager_param(struct st_manager *manager, enum st_manager_param param)
{
    return 0;
}

static void verify_gl_default_upload(const struct drm_opengpu_native_draw_plan *plan)
{
    const struct drm_opengpu_native_uniform_stage *stages[] = {&plan->vertex_uniforms, &plan->fragment_uniforms};
    assert(stages[0]->defaults.handle != stages[1]->defaults.handle);
    for (unsigned s = 0; s < ARRAY_SIZE(stages); s++) {
        const struct drm_opengpu_compute_uniform_view *view = &stages[s]->defaults;
        assert(view->handle > 0 && view->handle < next_bo);
        assert(!view->offset && view->bytes == GL_DEFAULT_VECTORS * 4 * sizeof(float));
        assert(bos[view->handle].data && bos[view->handle].size >= view->bytes);
        for (unsigned i = 0; i < GL_DEFAULT_VECTORS * 4; i++) {
            float actual;
            memcpy(&actual, bos[view->handle].data + i * sizeof(float), sizeof(float));
            assert(actual == default_uniform_word(s, i) / 256.0f);
        }
    }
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
    const struct opengpu_native_binned_draw *draw = (const void *)(uintptr_t)request->draws;
    const bool instanced = gl_is_instanced_case();
    assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_COLORMASK_WORD] == 15);
    if (instanced)
        verify_gl_instanced_submit(plan, draw);
    else
        assert(!plan->indices.handle);
    if (gl_case == GL_UNIFORM_BLOCK_CAPACITY)
        verify_gl_block_submit(plan, true);
    if (gl_case == GL_DEFAULT_UNIFORM_CAPACITY) {
        assert(!plan->vertex_uniforms.active_mask && !plan->fragment_uniforms.active_mask);
        verify_gl_default_upload(plan);
    }
    if (gl_case == GL_VARYING_CAPACITY) {
        const unsigned mask = OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_VARYINGMASK_WORD;
        const unsigned flat = OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_FLATMASK_WORD;
        assert(draw->words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_VARYINGSLOTS_WORD] == GL_VARYING_SLOTS);
        assert(draw->words[mask] == UINT32_MAX && draw->words[mask + 1] == UINT32_MAX);
        assert(!draw->words[flat] && !draw->words[flat + 1]);
        assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VARYINGSLOTS_WORD] == GL_VARYING_SLOTS);
    }
    const unsigned attributes = instanced ? 0 :
        (gl_case == GL_SPARSE_DRAW_BUFFERS || gl_case == GL_TYPED_FRAMEBUFFER) ? 1 : GL_ATTRIBUTES;
    for (unsigned i = 0; i < attributes; i++) {
        const struct drm_opengpu_compute_uniform_view *binding = &plan->bindings[i];
        float values[12];
        const size_t bytes = 3 * sizeof(float) * gl_attribute_values(i, attributes, values);
        assert(binding->handle > 0 && binding->handle < next_bo && bos[binding->handle].data);
        assert(binding->offset == GL_ATTRIBUTE_OFFSET && binding->bytes == bytes);
        assert(binding->offset + bytes <= bos[binding->handle].size);
        assert(!memcmp(bos[binding->handle].data + binding->offset, values, bytes));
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
        if (gl_case == GL_MIXED_FRAMEBUFFER) {
            const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
            const unsigned pitch = (gl_mixed_widths[slot] * 4 + 63u) & ~63u;
            assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_BINS_PRODUCER_SCREENWIDTH_WORD] == WIDTH);
            assert(frame->words[OPENGPU_NATIVE_LAYERED_FRAME_FRAME_BINS_PRODUCER_SCREENHEIGHT_WORD] == HEIGHT);
            assert(!images[i].offset && images[i].bytes == (HEIGHT - 1) * pitch + WIDTH * 4);
            for (unsigned y = 0; y < gl_mixed_heights[slot]; y++)
                for (unsigned x = 0; x < gl_mixed_widths[slot]; x++)
                    assert(!memcmp(bos[handle].data + y * pitch + 4 * x,
                                   gl_mixed_background, sizeof(gl_mixed_background)));
        }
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
    native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan,
        gl_is_instanced_case() || gl_case == GL_TYPED_FRAMEBUFFER ? 1 : GL_ATTRIBUTES,
        gl_color_handles, gl_color_targets(), false);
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

static GLuint link_gl_program(const char *vertex, const char *fragment, unsigned attributes, const char *link_failure)
{
    GLuint program = glCreateProgram();
    GLuint vs = compile_gl_shader(GL_VERTEX_SHADER, vertex);
    GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER, fragment);
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    for (unsigned i = 0; i < attributes; i++) {
        char name[16];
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
        if (link_failure)
            assert(strstr(message, link_failure));
    }
    assert(!!linked == !link_failure && glGetError() == GL_NO_ERROR);
    glDeleteShader(vs);
    glDeleteShader(fs);
    return program;
}

static void varying_shader_sources(char vertex[1024], char fragment[1024], bool overflow)
{
    const char *size = overflow ? "gl_MaxVaryingVectors+1" : "gl_MaxVaryingVectors";
    int length = snprintf(vertex, 1024,
        "attribute vec4 a0,a1,a2,a3,a4,a5,a6,a7,a8,a9,a10,a11,a12,a13,a14,a15;"
        "varying highp vec4 p[%s];void main(){gl_Position=a15;"
        "p[0]=a0;p[1]=a1;p[2]=a2;p[3]=a3;p[4]=a4;p[5]=a5;p[6]=a6;p[7]=a7;"
        "p[8]=a8;p[9]=a9;p[10]=a10;p[11]=a11;p[12]=a12;p[13]=a13;p[14]=a14;"
        "p[15]=a15;%s}",
        size, overflow ? "p[16]=a0.yzwx*0.5;" : "");
    assert(length > 0 && length < 1024);
    length = snprintf(fragment, 1024, "#extension GL_EXT_draw_buffers : require\n"
        "precision highp float;varying highp vec4 p[%s];void main(){"
        "gl_FragData[0]=p[0]+p[1].yzwx+p[2].zwxy+p[3].wxyz;"
        "gl_FragData[1]=p[4]+p[5].yzwx+p[6].zwxy+p[7].wxyz;"
        "gl_FragData[2]=p[8]+p[9].yzwx+p[10].zwxy+p[11].wxyz;"
        "gl_FragData[3]=p[12]+p[13].yzwx+p[14].zwxy+"
        "(p[15].wxyz+vec4(55.0,25.0,34.0,47.0))*0.0078125;%s}",
        size, overflow ? "gl_FragData[3]+=p[16];" : "");
    assert(length > 0 && length < 1024);
}

static void default_uniform_shaders(char vertex[1024], char fragment[1024], int overflow_stage)
{
    int length = snprintf(vertex, 1024,
        "attribute float a0,a1,a2,a3,a4,a5,a6,a7,a8,a9,a10,a11,a12,a13,a14;"
        "attribute vec4 a15; varying highp vec4 p0,p1,p2,p3,vFirst,vLast;"
        "uniform highp vec4 vertexDefaults[gl_MaxVertexUniformVectors%s];"
        "void main(){gl_Position=a15;p0=vec4(a0,a1,a2,a3);p1=vec4(a4,a5,a6,a7);"
        "p2=vec4(a8,a9,a10,a11);p3=vec4(a12,a13,a14,0.0);"
        "vFirst=vertexDefaults[0];vLast=vertexDefaults[gl_MaxVertexUniformVectors%s];}",
        overflow_stage == 0 ? "+1" : "", overflow_stage == 0 ? "" : "-1");
    assert(length > 0 && length < 1024);
    length = snprintf(fragment, 1024,
        "#extension GL_EXT_draw_buffers : require\n"
        "precision highp float; varying highp vec4 p0,p1,p2,p3,vFirst,vLast;"
        "uniform highp vec4 fragmentDefaults[gl_MaxFragmentUniformVectors%s];"
        "void main(){vec4 v=p0+p1+p2+p3;"
        "gl_FragData[0]=v+vFirst;gl_FragData[1]=v.yxwz+vLast;"
        "gl_FragData[2]=fragmentDefaults[0];gl_FragData[3]=fragmentDefaults[gl_MaxFragmentUniformVectors%s];}",
        overflow_stage == 1 ? "+1" : "", overflow_stage == 1 ? "" : "-1");
    assert(length > 0 && length < 1024);
}

static void upload_gl_default_arrays(GLuint program)
{
    const char *elements[][3] = {
        {"vertexDefaults[0]", "vertexDefaults[255]", "vertexDefaults[256]"},
        {"fragmentDefaults[0]", "fragmentDefaults[255]", "fragmentDefaults[256]"},
    };
    for (unsigned s = 0; s < ARRAY_SIZE(elements); s++) {
        GLint first = glGetUniformLocation(program, elements[s][0]);
        GLint last = glGetUniformLocation(program, elements[s][1]);
        assert(first >= 0 && last >= 0 && glGetUniformLocation(program, elements[s][2]) == -1);
        float values[GL_DEFAULT_VECTORS * 4], query[4];
        for (unsigned i = 0; i < ARRAY_SIZE(values); i++)
            values[i] = default_uniform_word(s, i) / 256.0f;
        glUniform4fv(first, GL_DEFAULT_VECTORS, values);
        glGetUniformfv(program, last, query);
        assert(!memcmp(query, values + ARRAY_SIZE(values) - 4, sizeof(query)));
    }
    assert(glGetError() == GL_NO_ERROR);
}

static void upload_gl_default_uniforms(GLuint program)
{
    GLint count;
    glGetProgramiv(program, GL_ACTIVE_UNIFORMS, &count);
    assert(count == 2);
    for (GLuint i = 0; i < (GLuint)count; i++) {
        char name[64];
        GLint size;
        GLenum type;
        glGetActiveUniform(program, i, sizeof(name), NULL, &size, &type, name);
        assert(size == GL_DEFAULT_VECTORS && type == GL_FLOAT_VEC4);
    }
    upload_gl_default_arrays(program);
}

static void gl_expected_pixel(unsigned slot, unsigned x, unsigned y, GLubyte pixel[4])
{
    if (gl_case == GL_MIXED_FRAMEBUFFER && (x >= WIDTH || y >= HEIGHT)) {
        memcpy(pixel, gl_mixed_background, sizeof(gl_mixed_background));
        return;
    }
    if (gl_is_instanced_case()) {
        gl_instance_pixel(x, pixel);
        return;
    }
    if (gl_case == GL_UNIFORM_BLOCK_CAPACITY) {
        gl_uniform_block_pixel(slot, pixel);
        return;
    }
    if (gl_case == GL_DEFAULT_UNIFORM_CAPACITY) {
        const unsigned vertex_contribution[][4] = {{28,32,36,24}, {32,28,24,36}};
        const unsigned base = slot % 2 ? (GL_DEFAULT_VECTORS - 1) * 4 : 0;
        for (unsigned c = 0; c < 4; c++) {
            const unsigned total = default_uniform_word(slot / 2, base + c) +
                (slot < 2 ? vertex_contribution[slot][c] : 0);
            pixel[c] = (GLubyte)((255 * total + 128) / 256);
        }
        return;
    }
    if (gl_case != GL_VARYING_CAPACITY) {
        const GLubyte expected[GL_COLOR_TARGETS][4] = {
            {28, 32, 36, 24}, {32, 28, 24, 36}, {36, 28, 24, 32}, {24, 28, 32, 36},
        };
        memcpy(pixel, expected[slot], 4);
        return;
    }

    /* Pixel centers in the lower 4x4 of the 8x8 viewport. Barycentrics
     * divided by W=1,2,4 have the common denominator 64. */
    const unsigned weights[] = {4 * (14 - 2 * x - 2 * y), 2 * (2 * x + 1), 2 * y + 1};
    const unsigned denominator = 1024 * (weights[0] + weights[1] + weights[2]);
    for (unsigned channel = 0; channel < 4; channel++) {
        unsigned total = 0;
        for (unsigned vertex = 0; vertex < 3; vertex++)
            for (unsigned term = 0; term < 4; term++)
                total += weights[vertex] * (1u << term) *
                    varying_component(4 * slot + term, vertex, (channel + term) % 4);
        pixel[channel] = (GLubyte)((510 * total + denominator) / (2 * denominator));
    }
}

static void draw_gl_vertex_capacity(struct pipe_context *pipe)
{
    session = sample_preflight_open_session(opengpu_gallium_context_id(pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_gl_vertex_draw;
    native_sync_wait = wait_gl_vertex_draw;

    const bool sparse = gl_case == GL_SPARSE_DRAW_BUFFERS;
    const bool varying = gl_case == GL_VARYING_CAPACITY;
    const bool blocks = gl_case == GL_UNIFORM_BLOCK_CAPACITY;
    const bool mixed = gl_case == GL_MIXED_FRAMEBUFFER;
    const bool instanced = gl_is_instanced_case();
    const unsigned attributes = sparse || instanced ? 1 : GL_ATTRIBUTES;
    const unsigned targets = gl_color_targets();
    const char *vertex = sparse ? "attribute vec4 a0; void main(){gl_Position=a0;}" :
        "attribute float a0,a1,a2,a3,a4,a5,a6,a7,a8,a9,a10,a11,a12,a13,a14;"
        "attribute vec4 a15; varying vec4 p0,p1,p2,p3;"
        "void main(){gl_Position=a15;p0=vec4(a0,a1,a2,a3);p1=vec4(a4,a5,a6,a7);"
        "p2=vec4(a8,a9,a10,a11);p3=vec4(a12,a13,a14,0.0);}";
    const char *fragment;
    char capacity_vertex[GL_BLOCK_SHADER_BYTES], capacity_fragment[GL_BLOCK_SHADER_BYTES];
    if (instanced) {
        vertex = gl_public_indirect_instancing ? gl_indirect_desktop_vertex_shader : gl_instance_vertex_shader;
        fragment = gl_public_indirect_instancing ? gl_indirect_desktop_fragment_shader : gl_instance_fragment_shader;
    } else if (blocks) {
        for (unsigned s = 0; s < 2; s++) {
            gl_uniform_block_shader(capacity_vertex, 0, s ? 1 : GL_BLOCKS_PER_STAGE + 1, GL_BLOCK_VECTORS);
            gl_uniform_block_shader(capacity_fragment, 1, s ? GL_BLOCKS_PER_STAGE + 1 : 1, GL_BLOCK_VECTORS);
            glDeleteProgram(link_gl_program(capacity_vertex, capacity_fragment, attributes, "uniform blocks (13/12)"));
        }
        gl_uniform_block_shader(capacity_vertex, 0, 1, GL_BLOCK_VECTORS + 1);
        gl_uniform_block_shader(capacity_fragment, 1, 1, GL_BLOCK_VECTORS);
        glDeleteProgram(link_gl_program(capacity_vertex, capacity_fragment, attributes, "too big (16400/16384)"));
        gl_uniform_block_shader(capacity_vertex, 0, GL_BLOCKS_PER_STAGE, GL_BLOCK_VECTORS);
        gl_uniform_block_shader(capacity_fragment, 1, GL_BLOCKS_PER_STAGE, GL_BLOCK_VECTORS);
        vertex = capacity_vertex;
        fragment = capacity_fragment;
    } else if (varying) {
        varying_shader_sources(capacity_vertex, capacity_fragment, true);
        glDeleteProgram(link_gl_program(capacity_vertex, capacity_fragment, attributes,
                                       "too many input vectors (17 > 16)"));
        varying_shader_sources(capacity_vertex, capacity_fragment, false);
        vertex = capacity_vertex;
        fragment = capacity_fragment;
    } else if (gl_case == GL_DEFAULT_UNIFORM_CAPACITY) {
        const char *overflow[] = {"Too many vertex shader default uniform", "Too many fragment shader default uniform"};
        for (unsigned s = 0; s < ARRAY_SIZE(overflow); s++) {
            default_uniform_shaders(capacity_vertex, capacity_fragment, s);
            glDeleteProgram(link_gl_program(capacity_vertex, capacity_fragment, attributes, overflow[s]));
        }
        default_uniform_shaders(capacity_vertex, capacity_fragment, -1);
        vertex = capacity_vertex;
        fragment = capacity_fragment;
    } else if (sparse) {
        fragment = "precision highp float;void main(){gl_FragColor=vec4(0.125,0.25,0.5,1.0);}";
    } else if (gl_case == GL_DRAW_BUFFERS || mixed) {
        const char *prelude = mixed ? "" : "#extension GL_EXT_draw_buffers : require\nprecision highp float;";
        int length = snprintf(capacity_fragment, sizeof(capacity_fragment),
            "%svarying vec4 p0,p1,p2,p3;"
            "void main(){vec4 sum=p0+p1+p2+p3;"
            "gl_FragData[0]=sum;gl_FragData[1]=sum.yxwz;"
            "gl_FragData[2]=sum.zxwy;gl_FragData[3]=sum.wxyz;}", prelude);
        assert(length > 0 && (size_t)length < sizeof(capacity_fragment));
        fragment = capacity_fragment;
    } else {
        fragment = "precision highp float;varying vec4 p0,p1,p2,p3;"
            "void main(){gl_FragColor=p0+p1+p2+p3;}";
    }
    GLuint program = link_gl_program(vertex, fragment, attributes, NULL);
    glUseProgram(program);
    GLuint uniform_buffer = blocks ? bind_gl_uniform_blocks(program) : 0;
    if (gl_case == GL_DEFAULT_UNIFORM_CAPACITY)
        upload_gl_default_uniforms(program);

    GLuint framebuffer, colors[GL_COLOR_TARGETS];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    GLuint seed_framebuffer = 0;
    if (mixed)
        glGenFramebuffers(1, &seed_framebuffer);
    glGenRenderbuffers(targets, colors);
    for (unsigned i = 0; i < targets; i++) {
        glBindRenderbuffer(GL_RENDERBUFFER, colors[i]);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8_OES,
                              mixed ? gl_mixed_widths[i] : WIDTH, mixed ? gl_mixed_heights[i] : HEIGHT);
        if (mixed) {
            glBindFramebuffer(GL_FRAMEBUFFER, seed_framebuffer);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colors[i]);
            assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            glClearColor(1, 1, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        }
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_RENDERBUFFER, colors[i]);
    }
    if (seed_framebuffer)
        glDeleteFramebuffers(1, &seed_framebuffer);
    if (targets > 1) {
        PFNGLDRAWBUFFERSEXTPROC draw_buffers =
            (PFNGLDRAWBUFFERSEXTPROC)_glapi_get_proc_address(blocks || mixed ? "glDrawBuffers" : "glDrawBuffersEXT");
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
        unsigned components = 4;
        if (instanced) {
            upload_gl_instance_positions();
        } else {
            float data[GL_ATTRIBUTE_OFFSET / sizeof(float) + ARRAY_SIZE(gl_positions)] = {0};
            components = gl_attribute_values(i, attributes, data + GL_ATTRIBUTE_OFFSET / sizeof(float));
            glBufferData(GL_ARRAY_BUFFER, GL_ATTRIBUTE_OFFSET + 3 * sizeof(float) * components, data, GL_STATIC_DRAW);
        }
        glVertexAttribPointer(i, components, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)GL_ATTRIBUTE_OFFSET);
        glEnableVertexAttribArray(i);
    }
    assert(glGetError() == GL_NO_ERROR);
    glEnableVertexAttribArray(GL_ATTRIBUTES);
    assert(glGetError() == GL_INVALID_VALUE);
    glViewport(0, 0, varying || mixed ? GL_EXTENDED_VIEWPORT : WIDTH,
                    varying || mixed ? GL_EXTENDED_VIEWPORT : HEIGHT);
    GLuint index_buffer = 0;
    if (instanced)
        index_buffer = submit_gl_instanced(pipe);
    else
        glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(sample_expected.submits == 1 && sample_expected.waits == 1 && glGetError() == GL_NO_ERROR);
    if (sample_live_directory) {
        GLuint read_framebuffer;
        glGenFramebuffers(1, &read_framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, read_framebuffer);
        for (unsigned slot = 0; slot < targets; slot++) {
            const unsigned width = mixed ? gl_mixed_widths[slot] : WIDTH;
            const unsigned height = mixed ? gl_mixed_heights[slot] : HEIGHT;
            const unsigned pixel_count = width * height;
            GLubyte pixels[4 * pixel_count];
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, colors[slot]);
            assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            assert(glGetError() == GL_NO_ERROR);
            for (unsigned i = 0; i < pixel_count; i++) {
                const GLubyte *color = pixels + 4 * i;
                GLubyte expected[4];
                gl_expected_pixel(slot, i % width, i / width, expected);
                if (memcmp(color, expected, sizeof(expected))) {
                    fprintf(stderr, "GL attachment %u pixel (%u, %u) returned %u %u %u %u\n",
                            slot, i % width, i / width, color[0], color[1], color[2], color[3]);
                    assert(!"GL readback differs from original fragment outputs");
                }
            }
        }
        glDeleteFramebuffers(1, &read_framebuffer);
    }

    if (index_buffer)
        glDeleteBuffers(1, &index_buffer);
    glDeleteBuffers(1, &uniform_buffer);
    glDeleteBuffers(attributes, buffers);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(targets, colors);
    assert(glGetError() == GL_NO_ERROR);
}

#include "native_gl_multisample.inc"
#include "native_gl_typed_mrt.inc"
#include "native_gl_indexed_blend.inc"
#include "native_gl_advanced_blend.inc"
#include "native_gl_visibility.inc"
#include "util/u_queue.h"

static void reset_background_context(struct st_context_iface *ctx, struct util_queue_monitoring *stats)
{
    assert(stats && !ctx->st_manager_private);
    ctx->st_manager_private = stats;
}

static void bind_reset_context(struct st_context_iface *ctx, bool threaded)
{
    assert(st_api_make_current(ctx, NULL, NULL));
    if (!threaded)
        return;
    const struct _glapi_table *direct = _glapi_get_dispatch();
    assert(st_api_make_current(NULL, NULL, NULL));
    ctx->start_thread(ctx);
    assert(st_api_make_current(ctx, NULL, NULL) && _glapi_get_dispatch() != direct);
    glActiveTexture(GL_TEXTURE1);
    glFlush();
    ctx->thread_finish(ctx);
    const struct util_queue_monitoring *stats = ctx->st_manager_private;
    assert(stats && stats->num_offloaded_items && stats->num_batches);
    gl_require_integer(GL_ACTIVE_TEXTURE, GL_TEXTURE1);
    glActiveTexture(GL_TEXTURE0);
    ctx->thread_finish(ctx);
}

static void check_lost_reset_dispatch(void)
{
    /* GLThread can answer this from client state without a server call. */
    GLint active = -1;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    assert(active == -1 && glGetError() == GL_CONTEXT_LOST);
    assert(glGetString(GL_VERSION) == NULL && glGetError() == GL_CONTEXT_LOST);
}

static void require_es_extension(const char *list, const char *name, bool expected)
{
    assert(list);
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

#include "native_gl_texture_builtins.inc"
#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
#include "native_gl_compute_textures.inc"
#include "native_gl_fragment_buffers.inc"
#include "native_gl_fragment_images.inc"
#include "native_gl_vertex_fetch.inc"
#endif
#include "native_gl_debug.inc"

enum { PUBLIC_FEEDBACK_BYTES = 512, PUBLIC_FEEDBACK_FIRST = 64, PUBLIC_FEEDBACK_SECOND = 320,
       PUBLIC_FEEDBACK_THIRD = 448 };
static struct {
    struct drm_opengpu_joint_feedback_layout layout;
    unsigned id, submits, waits, syncobj, color;
    bool separate;
} public_feedback;

static int submit_public_feedback(unsigned long ioctl, void *argument)
{
    if (ioctl == DRM_IOCTL_OPENGPU_JOINT_FEEDBACK) {
        struct drm_opengpu_joint_feedback *request = argument;
        if (request->operation == OPENGPU_JOINT_FEEDBACK_CREATE) {
            assert(!public_feedback.id);
            public_feedback.layout = *(const struct drm_opengpu_joint_feedback_layout *)(uintptr_t)request->layout;
            const struct drm_opengpu_joint_feedback_layout *layout = &public_feedback.layout;
            assert(layout->kind == 2 && layout->buffers == (public_feedback.separate ? 3 : 1));
            assert(layout->components[0] == (public_feedback.separate ? 4 : 9) &&
                   layout->components[1] == (public_feedback.separate ? 4 : 0) &&
                   layout->components[2] == (public_feedback.separate ? 1 : 0));
            assert(layout->targets[0].offset == PUBLIC_FEEDBACK_FIRST);
            if (public_feedback.separate)
                assert(layout->targets[1].handle == layout->targets[0].handle &&
                       layout->targets[1].offset == PUBLIC_FEEDBACK_SECOND &&
                       layout->targets[2].handle == layout->targets[0].handle &&
                       layout->targets[2].offset == PUBLIC_FEEDBACK_THIRD);
            for (unsigned i = 0; i < 8; i++)
                assert(layout->selectors[i] == i);
            assert(layout->selectors[8] == 68);
        } else {
            assert(public_feedback.id && request->feedback_id == public_feedback.id);
        }
        assert(!joint_geometry_feedback_control(session, request));
        if (request->operation == OPENGPU_JOINT_FEEDBACK_CREATE)
            public_feedback.id = request->feedback_id;
        return 0;
    }

    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && public_feedback.submits < 2);
    struct drm_opengpu_submit_native_binned *request = argument;
    assert(request->version == OPENGPU_NATIVE_LAYERED_FEEDBACK_SUBMIT_VERSION && request->plan_count == 1);
    const struct drm_opengpu_native_layered_feedback *feedback = (const void *)(uintptr_t)request->reserved[1];
    assert(feedback && feedback->feedback_id == public_feedback.id && !feedback->textures &&
           feedback->flags == (public_feedback.submits ? OPENGPU_NATIVE_LAYERED_FEEDBACK_DISCARD : 0));
    const struct opengpu_native_binned_draw *draw = (const void *)(uintptr_t)request->draws;
    assert(draw->words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_VERSION_WORD] == 2);
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    const struct opengpu_native_frame_resource *views = (const void *)(uintptr_t)request->resources;
    sample_live_plan = plan->draw;
    unsigned image = 0;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        if (views[i].role == OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE) {
            assert(!image && !views[i].index && !views[i].offset);
            image = views[i].gem_handle;
        }
    }
    assert(image && (!public_feedback.submits || public_feedback.color == image));
    public_feedback.color = image;
    assert(!native_kernel_syncobj_register(session, request->out_syncobj));
    const int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno);
    public_feedback.syncobj = request->out_syncobj;
    ++public_feedback.submits;
    return 0;
}

static int wait_public_feedback(unsigned handle, int *status)
{
    assert(handle == public_feedback.syncobj && public_feedback.submits == public_feedback.waits + 1);
    const struct drm_opengpu_joint_feedback_layout *layout = &public_feedback.layout;
    for (unsigned i = 0; i < layout->buffers; i++) {
        const struct drm_opengpu_compute_uniform_view *target = &layout->targets[i];
        const size_t bytes = 3 * layout->components[i] * sizeof(uint32_t);
        assert((1 + public_feedback.waits) * bytes <= target->bytes &&
               target->offset + target->bytes <= bos[target->handle].size);
        /* Test the app's mapping and untouched guards with a CPU control peer. */
        if (!sample_live_directory)
            memset(bos[target->handle].data + target->offset + public_feedback.waits * bytes,
                   0x31 + public_feedback.waits, bytes);
    }
    if (sample_live_directory)
        native_sample_gl_feedback_live(session, handle, sample_live_directory, &sample_live_plan,
                                       public_feedback.color, &layout->targets[0]);
    else
        assert(!native_feedback_cpu_complete(session, handle, public_feedback.waits != 0,
                                             public_feedback.waits != 0, 0));
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++public_feedback.waits;
    return 0;
}

static void check_public_feedback_bytes(GLubyte *expected, bool separate)
{
    for (unsigned i = 0; i < 6; ++i) {
        const float *position = gl_positions + 4 * (i % 3);
        const float values[9] = {position[0], position[1], position[2], position[3],
            position[0] + 0.5f, position[1] + 1.0f, position[2] + 2.0f, position[3] + 3.0f,
            position[0] + 5.0f};
        if (separate) {
            memcpy(expected + PUBLIC_FEEDBACK_FIRST + 16 * i, values, 16);
            memcpy(expected + PUBLIC_FEEDBACK_SECOND + 16 * i, values + 4, 16);
            memcpy(expected + PUBLIC_FEEDBACK_THIRD + 4 * i, values + 8, 4);
        } else {
            memcpy(expected + PUBLIC_FEEDBACK_FIRST + sizeof(values) * i, values, sizeof(values));
        }
    }
}

static void draw_public_feedback(bool separate)
{
    memset(&public_feedback, 0, sizeof(public_feedback));
    public_feedback.separate = separate;
    GLuint program = link_gl_program(
        "#version 300 es\nin highp vec4 a0; out highp vec4 captured;"
        "void main(){gl_Position=a0;captured=a0+vec4(0.5,1.0,2.0,3.0);gl_PointSize=a0.x+5.0;}",
        "#version 300 es\nprecision highp float; out vec4 color; void main(){color=vec4(1.0);}", 1, NULL);
    const GLchar *varyings[] = {"gl_Position", "captured", "gl_PointSize"};
    glTransformFeedbackVaryings(program, ARRAY_SIZE(varyings), varyings,
                                separate ? GL_SEPARATE_ATTRIBS : GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(program);
    GLint linked;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    assert(linked && glGetError() == GL_NO_ERROR);
    glUseProgram(program);
    GLuint target, object, query;
    GLubyte initial[PUBLIC_FEEDBACK_BYTES];
    memset(initial, 0x5a, sizeof(initial));
    glGenBuffers(1, &target);
    glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, target);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, sizeof(initial), initial, GL_STREAM_READ);
    glGenTransformFeedbacks(1, &object);
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, object);
    glBindBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, target, PUBLIC_FEEDBACK_FIRST, separate ? 128 : 256);
    if (separate) {
        glBindBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 1, target, PUBLIC_FEEDBACK_SECOND, 128);
        glBindBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 2, target, PUBLIC_FEEDBACK_THIRD, 64);
    }
    glGenQueries(1, &query);
    glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, query);
    glBeginTransformFeedback(GL_TRIANGLES);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    assert(glGetError() == GL_NO_ERROR && public_feedback.waits == 1);
    glPauseTransformFeedback();
    glEnable(GL_RASTERIZER_DISCARD);
    glResumeTransformFeedback();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glEndTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
    glDisable(GL_RASTERIZER_DISCARD);
    GLuint available = GL_FALSE, primitives;
    glGetQueryObjectuiv(query, GL_QUERY_RESULT_AVAILABLE, &available);
    assert(available == GL_TRUE);
    glGetQueryObjectuiv(query, GL_QUERY_RESULT, &primitives);
    assert(primitives == 2 && public_feedback.waits == 2 && glGetError() == GL_NO_ERROR);

    if (sample_live_directory) {
        check_public_feedback_bytes(initial, separate);
        GLubyte pixels[WIDTH * HEIGHT * 4];
        glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned i = 0; i < sizeof(pixels); ++i)
            assert(pixels[i] == 255);
    } else {
        const unsigned bytes = separate ? 48 : 108;
        memset(initial + PUBLIC_FEEDBACK_FIRST, 0x31, bytes);
        memset(initial + PUBLIC_FEEDBACK_FIRST + bytes, 0x32, bytes);
        if (separate) {
            memset(initial + PUBLIC_FEEDBACK_SECOND, 0x31, bytes);
            memset(initial + PUBLIC_FEEDBACK_SECOND + bytes, 0x32, bytes);
            memset(initial + PUBLIC_FEEDBACK_THIRD, 0x31, 12);
            memset(initial + PUBLIC_FEEDBACK_THIRD + 12, 0x32, 12);
        }
    }
    const void *mapped = glMapBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(initial), GL_MAP_READ_BIT);
    assert(mapped && !memcmp(mapped, initial, sizeof(initial)) && glUnmapBuffer(GL_TRANSFORM_FEEDBACK_BUFFER));
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
    glDeleteTransformFeedbacks(1, &object);
    glDeleteQueries(1, &query);
    glDeleteBuffers(1, &target);
    glUseProgram(0);
    glDeleteProgram(program);
    assert(glGetError() == GL_NO_ERROR);
}

static int public_vertex_feedback(const char *path, const char *directory, bool separate)
{
    assert(!getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_GLSL_VERSION_OVERRIDE") &&
           !getenv("MESA_EXTENSION_OVERRIDE"));
    sample_preflight_load(path);
    struct pipe_screen *screen = sample_preflight_screen();
    assert(opengpu_screen_vertex_feedback(screen));
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_OPENGL_ES2, .major = 2};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    puts((const char *)glGetString(GL_VERSION));
    assert(!strncmp((const char *)glGetString(GL_VERSION), "OpenGL ES 3.", 12));
    session = sample_preflight_open_session(opengpu_gallium_context_id(context->pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_public_feedback;
    native_sync_wait = wait_public_feedback;

    GLuint framebuffer, image;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    image = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, HEIGHT);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, image);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, WIDTH, HEIGHT);
    const GLuint vertices = bind_gl_triangle();
    if (directory) {
        sample_live_directory = directory;
        draw_public_feedback(separate);
        joint_geometry_feedback_live_cleanup(session);
    } else {
        draw_public_feedback(false);
        draw_public_feedback(true);
    }
    glDeleteBuffers(1, &vertices);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(1, &image);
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
    puts(directory ? "Public GLES feedback passed two device checkpoints, query, mapping and cleanup." :
         "Public GLES vertex feedback passed target ranges, pause/resume, counts and readback with a CPU control peer.");
    return 0;
}

#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
static int public_compute_uniform_preflight(const char *graphics_profile, const char *compute_profile)
{
    assert(!getenv("MESA_GL_VERSION_OVERRIDE") && !getenv("MESA_GLES_VERSION_OVERRIDE") &&
           !getenv("MESA_GLSL_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE"));
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, NULL, NULL, false);
    assert(manager.screen->get_param(manager.screen, PIPE_CAP_COMPUTE));
    assert(manager.screen->get_shader_param(manager.screen, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_INDIRECT_CONST_ADDR));
    gl_require_integer(GL_MAX_VERTEX_UNIFORM_BLOCKS, GL_BLOCKS_PER_STAGE);
    gl_require_integer(GL_MAX_FRAGMENT_UNIFORM_BLOCKS, GL_BLOCKS_PER_STAGE);
    gl_require_integer(GL_MAX_UNIFORM_BLOCK_SIZE, UBO_BYTES);
    const struct gl_context *mesa = _mesa_get_current_context();
    assert(mesa && mesa->API == API_OPENGLES2);
    const struct gl_constants *limits = &mesa->Const;
    const struct gl_extensions *extensions = &mesa->Extensions;
    const struct gl_program_constants *compute = &limits->Program[MESA_SHADER_COMPUTE];
    printf("Mesa GLSL feature level %u, ES version %u, vertex stride %u.\n",
           limits->GLSLVersion, mesa->Version, limits->MaxVertexAttribStride);
    printf("Compute invocations %u, shader storage blocks %u, atomic buffers %u, image uniforms %u.\n",
           limits->MaxComputeWorkGroupInvocations, compute->MaxShaderStorageBlocks,
           compute->MaxAtomicBuffers, compute->MaxImageUniforms);
    printf("Arrays of arrays %d, packing %d, integer functions %d, integer mix %d.\n",
           extensions->ARB_arrays_of_arrays, extensions->ARB_shading_language_packing,
           extensions->MESA_shader_integer_functions, extensions->EXT_shader_integer_mix);
    printf("Indirect draw %d, explicit uniform location %d, attachmentless framebuffer %d.\n",
           extensions->ARB_draw_indirect, extensions->ARB_explicit_uniform_location,
           extensions->ARB_framebuffer_no_attachments);
    printf("Stencil texturing %d, multisample textures %d, texture gather %d.\n",
           extensions->ARB_stencil_texturing, extensions->ARB_texture_multisample,
           extensions->ARB_texture_gather);
    printf("Default %s retained graphics uniform blocks with native compute discovery.\n",
           (const char *)glGetString(GL_VERSION));
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    return 0;
}
#endif

int main(int argc, char **argv)
{
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles-typed-mrt"))
        return public_typed_mrt(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
    if (argc == 4 && !strcmp(argv[1], "--compute-uniform-preflight"))
        return public_compute_uniform_preflight(argv[2], argv[3]);
    if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--gles31-combined-textures") ||
            !strcmp(argv[1], "--gles31-bounded-textures")))
        return public_es31_textures(argv[2], argv[3], argc == 5 ? argv[4] : NULL,
                                    !strcmp(argv[1], "--gles31-bounded-textures"));
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-sampler-array"))
        return public_es31_sampler_array(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-cube-texture-fetch"))
        return public_es31_cube_texture(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if (argc == 4 && !strcmp(argv[1], "--gles31-geometry-preflight"))
        return public_es31_geometry_preflight(argv[2], argv[3]);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-geometry-draw"))
        return public_es31_geometry_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) &&
        (!strcmp(argv[1], "--gles32-joint-capacity-draw") || !strcmp(argv[1], "--gles32-joint-shared-draw")))
        return public_es32_joint_capacity(argv[2], argv[3], argc == 5 ? argv[4] : NULL,
                                          !strcmp(argv[1], "--gles32-joint-shared-draw"));
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-bounding-box-draw")) {
        public_geometry_uniforms = JOINT_BOUNDING_BOX;
        return public_es32_geometry_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, JOINT_CONTINUE_NORMAL);
    }
    if ((argc == 4 || argc == 5) &&
        (!strcmp(argv[1], "--gles32-joint-uniforms") || !strcmp(argv[1], "--gles32-joint-uniform-range"))) {
        public_geometry_uniforms = !strcmp(argv[1], "--gles32-joint-uniforms") ? JOINT_INDEX : JOINT_RANGE;
        return public_es32_geometry_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, JOINT_CONTINUE_NORMAL);
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-geometry-draw"))
        return public_es32_geometry_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, JOINT_CONTINUE_NORMAL);
    if (argc == 5 || (argc == 6 && (!strcmp(argv[5], "--shared-reset-peer") ||
                                    !strcmp(argv[5], "--separate-fragment-program") ||
                                    !strcmp(argv[5], "--queued-reset-peer") ||
                                    !strcmp(argv[5], "--glthread-reset-peer") ||
                                    !strcmp(argv[5], "--concurrent-reset-peer")))) {
        separate_fragment_program = argc == 6 && !strcmp(argv[5], "--separate-fragment-program");
        queued_reset_peer = argc == 6 && !strcmp(argv[5], "--queued-reset-peer");
        concurrent_reset_peer = argc == 6 && !strcmp(argv[5], "--concurrent-reset-peer");
        public_geometry_threaded = concurrent_reset_peer || (argc == 6 && !strcmp(argv[5], "--glthread-reset-peer"));
        if (separate_fragment_program && !strcmp(argv[1], "--gles32-vertex-fault-draw"))
            return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_VERTEX_FAULT);
        public_geometry_shared_peer = argc == 6;
        if (!strcmp(argv[1], "--gles32-reset-draw"))
            return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_CANCEL);
        if (!strcmp(argv[1], "--gles32-timeout-draw"))
            return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_TIMEOUT);
        if (!strcmp(argv[1], "--gles32-scheduler-timeout-draw"))
            return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_SCHEDULER);
        if (public_geometry_shared_peer)
            return 1;
    }
    if (argc == 5 && !strcmp(argv[1], "--gles32-ubo-fault-draw")) {
        public_geometry_uniforms = JOINT_RANGE;
        return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_UBO_FAULT);
    }
    if (argc == 5 && !strcmp(argv[1], "--gles32-fragment-ubo-fault-draw"))
        return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_FRAGMENT_UBO_FAULT);
    if (argc == 5 && !strcmp(argv[1], "--gles32-patch-fetch-fault-draw"))
        return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_PATCH_FETCH_FAULT);
    if (argc == 5 && !strcmp(argv[1], "--gles32-fragment-fetch-fault-draw"))
        return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_FRAGMENT_FETCH_FAULT);
    if (argc == 6 && !strcmp(argv[1], "--gles32-vertex-fault-draw") &&
        (!strcmp(argv[5], "--mixed-fragment-program") ||
         !strcmp(argv[5], "--struct-fragment-program") || !strcmp(argv[5], "--matrix-array-fragment-program") ||
         !strcmp(argv[5], "--implicit-fragment-program") || !strcmp(argv[5], "--varying-fragment-program") || !strcmp(argv[5], "--array-fragment-program") ||
         !strcmp(argv[5], "--matrix-fragment-program"))) {
        patch_mixed = !strcmp(argv[5], "--mixed-fragment-program");
        patch_struct = !strcmp(argv[5], "--struct-fragment-program");
        patch_matrix_array = !strcmp(argv[5], "--matrix-array-fragment-program");
        patch_implicit = !strcmp(argv[5], "--implicit-fragment-program");
        patch_array = !strcmp(argv[5], "--array-fragment-program");
        patch_matrix = !strcmp(argv[5], "--matrix-fragment-program");
        separate_fragment_program = varying_fragment_program = true;
        return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_VERTEX_FAULT);
    }
    if (argc == 5 && !strcmp(argv[1], "--gles32-vertex-fault-draw"))
        return public_es32_geometry_draw(argv[2], argv[3], argv[4], JOINT_CONTINUE_GL_VERTEX_FAULT);
    if (argc == 4 && !strcmp(argv[1], "--gles31-raster-query"))
        return public_es31_raster_query(argv[2], argv[3]);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-scissor-draw"))
        return public_es31_scissor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-scissor-clamp-draw"))
        return public_es31_scissor_clamp(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-scissor-empty-draw"))
        return public_es31_scissor_empty(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-scissor-outside-draw"))
        return public_es31_scissor_outside(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-scissor-negative-origin-draw"))
        return public_es31_scissor_negative_origin(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-viewport-draw"))
        return public_es31_viewport(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-viewport-negative-draw"))
        return public_es31_viewport_negative(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-viewport-boundary-draw"))
        return public_es31_viewport_boundary(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-viewport-min-origin-draw"))
        return public_es31_viewport_min_origin(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-viewport-clamp-draw"))
        return public_es31_viewport_clamp(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-line-draw"))
        return public_es31_line(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-line-endpoint-precision-draw"))
        return public_es31_line_endpoint_precision(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-wide-line-draw"))
        return public_es31_wide_line(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-line-width-draw"))
        return public_es31_invalid_line_width(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-wide-line-max-draw"))
        return public_es31_wide_line_max(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-draw"))
        return public_es31_polygon_offset(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-equal-draw"))
        return public_es31_polygon_offset_equal(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-subunit-draw"))
        return public_es31_polygon_offset_subunit(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-factor-draw"))
        return public_es31_polygon_offset_factor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-units-draw"))
        return public_es31_polygon_offset_units(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-stencil-only-bypass-draw"))
        return public_es31_polygon_offset_stencil_only_bypass(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-d32f-polygon-offset-draw"))
        return public_es31_d32f_polygon_offset(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-point-bypass-draw"))
        return public_es31_polygon_offset_point_bypass(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-line-bypass-draw"))
        return public_es31_polygon_offset_line_bypass(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-no-depth-bypass-draw"))
        return public_es31_polygon_offset_no_depth_bypass(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-frag-depth-bypass-draw"))
        return public_es31_polygon_offset_frag_depth_bypass(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-positive-draw"))
        return public_es31_polygon_offset_positive(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-polygon-offset-slope-draw"))
        return public_es31_polygon_offset_slope(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-base-vertex-draw"))
        return public_es31_base_vertex(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-restart-draw"))
        return public_es31_restart(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-ubyte-restart-draw"))
        return public_es31_ubyte_restart(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-ubyte-restart-offset-draw"))
        return public_es31_ubyte_restart_offset(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-instanced-restart-draw"))
        return public_es31_instanced_restart(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-uint-restart-draw"))
        return public_es31_uint_restart(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-uint-restart-offset-draw"))
        return public_es31_uint_restart_offset(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-instanced-draw"))
        return public_es31_instanced(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-first-vertex-instanced-draw"))
        return public_es31_first_vertex_instanced(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-indexed-instanced-draw"))
        return public_es31_indexed_instanced(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if (argc == 4 || argc == 5) {
        for (unsigned i = 0; i < ARRAY_SIZE(fetch_draws); ++i) {
            char option[64];
            snprintf(option, sizeof(option), "--gles31-%s-draw", fetch_draws[i].name);
            if (!strcmp(argv[1], option))
                return public_es31_full_input(argv[2], argv[3], argc == 5 ? argv[4] : NULL, &fetch_draws[i]);
        }
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-combined-input-draw"))
        return public_es31_combined_input(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-divisor-draw"))
        return public_es31_divisor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-range-draw"))
        return public_es31_depth_range(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-range-reversed-draw"))
        return public_es31_depth_range_reversed(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-range-clamp-draw"))
        return public_es31_depth_range_clamp(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-vec3-attribute-draw"))
        return public_es31_vec3_attribute(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-vec2-attribute-draw"))
        return public_es31_vec2_attribute(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-uint-index-draw"))
        return public_es31_uint_index(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-ubyte-index-draw"))
        return public_es31_ubyte_index(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-index-draw"))
        return public_es31_invalid_index_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-instanced-draw"))
        return public_es31_invalid_instanced_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-normalized-attribute-draw"))
        return public_es31_normalized(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-offset-normalized-draw"))
        return public_es31_offset_normalized(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-normalized-divisor-draw"))
        return public_es31_normalized_divisor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-mixed-attributes-divisor-draw"))
        return public_es31_mixed_attributes_divisor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-offset-normalized-divisor-draw"))
        return public_es31_offset_normalized_divisor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-divisor2-draw"))
        return public_es31_divisor2(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-s8-normalized-draw"))
        return public_es31_s8_normalized(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-f16-draw"))
        return public_es31_f16(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-s8-raw-draw"))
        return public_es31_s8_raw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-u8-raw-draw"))
        return public_es31_u8_raw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-unorm16-draw"))
        return public_es31_unorm16(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-snorm16-draw"))
        return public_es31_snorm16(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-s16-raw-draw"))
        return public_es31_s16_raw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-u16-raw-draw"))
        return public_es31_u16_raw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-u32-raw-draw"))
        return public_es31_u32_raw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-s32-raw-draw"))
        return public_es31_s32_raw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-unorm32-draw"))
        return public_es31_unorm32(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-snorm32-draw"))
        return public_es31_snorm32(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-unorm2101010-draw"))
        return public_es31_unorm2101010(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-uint2101010-draw"))
        return public_es31_uint2101010(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-fixed16-draw"))
        return public_es31_fixed16(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-mediump-draw"))
        return public_es31_mediump(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-uniform-block-draw"))
        return public_es31_uniform_block(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-vertex-uniform-block-draw"))
        return public_es31_vertex_uniform_block(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-full-resource-combo-draw"))
        return public_es31_full_resource_combo(argv[2], argv[3], argc == 5 ? argv[4] : NULL, COMBO_FRAGMENT);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-dual-stage-split-draw"))
        return public_es31_full_resource_combo(argv[2], argv[3], argc == 5 ? argv[4] : NULL, COMBO_SPLIT);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-dual-stage-resources-draw"))
        return public_es31_full_resource_combo(argv[2], argv[3], argc == 5 ? argv[4] : NULL, COMBO_DUAL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-dual-stage-indexed-draw"))
        return public_es31_full_resource_combo(argv[2], argv[3], argc == 5 ? argv[4] : NULL, COMBO_DUAL_INDEXED);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-dual-stage-msaa-draw"))
        return public_es31_full_resource_combo(argv[2], argv[3], argc == 5 ? argv[4] : NULL, COMBO_SPLIT_MSAA);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-ubo-alias-limit-draw"))
        return public_es31_ubo_alias_limit(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-edge-tie-draw"))
        return public_es31_edge_tie(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-fragcoord-draw"))
        return public_es31_fragcoord(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-discard-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_DISCARD);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-projective-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_PROJECTIVE);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-region-copy-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_REGION_COPY);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-typed-blit-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_TYPED_BLIT);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-projective-offset-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_PROJECTIVE_OFFSET);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-mip-sampler-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_MIP_SAMPLER);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-generated-mips-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_GENERATED_MIPS);
    if ((argc == 4 || argc == 5) && !strncmp(argv[1], "--gles31-uploads-", sizeof("--gles31-uploads-") - 1))
        return public_gles_uploads(argv[2], argv[3], argc == 5 ? argv[4] : NULL,
                                   argv[1] + sizeof("--gles31-uploads-") - 1);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-helper-derivatives-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_HELPER);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-fused-rounding-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_ROUNDING);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-stage-precision-draw"))
        return public_fragment_draw(argv[2], argv[3], argc == 5 ? argv[4] : NULL, FRAGMENT_STAGE_PRECISION);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-pointcoord-draw"))
        return public_es31_pointcoord(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-index-offset-draw"))
        return public_es31_index_offset(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-uint-index-offset-draw"))
        return public_es31_uint_index_offset(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-indexed-strip-offset-draw"))
        return public_es31_indexed_strip_offset(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-lowp-draw"))
        return public_es31_lowp(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-frontfacing-draw"))
        return public_es31_frontfacing(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-s32-pure-draw"))
        return public_es31_s32_pure(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-u32-pure-draw"))
        return public_es31_u32_pure(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-u16-pure-draw"))
        return public_es31_u16_pure(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-s16-pure-draw"))
        return public_es31_s16_pure(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-u8-pure-draw"))
        return public_es31_u8_pure(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-s8-pure-draw"))
        return public_es31_s8_pure(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-greater-draw"))
        return public_es31_depth_greater(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-depth-state-draw"))
        return public_es31_invalid_depth_state(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-always-draw"))
        return public_es31_depth_always(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-never-draw"))
        return public_es31_depth_never(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-notequal-draw"))
        return public_es31_depth_notequal(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-gequal-draw"))
        return public_es31_depth_gequal(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-lequal-draw"))
        return public_es31_depth_lequal(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-equal-draw"))
        return public_es31_depth_equal(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-depth-draw"))
        return public_es31_blend_depth(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-depth-scissor-draw"))
        return public_es31_blend_depth_scissor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-test-draw"))
        return public_es31_stencil_test(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-always-draw"))
        return public_es31_stencil_always(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-scissor-draw"))
        return public_es31_stencil_scissor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-lequal-draw"))
        return public_es31_stencil_lequal(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-gequal-draw"))
        return public_es31_stencil_gequal(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-greater-draw"))
        return public_es31_stencil_greater(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-less-draw"))
        return public_es31_stencil_less(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-notequal-draw"))
        return public_es31_stencil_notequal(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-stencil-state-draw"))
        return public_es31_invalid_stencil_state(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-two-sided-draw"))
        return public_es31_stencil_two_sided(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-stencil-ops-wrap-draw"))
        return public_es31_stencil_ops_wrap(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-stencil-draw"))
        return public_es31_blend_stencil(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-stencil-combo-draw"))
        return public_es31_depth_stencil_combo(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-depth-stencil-draw"))
        return public_es31_blend_depth_stencil(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-stencil-scissor-draw"))
        return public_es31_depth_stencil_scissor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-depth-write-mask-draw"))
        return public_es31_depth_write_mask(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-d24-depth-quantization-draw"))
        return public_es31_d24_depth_quantization(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-d24-translated-planes-draw"))
        return public_es31_d24_depth_quantization(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-color-mask-draw"))
        return public_es31_color_mask(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-color-mask-zero-draw"))
        return public_es31_color_mask_zero(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-minmax-draw"))
        return public_es31_blend_minmax(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-dst-color-draw"))
        return public_es31_blend_dst_color(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-src-color-draw"))
        return public_es31_blend_src_color(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-inv-src-color-draw"))
        return public_es31_blend_inv_src_color(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-inv-dst-color-draw"))
        return public_es31_blend_inv_dst_color(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-cull-draw"))
        return public_es31_blend_cull(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-src-alpha-saturate-draw"))
        return public_es31_blend_src_alpha_saturate(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-dst-alpha-draw"))
        return public_es31_blend_dst_alpha(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-inv-dst-alpha-draw"))
        return public_es31_blend_inv_dst_alpha(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-src-alpha-fract-draw"))
        return public_es31_blend_src_alpha_fract(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-alpha-subtract-draw"))
        return public_es31_blend_alpha_subtract(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-reverse-subtract-draw"))
        return public_es31_blend_reverse_subtract(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-reverse-alpha-draw"))
        return public_es31_blend_reverse_alpha(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-alpha-draw"))
        return public_es31_blend_alpha(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-vertex-binding-draw"))
        return public_es31_invalid_vertex_binding(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-attribute-binding-draw"))
        return public_es31_invalid_attribute_binding(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-attribute-state-draw"))
        return public_es31_invalid_attribute_state(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-mask-draw"))
        return public_es31_blend_mask(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-subtract-draw"))
        return public_es31_blend_subtract(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-separate-draw"))
        return public_es31_blend_separate(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-constant-draw"))
        return public_es31_blend_constant(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-color-clamp-draw"))
        return public_es31_blend_color_clamp(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-constant-alpha-draw"))
        return public_es31_blend_constant_alpha(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-inv-constant-color-draw"))
        return public_es31_blend_inv_constant_color(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-blend-inv-constant-alpha-draw"))
        return public_es31_blend_inv_constant_alpha(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-additive-blend-draw"))
        return public_es31_additive_blend(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-blend-state-draw"))
        return public_es31_invalid_blend_state(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-four-attachments-draw"))
        return public_es31_four_attachments(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-four-attachments-blend-depth-draw"))
        return public_es31_four_attachments_blend_depth(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-four-attachments-blend-depth-stencil-draw"))
        return public_es31_four_attachments_blend_depth_stencil(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-four-attachments-blend-depth-scissor-draw"))
        return public_es31_four_attachments_blend_depth_scissor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--gles31-four-attachments-independent-blend-draw") ||
                                    !strcmp(argv[1], "--gles32-indexed-blend-draw")))
        return public_es_four_attachments_independent_blend(argv[2], argv[3], argc == 5 ? argv[4] : NULL,
                                                           !strcmp(argv[1], "--gles32-indexed-blend-draw"));
    if ((argc == 4 || argc == 5) &&
        !strcmp(argv[1], "--gles31-four-attachments-independent-blend-depth-stencil-draw"))
        return public_es31_four_attachments_independent_blend_depth_stencil(argv[2], argv[3],
                                                                          argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-four-attachments-scissor-draw"))
        return public_es31_four_attachments_scissor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-shared-edge-clip-draw"))
        return public_es31_shared_edge_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-shared-edge-clip-cw-draw"))
        return public_es31_shared_edge_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-clip-draw"))
        return public_es31_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-viewport-scissor-clip-draw"))
        return public_es31_viewport_scissor_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-viewport-scissor-draw"))
        return public_es31_invalid_viewport_scissor(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-clip-state-combo-draw"))
        return public_es31_clip_state_combo(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-line-clip-draw"))
        return public_es31_line_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-line-guard-band-draw"))
        return public_es31_line_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-line-clip-varying-draw"))
        return public_es31_line_clip_varying(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-clip-state-draw"))
        return public_es31_invalid_clip_state(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-clip-boundary-draw"))
        return public_es31_clip_boundary(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-side-clip-draw"))
        return public_es31_side_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-point-clip-draw"))
        return public_es31_point_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-point-guard-band-draw"))
        return public_es31_point_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-perspective-clip-draw"))
        return public_es31_perspective_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-perspective-extreme-varying-draw"))
        return public_es31_perspective_extreme_varying(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-perspective-extreme-clip-draw"))
        return public_es31_perspective_extreme_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-clip-varying-draw"))
        return public_es31_clip_varying(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-scissor-clear-draw"))
        return public_es31_scissor_clear(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-scissor-clear-empty-draw"))
        return public_es31_scissor_clear_empty(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-scissor-outside-clear-draw"))
        return public_es31_scissor_outside_clear(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-cull-front-draw"))
        return public_es31_cull_front(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-cull-front-cw-draw"))
        return public_es31_cull_front_cw(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-invalid-cull-state-draw"))
        return public_es31_invalid_cull_state(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-cull-back-draw"))
        return public_es31_cull_back(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-cull-front-back-draw"))
        return public_es31_cull_front_back(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-flat-varying-draw"))
        return public_es31_flat_varying(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-flat-multi-draw"))
        return public_es31_flat_multi(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-flat-clip-draw"))
        return public_es31_flat_clip(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-triangle-fan-draw"))
        return public_es31_triangle_fan(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-offset-attribute-draw"))
        return public_es31_offset_attribute(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-triangle-strip-draw"))
        return public_es31_triangle_strip(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-line-loop-draw"))
        return public_es31_line_loop(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-line-strip-draw"))
        return public_es31_line_strip(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-first-vertex-draw"))
        return public_es31_first_vertex(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-facing-cull-draw"))
        return public_es31_facing_cull(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-point-draw"))
        return public_es31_point(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-point-subpixel-boundary-draw"))
        return public_es31_point_subpixel_boundary(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-point-size-clamp-draw"))
        return public_es31_point_size_clamp(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-nan-point-size-draw"))
        return public_es31_nan_point_size(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-zero-point-size-draw"))
        return public_es31_zero_point_size(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-point-sizes-draw"))
        return public_es31_point_sizes(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-point-max-draw"))
        return public_es31_point_max(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if (argc == 4 && !strcmp(argv[1], "--gles31-resource-limits"))
        return public_es31_resource_limits(argv[2], argv[3]);
    if (argc == 4 && !strcmp(argv[1], "--gles31-stage-interfaces"))
        return public_es31_stage_interfaces(argv[2], argv[3]);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-srgb-decode-draw"))
        return public_es32_srgb_decode(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--gles31-cube-array-texture-fetch") ||
                                     !strcmp(argv[1], "--gles32-cube-array-draw")))
        return public_es_cube_array_texture(argv[2], argv[3], argc == 5 ? argv[4] : NULL,
                                             !strcmp(argv[1], "--gles32-cube-array-draw"));
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-multisample-texture-fetch"))
        return public_multisample_texture(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-multisample-copy-draw"))
        return public_multisample_texture(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-robust-combined-stores")) {
        combined_outputs = combined_stores = true;
        return public_fragment_images(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true, GL_TEXTURE_2D);
    }
    if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--gles31-combined-outputs") ||
                                     !strcmp(argv[1], "--gles31-combined-stores"))) {
        combined_stores = !strcmp(argv[1], "--gles31-combined-stores");
        combined_outputs = true;
        return public_fragment_images(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false, GL_TEXTURE_2D);
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-fragment-images"))
        return public_fragment_images(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false, GL_TEXTURE_2D);
    if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--gles32-robust-image-atomics") ||
        !strcmp(argv[1], "--gles32-robust-image-float-exchange") ||
        !strcmp(argv[1], "--gles32-robust-image-signed-atomics") ||
        !strcmp(argv[1], "--gles32-robust-fragment-images") ||
        !strcmp(argv[1], "--gles32-robust-image-cube") ||
        !strcmp(argv[1], "--gles32-robust-image-layers") || !strcmp(argv[1], "--gles32-robust-image-depth"))) {
        fragment_image_atomics = !strcmp(argv[1], "--gles32-robust-image-float-exchange") ? GL_R32F :
            !strcmp(argv[1], "--gles32-robust-image-signed-atomics") ? GL_R32I :
            !strcmp(argv[1], "--gles32-robust-image-atomics") ? GL_R32UI : 0;
        return public_fragment_images(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true,
                                      !strcmp(argv[1], "--gles32-robust-image-cube") ? GL_TEXTURE_CUBE_MAP :
                                      !strcmp(argv[1], "--gles32-robust-image-layers") ? GL_TEXTURE_2D_ARRAY :
                                      !strcmp(argv[1], "--gles32-robust-image-depth") ? GL_TEXTURE_3D : GL_TEXTURE_2D);
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-fragment-buffers"))
        return public_fragment_buffers(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles32-robust-fragment-buffers")) {
        return public_fragment_buffers(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true);
    }
    if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--gles31-runtime-gather") ||
                                    !strcmp(argv[1], "--gles32-android-gather-draw")))
        return public_es_runtime_gather(argv[2], argv[3], argc == 5 ? argv[4] : NULL,
                                        !strcmp(argv[1], "--gles32-android-gather-draw"));
    if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--gles31-compute-textures-image-atomics") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-group-shared-mixed") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-group-shared-mixed") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-group-shared-xyz") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-group-shared-xyz") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-group-shared") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-group-shared") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-group-x") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-group-y") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-group-z") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-group-xyz") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-group-x") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-group-y") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-group-z") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-group-xyz") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-atomics") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-gdf-log-recovery") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-gdf-log-recovery") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-gdf-recovery") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-gdf-recovery") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-log-recovery") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-log-recovery") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-recovery") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-recovery") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-watchdog") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-watchdog") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-read-fault") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-read-fault") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-debug") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-debug") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-contention") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-contention") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-cube-mip") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-cube-mip-plane") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-cube") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-array-mip-plane") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-array-mip") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-array") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-cube-mip") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-cube-mip-plane") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-cube") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-array-mip-plane") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-array-mip") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-array") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-3d-mip-plane") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-3d-mip") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-3d") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-3d-mip-plane") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-3d-mip") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-3d") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-y-mip2") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-y-mip2") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds-y") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds-y") ||
            !strcmp(argv[1], "--gles31-compute-textures-image-bounds") ||
            !strcmp(argv[1], "--gles32-compute-textures-image-bounds"))) {
        public_compute.image_atomics = true;
        const char *group = strstr(argv[1], "-image-group-");
        if (group) {
            group += strlen("-image-group-");
            public_compute.shared_group = !strncmp(group, "shared", 6);
            if (public_compute.shared_group)
                group = group[6] ? group + 7 : "x";
            const bool mixed = !strcmp(group, "mixed");
            const bool xyz = mixed || !strcmp(group, "xyz");
            for (unsigned i = 0; i < 3; ++i)
                public_compute.local[i] = xyz ? (i == 2 ? 8 : mixed && i == 1 ? 3 : 4) : (*group == "xyz"[i] ? 128 : 1);
        }
        public_compute.log_recovery = strstr(argv[1], "-log-recovery") != NULL;
        public_compute.history = strstr(argv[1], "-image-gdf-") != NULL;
        public_compute.recovery = public_compute.history || public_compute.log_recovery || strstr(argv[1], "-image-recovery") != NULL;
        public_compute.watchdog = strstr(argv[1], "-image-watchdog") != NULL;
        public_compute.read_fault = public_compute.watchdog || public_compute.recovery || strstr(argv[1], "-image-read-fault") != NULL;
        public_compute.debug_retry = strstr(argv[1], "-image-debug") != NULL;
        public_compute.bounded = strstr(argv[1], "-image-bounds") != NULL;
        public_compute.layered_target = strstr(argv[1], "-bounds-cube") ? GL_TEXTURE_CUBE_MAP :
                                        strstr(argv[1], "-bounds-array") ? GL_TEXTURE_2D_ARRAY :
                                        strstr(argv[1], "-bounds-3d") ? GL_TEXTURE_3D : 0;
        public_compute.single_plane = strstr(argv[1], "-mip-plane") != NULL;
        public_compute.image_layer = public_compute.single_plane ?
            (public_compute.layered_target == GL_TEXTURE_CUBE_MAP ? 5 : 1) : 0;
        public_compute.image_mip = strstr(argv[1], "-mip2") ? 2 : strstr(argv[1], "-mip") != NULL;
        public_compute.bounds_y = strstr(argv[1], "-image-bounds-y") != NULL;
        public_compute.contended = strstr(argv[1], "-image-contention") != NULL;
        public_compute.es32 = !strncmp(argv[1], "--gles32-", 9);
        assert(!getenv("OPENGPU_ES32_VERSION"));
        return public_compute_textures(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-compute-textures"))
        return public_compute_textures(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-compute-textures-flow"))
        return public_compute_textures(argv[2], argv[3], argc == 5 ? argv[4] : NULL, true);
    if ((argc == 4 || argc == 5) && (!strcmp(argv[1], "--gles31-compute-textures-bounded") ||
            !strcmp(argv[1], "--gles31-compute-textures-bounded-indirect-recovery") ||
            !strcmp(argv[1], "--gles32-compute-textures-bounded-indirect-recovery") ||
            !strcmp(argv[1], "--gles31-compute-textures-bounded-indirect-fault") ||
            !strcmp(argv[1], "--gles32-compute-textures-bounded-indirect-fault") ||
            !strcmp(argv[1], "--gles31-compute-textures-bounded-indirect") ||
            !strcmp(argv[1], "--gles31-compute-textures-bounded-storage") ||
            !strcmp(argv[1], "--gles31-compute-textures-bounded-counter"))) {
        public_compute.short_storage = !strcmp(argv[1], "--gles31-compute-textures-bounded-storage");
        public_compute.short_counter = !strcmp(argv[1], "--gles31-compute-textures-bounded-counter");
        public_compute.es32 = !strncmp(argv[1], "--gles32-", 9);
        public_compute.recovery = strstr(argv[1], "-indirect-recovery") != NULL;
        public_compute.history = public_compute.read_fault = public_compute.recovery || strstr(argv[1], "-indirect-fault") != NULL;
        public_compute.indirect = public_compute.read_fault || public_compute.short_counter || !strcmp(argv[1], "--gles31-compute-textures-bounded-indirect");
        public_compute.bounded = true;
        return public_compute_textures(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-compute-textures-offset")) {
        public_compute.offset = true;
        return public_compute_textures(argv[2], argv[3], argc == 5 ? argv[4] : NULL, false);
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-compute-textures-i"))
        return public_compute_textures_i(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-compute-textures-f"))
        return public_compute_textures_f(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-compute-textures-border"))
        return public_compute_textures_border(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gles31-compute-textures-msaa"))
        return public_compute_textures_msaa(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
#endif
#ifdef OPENGPU_TEST_GPU_INDIRECT_DRAW
    const bool capture_indirect = argc == 6 && (!strcmp(argv[1], "--gpu-indirect-arrays-capture") ||
                                                !strcmp(argv[1], "--gpu-indirect-elements-capture"));
    const bool live_indirect = argc == 7 && (!strcmp(argv[1], "--gpu-indirect-arrays-live") ||
                                             !strcmp(argv[1], "--gpu-indirect-elements-live"));
    const bool public_gpu_indirect = argc == 7 && (!strcmp(argv[1], "--gpu-public-indirect-arrays-live") ||
                                                   !strcmp(argv[1], "--gpu-public-indirect-elements-live"));
    if (capture_indirect || live_indirect || public_gpu_indirect) {
        open_gpu_indirect(argv[3], argv[4], argv[5], capture_indirect);
        native_compute_ioctl = gpu_indirect_ioctl;
        const bool arrays = strstr(argv[1], "-arrays-") != NULL;
        argv[1] = public_gpu_indirect ? (arrays ? "--public-indirect-arrays" : "--public-indirect-elements") :
            (arrays ? "--indirect-arrays" : "--indirect-elements");
        if (!capture_indirect)
            argv[3] = argv[6];
        argc = capture_indirect ? 3 : 4;
    }
    if (argc == 3 && !strcmp(argv[1], "--indirect-command-compiler-preflight")) {
        void *program = cs_frontend_compile_buffers(argv[2], NULL);
        assert(program && !cs_frontend_shared_bytes(program) &&
               cs_frontend_storage_binding(program, 0) == 0 && cs_frontend_tokens(program));
        cs_frontend_destroy(program);
        puts("Original Mesa indirect command producer compiled in the GL replay executable.");
        return 0;
    }
#endif
    if (argc == 3 && !strcmp(argv[1], "--stencil-texture-preflight"))
        return public_stencil_texture(argv[2], NULL, STENCIL_CLEAR);
    if (argc == 3 && !strcmp(argv[1], "--stencil-array-preflight"))
        return public_stencil_texture(argv[2], NULL, STENCIL_ARRAY);
    if (argc == 3 && !strcmp(argv[1], "--stencil-raster-preflight"))
        return public_stencil_raster(argv[2], NULL);
    if (argc == 4 && !strcmp(argv[1], "--stencil-raster-live"))
        return public_stencil_raster(argv[2], argv[3]);
    if (argc == 4 && !strcmp(argv[1], "--stencil-texture-live"))
        return public_stencil_texture(argv[2], argv[3], STENCIL_UPLOAD);
    if (argc == 4 && !strcmp(argv[1], "--stencil-clear-live"))
        return public_stencil_texture(argv[2], argv[3], STENCIL_CLEAR);
    if (argc == 4 && !strcmp(argv[1], "--stencil-array-live"))
        return public_stencil_texture(argv[2], argv[3], STENCIL_ARRAY);
    if (argc == 3 && !strcmp(argv[1], "--sample-extension-preflight"))
        return public_sample_extension_preflight(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "--reset-status-preflight"))
        return public_reset_status_preflight(argv[2], false);
#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
    if (argc == 4 && !strcmp(argv[1], "--gles32-resource-bounds")) {
        assert(!getenv("OPENGPU_ES32_VERSION"));
        rendered_compute.host = native_rendered_compute_open(argv[3]);
        native_compute_ioctl = rendered_compute_request;
        const int result = public_resource_bounds_preflight(argv[2]);
        assert(!compute_host_destroy(rendered_compute.host));
        return result;
    }
    if (argc == 4 && !strcmp(argv[1], "--gles32-robust-api")) {
        rendered_compute.host = native_rendered_compute_open(argv[3]);
        native_compute_ioctl = rendered_compute_request;
        const int result = public_reset_status_preflight(argv[2], true);
        assert(!compute_host_destroy(rendered_compute.host));
        return result;
    }
#endif
    if (argc == 3 && !strcmp(argv[1], "--debug-object-preflight"))
        return public_debug_object_preflight(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "--visibility-preflight"))
        return public_visibility_preflight(argv[2], false, NULL, 0, 0);
    if (argc == 3 && !strcmp(argv[1], "--attachmentless-preflight"))
        return public_visibility_preflight(argv[2], true, NULL, 0, 0);
    if ((argc == 4 || argc == 6) && !strcmp(argv[1], "--attachmentless-live")) {
        char *layer_end, *sample_end;
        const unsigned long layers = argc == 6 ? strtoul(argv[4], &layer_end, 10) : 1;
        const unsigned long samples = argc == 6 ? strtoul(argv[5], &sample_end, 10) : 1;
        if ((argc == 6 && (*layer_end || *sample_end)) || !layers || layers > PUBLIC_ARRAY_LAYERS ||
            (samples != 1 && samples != 2 && samples != 4))
            return 2;
        return public_visibility_preflight(argv[2], true, argv[3], layers, samples);
    }
    if ((argc == 3 || argc == 4) && (!strcmp(argv[1], "--gles-astc-linear") ||
                                    !strcmp(argv[1], "--gles-astc-srgb")))
        return public_gles_compressed_matrix(argv[2], argc == 4 ? argv[3] : NULL,
                                             !strcmp(argv[1], "--gles-astc-srgb"), false);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--gles-etc2"))
        return public_gles_compressed_matrix(argv[2], argc == 4 ? argv[3] : NULL, false, true);
    if ((argc == 3 || argc == 4) && (!strcmp(argv[1], "--gles-astc") ||
                                    !strcmp(argv[1], "--gles-astc-subimage")))
        return public_gles_astc(argv[2], argc == 4 ? argv[3] : NULL,
                               !strcmp(argv[1], "--gles-astc-subimage") ? ASTC_SUBIMAGE : ASTC_VOID_EXTENT);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--gles-astc-blocks"))
        return public_gles_astc(argv[2], argc == 4 ? argv[3] : NULL, ASTC_BLOCK_MODES);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--gles-astc-blocks-srgb"))
        return public_gles_astc(argv[2], argc == 4 ? argv[3] : NULL, ASTC_BLOCK_MODES_SRGB);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--gl-multisample-texture-fetch"))
        return public_gl_multisample_texture_fetch(argv[2], argc == 4 ? argv[3] : NULL);
    if (argc == 3 && !strcmp(argv[1], "--gl-multisample-texture-storage"))
        return public_gl_multisample_texture_storage(argv[2]);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--gl-texture-gather"))
        return public_gl_texture_gather(argv[2], argc == 4 ? argv[3] : NULL);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--gl-combined-textures"))
        return public_gl_combined_textures(argv[2], argc == 4 ? argv[3] : NULL);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--border-textures"))
        return public_border_textures(argv[2], argc == 4 ? argv[3] : NULL);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "--texture-capacity"))
        return public_texture_capacity(argv[2], argc == 4 ? argv[3] : NULL);
    if (argc == 3 && !strcmp(argv[1], "--vertex-feedback-preflight"))
        return public_vertex_feedback(argv[2], NULL, false);
    if (argc == 5 && !strcmp(argv[1], "--vertex-feedback-live")) {
        const bool separate = !strcmp(argv[4], "separate");
        if (!separate && strcmp(argv[4], "interleaved"))
            return 2;
        return public_vertex_feedback(argv[2], argv[3], separate);
    }
    if (argc == 4 && !strcmp(argv[1], "--indexed-blend-preflight"))
        return public_indexed_blend(argv[3], strtoul(argv[2], NULL, 10), NULL);
    if (argc == 5 && !strcmp(argv[1], "--indexed-blend-live"))
        return public_indexed_blend(argv[3], strtoul(argv[2], NULL, 10), argv[4]);
    if (argc == 4 && !strcmp(argv[1], "--advanced-blend-preflight"))
        return public_advanced_blend(argv[2], argv[3], NULL);
    if (argc == 5 && !strcmp(argv[1], "--advanced-blend-live"))
        return public_advanced_blend(argv[2], argv[3], argv[4]);
    if (argc >= 2 && !strcmp(argv[1], "--multisample"))
        return public_gl_multisample(argc - 1, argv + 1, GL_SAMPLE_COVERAGE_DRAW);
    if (argc == 4 && !strcmp(argv[1], "--multisample-dither"))
        return public_gl_multisample(argc - 1, argv + 1, GL_SAMPLE_DITHER_DRAW);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--multisample-dither-gles"))
        return public_gl_multisample(argc - 1, argv + 1, GLES_SAMPLE_DITHER_ON_DRAW);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--multisample-dither-off-gles"))
        return public_gl_multisample(argc - 1, argv + 1, GLES_SAMPLE_DITHER_OFF_DRAW);
    if (argc >= 2 && !strcmp(argv[1], "--multisample-stencil"))
        return public_gl_multisample(argc - 1, argv + 1, GL_SAMPLE_STENCIL_DRAW);
    if (argc >= 2 && !strcmp(argv[1], "--multisample-center"))
        return public_gl_multisample(argc - 1, argv + 1, GL_SAMPLE_CENTER_DRAW);
    if (argc >= 2 && !strcmp(argv[1], "--multisample-polygon-offset-gles"))
        return public_gl_multisample(argc - 1, argv + 1, GLES_SAMPLE_POLYGON_OFFSET_DRAW);
    if (argc >= 2 && !strcmp(argv[1], "--multisample-textures"))
        return public_gl_multisample(argc - 1, argv + 1, GL_SAMPLE_TEXTURE_DRAW);
    if (argc >= 2 && !strcmp(argv[1], "--multisample-rate"))
        return public_gl_multisample(argc - 1, argv + 1, GL_SAMPLE_RATE_DRAW);
    if (argc >= 2 && !strcmp(argv[1], "--multisample-rate-gles"))
        return public_gl_multisample(argc - 1, argv + 1, GLES_SAMPLE_RATE_DRAW);
    if (argc >= 2 && !strcmp(argv[1], "--multisample-interpolation-gles"))
        return public_gl_multisample(argc - 1, argv + 1, GLES_SAMPLE_INTERPOLATION_DRAW);
    if (argc >= 4 && !strcmp(argv[1], "--multisample-minimum-gles")) {
        const bool half = !strcmp(argv[2], "half");
        assert(half || !strcmp(argv[2], "zero"));
        return public_gl_multisample(argc - 1, argv + 1,
                                    half ? GLES_SAMPLE_MINIMUM_HALF_DRAW : GLES_SAMPLE_MINIMUM_ZERO_DRAW);
    }
    if (argc >= 2 && !strcmp(argv[1], "--depth-texture"))
        return public_gl_depth_texture(argc - 1, argv + 1, GL_TEXTURE_2D, GL_NONE, GL_SAMPLE_D16, false, false, false);
#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
    if (argc >= 2 && !strcmp(argv[1], "--gles31-depth-texture")) {
        assert(argc == 6 || argc == 7);
        const bool lequal = !strcmp(argv[2], "lequal");
        const bool d24 = !strcmp(argv[3], "d24");
        assert((lequal || !strcmp(argv[2], "gequal")) && (d24 || !strcmp(argv[3], "d16")));
        rendered_compute.host = native_rendered_compute_open(argv[5]);
        native_compute_ioctl = rendered_compute_request;
        char *args[] = {argv[1], argv[4], argc == 7 ? argv[6] : NULL};
        int result = public_gl_depth_texture(argc - 4, args, GL_TEXTURE_2D, lequal ? GL_LEQUAL : GL_GEQUAL,
                                             d24 ? GL_SAMPLE_D24 : GL_SAMPLE_D16, false, false, true);
        assert(!compute_host_destroy(rendered_compute.host));
        return result;
    }
#endif
    if (argc >= 4 && (!strcmp(argv[1], "--depth-texture-public-1d") || !strcmp(argv[1], "--depth-texture-public"))) {
        const bool filter = !strcmp(argv[2], "none");
        assert(filter || !strcmp(argv[2], "lequal") || !strcmp(argv[2], "gequal"));
        enum public_depth_case depth = GL_SAMPLE_D16;
        if (argc >= 5) {
            if (!strcmp(argv[3], "d24")) depth = GL_SAMPLE_D24;
            if (!strcmp(argv[3], "d32f")) depth = GL_SAMPLE_D32F;
            if (!strcmp(argv[3], "d32fs8")) depth = GL_SAMPLE_D32FS8;
        }
        int start = depth == GL_SAMPLE_D16 ? 2 : 3;
        const bool legacy_clamp = argc > start + 2 && !strcmp(argv[start + 1], "clamp");
        assert(!filter || !legacy_clamp);
        start += legacy_clamp;
        return public_gl_depth_texture(argc - start, argv + start,
            !strcmp(argv[1], "--depth-texture-public-1d") ? GL_TEXTURE_1D : GL_TEXTURE_2D,
            filter ? GL_NONE : !strcmp(argv[2], "lequal") ? GL_LEQUAL : GL_GEQUAL,
            depth, legacy_clamp, filter, false);
    }
    if (argc >= 2 && !strcmp(argv[1], "--draw-buffers"))
        gl_case = GL_DRAW_BUFFERS;
    else if (argc >= 2 && !strcmp(argv[1], "--sparse-draw-buffers"))
        gl_case = GL_SPARSE_DRAW_BUFFERS;
    else if (argc >= 2 && !strcmp(argv[1], "--varying-capacity"))
        gl_case = GL_VARYING_CAPACITY;
    else if (argc >= 2 && !strcmp(argv[1], "--default-uniform-capacity"))
        gl_case = GL_DEFAULT_UNIFORM_CAPACITY;
    else if (argc >= 2 && !strcmp(argv[1], "--uniform-block-capacity"))
        gl_case = GL_UNIFORM_BLOCK_CAPACITY;
    else if (argc >= 2 && (!strcmp(argv[1], "--public-indirect-arrays") ||
                          !strcmp(argv[1], "--public-indirect-elements"))) {
        gl_case = !strcmp(argv[1], "--public-indirect-arrays") ? GL_INSTANCED_ARRAYS : GL_INSTANCED_ELEMENTS;
        gl_public_indirect_instancing = gl_indirect_instancing = true;
    }
    else if (argc >= 2 && !strcmp(argv[1], "--indirect-arrays")) {
        gl_case = GL_INSTANCED_ARRAYS;
        gl_indirect_instancing = true;
    } else if (argc >= 2 && !strcmp(argv[1], "--indirect-elements")) {
        gl_case = GL_INSTANCED_ELEMENTS;
        gl_indirect_instancing = true;
    } else if (argc >= 2 && !strcmp(argv[1], "--instanced-arrays"))
        gl_case = GL_INSTANCED_ARRAYS;
    else if (argc >= 2 && !strcmp(argv[1], "--instanced-elements"))
        gl_case = GL_INSTANCED_ELEMENTS;
    else if (argc >= 2 && !strcmp(argv[1], "--instanced-client-elements"))
        gl_case = GL_INSTANCED_CLIENT_ELEMENTS;
    else if (argc >= 2 && !strcmp(argv[1], "--mixed-framebuffer"))
        gl_case = GL_MIXED_FRAMEBUFFER;
    const bool blocks = gl_case == GL_UNIFORM_BLOCK_CAPACITY;
    const bool instanced = gl_is_instanced_case();
    const bool mixed = gl_case == GL_MIXED_FRAMEBUFFER;
    const bool desktop = blocks || mixed || gl_public_indirect_instancing;
    assert(!gl_indirect_instancing || argc >= 3);
    if (gl_case != GL_VERTEX_CAPACITY) {
        argc--;
        argv++;
        assert(desktop || instanced || argc >= 2);
    }
    assert(argc >= 1 && argc <= 3);
    assert(gl_case != GL_SPARSE_DRAW_BUFFERS || argc == 2);
    assert(!getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_GL_VERSION_OVERRIDE"));
    assert(!getenv("MESA_GLSL_VERSION_OVERRIDE") && !getenv("MESA_EXTENSION_OVERRIDE"));
    if (argc >= 2) {
        sample_preflight_load(argv[1]);
    }
    if (argc == 3)
        sample_live_directory = argv[2];

    struct pipe_screen *screen = sample_preflight_screen();
    assert(screen && (!!opengpu_screen_sample_runtime(screen) == (argc >= 2)));
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_OPENGL_ES2, .major = 2};
    if (desktop)
        attribs = (struct st_context_attribs){.profile = ST_PROFILE_DEFAULT, .major = 1};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));

    if (instanced) {
        const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
        if (gl_public_indirect_instancing)
            assert(extensions && strstr(extensions, "GL_ARB_draw_indirect") &&
                   strstr(extensions, "GL_ARB_draw_instanced"));
        else
            assert(extensions && !!strstr(extensions, "GL_EXT_draw_instanced") == (argc >= 2));
    }
    if (mixed) {
        const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
        assert(extensions && !!strstr(extensions, "GL_ARB_framebuffer_object") == (argc >= 2));
    }
    GLint limit = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &limit);
    assert(glGetError() == GL_NO_ERROR && limit == (argc >= 2 ? GL_ATTRIBUTES : 8));
    GLint draw_buffers = 0, color_attachments = 0;
    glGetIntegerv(GL_MAX_DRAW_BUFFERS_EXT, &draw_buffers);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS_EXT, &color_attachments);
    assert(glGetError() == GL_NO_ERROR && draw_buffers == (argc >= 2 ? GL_COLOR_TARGETS : 1));
    assert(color_attachments == draw_buffers);
    GLint varyings = 0;
    if (blocks) {
        check_gl_uniform_block_limits(argc >= 2);
    } else if (!desktop) {
        glGetIntegerv(GL_MAX_VARYING_VECTORS, &varyings);
        assert(glGetError() == GL_NO_ERROR && varyings == (argc >= 2 ? GL_VARYING_SLOTS : 8));
    }
    if (gl_case == GL_DEFAULT_UNIFORM_CAPACITY) {
        GLint vertex_uniforms = 0, fragment_uniforms = 0;
        glGetIntegerv(GL_MAX_VERTEX_UNIFORM_VECTORS, &vertex_uniforms);
        glGetIntegerv(GL_MAX_FRAGMENT_UNIFORM_VECTORS, &fragment_uniforms);
        assert(glGetError() == GL_NO_ERROR && vertex_uniforms == GL_DEFAULT_VECTORS &&
               fragment_uniforms == GL_DEFAULT_VECTORS);
        printf("GLES reports %d vertex and %d fragment default uniform vectors.\n", vertex_uniforms, fragment_uniforms);
    }
    printf("%s reports GL_MAX_VERTEX_ATTRIBS=%d, GL_MAX_DRAW_BUFFERS=%d, GL_MAX_COLOR_ATTACHMENTS=%d",
           (const char *)glGetString(GL_VERSION), limit, draw_buffers, color_attachments);
    if (!desktop)
        printf(", GL_MAX_VARYING_VECTORS=%d", varyings);
    putchar('\n');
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
    native_kernel_profile_destroy(profile);
    no_leaks();
#ifdef OPENGPU_TEST_GPU_INDIRECT_DRAW
    if (gpu_indirect.host)
        assert(gpu_indirect.retired && !compute_host_destroy(gpu_indirect.host));
#endif
    const char *api = desktop ? "OpenGL" : "GLES";
    if (instanced && argc >= 2)
        printf("%s checked a four-instance %s draw with %s.\n",
               gl_public_indirect_instancing ? "Public OpenGL indirect drawing" :
               gl_indirect_instancing ? "Gallium indirect drawing" : "Public GLES instancing",
               gl_case == GL_INSTANCED_ARRAYS ? "non-indexed" : "16-bit indexed",
               sample_live_directory ? "instance-ID pixels, image readback and observed cleanup" : "modeled retirement");
    else if (mixed && argc >= 2)
        printf("Public OpenGL mixed-size renderbuffers checked original dimensions, pitches and %s.\n",
               sample_live_directory ? "pixel readback and observed cleanup" : "modeled retirement");
    else if (sample_live_directory)
        printf("Public %s draw matched sixteen vertex bindings, %u image readbacks and observed context cleanup.\n",
               api, gl_color_targets());
    else if (gl_case == GL_SPARSE_DRAW_BUFFERS)
        puts("Public GLES sparse draw buffers matched color slots 1 and 3, scissored clear and modeled retirement.");
    else if (argc >= 2)
        printf("Public %s draw checked sixteen vertex bindings, %u color targets and modeled retirement.\n",
               api, gl_color_targets());
    return 0;
}
