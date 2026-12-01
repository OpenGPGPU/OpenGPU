/* SPDX-License-Identifier: MIT */
/* Original linked Mesa shader and Gallium GEM inputs for the private GNQ7–9
 * qualification. The kernel bridge owns actual BUILD, enqueue and retirement. */
#define main unused_cs_callback_main
#define OPENGPU_CS_NATIVE_LAYOUT
#define OPENGPU_CS_CALLBACK_BO_SLOTS 1024u
#define OPENGPU_CS_REAL_TGSI_DUMP
#define OPENGPU_CS_REAL_MESA_SURFACES
#include "cs_callback_flow.c"
#undef main
#include "opengpu_native_sample_graphics.h"
#include "opengpu_native_sample_program.h"
#include "opengpu_native_five.h"
#include "opengpu_native_five_stage.h"
#include "opengpu_native_joint_build_source.h"
#include "../../scripts/native_joint_geometry_live_bridge.h"

enum { WIDTH = 4, HEIGHT = 4, IMAGE_PITCH = 192,
    IMAGE_OFFSET = 64, UBO_STRIDE = 16448, UBO_BYTES = 16384, DEFAULT_WORDS = 1024 };
/* The retained compiler API uses native stage IDs in linked order. */
static const unsigned stages[] = {0, 4, 5, 3, 1};
static const enum pipe_shader_type pipe_stages[] = {PIPE_SHADER_VERTEX, PIPE_SHADER_TESS_CTRL,
    PIPE_SHADER_TESS_EVAL, PIPE_SHADER_GEOMETRY, PIPE_SHADER_FRAGMENT};
static struct native_kernel_session *session;
static struct native_kernel_profile *profile;

static int parameter(unsigned param, uint64_t *value)
{
    return native_kernel_profile_query(profile, param, value);
}

static int submit_geometry(unsigned long request, void *argument)
{
    assert(request == DRM_IOCTL_OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY);
    int ret = native_kernel_submit_joint_geometry(session, argument, NULL, NULL);
    if (ret) { errno = -ret; return -1; }
    return 0;
}

static void *allocate(unsigned handle, uint64_t bytes)
{
    return native_kernel_original_allocate(session, handle, bytes);
}

static int close_original(unsigned handle)
{
    return native_kernel_original_close(session, handle);
}

static int references(unsigned handle)
{
    return native_kernel_original_refcount(session, handle);
}

static unsigned handle_of(struct pipe_resource *resource)
{
    return pipe_opengpu_resource_handle(opengpu_resource(resource)->gpu);
}

static struct opengpu_native_joint_view view(struct pipe_screen *screen, unsigned bytes, unsigned offset)
{
    struct pipe_resource *resource = buffer(screen, bytes + offset);
    assert(resource);
    unsigned handle = handle_of(resource);
    memset(bos[handle].data, 0xa5, bos[handle].size);
    return (struct opengpu_native_joint_view){resource, offset, bytes};
}

static void *map_view(const struct opengpu_native_joint_view *v)
{
    return bos[handle_of(v->resource)].data + v->offset;
}

static void path(char filename[4096], const char *directory, const char *name)
{
    int length = snprintf(filename, 4096, "%s/%s", directory, name);
    assert(length > 0 && length < 4096);
}

static struct opengpu_native_five_source *compile_sources(struct pipe_context *pipe, const char *directory,
    unsigned domain, bool vertex_mutation)
{
    static const char *const suffixes[] = {"vert", "tesc", "tese", "geom", "frag"};
    char filenames[5][4096];
    const char *files[5];
    for (unsigned i = 0; i < 5; i++) {
        char name[32];
        snprintf(name, sizeof(name), "domain-%u%s.%s", domain, vertex_mutation && i == 0 ? "-mutated" : "",
            suffixes[i]);
        path(filenames[i], directory, name);
        files[i] = filenames[i];
    }
    struct opengpu_native_five_link *link = opengpu_native_five_link_create_nir(files);
    assert(link);
    const struct {
        void *(*create)(struct pipe_context *, const struct pipe_shader_state *);
        void (*bind)(struct pipe_context *, void *);
        void (*destroy)(struct pipe_context *, void *);
    } callbacks[5] = {
        {pipe->create_vs_state, pipe->bind_vs_state, pipe->delete_vs_state},
        {pipe->create_tcs_state, pipe->bind_tcs_state, pipe->delete_tcs_state},
        {pipe->create_tes_state, pipe->bind_tes_state, pipe->delete_tes_state},
        {pipe->create_gs_state, pipe->bind_gs_state, pipe->delete_gs_state},
        {pipe->create_fs_state, pipe->bind_fs_state, pipe->delete_fs_state},
    };
    void *shaders[5];
    assert(pipe->set_patch_vertices);
    pipe->set_patch_vertices(pipe, 2);
    for (unsigned s = 0; s < 5; s++) {
        assert(callbacks[s].create && callbacks[s].bind && callbacks[s].destroy);
        struct pipe_shader_state state = {.type = PIPE_SHADER_IR_NIR};
        state.ir.nir = opengpu_native_five_link_take_nir(link, s);
        assert(state.ir.nir);
        assert(pipe->screen->get_shader_param(pipe->screen, pipe_stages[s], PIPE_SHADER_CAP_PREFERRED_IR) ==
            PIPE_SHADER_IR_NIR);
        shaders[s] = callbacks[s].create(pipe, &state);
        assert(shaders[s]);
        callbacks[s].bind(pipe, shaders[s]);
    }
    struct opengpu_native_joint_view ubo = view(pipe->screen, 72 * UBO_STRIDE + 256, 0);
    uint32_t *values = map_view(&ubo);
    for (unsigned i = 0; i < ubo.bytes / 4; i++)
        values[i] = 0x13579bdfu + i * 33u;
    struct pipe_resource *buffers[72] = {0};
    unsigned offsets[72] = {0}, sizes[72] = {0};
    enum pipe_shader_type rebound_stage = PIPE_SHADER_TYPES;
    unsigned rebound_slot = 0;
    for (unsigned s = 0; s < 5; s++) {
        assert(opengpu_native_five_blocks(link, stages[s]) == 12);
        assert(opengpu_native_five_defaults(link, stages[s]) == DEFAULT_WORDS);
        uint32_t defaults[DEFAULT_WORDS];
        for (unsigned i = 0; i < DEFAULT_WORDS; i++)
            defaults[i] = 0x76543210u - i - s * 4096;
        assert(!opengpu_native_five_bind_defaults(link, pipe, stages[s], defaults, DEFAULT_WORDS));
        for (unsigned slot = 0; slot < 12; slot++) {
            unsigned binding = opengpu_native_five_binding(link, stages[s], slot);
            assert(binding < 72 && !buffers[binding]);
            buffers[binding] = ubo.resource;
            offsets[binding] = 4 + binding * UBO_STRIDE;
            sizes[binding] = UBO_BYTES;
            if (binding == 71) {
                rebound_stage = pipe_stages[s];
                rebound_slot = slot + 1;
            }
        }
    }
    assert(buffers[71] && rebound_slot && !opengpu_native_five_bind_ubos(link, pipe, buffers, offsets, sizes));
    struct opengpu_native_five_source *source = opengpu_native_five_context_source(pipe);
    assert(source);
    pipe->set_constant_buffer(pipe, rebound_stage, rebound_slot, false, NULL);
    assert(!opengpu_native_five_context_source(pipe) && errno == EINVAL);
    struct opengpu_native_joint_view rebound = view(pipe->screen, UBO_BYTES, 64);
    memset(map_view(&rebound), 0x5a, UBO_BYTES);
    buffers[71] = rebound.resource;
    offsets[71] = rebound.offset;
    assert(!opengpu_native_five_bind_ubos(link, pipe, buffers, offsets, sizes));
    uint32_t replacement_defaults[DEFAULT_WORDS] = {0};
    assert(!opengpu_native_five_bind_defaults(link, pipe, 1, replacement_defaults, DEFAULT_WORDS));
    struct pipe_constant_buffer current;
    assert(!opengpu_native_joint_geometry_uniform_binding(pipe, rebound_stage, rebound_slot, &current));
    assert(current.buffer == rebound.resource && current.buffer_offset == rebound.offset &&
        current.buffer_size == UBO_BYTES);
    assert(!opengpu_native_joint_geometry_uniform_binding(pipe, PIPE_SHADER_FRAGMENT, 0, &current));
    assert(current.buffer_offset == 0 && current.buffer_size == sizeof(replacement_defaults));
    const void *current_defaults = pipe_opengpu_resource_map(opengpu_resource(current.buffer)->gpu);
    assert(current_defaults && !memcmp(current_defaults, replacement_defaults, sizeof(replacement_defaults)));
    /* The submitter receives the old binding 71 and FS default window
     * after both have been rebound and the caller releases its references. */
    for (unsigned i = 0; i < 5; i++)
        for (unsigned slot = 0; slot < 13; slot++)
            pipe->set_constant_buffer(pipe, pipe_stages[i], slot, false, NULL);
    for (unsigned s = 0; s < 5; s++) {
        callbacks[s].bind(pipe, NULL);
        callbacks[s].destroy(pipe, shaders[s]);
    }
    assert(!opengpu_native_five_context_source(pipe) && errno == EINVAL);
    opengpu_native_five_link_destroy(link);
    pipe_resource_reference(&rebound.resource, NULL);
    pipe_resource_reference(&ubo.resource, NULL);
    return source;
}

static void write_code(const struct opengpu_native_five_description *shader, unsigned record,
    const char *directory)
{
    for (unsigned i = 0; i < 5; i++) {
        const struct drm_opengpu_native_program_view *code = &shader->code[i];
        assert(code->bytes && !code->entry_offset && code->offset + code->bytes <= bos[code->handle].size);
        char name[48], filename[4096];
        snprintf(name, sizeof(name), "record-%u-stage-%u.words", record, i);
        path(filename, directory, name);
        FILE *file = fopen(filename, "wx");
        assert(file && fwrite(bos[code->handle].data + code->offset, 1, code->bytes, file) == code->bytes &&
               !fclose(file));
    }
}

enum patch_recipe { PATCH_DEFAULT, PATCH_FULL, PATCH_MIXED };

static struct opengpu_native_joint_catalog_draw capture_draw(struct pipe_context *pipe,
    const struct opengpu_native_joint_view *vertices, const struct opengpu_native_joint_view *indices,
    unsigned instances, unsigned divisor)
{
    struct pipe_vertex_buffer buffers[] = {
        {.stride = 16, .buffer_offset = vertices->offset + 16, .buffer.resource = vertices->resource},
        {.stride = 16, .buffer_offset = vertices->offset, .buffer.resource = vertices->resource},
    };
    struct pipe_vertex_element elements[16] = {
        {.vertex_buffer_index = 15, .src_format = PIPE_FORMAT_R32G32B32A32_FLOAT, .instance_divisor = divisor},
        {.vertex_buffer_index = 15, .src_format = PIPE_FORMAT_R16G16_SNORM, .instance_divisor = divisor + 1},
        {.vertex_buffer_index = 15, .src_format = PIPE_FORMAT_R8_UINT, .instance_divisor = divisor + 1, .src_offset = 4},
        {.vertex_buffer_index = 14, .src_format = PIPE_FORMAT_R32G32_FLOAT, .instance_divisor = divisor},
    };
    for (unsigned a = 4; a < ARRAY_SIZE(elements); ++a)
        elements[a] = elements[a % 4];
    pipe->set_vertex_buffers(pipe, 14, 2, 0, false, buffers);
    void *ve = pipe->create_vertex_elements_state(pipe, ARRAY_SIZE(elements), elements);
    assert(ve);
    pipe->bind_vertex_elements_state(pipe, ve);
    struct pipe_draw_info info = {.mode = PIPE_PRIM_PATCHES, .index_size = 1, .primitive_restart = true,
        .index.resource = indices->resource, .start_instance = 7, .instance_count = instances, .restart_index = 255};
    const struct pipe_draw_start_count_bias draw = {.start = indices->offset + 1, .count = 2, .index_bias = -1};
    struct opengpu_native_joint_catalog_draw captured;
    assert(!opengpu_native_joint_capture_draw(pipe, &info, &draw, ARRAY_SIZE(elements), &captured));
    unsigned split = captured.attributes[1].binding;
    assert(split < 14 && captured.attributes[2].binding == split &&
        captured.bindings[split].divisor == divisor + 1 &&
        captured.bindings[split].view.resource == vertices->resource &&
        captured.bindings[split].view.offset == vertices->offset);
    assert(captured.attributes[1].components == 2 &&
        captured.attributes[1].format == OPENGPU_NATIVE_BINNED_INPUT_FORMAT_SNORM16 &&
        captured.attributes[2].components == 1 && captured.attributes[2].offset == 4 &&
        captured.attributes[2].format == OPENGPU_NATIVE_BINNED_INPUT_FORMAT_UINT8);
    assert(captured.attributes[3].binding == 14 &&
        captured.bindings[14].view.resource == vertices->resource &&
        captured.bindings[14].view.offset == vertices->offset + 16 &&
        captured.attributes[15].binding == 14);

    struct pipe_draw_start_count_bias beyond = draw;
    beyond.start = indices->offset + indices->bytes - 1;
    assert(opengpu_native_joint_capture_draw(pipe, &info, &beyond, 1, &captured) && errno == EINVAL);
    assert(captured.indices.resource == indices->resource && captured.indices.offset == draw.start &&
        captured.indices.bytes == 2);

    const struct pipe_draw_start_count_bias short_draw = {.start = 1, .count = 1};
    for (unsigned size = 2; size <= 4; size *= 2) {
        info.index_size = size;
        info.index.resource = vertices->resource;
        assert(!opengpu_native_joint_capture_draw(pipe, &info, &short_draw, 1, &captured));
        assert(captured.index_format == (size == 2 ? 2 : 3) &&
            captured.indices.offset == size && captured.indices.bytes == size);
    }
    info.index_size = 0;
    assert(!opengpu_native_joint_capture_draw(pipe, &info, &short_draw, 1, &captured));
    assert(!captured.indexed && !captured.indices.resource && captured.first_vertex == short_draw.start &&
        !captured.primitive_restart && captured.base_instance == 7);
    info.index_size = 1;
    info.index.resource = indices->resource;

    assert(!opengpu_native_joint_capture_draw(pipe, &info, &draw, 1, &captured));
    assert(captured.attributes[0].binding == 15 && captured.bindings[15].divisor == divisor &&
        captured.bindings[15].view.offset == vertices->offset && captured.bindings[15].view.bytes == vertices->bytes);
    pipe->bind_vertex_elements_state(pipe, NULL);
    pipe->delete_vertex_elements_state(pipe, ve);
    pipe->set_vertex_buffers(pipe, 14, 0, 2, false, NULL);
    return captured;
}

static void submit_domain(struct pipe_context *pipe,
    const char *sources, const char *directory, unsigned record, unsigned domain, bool vertex_mutation,
    enum patch_recipe patch, bool instance_divisor, bool pixel_mask, unsigned fragment_abi, FILE *layout)
{
    struct opengpu_native_five_source *source = compile_sources(pipe, sources, domain, vertex_mutation);
    struct opengpu_native_five_description shader;
    assert(!opengpu_native_five_source_describe(source, &shader));
    assert(shader.vertex_layout.attributes == 1 && shader.vertex_layout.varyings == 16);
    assert(shader.fragment.metadata.abi_version == fragment_abi &&
        shader.fragment.metadata.writes_sample_mask == pixel_mask &&
        shader.fragment.metadata.color_slots == 4);
    if (patch != PATCH_DEFAULT) {
        const struct opengpu_native_tess_layout *tcs = &shader.tess[0].layout, *tes = &shader.tess[1].layout;
        const unsigned vertex_components = patch == PATCH_MIXED ? 60 : 64;
        const unsigned patch_components = patch == PATCH_MIXED ? 120 : 0;
        assert(tcs->output_vertices == 32 && tcs->output_components == vertex_components &&
            tcs->patch_components == patch_components);
        assert(tes->owned_patch_reads == 1 && tes->input_components == vertex_components &&
            tes->tes_patch_layout.output_vertices == 32 &&
            tes->tes_patch_layout.output_components == vertex_components &&
            tes->tes_patch_layout.patch_components == patch_components);
        assert(shader.tess[1].words && shader.tess[1].words <= 512);
        printf("Original Mesa %s patch domain=%u vertices=32 components=%u TES words=%u\n",
            patch == PATCH_MIXED ? "mixed" : "full", domain, vertex_components, shader.tess[1].words);
    }
    write_code(&shader, record, directory);

    struct pipe_screen *screen = pipe->screen;
    struct opengpu_native_joint_view vertices = view(screen, 256 * 16, 64);
    float center = pixel_mask ? -0.25f : -0.375f;
    float first[4] = {center, center, 0, 1}, second[4] = {-0.75f, -0.75f, 0, 1};
    memcpy((char *)map_view(&vertices) + 254 * 16, first, sizeof(first));
    memcpy((char *)map_view(&vertices) + 2 * 16, second, sizeof(second));
    const unsigned instances = instance_divisor ? 5 : 1;
    if (instance_divisor) {
        const float positions[][4] = {
            {-0.375f, -0.375f, 0, 1}, {0.125f, -0.375f, 0, 1}, {0.625f, -0.375f, 0, 1},
        };
        memcpy((char *)map_view(&vertices) + 7 * 16, positions, sizeof(positions));
    }
    struct opengpu_native_joint_view indices = view(screen, 4, 2);
    memcpy(map_view(&indices), (unsigned char[]){4, 255, 3, 0}, 4);
    struct opengpu_native_joint_catalog_draw draw =
        capture_draw(pipe, &vertices, &indices, instances, instance_divisor ? 2 : 0);
    draw.token = 41 + record;
    draw.scratch = view(screen, (7 + 4 + 4 * shader.vertex_layout.varyings) * 512, 64);
    struct opengpu_native_joint_invocation invocation = {(UINT64_C(1) << 32) + record + 3, 0, 2};
    struct opengpu_native_joint_range_request range = {
        .flags = 3, .task_id_base = 60 + record * 8, .patch_count = instances, .patches_per_instance = 1, .instances = instances,
    };
    struct opengpu_native_joint_build_request request = {
        .context = pipe, .pass = 11 + record, .generation = 41 + record, .state_count = 1,
        .draws = &draw, .draw_count = 1, .invocations = &invocation, .invocation_count = 1,
        .ranges = &range, .range_count = 1,
        .frame = {.width = WIDTH, .height = HEIGHT, .samples = pixel_mask ? 4 : 1,
            .color_mask = 15, .tile_log2 = 3},
    };
    struct opengpu_native_joint_frame *frame = &request.frame;
    frame->primitives = view(screen, 65536, 64);
    frame->directory = view(screen, 4096, 64);
    frame->pool[0] = view(screen, 65536, 0);
    unsigned image_pitch = pixel_mask ? 320 : IMAGE_PITCH;
    for (unsigned i = 0; i < 4; i++) {
        frame->scratch[i] = view(screen, shader.fragment.metadata.prefix_bytes, 64);
        struct opengpu_native_joint_attachment *attachment = &frame->attachments[i];
        *attachment = (struct opengpu_native_joint_attachment){.format = 26, .load_op = 1, .channel_mask = 15,
            .image = {.view = view(screen, image_pitch * HEIGHT, IMAGE_OFFSET), .row_pitch = image_pitch, .store = 1}};
        for (unsigned c = 0; c < 4; c++)
            attachment->clear[c] = 0x10203040u + 16 * i + c;
    }
    struct opengpu_native_joint_build_source *owner =
        opengpu_native_joint_geometry_build_source_create_driver(&request, source);
    assert(owner);

    struct opengpu_native_joint_build_description original;
    assert(!opengpu_native_joint_build_source_describe(owner, &original));
    assert(original.domain == domain && original.geometry->program.handle == shader.code[3].handle);
    opengpu_native_five_source_destroy(source);
    /* The linked bundle alone holds all five original program objects. */
    for (unsigned i = 0; i < 5; i++) assert(bos[shader.code[i].handle].handle);
    uint64_t fence = 0;
    int status = opengpu_native_joint_build_source_submit(owner, 0, 1, &fence);
    if (status) fprintf(stderr, "Original Mesa geometry domain %u DRM submission: %d\n", domain, errno);
    assert(!status && fence);

    fprintf(layout, "%s{\"record\":%u,\"domain\":%u,\"pass\":%u,\"generation\":%u,\"images\":[",
        record ? "," : "", record, domain, request.pass, request.generation);
    for (unsigned i = 0; i < 4; i++) {
        struct opengpu_native_joint_view *image = &frame->attachments[i].image.view;
        uint64_t physical, allocation;
        assert(!native_kernel_original_physical(session, handle_of(image->resource), &physical, &allocation));
        fprintf(layout, "%s{\"allocation\":%llu,\"allocationBytes\":%llu,\"imageOffset\":%llu,\"imageBytes\":%llu}",
            i ? "," : "", (unsigned long long)physical, (unsigned long long)allocation,
            (unsigned long long)image->offset, (unsigned long long)image->bytes);
        pipe_resource_reference(&image->resource, NULL);
        pipe_resource_reference(&frame->scratch[i].resource, NULL);
    }
    fputs("]}", layout);
    pipe_resource_reference(&frame->primitives.resource, NULL);
    pipe_resource_reference(&frame->directory.resource, NULL);
    pipe_resource_reference(&frame->pool[0].resource, NULL);
    pipe_resource_reference(&draw.scratch.resource, NULL);
    pipe_resource_reference(&vertices.resource, NULL);
    pipe_resource_reference(&indices.resource, NULL);
    opengpu_native_joint_build_source_destroy(owner);
    for (unsigned i = 0; i < 5; i++) assert(references(shader.code[i].handle) > 0);
}

int main(int argc, char **argv)
{
    const bool gjp3_profile = argc > 4 && !strcmp(argv[argc - 1], "--gjp3-profile");
    if (gjp3_profile)
        --argc;
    const char *option = argc == 5 ? argv[4] : "";
    enum joint_geometry_live_recipe recipe = JOINT_GEOMETRY_LIVE_NORMAL;
    if (!strcmp(option, "--uniform-recovery")) recipe = JOINT_GEOMETRY_LIVE_MESA_RECOVERY;
    if (!strcmp(option, "--vertex-uniform-recovery")) recipe = JOINT_GEOMETRY_LIVE_MESA_VERTEX_RECOVERY;
    if (!strcmp(option, "--fragment-uniform-recovery")) recipe = JOINT_GEOMETRY_LIVE_MESA_FRAGMENT_RECOVERY;
    const bool uniform_recovery = recipe != JOINT_GEOMETRY_LIVE_NORMAL;
    const bool vertex_mutation = !strcmp(option, "--vertex-mutation");
    const bool full_patch_run = !strcmp(option, "--full-patch");
    const bool mixed_patch_run = !strcmp(option, "--mixed-patch");
    const bool pixel_mask = !strcmp(option, "--pixel-mask");
    const bool paired = !strcmp(option, "--paired");
    const bool instance_divisor = !strcmp(option, "--instance-divisor");
    if (paired) recipe = JOINT_GEOMETRY_LIVE_MESA_PAIRED;
    if (argc != 4 && (argc != 5 ||
        (!uniform_recovery && !vertex_mutation && !full_patch_run && !mixed_patch_run &&
         !paired && !instance_divisor && !pixel_mask))) {
        fputs("usage: native-five-geometry SOURCES PROFILE_OR_--cpu-preflight_OR_--full-patch-preflight SESSION_DIR "
              "[--uniform-recovery|--vertex-uniform-recovery|--fragment-uniform-recovery|--vertex-mutation|"
              "--full-patch|--mixed-patch|--paired|--instance-divisor|--pixel-mask] [--gjp3-profile]\n",
              stderr);
        return 2;
    }
    const bool full_patch_preflight = !strcmp(argv[2], "--full-patch-preflight");
    if (full_patch_preflight && argc != 4) return 2;
    const bool cpu_preflight = full_patch_preflight || !strcmp(argv[2], "--cpu-preflight");
    enum patch_recipe patch = PATCH_DEFAULT;
    if (full_patch_preflight || full_patch_run)
        patch = PATCH_FULL;
    else if (mixed_patch_run)
        patch = PATCH_MIXED;
    profile = joint_geometry_live_profile(cpu_preflight ? NULL : argv[2], pixel_mask || gjp3_profile);
    assert(profile);
    native_parameter_query = parameter;
    struct pipe_screen *screen = opengpu_drm_screen_create(7, NULL);
    assert(screen);
    struct pipe_context *pipe = screen->context_create(screen, NULL, 0);
    assert(pipe);
    unsigned context = opengpu_gallium_context_id(pipe);
    assert(context);
    session = native_kernel_session_create_profile(context, profile);
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = submit_geometry;

    char filename[4096];
    path(filename, argv[3], "original-inputs.json");
    FILE *layout = fopen(filename, "wx");
    assert(layout);
    fprintf(layout, "{\"context\":%u,\"cpuPreflight\":%s,\"galliumInputs\":true,\"records\":[",
        context, cpu_preflight ? "true" : "false");
    const unsigned count = uniform_recovery ? JOINT_GEOMETRY_MESA_RECOVERY_RECORDS :
        (vertex_mutation ? 2 : 1) * JOINT_GEOMETRY_LIVE_RECORDS;
    const unsigned per_domain = count / JOINT_GEOMETRY_LIVE_RECORDS;
    const unsigned fragment_abi = pixel_mask || gjp3_profile ? 10 : 5;
    for (unsigned record = 0; record < count; record++)
        submit_domain(pipe, argv[1], argv[3], record, record / per_domain,
            vertex_mutation && record % per_domain != 0, patch, instance_divisor, pixel_mask, fragment_abi, layout);
    fputs("]}\n", layout);
    assert(!fclose(layout));

    if (paired)
        for (unsigned record = 0; record < count; ++record)
            assert(!native_kernel_prepare_geometry_pair(session, record));
    joint_geometry_live_export(session, argv[3]);
    joint_geometry_live_run(session, count, cpu_preflight, recipe);
    assert(!native_kernel_session_destroy(session));
    pipe->destroy(pipe);
    screen->destroy(screen);
    native_kernel_profile_destroy(profile);
    if (uniform_recovery)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_UNIFORM_RECOVERY_DUT_CLEANUP records=27 domains=isoline,triangle,quad");
    else if (vertex_mutation)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_VERTEX_MUTATION_DUT_CLEANUP records=6 domains=isoline,triangle,quad");
    else if (full_patch_run)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_FULL_PATCH_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (mixed_patch_run)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_MIXED_PATCH_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (paired)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_PAIRED_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (instance_divisor)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_INSTANCE_DIVISOR_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (pixel_mask)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_PIXEL_MASK_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    return 0;
}
