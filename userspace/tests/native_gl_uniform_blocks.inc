/* SPDX-License-Identifier: MIT */
#include <stdarg.h>

enum {
    GL_BLOCKS_PER_STAGE = 12,
    GL_BLOCK_BINDINGS = 2 * GL_BLOCKS_PER_STAGE,
    GL_BLOCK_VECTORS = UBO_BYTES / (4 * sizeof(float)),
    GL_BLOCK_SHADER_BYTES = 4096,
};

static unsigned gl_block_word(unsigned stage, unsigned block, unsigned word)
{
    return 3 + (5 * stage + 3 * block + 7 * word + word / 4) % 13;
}

static void verify_gl_block_submit(const struct drm_opengpu_native_draw_plan *plan, bool dynamic_index)
{
    const struct drm_opengpu_native_uniform_stage *stages[] = {&plan->vertex_uniforms, &plan->fragment_uniforms};
    unsigned handle = stages[0]->blocks[0].handle;
    assert(handle && handle < next_bo && bos[handle].data);
    for (unsigned stage = 0; stage < ARRAY_SIZE(stages); stage++) {
        const unsigned full_mask = (1u << GL_BLOCKS_PER_STAGE) - 1;
        unsigned seen = 0;
        assert(stages[stage]->active_mask == full_mask);
        if (dynamic_index) {
            const struct drm_opengpu_compute_uniform_view *defaults = &stages[stage]->defaults;
            assert(defaults->handle && defaults->handle < next_bo && defaults->bytes >= sizeof(uint32_t));
            assert(bos[defaults->handle].data &&
                   defaults->offset <= bos[defaults->handle].size &&
                   defaults->bytes <= bos[defaults->handle].size - defaults->offset);
            uint32_t relative_index;
            memcpy(&relative_index, bos[defaults->handle].data + defaults->offset, sizeof(relative_index));
            assert(relative_index == GL_BLOCK_VECTORS - 1);
        }
        for (unsigned slot = 0; slot < GL_BLOCKS_PER_STAGE; slot++) {
            const struct drm_opengpu_compute_uniform_view *view = &stages[stage]->blocks[slot];
            assert(view->handle == handle && view->bytes == UBO_BYTES &&
                   view->offset % UBO_STRIDE == 0 && view->offset <= bos[handle].size &&
                   view->bytes <= bos[handle].size - view->offset);
            unsigned index = view->offset / UBO_STRIDE;
            assert(index / GL_BLOCKS_PER_STAGE == stage);
            unsigned block = index % GL_BLOCKS_PER_STAGE;
            assert(!(seen & (1u << block)));
            seen |= 1u << block;
            for (unsigned word = 0; word < 4 * GL_BLOCK_VECTORS; word++) {
                float actual;
                memcpy(&actual, bos[handle].data + view->offset + word * sizeof(actual), sizeof(actual));
                assert(actual == gl_block_word(stage, block, word) / 256.0f);
            }
        }
        assert(seen == full_mask);
    }
}

static size_t append_block_source(char source[GL_BLOCK_SHADER_BYTES], size_t at, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int added = vsnprintf(source + at, GL_BLOCK_SHADER_BYTES - at, format, args);
    va_end(args);
    assert(added >= 0 && (size_t)added < GL_BLOCK_SHADER_BYTES - at);
    return at + added;
}

static void gl_uniform_block_shader(char source[GL_BLOCK_SHADER_BYTES], unsigned stage,
                                    unsigned blocks, unsigned vectors)
{
    size_t at = append_block_source(source, 0,
        "#version 120\n#extension GL_ARB_uniform_buffer_object : require\n"
        "varying vec4 attribSum,vertexFirst,vertexLast;\n");
    if (!stage)
        at = append_block_source(source, at,
            "attribute float a0,a1,a2,a3,a4,a5,a6,a7,a8,a9,a10,a11,a12,a13,a14;"
            "attribute vec4 a15;\n");
    const char prefix = stage ? 'F' : 'V';
    at = append_block_source(source, at, "uniform int %cIndex;\n", prefix);
    for (unsigned i = 0; i < blocks; i++)
        at = append_block_source(source, at, "layout(std140) uniform %c%u {vec4 u%c%u[%u];};\n",
                                 prefix, i, prefix, i, vectors);
    at = append_block_source(source, at, "void main(){ vec4 first=vec4(0.0), last=vec4(0.0);\n");
    for (unsigned i = 0; i < blocks; i++) {
        char component = "xyzw"[(i / 3) % 4];
        unsigned weight = 1u << (i % 3);
        at = append_block_source(source, at, "first.%c+=%u.0*u%c%u[0].x; last.%c+=%u.0*u%c%u[",
                                 component, weight, prefix, i, component, weight, prefix, i);
        if (i)
            at = append_block_source(source, at, "%u].w;\n", vectors - 1);
        else
            at = append_block_source(source, at, "%cIndex].w;\n", prefix);
    }
    if (stage)
        append_block_source(source, at, "gl_FragData[0]=vertexFirst+attribSum;"
            "gl_FragData[1]=vertexLast+attribSum.yxwz;gl_FragData[2]=first;gl_FragData[3]=last;}\n");
    else
        append_block_source(source, at, "gl_Position=a15;"
            "attribSum=vec4(a0+a4+a8+a12,a1+a5+a9+a13,a2+a6+a10+a14,a3+a7+a11);"
            "vertexFirst=first; vertexLast=last;}\n");
}

static void gl_require_integer(GLenum pname, GLint expected)
{
    GLint value = -1;
    glGetIntegerv(pname, &value);
    if (value != expected)
        fprintf(stderr, "GL query %#x returned %d, expected %d\n", pname, value, expected);
    assert(glGetError() == GL_NO_ERROR && value == expected);
}

static void check_gl_uniform_block_limits(bool protected_profile)
{
    const char *extensions = (const char *)glGetString(GL_EXTENSIONS);
    assert(extensions && (!!strstr(extensions, "GL_ARB_uniform_buffer_object") == protected_profile));
    if (!protected_profile)
        return;
    gl_require_integer(GL_MAX_VERTEX_UNIFORM_BLOCKS, GL_BLOCKS_PER_STAGE);
    gl_require_integer(GL_MAX_FRAGMENT_UNIFORM_BLOCKS, GL_BLOCKS_PER_STAGE);
    gl_require_integer(GL_MAX_COMBINED_UNIFORM_BLOCKS, GL_BLOCK_BINDINGS);
    gl_require_integer(GL_MAX_UNIFORM_BUFFER_BINDINGS, GL_BLOCK_BINDINGS);
    gl_require_integer(GL_MAX_UNIFORM_BLOCK_SIZE, UBO_BYTES);
    gl_require_integer(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, UBO_STRIDE - UBO_BYTES);
    const GLenum defaults[] = {GL_MAX_VERTEX_UNIFORM_COMPONENTS, GL_MAX_FRAGMENT_UNIFORM_COMPONENTS};
    const GLenum combined[] = {GL_MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS, GL_MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS};
    for (unsigned stage = 0; stage < ARRAY_SIZE(defaults); stage++) {
        GLint components = 0;
        glGetIntegerv(defaults[stage], &components);
        assert(components > 0 && glGetError() == GL_NO_ERROR);
        gl_require_integer(combined[stage], components + GL_BLOCKS_PER_STAGE * UBO_BYTES / sizeof(float));
    }
    printf("OpenGL reports %u blocks per stage, %u total bindings, %u bytes per block and %u-byte offsets.\n",
           GL_BLOCKS_PER_STAGE, GL_BLOCK_BINDINGS, UBO_BYTES, UBO_STRIDE - UBO_BYTES);
}

static GLuint bind_gl_block_ranges(GLuint program, unsigned binding_count)
{
    PFNGLGETUNIFORMBLOCKINDEXPROC get_index = (PFNGLGETUNIFORMBLOCKINDEXPROC)_glapi_get_proc_address("glGetUniformBlockIndex");
    PFNGLGETACTIVEUNIFORMBLOCKIVPROC get_block = (PFNGLGETACTIVEUNIFORMBLOCKIVPROC)_glapi_get_proc_address("glGetActiveUniformBlockiv");
    PFNGLGETACTIVEUNIFORMSIVPROC get_uniform = (PFNGLGETACTIVEUNIFORMSIVPROC)_glapi_get_proc_address("glGetActiveUniformsiv");
    PFNGLUNIFORMBLOCKBINDINGPROC set_unit = (PFNGLUNIFORMBLOCKBINDINGPROC)_glapi_get_proc_address("glUniformBlockBinding");
    PFNGLBINDBUFFERBASEPROC bind_base = (PFNGLBINDBUFFERBASEPROC)_glapi_get_proc_address("glBindBufferBase");
    PFNGLBINDBUFFERRANGEPROC bind_range = (PFNGLBINDBUFFERRANGEPROC)_glapi_get_proc_address("glBindBufferRange");
    PFNGLGETINTEGERI_VPROC get_indexed = (PFNGLGETINTEGERI_VPROC)_glapi_get_proc_address("glGetIntegeri_v");
    assert(get_index && get_block && get_uniform && set_unit && bind_base && bind_range && get_indexed);

    GLint value;
    glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &value);
    assert(value == GL_BLOCK_BINDINGS && glGetError() == GL_NO_ERROR);
    assert(binding_count >= GL_BLOCK_BINDINGS);
    const unsigned backing_bytes = GL_BLOCK_BINDINGS * UBO_STRIDE;
    float *data = calloc(backing_bytes / sizeof(*data), sizeof(*data));
    assert(data);
    for (unsigned index = 0; index < GL_BLOCK_BINDINGS; index++)
        for (unsigned word = 0; word < 4 * GL_BLOCK_VECTORS; word++)
            data[index * (UBO_STRIDE / sizeof(*data)) + word] =
                gl_block_word(index / GL_BLOCKS_PER_STAGE, index % GL_BLOCKS_PER_STAGE, word) / 256.0f;
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_UNIFORM_BUFFER, buffer);
    glBufferData(GL_UNIFORM_BUFFER, backing_bytes, data, GL_STATIC_DRAW);
    free(data);
    assert(glGetError() == GL_NO_ERROR);

    for (unsigned index = 0; index < GL_BLOCK_BINDINGS; index++) {
        const unsigned stage = index / GL_BLOCKS_PER_STAGE;
        const unsigned unit = binding_count - GL_BLOCK_BINDINGS + (7 * index + 5) % GL_BLOCK_BINDINGS;
        const GLint offset = index * UBO_STRIDE;
        const GLint size = UBO_BYTES + (index == GL_BLOCK_BINDINGS - 1);
        char name[12];
        snprintf(name, sizeof(name), "%c%u", stage ? 'F' : 'V', index % GL_BLOCKS_PER_STAGE);
        const GLuint block = get_index(program, name);
        assert(block != GL_INVALID_INDEX);
        get_block(program, block, GL_UNIFORM_BLOCK_DATA_SIZE, &value);
        assert(value == UBO_BYTES);
        get_block(program, block, GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER, &value);
        assert(value == !stage);
        get_block(program, block, GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER, &value);
        assert(value == !!stage);
        get_block(program, block, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &value);
        assert(value == 1);
        GLint member;
        get_block(program, block, GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES, &member);
        const GLuint uniform = member;
        get_uniform(program, 1, &uniform, GL_UNIFORM_OFFSET, &value);
        assert(value == 0);
        get_uniform(program, 1, &uniform, GL_UNIFORM_ARRAY_STRIDE, &value);
        assert(value == 16);
        get_uniform(program, 1, &uniform, GL_UNIFORM_SIZE, &value);
        assert(value == GL_BLOCK_VECTORS);
        set_unit(program, block, unit);
        get_block(program, block, GL_UNIFORM_BLOCK_BINDING, &value);
        assert(value == (GLint)unit);
        if (index)
            bind_range(GL_UNIFORM_BUFFER, unit, buffer, offset, size);
        else
            bind_base(GL_UNIFORM_BUFFER, unit, buffer);
        assert(glGetError() == GL_NO_ERROR);
        if (index == GL_BLOCK_BINDINGS - 1) {
            bind_range(GL_UNIFORM_BUFFER, unit, buffer, offset + 1, size);
            assert(glGetError() == GL_INVALID_VALUE);
            set_unit(program, block, binding_count);
            assert(glGetError() == GL_INVALID_VALUE);
            get_block(program, block, GL_UNIFORM_BLOCK_BINDING, &value);
            assert(value == (GLint)unit);
        }
        get_indexed(GL_UNIFORM_BUFFER_BINDING, unit, &value);
        assert(value == (GLint)buffer);
        get_indexed(GL_UNIFORM_BUFFER_START, unit, &value);
        assert(value == offset);
        if (index) {
            get_indexed(GL_UNIFORM_BUFFER_SIZE, unit, &value);
            assert(value == size);
        }
        assert(glGetError() == GL_NO_ERROR);
    }
    return buffer;
}

static GLuint bind_gl_uniform_blocks(GLuint program)
{
    const GLint vertex_index = glGetUniformLocation(program, "VIndex");
    const GLint fragment_index = glGetUniformLocation(program, "FIndex");
    assert(vertex_index >= 0 && fragment_index >= 0);
    glUniform1i(vertex_index, GL_BLOCK_VECTORS - 1);
    glUniform1i(fragment_index, GL_BLOCK_VECTORS - 1);
    return bind_gl_block_ranges(program, GL_BLOCK_BINDINGS);
}

static void gl_uniform_block_pixel(unsigned target, GLubyte pixel[4])
{
    const unsigned attrib[][4] = {{28, 32, 36, 24}, {32, 28, 24, 36}};
    const unsigned word = target % 2 ? 4 * GL_BLOCK_VECTORS - 1 : 0;
    for (unsigned c = 0; c < 4; c++) {
        unsigned numerator = target < 2 ? attrib[target][c] : 0;
        for (unsigned term = 0; term < 3; term++)
            numerator += (1u << term) * gl_block_word(target / 2, 3 * c + term, word);
        pixel[c] = (GLubyte)((255 * numerator + 128) / 256);
    }
}
