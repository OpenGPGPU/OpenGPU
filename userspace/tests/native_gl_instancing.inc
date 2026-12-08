/* SPDX-License-Identifier: MIT */

enum { GL_INSTANCES = 4, GL_INSTANCE_VERTEX_COUNT = 6 };

static const float gl_instance_vertices[][4] = {
    {2.0f, 2.0f, 0.0f, 1.0f},
    {-1.0f, -1.0f, 0.0f, 1.0f}, {-0.5f, -1.0f, 0.0f, 1.0f}, {-1.0f, 1.0f, 0.0f, 1.0f},
    {-1.0f, 1.0f, 0.0f, 1.0f}, {-0.5f, -1.0f, 0.0f, 1.0f}, {-0.5f, 1.0f, 0.0f, 1.0f},
    {3.0f, 3.0f, 0.0f, 1.0f},
};

static const GLushort gl_instance_indices[] = {0, 7, 4, 5, 6, 1, 2, 3, 7};
static const GLushort gl_indirect_indices[] = {0, 7, 5, 6, 7, 2, 3, 4, 7};
enum { GL_INSTANCE_INDEX_OFFSET = 2 * sizeof(GLushort) };
static bool gl_indirect_instancing;
static bool gl_public_indirect_instancing;
static void (*original_instance_draw)(struct pipe_context *, const struct pipe_draw_info *,
    unsigned, const struct pipe_draw_indirect_info *, const struct pipe_draw_start_count_bias *, unsigned);

static const char gl_instance_vertex_shader[] =
    "#extension GL_EXT_draw_instanced : require\n"
    "attribute vec4 a0; varying highp vec4 instanceColor;"
    "void main(){float id=float(gl_InstanceIDEXT);"
    "gl_Position=a0+vec4(id*0.5,0.0,0.0,0.0);"
    "instanceColor=vec4(0.06640625+0.11328125*id,0.19921875+0.04296875*id,0.12109375+0.06640625*id,1.0);}";
static const char gl_instance_fragment_shader[] =
    "precision highp float; varying highp vec4 instanceColor;"
    "void main(){gl_FragColor=instanceColor;}";
static const char gl_indirect_desktop_vertex_shader[] =
    "#extension GL_ARB_draw_instanced : require\n"
    "attribute vec4 a0; varying vec4 instanceColor;"
    "void main(){float id=float(gl_InstanceIDARB);"
    "gl_Position=a0+vec4(id*0.5,0.0,0.0,0.0);"
    "instanceColor=vec4(0.06640625+0.11328125*id,0.19921875+0.04296875*id,0.12109375+0.06640625*id,1.0);}";
static const char gl_indirect_desktop_fragment_shader[] =
    "varying vec4 instanceColor;void main(){gl_FragColor=instanceColor;}";

static bool gl_is_instanced_case(void)
{
    return gl_case == GL_INSTANCED_ARRAYS || gl_case == GL_INSTANCED_ELEMENTS ||
        gl_case == GL_INSTANCED_CLIENT_ELEMENTS;
}

static void gl_instance_pixel(unsigned x, GLubyte pixel[4])
{
    assert(x < GL_INSTANCES);
    pixel[0] = 17 + 29 * x;
    pixel[1] = 51 + 11 * x;
    pixel[2] = 31 + 17 * x;
    pixel[3] = 255;
}

static void upload_gl_instance_positions(void)
{
    GLubyte data[GL_ATTRIBUTE_OFFSET + sizeof(gl_instance_vertices)] = {0};
    memcpy(data + GL_ATTRIBUTE_OFFSET, gl_instance_vertices, sizeof(gl_instance_vertices));
    glBufferData(GL_ARRAY_BUFFER, sizeof(data), data, GL_STATIC_DRAW);
}

/* Use Mesa's ordinary GL setup, then exercise the Gallium indirect entry
 * with a real parameter buffer. The default GLES profile is unchanged. */
static void submit_indirect_instancing(struct pipe_context *pipe, const struct pipe_draw_info *info,
    unsigned token, const struct pipe_draw_indirect_info *original_indirect,
    const struct pipe_draw_start_count_bias *draw, unsigned count)
{
    assert(!original_indirect && count == 1 && draw->count == GL_INSTANCE_VERTEX_COUNT);
    assert(info->instance_count == GL_INSTANCES && !info->start_instance);
    assert(!info->index_size || !draw->index_bias);
    assert(info->index_size ? draw->start == GL_INSTANCE_INDEX_OFFSET / sizeof(GLushort) : draw->start == 1);
    pipe->draw_vbo = original_instance_draw;
    original_instance_draw = NULL;

#ifdef OPENGPU_TEST_GPU_INDIRECT_DRAW
    if (gpu_indirect.host) {
        struct pipe_resource *arguments = dispatch_gpu_indirect(pipe, NULL);
        const struct pipe_draw_indirect_info indirect = {
            .offset = info->index_size ? 4092u : 64u, .draw_count = 1, .buffer = arguments,
        };
        const struct pipe_draw_start_count_bias unused = {0};
        struct pipe_draw_info command = *info;
        command.instance_count = 0;
        const unsigned before = sample_expected.submits;
        pipe->draw_vbo(pipe, &command, token, &indirect, &unused, 1);
        assert(sample_expected.submits == before + 1 && gpu_indirect.published && gpu_indirect.retired);
        pipe_resource_reference(&arguments, NULL);
        return;
    }
#endif
    const unsigned bytes = (info->index_size ? 5u : 4u) * sizeof(uint32_t);
    struct opengpu_native_joint_view view_args = view(pipe->screen, bytes, 64);
    uint32_t *arguments = map_view(&view_args);
    const uint32_t words[] = {GL_INSTANCE_VERTEX_COUNT, GL_INSTANCES, draw->start,
                              info->index_size ? UINT32_MAX : 0u, 0u};
    memcpy(arguments, words, bytes);
    struct pipe_draw_indirect_info indirect = {.offset = view_args.offset, .draw_count = 1,
                                               .buffer = view_args.resource};
    const struct pipe_draw_start_count_bias unused_draw = {0};
    struct pipe_draw_info command_info = *info;
    command_info.instance_count = 0;
    struct pipe_draw_info rejected = command_info;
    rejected.take_index_buffer_ownership = false;
    const unsigned before = sample_expected.submits;

    struct pipe_draw_indirect_info short_command = indirect;
    short_command.offset += sizeof(uint32_t);
    pipe->draw_vbo(pipe, &rejected, token, &short_command, &unused_draw, 1);
    arguments[1] = 0;
    pipe->draw_vbo(pipe, &rejected, token, &indirect, &unused_draw, 1);
    assert(sample_expected.submits == before);

    arguments[1] = GL_INSTANCES;
    pipe->draw_vbo(pipe, &command_info, token, &indirect, &unused_draw, 1);
    assert(sample_expected.submits == before + 1);
    pipe_resource_reference(&view_args.resource, NULL);
}

static void bind_indirect_instancing_entry(struct pipe_context *pipe)
{
    if (gl_indirect_instancing) {
        original_instance_draw = pipe->draw_vbo;
        pipe->draw_vbo = submit_indirect_instancing;
    }
}

static GLuint submit_public_gl_indirect(struct pipe_context *pipe)
{
    typedef void (GL_APIENTRYP draw_arrays_indirect)(GLenum, const void *);
    typedef void (GL_APIENTRYP draw_elements_indirect)(GLenum, GLenum, const void *);
    const draw_arrays_indirect arrays = (draw_arrays_indirect)_glapi_get_proc_address("glDrawArraysIndirect");
    const draw_elements_indirect elements = (draw_elements_indirect)_glapi_get_proc_address("glDrawElementsIndirect");
    assert(arrays && elements);

    const bool indexed = gl_case == GL_INSTANCED_ELEMENTS;
    GLuint indices = 0, arguments;
    if (indexed) {
        glGenBuffers(1, &indices);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(gl_indirect_indices), gl_indirect_indices, GL_STATIC_DRAW);
    }
    const unsigned offset = indexed ? 4092u : 64u;
    const uint32_t command[] = {GL_INSTANCE_VERTEX_COUNT, GL_INSTANCES,
        indexed ? GL_INSTANCE_INDEX_OFFSET / sizeof(GLushort) : 1u, indexed ? UINT32_MAX : 0u, 0u};
    uint32_t initial[8192 / sizeof(uint32_t)];
    bool gpu_writes = false;
#ifdef OPENGPU_TEST_GPU_INDIRECT_DRAW
    gpu_writes = gpu_indirect.host != NULL;
    if (gpu_writes)
        use_gpu_indirect_allocator();
#endif
    if (gpu_writes) {
        for (unsigned i = 0; i < ARRAY_SIZE(initial); ++i)
            initial[i] = 0xdeadbeefu;
    } else {
        memset(initial, 0xa5, sizeof(initial));
        memcpy(initial + offset / sizeof(uint32_t), command, (indexed ? 5u : 4u) * sizeof(uint32_t));
    }
    glGenBuffers(1, &arguments);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, arguments);
    glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(initial), initial, GL_STATIC_DRAW);
    assert(glGetError() == GL_NO_ERROR);
#ifdef OPENGPU_TEST_GPU_INDIRECT_DRAW
    if (gpu_writes) {
        struct gl_context *context = _mesa_get_current_context();
        assert(context && context->DrawIndirectBuffer && context->DrawIndirectBuffer->buffer);
        dispatch_gpu_indirect(pipe, context->DrawIndirectBuffer->buffer);
    }
#endif

    const void *address = (const void *)(uintptr_t)offset;
    if (indexed)
        elements(GL_TRIANGLES, GL_UNSIGNED_SHORT, address);
    else
        arrays(GL_TRIANGLES, address);
    assert(glGetError() == GL_NO_ERROR);
    glDeleteBuffers(1, &arguments);
    return indices;
}

static GLuint submit_gl_instanced(struct pipe_context *pipe)
{
    if (gl_public_indirect_instancing)
        return submit_public_gl_indirect(pipe);
    const PFNGLDRAWARRAYSINSTANCEDEXTPROC arrays =
        (PFNGLDRAWARRAYSINSTANCEDEXTPROC)_glapi_get_proc_address("glDrawArraysInstancedEXT");
    const PFNGLDRAWELEMENTSINSTANCEDEXTPROC elements =
        (PFNGLDRAWELEMENTSINSTANCEDEXTPROC)_glapi_get_proc_address("glDrawElementsInstancedEXT");
    assert(arrays && elements);
    if (gl_case == GL_INSTANCED_ARRAYS) {
        arrays(GL_TRIANGLES, -1, GL_INSTANCE_VERTEX_COUNT, GL_INSTANCES);
        assert(glGetError() == GL_INVALID_VALUE);
        arrays(GL_TRIANGLES, 1, GL_INSTANCE_VERTEX_COUNT, 0);
        assert(glGetError() == GL_NO_ERROR);
        bind_indirect_instancing_entry(pipe);
        arrays(GL_TRIANGLES, 1, GL_INSTANCE_VERTEX_COUNT, GL_INSTANCES);
        return 0;
    }

    GLuint index_buffer = 0;
    const void *indices = gl_instance_indices + 2;
    if (gl_case == GL_INSTANCED_ELEMENTS) {
        glGenBuffers(1, &index_buffer);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index_buffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(gl_instance_indices),
                     gl_indirect_instancing ? gl_indirect_indices : gl_instance_indices, GL_STATIC_DRAW);
        indices = (const void *)(uintptr_t)GL_INSTANCE_INDEX_OFFSET;
    }
    assert(glGetError() == GL_NO_ERROR);
    elements(GL_TRIANGLES, GL_INSTANCE_VERTEX_COUNT, GL_FLOAT, indices, GL_INSTANCES);
    assert(glGetError() == GL_INVALID_ENUM);
    elements(GL_TRIANGLES, GL_INSTANCE_VERTEX_COUNT, GL_UNSIGNED_SHORT, indices, 0);
    assert(glGetError() == GL_NO_ERROR);
    bind_indirect_instancing_entry(pipe);
    elements(GL_TRIANGLES, GL_INSTANCE_VERTEX_COUNT, GL_UNSIGNED_SHORT, indices, GL_INSTANCES);
    return index_buffer;
}

static void verify_gl_instanced_submit(const struct drm_opengpu_native_draw_plan *plan,
                                       const struct opengpu_native_binned_draw *draw)
{
    const bool indexed = gl_case != GL_INSTANCED_ARRAYS;
    const uint32_t *words = draw->words;
    assert(words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_ATTRIBUTESLOTS_WORD] == 1);
    assert(words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_INPUT_COUNT_WORD] == GL_INSTANCE_VERTEX_COUNT);
    assert(words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_INPUT_INSTANCES_WORD] == GL_INSTANCES);
    assert(words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_INPUT_FIRSTVERTEX_WORD] == (indexed ? 0 : 1));
    assert(words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_INPUT_INDEXFORMAT_WORD] == (indexed ? 2 : 0));
    assert(words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_INPUT_BASEVERTEX_WORD] ==
           (indexed && gl_indirect_instancing ? UINT32_MAX : 0));
    assert(!words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_INPUT_BASEINSTANCE_WORD]);

    const struct drm_opengpu_compute_uniform_view *vertices = &plan->bindings[0];
    assert(vertices->handle && vertices->handle < next_bo && bos[vertices->handle].data);
    assert(vertices->offset == GL_ATTRIBUTE_OFFSET && vertices->bytes == sizeof(gl_instance_vertices));
    assert(vertices->offset + vertices->bytes <= bos[vertices->handle].size);
    assert(!memcmp(bos[vertices->handle].data + vertices->offset, gl_instance_vertices, sizeof(gl_instance_vertices)));

    const struct drm_opengpu_compute_uniform_view *indices = &plan->indices;
    if (indexed) {
        assert(indices->handle && indices->handle < next_bo && indices->handle != vertices->handle);
        assert(bos[indices->handle].data && indices->bytes == GL_INSTANCE_VERTEX_COUNT * sizeof(GLushort));
        assert(indices->offset <= bos[indices->handle].size &&
               indices->bytes <= bos[indices->handle].size - indices->offset);
        if (gl_case == GL_INSTANCED_ELEMENTS)
            assert(indices->offset == GL_INSTANCE_INDEX_OFFSET);
        const GLushort *original = gl_indirect_instancing ? gl_indirect_indices : gl_instance_indices;
        assert(!memcmp(bos[indices->handle].data + indices->offset, original + 2, indices->bytes));
    } else {
        assert(!indices->handle && !indices->bytes && !indices->offset);
    }
}
