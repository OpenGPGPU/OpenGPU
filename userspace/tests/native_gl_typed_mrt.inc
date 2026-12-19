/* SPDX-License-Identifier: MIT */

/* Use legal GLES renderbuffer formats. Match the native storage and shader
 * output type independently at the original protected submission. */
struct typed_mrt_target {
    GLenum format;
    unsigned storage, type;
};

static const struct typed_mrt_target typed_mrt_sets[][GL_COLOR_TARGETS] = {
    {{GL_R8, 0, 0}, {GL_RG8, 1, 0}, {GL_RGB8, 3, 0}, {GL_RGBA8, 3, 0}},
    {{GL_RGB565, 4, 0}, {GL_RGBA4, 5, 0}, {GL_RGB5_A1, 6, 0}, {GL_RGB10_A2, 7, 0}},
    {{GL_SRGB8_ALPHA8, 8, 0}, {GL_R8I, 9, 2}, {GL_R8UI, 10, 1}, {GL_RGB10_A2UI, 27, 1}},
    {{GL_R16I, 11, 2}, {GL_R16UI, 12, 1}, {GL_R32I, 13, 2}, {GL_R32UI, 14, 1}},
    {{GL_RG8I, 15, 2}, {GL_RG8UI, 16, 1}, {GL_RG16I, 17, 2}, {GL_RG16UI, 18, 1}},
    {{GL_RG32I, 19, 2}, {GL_RG32UI, 20, 1}, {GL_RGBA8I, 21, 2}, {GL_RGBA8UI, 22, 1}},
    {{GL_RGBA16I, 23, 2}, {GL_RGBA16UI, 24, 1}, {GL_RGBA32I, 25, 2}, {GL_RGBA32UI, 26, 1}},
    {{GL_R16F, 28, 0}, {GL_R32F, 29, 0}, {GL_RG16F, 30, 0}, {GL_RG32F, 31, 0}},
    {{GL_RGBA16F, 34, 0}, {GL_RGBA32F, 35, 0}, {GL_RGBA8UI, 22, 1}, {GL_RGBA8, 3, 0}},
};
static const struct typed_mrt_target *typed_mrt;

static int submit_typed_mrt(unsigned long ioctl, void *argument)
{
    const struct drm_opengpu_submit_native_binned *request = argument;
    const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
    const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)request->states;
    const unsigned first = OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT_WORD;
    const unsigned stride = OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS1_FORMAT_WORD - first;
    for (unsigned i = 0; i < GL_COLOR_TARGETS; i++) {
        const unsigned format = frame->words[first + i * stride];
        const unsigned type = state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_COLORTYPES0_WORD + i];
        if (format != typed_mrt[i].storage || type != typed_mrt[i].type)
            fprintf(stderr, "slot %u GLES 0x%x storage %u type %u\n", i, typed_mrt[i].format, format, type);
        assert(format == typed_mrt[i].storage && type == typed_mrt[i].type);
    }
    return submit_gl_vertex_draw(ioctl, argument);
}

static GLuint typed_mrt_program(void)
{
    const char *types[] = {"vec4", "uvec4", "ivec4"};
    const char *values[] = {"vec4(1.0,0.25,0.75,1.0)", "uvec4(5u,17u,38u,3u)", "ivec4(-7,13,-23,63)"};
    char fragment[1024] = "#version 300 es\nprecision highp float; precision highp int;\n";
    size_t n = strlen(fragment);
    for (unsigned i = 0; i < GL_COLOR_TARGETS; i++) {
        n += snprintf(fragment + n, sizeof(fragment) - n, "layout(location=%u) out %s c%u;\n",
                      i, types[typed_mrt[i].type], i);
        assert(n < sizeof(fragment));
    }
    n += snprintf(fragment + n, sizeof(fragment) - n, "void main(){");
    assert(n < sizeof(fragment));
    for (unsigned i = 0; i < GL_COLOR_TARGETS; i++) {
        const char *value = typed_mrt[i].storage >= 28 ? "vec4(-0.5,0.25,1.5,1.0)" : values[typed_mrt[i].type];
        n += snprintf(fragment + n, sizeof(fragment) - n, "c%u=%s;", i, value);
        assert(n + 1 < sizeof(fragment));
    }
    strcpy(fragment + n, "}");
    return link_gl_program("#version 300 es\nin vec4 a0; void main(){gl_Position=a0;}", fragment, 1, NULL);
}

static void typed_mrt_readback(unsigned slot)
{
    const unsigned type = typed_mrt[slot].type;
    const bool floating = typed_mrt[slot].storage >= 28;
    glReadBuffer(GL_COLOR_ATTACHMENT0 + slot);
    union {
        GLubyte unorm[HEIGHT][WIDTH][4];
        GLint signed_int[HEIGHT][WIDTH][4];
        GLuint unsigned_int[HEIGHT][WIDTH][4];
        GLfloat fp[HEIGHT][WIDTH][4];
    } data;
    glReadPixels(0, 0, WIDTH, HEIGHT, type ? GL_RGBA_INTEGER : GL_RGBA,
                 type == 1 ? GL_UNSIGNED_INT : type == 2 ? GL_INT : floating ? GL_FLOAT : GL_UNSIGNED_BYTE, &data);
    assert(glGetError() == GL_NO_ERROR);
    /* Red exists in every format. The independent device oracle checks
     * every stored channel and all bytes surrounding the scissored area. */
    for (unsigned y = 0; y < HEIGHT; y++)
        for (unsigned x = 0; x < WIDTH; x++) {
            const bool covered = x >= 1 && y >= 1 && y < 3;
            if (type == 1)
                assert(data.unsigned_int[y][x][0] == (covered ? 5 : 0));
            else if (type == 2)
                assert(data.signed_int[y][x][0] == (covered ? -7 : 0));
            else if (floating)
                assert(data.fp[y][x][0] == (covered ? -0.5f : 0.0f));
            else
                assert(data.unorm[y][x][0] == (covered ? 255 : 0));
        }
}

static void typed_mrt_session(struct pipe_context *pipe)
{
    session = sample_preflight_open_session(opengpu_gallium_context_id(pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_typed_mrt;
    native_sync_wait = wait_gl_vertex_draw;
}

static void typed_mrt_finish(struct pipe_screen *screen)
{
    screen->destroy(screen);
    for (unsigned h = 1; h < next_bo; ++h)
        if (bos[h].native_owned)
            maybe_free(h);
    assert(!native_kernel_session_destroy(session));
    native_kernel_profile_destroy(profile);
    no_leaks();
}

static int public_typed_mrt(const char *group, const char *path, const char *directory)
{
    assert(strlen(group) == 1 && group[0] >= '0' && (unsigned)(group[0] - '0') < ARRAY_SIZE(typed_mrt_sets));
    assert(!getenv("MESA_GLES_VERSION_OVERRIDE") && !getenv("MESA_GLSL_VERSION_OVERRIDE") &&
           !getenv("MESA_EXTENSION_OVERRIDE"));
    typed_mrt = typed_mrt_sets[group[0] - '0'];
    gl_case = GL_TYPED_FRAMEBUFFER;
    sample_preflight_load(path);
    sample_live_directory = directory;
    struct pipe_screen *screen = sample_preflight_screen();
    struct st_manager manager = {.screen = screen, .get_param = gl_manager_param};
    struct st_context_attribs attribs = {.profile = ST_PROFILE_OPENGL_ES2, .major = 3};
    enum st_context_error error = ST_CONTEXT_SUCCESS;
    struct st_context_iface *context = st_api_create_context(&manager, &attribs, &error, NULL);
    assert(context && error == ST_CONTEXT_SUCCESS && st_api_make_current(context, NULL, NULL));
    typed_mrt_session(context->pipe);
    GLuint images[GL_COLOR_TARGETS], framebuffer, buffer;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const GLenum attachments[] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2, GL_COLOR_ATTACHMENT3};
    for (unsigned i = 0; i < GL_COLOR_TARGETS; i++) {
        images[i] = new_sample_renderbuffer(NULL, typed_mrt[i].format, 1, WIDTH, HEIGHT);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, attachments[i], GL_RENDERBUFFER, images[i]);
    }
    glDrawBuffers(GL_COLOR_TARGETS, attachments);
    assert(glGetError() == GL_NO_ERROR && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    for (unsigned i = 0; i < GL_COLOR_TARGETS; i++) {
        if (typed_mrt[i].type == 1)
            glClearBufferuiv(GL_COLOR, i, (GLuint[4]){0});
        else if (typed_mrt[i].type == 2)
            glClearBufferiv(GL_COLOR, i, (GLint[4]){0});
        else
            glClearBufferfv(GL_COLOR, i, (GLfloat[4]){0});
    }
    glDisable(GL_DITHER);
    glViewport(0, 0, WIDTH, HEIGHT);
    glScissor(1, 1, 3, 2);
    glEnable(GL_SCISSOR_TEST);
    GLuint program = typed_mrt_program();
    glUseProgram(program);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, GL_ATTRIBUTE_OFFSET + sizeof(gl_positions), NULL, GL_STATIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, GL_ATTRIBUTE_OFFSET, sizeof(gl_positions), gl_positions);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, (const void *)(uintptr_t)GL_ATTRIBUTE_OFFSET);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory)
        for (unsigned i = 0; i < GL_COLOR_TARGETS; i++)
            typed_mrt_readback(i);
    glDeleteBuffers(1, &buffer);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteRenderbuffers(GL_COLOR_TARGETS, images);
    assert(glGetError() == GL_NO_ERROR && st_api_make_current(NULL, NULL, NULL));
    context->destroy(context);
    manager.destroy(&manager);
    typed_mrt_finish(screen);
    printf("GLES typed MRT %s passed %s.\n", group, directory ? "device readback" : "modeled retirement");
    return 0;
}

/* Request three-component storage directly. GLES RGB8 is RGBX8 in Mesa,
 * and GLES does not require renderable RGB16F or RGB32F renderbuffers. */
static int gallium_typed_rgb(const char *sources, const char *profile_path, const char *directory)
{
    static const struct typed_mrt_target rgb[] = {
        {PIPE_FORMAT_R8G8B8_UNORM, 2, 0}, {PIPE_FORMAT_R16G16B16_FLOAT, 32, 0},
        {PIPE_FORMAT_R32G32B32_FLOAT, 33, 0}, {PIPE_FORMAT_R32G32B32A32_FLOAT, 35, 0},
    };
    typed_mrt = rgb;
    gl_case = GL_TYPED_FRAMEBUFFER;
    sample_preflight_load(profile_path);
    sample_live_directory = directory;
    struct pipe_screen *screen = sample_preflight_screen();
    struct pipe_context *pipe = screen->context_create(screen, NULL, 0);
    assert(pipe);
    typed_mrt_session(pipe);
    char vertex[4096], fragment[4096];
    path(vertex, sources, "extended-multiply.vert");
    path(fragment, sources, "typed-rgb.frag");
    void *linked = graphics_uniform_compile_linked_nir(vertex, fragment);
    assert(linked);
    struct pipe_shader_state vs_state = {.type = PIPE_SHADER_IR_NIR, .ir.nir = graphics_uniform_take_nir(linked, 0)};
    struct pipe_shader_state fs_state = {.type = PIPE_SHADER_IR_NIR, .ir.nir = graphics_uniform_take_nir(linked, 1)};
    void *vs = pipe->create_vs_state(pipe, &vs_state), *fs = pipe->create_fs_state(pipe, &fs_state);
    assert(vs && fs);
    pipe->bind_vs_state(pipe, vs);
    pipe->bind_fs_state(pipe, fs);
    struct pipe_framebuffer_state fb = {.width = WIDTH, .height = HEIGHT, .samples = 1, .nr_cbufs = ARRAY_SIZE(rgb)};
    for (unsigned i = 0; i < fb.nr_cbufs; i++) {
        struct pipe_resource templ = {.target = PIPE_TEXTURE_2D, .format = rgb[i].format,
            .width0 = WIDTH, .height0 = HEIGHT, .depth0 = 1, .array_size = 1,
            .nr_samples = 1, .nr_storage_samples = 1, .bind = PIPE_BIND_RENDER_TARGET};
        struct pipe_resource *image = screen->resource_create(screen, &templ);
        assert(image);
        unsigned handle = handle_of(image);
        memset(bos[handle].data, 0xa5, bos[handle].size);
        const struct pipe_surface surface = {.format = templ.format};
        fb.cbufs[i] = pipe->create_surface(pipe, image, &surface);
        assert(fb.cbufs[i]);
        pipe_resource_reference(&image, NULL);
    }
    pipe->set_framebuffer_state(pipe, &fb);
    const union pipe_color_union black = {.f = {0}};
    pipe->clear(pipe, PIPE_CLEAR_COLOR0 | PIPE_CLEAR_COLOR1 | PIPE_CLEAR_COLOR2 | PIPE_CLEAR_COLOR3,
                NULL, &black, 0, 0);
    const struct pipe_blend_state blend = {.rt = {{.colormask = PIPE_MASK_RGBA}}};
    const struct pipe_rasterizer_state raster = {.front_ccw = 1, .half_pixel_center = 1, .scissor = 1,
        .depth_clip_near = 1, .depth_clip_far = 1};
    const struct pipe_depth_stencil_alpha_state tests = {0};
    void *bs = pipe->create_blend_state(pipe, &blend), *rs = pipe->create_rasterizer_state(pipe, &raster);
    void *ds = pipe->create_depth_stencil_alpha_state(pipe, &tests);
    assert(bs && rs && ds);
    pipe->bind_blend_state(pipe, bs);
    pipe->bind_rasterizer_state(pipe, rs);
    pipe->bind_depth_stencil_alpha_state(pipe, ds);
    const struct pipe_scissor_state scissor = {.minx = 1, .miny = 1, .maxx = 4, .maxy = 3};
    pipe->set_scissor_states(pipe, 0, 1, &scissor);
    struct opengpu_native_joint_view positions = view(screen, sizeof(gl_positions), GL_ATTRIBUTE_OFFSET);
    memcpy(map_view(&positions), gl_positions, sizeof(gl_positions));
    const struct pipe_vertex_buffer vb = {.stride = 16, .buffer_offset = positions.offset,
        .buffer.resource = positions.resource};
    const struct pipe_vertex_element element = {.src_format = PIPE_FORMAT_R32G32B32A32_FLOAT};
    pipe->set_vertex_buffers(pipe, 0, 1, 0, false, &vb);
    void *elements = pipe->create_vertex_elements_state(pipe, 1, &element);
    assert(elements);
    pipe->bind_vertex_elements_state(pipe, elements);
    const struct pipe_draw_info info = {.mode = PIPE_PRIM_TRIANGLES, .instance_count = 1};
    const struct pipe_draw_start_count_bias draw = {.count = 3};
    pipe->draw_vbo(pipe, &info, 0, NULL, &draw, 1);
    assert(sample_expected.submits == 1 && sample_expected.waits == 1);
    pipe->set_vertex_buffers(pipe, 0, 0, 1, false, NULL);
    pipe_resource_reference(&positions.resource, NULL);
    pipe->bind_vertex_elements_state(pipe, NULL);
    pipe->delete_vertex_elements_state(pipe, elements);
    pipe->bind_fs_state(pipe, NULL);
    pipe->bind_vs_state(pipe, NULL);
    pipe->delete_fs_state(pipe, fs);
    pipe->delete_vs_state(pipe, vs);
    pipe->bind_blend_state(pipe, NULL);
    pipe->bind_rasterizer_state(pipe, NULL);
    pipe->bind_depth_stencil_alpha_state(pipe, NULL);
    pipe->delete_blend_state(pipe, bs);
    pipe->delete_rasterizer_state(pipe, rs);
    pipe->delete_depth_stencil_alpha_state(pipe, ds);
    for (unsigned i = 0; i < fb.nr_cbufs; ++i)
        pipe_surface_reference(&fb.cbufs[i], NULL);
    graphics_uniform_destroy(linked);
    pipe->destroy(pipe);
    typed_mrt_finish(screen);
    printf("Gallium typed RGB passed %s.\n", directory ? "device readback" : "modeled retirement");
    return 0;
}
