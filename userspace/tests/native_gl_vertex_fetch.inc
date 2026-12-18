/* SPDX-License-Identifier: MIT */
/* A single element stream crosses a cache line and a restart boundary.
 * The high bit of every non-restart index is cancelled by signed baseVertex.
 * Each instance covers one row. Column 2 must stay clear between the runs. */
struct fetch_draw {
    const char *name;
    GLenum mode, indices;
    GLint bias;
    unsigned width;
    unsigned format[GL_ATTRIBUTES];
};

static const struct fetch_draw fetch_draws[] = {
    {"full-input-ubyte", GL_TRIANGLES, GL_UNSIGNED_BYTE, -128, 1,
        {0, 7, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 24, 5}},
    {"full-input-ushort", GL_TRIANGLE_STRIP, GL_UNSIGNED_SHORT, -32768, 2,
        {0, 7, 1, 2, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 8}},
    {"full-input-uint", GL_TRIANGLE_FAN, GL_UNSIGNED_INT, INT32_MIN, 4,
        {0, 7, 1, 2, 5, 6, 3, 4, 20, 21, 14, 15, 12, 13, 24, 5}},
};

/* In native input v2 format order. Raw integers go through the integer API.
 * Scaled, normalized and packed attributes use the float API. */
static const GLenum fetch_types[] = {
    GL_FLOAT, GL_UNSIGNED_INT, GL_INT, GL_UNSIGNED_SHORT, GL_SHORT, GL_UNSIGNED_BYTE, GL_BYTE,
    GL_HALF_FLOAT, GL_UNSIGNED_BYTE, GL_BYTE, GL_UNSIGNED_SHORT, GL_SHORT, GL_UNSIGNED_INT, GL_INT,
    GL_UNSIGNED_BYTE, GL_BYTE, GL_UNSIGNED_SHORT, GL_SHORT, GL_UNSIGNED_INT, GL_INT,
    GL_UNSIGNED_INT_2_10_10_10_REV, GL_INT_2_10_10_10_REV,
    GL_UNSIGNED_INT_2_10_10_10_REV, GL_INT_2_10_10_10_REV, GL_FIXED
};
static const unsigned fetch_divisors[] = {0, 1, 0, 2, 3, 1, 0, 2, 3, 1, 0, 2, 3, 1, 2, 0};
static const unsigned fetch_order[] = {2, 0, 3, 1, 5, 7, 4, 6};

static bool fetch_integer(unsigned format)
{
    return format >= 1 && format <= 6;
}

static bool fetch_normalized(unsigned format)
{
    return format >= 14 && format <= 21;
}

static unsigned fetch_components(unsigned slot)
{
    return slot == 15 ? 1 : slot == 3 ? 2 : slot == 4 ? 3 : 4;
}

static unsigned fetch_bytes(unsigned format)
{
    switch (fetch_types[format]) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_HALF_FLOAT: case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    default: return 4;
    }
}

/* Components in units of one output byte. The normalized groups use 24
 * so both quarter steps and the packed two-bit alpha thirds are observable. */
static int fetch_component(unsigned format, unsigned slot, unsigned record, unsigned c)
{
    const bool negative = format == 24 ? (record + c) % 2 :
                          fetch_integer(format) ? !(format & 1) : (format & 1);
    int magnitude = 1 + (2 * slot + 5 * record + 3 * c) % 19;
    if (fetch_normalized(format))
        magnitude = 6 * (1 + (slot + record + c) % 4);
    if (format >= 20 && format <= 23 && c == 3)
        magnitude = (negative ? 1 : record % 4) * (format == 20 ? 8 : format == 21 ? 24 : 1);
    return negative ? -magnitude : magnitude;
}

static void fetch_encode(const struct fetch_draw *draw, unsigned slot, unsigned record, GLubyte *data)
{
    if (slot == 0) {
        unsigned ordinal = 0;
        while (fetch_order[ordinal] != record)
            ++ordinal;
        const unsigned corner = ordinal % 4;
        const bool high = draw->mode == GL_TRIANGLE_FAN ? corner == 1 || corner == 2 : corner & 1;
        const float position[] = {
            ordinal < 4 ? (high ? 0.0f : -1.0f) : (high ? 0.375f : 1.0f),
            corner < 2 ? -1.0f : -0.5f, 0.0f, 1.0f};
        memcpy(data, position, sizeof(position));
        return;
    }
    if (slot == 1) {
        /* Half-precision instance translations of 0, 0.5, 1 and 1.5. */
        const uint16_t shift[] = {0, 0x3800, 0x3c00, 0x3e00};
        const uint16_t half[] = {0, shift[record], 0x4000, 0x4200};
        memcpy(data, half, sizeof(half));
        return;
    }
    unsigned format = draw->format[slot], bytes = fetch_bytes(format);
    const bool packed = format >= 20 && format <= 23;
    uint32_t word = 0;
    for (unsigned c = 0; c < fetch_components(slot); ++c) {
        const unsigned bits = packed ? (c == 3 ? 2 : 10) : bytes * 8;
        int64_t value = fetch_component(format, slot, record, c);
        if (fetch_normalized(format)) {
            const int64_t scale = INT64_C(1) << (bits - (format & 1));
            if (value == -24)
                value = -scale;
            else
                value = (value * (scale - 1) + (value < 0 ? -12 : 12)) / 24;
        } else if (format == 24) {
            value *= 4096; /* The vertex shader multiplies 16.16 inputs by 16. */
        }
        const uint32_t raw = (uint32_t)value;
        if (packed)
            word |= (raw & ((1u << bits) - 1)) << (10 * c);
        else
            memcpy(data + c * bytes, &raw, bytes);
    }
    if (packed)
        memcpy(data, &word, sizeof(word));
}

static void fetch_bind_array(const struct fetch_draw *draw, unsigned slot, GLuint buffer)
{
    const unsigned format = draw->format[slot], count = fetch_components(slot);
    const unsigned divisor = fetch_divisors[slot], records = divisor ? 1 + 3 / divisor : 8;
    const unsigned relative = slot == 15 ? 2047 : 4, stride = slot == 15 ? 2048 : 32;
    const unsigned base = 4 * (1 + slot % 4);
    const unsigned bytes = format >= 20 && format <= 23 ? 4 : count * fetch_bytes(format);
    const unsigned size = base + relative + (records - 1) * stride + bytes;
    GLubyte *payload = malloc(size);
    assert(payload);
    memset(payload, 0xa5, size);
    for (unsigned i = 0; i < records; ++i)
        fetch_encode(draw, slot, i, payload + base + relative + i * stride);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, size, payload, GL_STATIC_DRAW);
    free(payload);
    glBindVertexBuffer(slot, buffer, base, stride);
    glVertexAttribBinding(slot, slot);
    glVertexBindingDivisor(slot, divisor);
    if (fetch_integer(format))
        glVertexAttribIFormat(slot, count, fetch_types[format], relative);
    else
        glVertexAttribFormat(slot, count, fetch_types[format], fetch_normalized(format), relative);
    glEnableVertexAttribArray(slot);
    assert(glGetError() == GL_NO_ERROR);
}

static void fetch_validate_last_binding(GLuint buffer)
{
    /* GLES 3.1 table 10.1 accepts FIXED only on the floating-point path. */
    glVertexAttribIFormat(14, 4, GL_FIXED, 4);
    assert(glGetError() == GL_INVALID_ENUM);
    glVertexAttribFormat(15, 1, GL_UNSIGNED_BYTE, GL_TRUE, 2048);
    assert(glGetError() == GL_INVALID_VALUE);
    glVertexAttribIFormat(15, 1, GL_BYTE, 2048);
    assert(glGetError() == GL_INVALID_VALUE);
    glBindVertexBuffer(15, buffer, 0, 2049);
    assert(glGetError() == GL_INVALID_VALUE);
    GLint relative, stride, divisor;
    glGetVertexAttribiv(15, GL_VERTEX_ATTRIB_RELATIVE_OFFSET, &relative);
    glGetIntegeri_v(GL_VERTEX_BINDING_STRIDE, 15, &stride);
    glGetIntegeri_v(GL_VERTEX_BINDING_DIVISOR, 15, &divisor);
    assert(glGetError() == GL_NO_ERROR && relative == 2047 && stride == 2048 && !divisor);
}

static GLuint fetch_program(const struct fetch_draw *draw)
{
    char vs[GL_BLOCK_SHADER_BYTES], fs[GL_BLOCK_SHADER_BYTES];
    const char *header = "#version 310 es\nprecision highp float;\nprecision highp int;\n";
    size_t v = append_block_source(vs, 0, "%s", header);
    size_t f = append_block_source(fs, 0, "%suniform highp sampler2D tex;\n"
                                  "layout(location=0) out vec4 color[4];\n", header);
    for (unsigned i = 0; i < GL_ATTRIBUTES; ++i) {
        const unsigned format = draw->format[i];
        const char *type = !fetch_integer(format) ? "vec4" : (format & 1) ? "uvec4" : "ivec4";
        const char *qualifier = !fetch_divisors[i] ? "flat " : i == 1 || i == 13 ? "centroid " : "";
        v = append_block_source(vs, v, "in %s a%u;\n%sout vec4 v%u;\n", type, i, qualifier, i);
        f = append_block_source(fs, f, "%sin vec4 v%u;\n", qualifier, i);
    }
    v = append_block_source(vs, v,
        "void main(){\ngl_Position=vec4(a0.xy+a1.xy,a0.zw);\n"
        "v0=vec4(float(gl_VertexID),float(gl_InstanceID),a0.zw);\n"
        "v1=vec4(a0.xy*16.0,a1.zw);\n");
    for (unsigned i = 2; i < GL_ATTRIBUTES; ++i)
        v = append_block_source(vs, v, "v%u=vec4(a%u)%s;\n", i, i, i == 14 ? "*16.0" : "");
    append_block_source(vs, v, "}\n");
    f = append_block_source(fs, f, "void main(){\n");
    for (unsigned i = 0; i < GL_COLOR_TARGETS; ++i) {
        unsigned j = 4 * i;
        f = append_block_source(fs, f,
            "color[%u]=(vec4(96.0)+(v%u+v%u+v%u+v%u)*%u.0)*(1.0/255.0)%s;\n",
            i, j, j + 1, j + 2, j + 3, fetch_normalized(draw->format[j]) ? 24 : 1,
            i ? "" : "*texture(tex,vec2(0.5))");
    }
    append_block_source(fs, f, "}\n");
    return link_gl_program(vs, fs, GL_ATTRIBUTES, NULL);
}

static void fetch_readback(const struct fetch_draw *draw)
{
    /* Last vertex for each covered column after assembly, in window order. */
    const int provoking[][4] = {{3, -1, -1, 4}, {3, 1, -1, 4}, {1, 3, -1, 6}};
    const int *ids = provoking[draw->mode - GL_TRIANGLES];
    for (unsigned target = 0; target < GL_COLOR_TARGETS; ++target) {
        GLubyte pixels[4][WIDTH][4];
        glReadBuffer(GL_COLOR_ATTACHMENT0 + target);
        glReadPixels(0, 0, WIDTH, 4, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        assert(glGetError() == GL_NO_ERROR);
        for (unsigned y = 0; y < 4; ++y)
            for (unsigned x = 0; x < WIDTH; ++x)
                for (unsigned c = 0; c < 4; ++c) {
                    int value = 0;
                    if (ids[x] >= 0) {
                        value = 96;
                        if (!target) {
                            const int vertex[] = {ids[x], (int)y, 0, 1};
                            const int local[] = {8 * (int)x - 12, -12, 2, 3};
                            value += vertex[c] + local[c];
                        }
                        for (unsigned i = target ? 4 * target : 2; i < 4 * (target + 1); ++i) {
                            unsigned record = fetch_divisors[i] ? y / fetch_divisors[i] : (unsigned)ids[x];
                            if (c < fetch_components(i))
                                value += fetch_component(draw->format[i], i, record, c);
                            else if (c == 3)
                                value += fetch_normalized(draw->format[i]) ? 24 : 1;
                        }
                    }
                    assert(pixels[y][x][c] == value);
                }
    }
}

static int public_es31_full_input(const char *graphics_profile, const char *compute_profile,
                                  const char *directory, const struct fetch_draw *draw)
{
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context(&manager, graphics_profile, directory,
                                                             submit_public_es31_four_attachments, false);
    native_sync_wait = wait_public_mrt_textures;
    gl_require_integer(GL_MAJOR_VERSION, 3);
    gl_require_integer(GL_MINOR_VERSION, 1);
    gl_require_integer(GL_MAX_VERTEX_ATTRIBS, GL_ATTRIBUTES);
    gl_require_integer(GL_MAX_VERTEX_ATTRIB_BINDINGS, GL_ATTRIBUTES);
    gl_require_integer(GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET, 2047);
    gl_require_integer(GL_MAX_VERTEX_ATTRIB_STRIDE, 2048);

    GLuint framebuffer, colors[GL_COLOR_TARGETS];
    GLenum targets[GL_COLOR_TARGETS];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    for (unsigned i = 0; i < GL_COLOR_TARGETS; ++i) {
        colors[i] = new_sample_renderbuffer(NULL, GL_RGBA8, 1, WIDTH, 4);
        targets[i] = GL_COLOR_ATTACHMENT0 + i;
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, targets[i], GL_RENDERBUFFER, colors[i]);
    }
    glDrawBuffers(GL_COLOR_TARGETS, targets);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, WIDTH, 4);
    glDisable(GL_DITHER);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint texture;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    const GLubyte white[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const GLuint program = fetch_program(draw);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    GLuint vao, buffers[GL_ATTRIBUTES], indices;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(GL_ATTRIBUTES, buffers);
    for (unsigned i = 0; i < GL_ATTRIBUTES; ++i) {
        char name[8];
        snprintf(name, sizeof(name), "a%u", i);
        assert(glGetAttribLocation(program, name) == (GLint)i);
        fetch_bind_array(draw, i, buffers[i]);
    }
    fetch_validate_last_binding(buffers[15]);

    const unsigned start = 64 - draw->width;
    GLubyte stream[64 + 8 * 4];
    memset(stream, 0xd3, sizeof(stream));
    for (unsigned i = 0; i < 9; ++i) {
        const uint32_t value = i == 4 ? UINT32_MAX :
            fetch_order[i - (i > 4)] - (uint32_t)draw->bias;
        memcpy(stream + start + i * draw->width, &value, draw->width);
    }
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, start + 9 * draw->width, stream, GL_STATIC_DRAW);
    glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    assert(glGetError() == GL_NO_ERROR);
    glDrawElementsInstancedBaseVertex(draw->mode, 9, draw->indices, (void *)(uintptr_t)start, 4, draw->bias);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory)
        fetch_readback(draw);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &texture);
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(GL_ATTRIBUTES, buffers);
    glDeleteBuffers(1, &indices);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(GL_COLOR_TARGETS, colors);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    printf("Default OpenGL ES 3.1 %s draw %s.\n", draw->name,
           directory ? "completed with device readback" : "passed protected submission");
    return 0;
}
