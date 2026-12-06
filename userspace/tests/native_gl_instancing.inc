/* SPDX-License-Identifier: MIT */

enum { GL_INSTANCES = 4, GL_INSTANCE_VERTEX_COUNT = 6 };

static const float gl_instance_vertices[][4] = {
    {2.0f, 2.0f, 0.0f, 1.0f},
    {-1.0f, -1.0f, 0.0f, 1.0f}, {-0.5f, -1.0f, 0.0f, 1.0f}, {-1.0f, 1.0f, 0.0f, 1.0f},
    {-1.0f, 1.0f, 0.0f, 1.0f}, {-0.5f, -1.0f, 0.0f, 1.0f}, {-0.5f, 1.0f, 0.0f, 1.0f},
    {3.0f, 3.0f, 0.0f, 1.0f},
};

static const GLushort gl_instance_indices[] = {0, 7, 4, 5, 6, 1, 2, 3, 7};
enum { GL_INSTANCE_INDEX_OFFSET = 2 * sizeof(GLushort) };

static const char gl_instance_vertex_shader[] =
    "#extension GL_EXT_draw_instanced : require\n"
    "attribute vec4 a0; varying highp vec4 instanceColor;"
    "void main(){float id=float(gl_InstanceIDEXT);"
    "gl_Position=a0+vec4(id*0.5,0.0,0.0,0.0);"
    "instanceColor=vec4(0.06640625+0.11328125*id,0.19921875+0.04296875*id,0.12109375+0.06640625*id,1.0);}";
static const char gl_instance_fragment_shader[] =
    "precision highp float; varying highp vec4 instanceColor;"
    "void main(){gl_FragColor=instanceColor;}";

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

static GLuint submit_gl_instanced(void)
{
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
        arrays(GL_TRIANGLES, 1, GL_INSTANCE_VERTEX_COUNT, GL_INSTANCES);
        return 0;
    }

    GLuint index_buffer = 0;
    const void *indices = gl_instance_indices + 2;
    if (gl_case == GL_INSTANCED_ELEMENTS) {
        glGenBuffers(1, &index_buffer);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index_buffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(gl_instance_indices), gl_instance_indices, GL_STATIC_DRAW);
        indices = (const void *)(uintptr_t)GL_INSTANCE_INDEX_OFFSET;
    }
    assert(glGetError() == GL_NO_ERROR);
    elements(GL_TRIANGLES, GL_INSTANCE_VERTEX_COUNT, GL_FLOAT, indices, GL_INSTANCES);
    assert(glGetError() == GL_INVALID_ENUM);
    elements(GL_TRIANGLES, GL_INSTANCE_VERTEX_COUNT, GL_UNSIGNED_SHORT, indices, 0);
    assert(glGetError() == GL_NO_ERROR);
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
        assert(!memcmp(bos[indices->handle].data + indices->offset, gl_instance_indices + 2, indices->bytes));
    } else {
        assert(!indices->handle && !indices->bytes && !indices->offset);
    }
}
