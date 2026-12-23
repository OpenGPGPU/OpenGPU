/* SPDX-License-Identifier: MIT */
/* Original linked Mesa shader and Gallium GEM inputs for the private GNQ7–9
 * qualification. The kernel bridge owns actual BUILD, enqueue and retirement. */
#define main unused_cs_callback_main
#define OPENGPU_CS_NATIVE_LAYOUT
#define OPENGPU_CS_CALLBACK_BO_SLOTS 1024u
#define OPENGPU_CS_REAL_TGSI_DUMP
#define OPENGPU_CS_REAL_MESA_SURFACES
#define OPENGPU_CS_REAL_MESA_UPLOAD
#include "cs_callback_flow.c"
#undef main
#include "opengpu_native_sample_graphics.h"
#include "opengpu_native_sample_program.h"
#include "opengpu_native_sample_transport_abi.h"
#include "opengpu_native_five.h"
#include "opengpu_native_five_stage.h"
#include "opengpu_native_joint_build_source.h"
#include "graphics_uniform_frontend.h"
#include "opengpu_six_stage_texture_abi.h"
#include "opengpu_tess_frontend.h"
#include "opengpu_texture_image_format_abi.h"
#include "opengpu_texture_image_level_abi.h"
#include "opengpu_texture_sampler_abi.h"
#include "opengpu_buffer_texture.h"
#include "opengpu_typed_fragment_state_abi.h"
#include "compiler/shader_enums.h"
#include "compiler/glsl_types.h"
#include "../../scripts/native_joint_geometry_live_bridge.h"

enum { WIDTH = 4, HEIGHT = 4, IMAGE_PITCH = 192,
    IMAGE_OFFSET = 64, UBO_STRIDE = 16448, UBO_BYTES = 16384, DEFAULT_WORDS = 1024,
    SHARED_TCS_BINDING = 23, SHARED_TES_BINDING = 35, REBOUND_FS_WINDOW = 72,
    WIDE_ATTRIBUTES = 16, AUX_VERTEX_BYTES = (WIDE_ATTRIBUTES - 1) * 4 * sizeof(uint32_t),
    PATCH_CONTROL_POINTS = 32, ARRAY_RENDER_LAYER = 2 };
/* The retained compiler API uses native stage IDs in linked order. */
static const unsigned stages[] = {0, 4, 5, 3, 1};
static const enum pipe_shader_type pipe_stages[] = {PIPE_SHADER_VERTEX, PIPE_SHADER_TESS_CTRL,
    PIPE_SHADER_TESS_EVAL, PIPE_SHADER_GEOMETRY, PIPE_SHADER_FRAGMENT};
static const uint32_t texture_colors[] = {
    0x000000ff, 0x0000ff00, 0xff000003, 0xffff0000, 0xff0000ff, 0xff00ff00,
};
static const uint32_t first_array_colors[] = {
    0x11000080, 0x22008000, 0x33000044, 0x44550000, 0x550000ff, 0x66006000,
};
static struct native_kernel_session *session;
static struct native_kernel_profile *profile;
static const char *ordinary_session;
static bool ordinary_preflight, ordinary_indexed_blend, signed_indexed_blend;
static unsigned ordinary_advanced_blend;
static unsigned ordinary_minimum_sample_fragment;
static bool ordinary_blend_barrier;
static bool ordinary_followup_sample;
static unsigned ordinary_draw_index;
static bool ordinary_compressed_fault;
static bool ordinary_read_recovery;
static bool ordinary_cancel_read;
static bool ordinary_precision_recovery;
static bool ordinary_volume_recovery;
static int compressed_format_set = -1;
static struct joint_compressed_view_expectation compressed_views[ARRAY_SIZE(stages)];
static unsigned ordinary_syncobj, ordinary_waits;
static int attachmentless_patch_sample_mode = -1;
static struct opengpu_native_sample_runtime sample_profile;
static struct {
    unsigned sample_mode, fragment_version, interpolation_version, raster_mask, color[4], depth, vertex, indices;
    unsigned submits, waits, syncobj;
    unsigned storage[2], counter, buffer_program;
    uint64_t linear_mask;
    unsigned arrays[2], array_slots[2];
    unsigned sampler_handles[2], sampler_slots[2], sampler_index;
    bool coverage, qualifiers, forced_interpolation, array_attachments, extended_multiply;
} sample_expected;
static struct drm_opengpu_compute_uniform_view sample_sampler_views[2];
static struct {
    unsigned handle, slot, format, bytes;
} sample_format_views[3];
enum {
    SAMPLE_BUFFER_TEXELS = 65536,
    SAMPLE_BUFFER_OFFSET = 4096 - 4,
    SAMPLE_BUFFER_BYTES = SAMPLE_BUFFER_TEXELS * 3 * sizeof(float),
    SAMPLE_CUBE_ARRAY_FACES = 252,
    SAMPLE_MS_ARRAY_LAYERS = 256,
};
static const struct {
    unsigned unit, pipe_target, pipe_format, target, format;
    unsigned width, height, layers, samples, first_layer, last_layer, offset, bytes;
} sample_special_textures[] = {
    {3, PIPE_BUFFER, PIPE_FORMAT_R32G32B32_FLOAT, OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_BUFFER,
        OPENGPU_TEXTURE_FORMAT_RGB32F, SAMPLE_BUFFER_OFFSET + SAMPLE_BUFFER_BYTES + 16,
        1, 1, 0, 0, 0, SAMPLE_BUFFER_OFFSET, SAMPLE_BUFFER_BYTES},
    {7, PIPE_TEXTURE_CUBE_ARRAY, PIPE_FORMAT_R8G8B8A8_UNORM, OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY,
        OPENGPU_TEXTURE_FORMAT_RGBA8, 1, 1, SAMPLE_CUBE_ARRAY_FACES, 0, 6, SAMPLE_CUBE_ARRAY_FACES - 1,
        6 * 64, (SAMPLE_CUBE_ARRAY_FACES - 7) * 64 + 4},
    {11, PIPE_TEXTURE_2D_ARRAY, PIPE_FORMAT_R8G8B8A8_UINT, OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY,
        OPENGPU_TEXTURE_FORMAT_RGBA8UI, 2, 2, SAMPLE_MS_ARRAY_LAYERS, 4, 1, SAMPLE_MS_ARRAY_LAYERS - 1,
        512, (SAMPLE_MS_ARRAY_LAYERS - 2) * 512 + 3 * 128 + 64 + 8},
    {17, PIPE_TEXTURE_2D_ARRAY, PIPE_FORMAT_S8_UINT, OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY,
        OPENGPU_TEXTURE_FORMAT_STENCIL_INDEX8, 4, 4, 3, 0, 1, 2, 256, 452},
};
static struct {
    struct drm_opengpu_compute_uniform_view texels[ARRAY_SIZE(sample_special_textures)];
    unsigned slots[ARRAY_SIZE(sample_special_textures)];
    unsigned formats[ARRAY_SIZE(sample_special_textures)];
    unsigned targets[ARRAY_SIZE(sample_special_textures)];
    unsigned samples[ARRAY_SIZE(sample_special_textures)];
    bool vertex_buffer;
} sample_special_views;
static struct {
    struct pipe_resource *texture;
    unsigned slot, samples, planar_slot;
    struct drm_opengpu_compute_uniform_view planar_view;
    bool rendering;
} sample_msaa_attachment;
enum {
    CUBE_ARRAY_FACES = 12, CUBE_ARRAY_RENDER_FACE = 9, CUBE_ARRAY_ROW_PITCH = 64,
    CUBE_ARRAY_MIP_OFFSET = CUBE_ARRAY_FACES * HEIGHT * 2 * CUBE_ARRAY_ROW_PITCH,
};
static struct {
    struct pipe_resource *texture;
    unsigned slot;
    bool rendering;
} sample_cube_attachment;
static unsigned sample_format_case;
static struct {
    unsigned source, destination, width, height, sample_mode, slot, format, submits;
    uint64_t source_offset, destination_offset, source_bytes, destination_bytes;
    unsigned source_step, destination_step;
    struct pipe_resource *release_source;
} resolve_expected;
static const char *sample_live_directory;
static struct drm_opengpu_native_draw_plan sample_live_plan;
static const struct pipe_blend_color indexed_blend_color = {.color = {0.25f, 0.5f, 0.75f, 0.125f}};
struct feedback_draw_expectation {
    bool restore, discard;
    int error;
};
struct feedback_draw_peer {
    unsigned id, syncobj, submits, target;
    unsigned operations[OPENGPU_JOINT_FEEDBACK_DESTROY + 1];
    struct feedback_draw_expectation expected;
    struct drm_opengpu_native_program_view program;
    struct opengpu_native_five_feedback layout;
    const char *live_directory;
    bool live_append;
};
static struct feedback_draw_peer *feedback_peer;

static int parameter(unsigned param, uint64_t *value)
{
    return native_kernel_profile_query(profile, param, value);
}

static void check_indexed_blend(const struct drm_opengpu_submit_tessellation_joint *draw)
{
    const uint32_t *state = (const void *)(uintptr_t)draw->states;
    /* Expected wire fields in order: enable, factors, equations, mask. */
    const uint32_t buffers[] = {
        1u | (11u << 1) | (1u << 5) | (1u << 9) | (2u << 17) | (13u << 23),
        1u | (4u << 1) | (5u << 5) | (1u << 9) | (1u << 13) | (4u << 20) | (14u << 23),
        1u | (1u << 5) | (1u << 13) | (3u << 23),
        12u << 23,
    };
    const uint32_t types[] = {0, 0, 1, signed_indexed_blend ? 2 : 1};
#define GFS(field) OPENGPU_TYPED_FRAGMENT_STATE_##field##_WORD
    assert(draw->state_count == 1 && state[GFS(VERSION)] == 2 && state[GFS(BLEND_VERSION)] == 2);
    assert(state[GFS(FRAGMENT_COLORMASK)] == 15);
    assert(!memcmp(&state[GFS(FRAGMENT_COLORTYPES0)], types, sizeof(types)));
    assert(!memcmp(&state[GFS(BLEND_BUFFERS0)], buffers, sizeof(buffers)));
    assert(!memcmp(&state[GFS(BLEND_CONSTANT0)], indexed_blend_color.color, sizeof(indexed_blend_color.color)));
#undef GFS
}

static unsigned selected_advanced_blend_mode(void)
{
    const char *option = getenv("OPENGPU_TEST_ADVANCED_BLEND_EQUATION");
    if (!option)
        return BLEND_MULTIPLY;
    char *end;
    const unsigned long equation = strtoul(option, &end, 10);
    assert(*option && !*end && equation <= BLEND_HSL_LUMINOSITY - BLEND_MULTIPLY);
    return BLEND_MULTIPLY + equation;
}

static void check_advanced_blend(const struct drm_opengpu_submit_tessellation_joint *draw, unsigned mode)
{
    const uint32_t *state = (const void *)(uintptr_t)draw->states;
    const char *dither = getenv("OPENGPU_TEST_JOINT_DITHER");
#define GFS(field) OPENGPU_TYPED_FRAGMENT_STATE_##field##_WORD
    assert(draw->state_count == 1 && state[GFS(VERSION)] == 3 && state[GFS(BLEND_VERSION)] == 3);
    const bool coverage = getenv("OPENGPU_TEST_JOINT_ALPHA_TO_COVERAGE") != NULL;
    assert(state[GFS(TESTS_VERSION)] == (dither && !strcmp(dither, "on") ?
        (coverage ? OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ORDERED_DITHER_COVERAGE :
                    OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ORDERED_DITHER) :
        (coverage ? OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_ALPHA_TO_COVERAGE : 1)));
    assert(state[GFS(FRAGMENT_COLORMASK)] == 1 && state[GFS(FRAGMENT_COLORTYPES0)] == 0);
    assert(state[GFS(BLEND_BUFFERS0)] == (1u | (15u << 23) | (1u << 27) | ((mode - BLEND_MULTIPLY) << 28)));
#undef GFS
}

static void check_joint_interpolation_admission(const struct drm_opengpu_submit_tessellation_joint_geometry *draw)
{
    struct drm_opengpu_submit_tessellation_joint_geometry altered = *draw;
    uint32_t state[OPENGPU_TYPED_FRAGMENT_STATE_BYTES / sizeof(uint32_t)];
    const unsigned word = OPENGPU_TYPED_FRAGMENT_STATE_INTERPOLATIONPROGRAMVERSION_WORD;
    const unsigned invalid_versions[] = {0, 2};
    assert(draw->joint.state_count == 1);
    memcpy(state, (const void *)(uintptr_t)draw->joint.states, sizeof(state));
    assert(state[word] == OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION);
    altered.joint.states = (uintptr_t)state;
    const int fence_status = native_kernel_syncobj_status(session, altered.joint.out_syncobj);
    for (unsigned i = 0; i < ARRAY_SIZE(invalid_versions); ++i) {
        state[word] = invalid_versions[i];
        assert(native_kernel_submit_joint_geometry(session, &altered, NULL, NULL) == -EINVAL);
        assert(altered.joint.fence_seqno == draw->joint.fence_seqno &&
            native_kernel_syncobj_status(session, altered.joint.out_syncobj) == fence_status);
    }
}

static int submit_geometry(unsigned long request, void *argument)
{
    if (request == DRM_IOCTL_OPENGPU_JOINT_FEEDBACK) {
        struct drm_opengpu_joint_feedback *command = argument;
        assert(feedback_peer && command->operation <= OPENGPU_JOINT_FEEDBACK_DESTROY);
        feedback_peer->operations[command->operation]++;
        if (command->operation == OPENGPU_JOINT_FEEDBACK_CREATE) {
            const struct drm_opengpu_joint_feedback_layout *layout = (const void *)(uintptr_t)command->layout;
            assert(!memcmp(&layout->program, &feedback_peer->program, sizeof(layout->program)));
            assert(layout->kind == 0 && layout->buffers == feedback_peer->layout.buffers &&
                layout->flags == (layout->buffers == 1 ? OPENGPU_JOINT_FEEDBACK_INTERLEAVED : 0));
            assert(!memcmp(layout->components, feedback_peer->layout.components, sizeof(layout->components)));
            assert(!memcmp(layout->selectors, feedback_peer->layout.selectors, sizeof(layout->selectors)));
            for (unsigned i = 0; i < layout->buffers; i++)
                assert(layout->targets[i].handle == feedback_peer->target &&
                    layout->targets[i].offset == 64 + i * 64 &&
                    layout->targets[i].bytes == (feedback_peer->live_append && layout->buffers == 1 ? 128 : 64));
        } else {
            assert(command->feedback_id == feedback_peer->id);
        }
        int status = joint_geometry_feedback_control(session, command);
        if (status) { errno = -status; return -1; }
        feedback_peer->id = command->feedback_id;
        return 0;
    }
    assert(request == DRM_IOCTL_OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY);
    const struct drm_opengpu_submit_tessellation_joint_geometry *draw = argument;
    if (getenv("OPENGPU_TEST_JOINT_BOUNDED_DRAW"))
        assert(draw->joint.flags == (OPENGPU_GRAPHICS_UNIFORM_BOUNDS | OPENGPU_VERTEX_ATTRIBUTE_BOUNDS |
                                     OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS));
    if (feedback_peer) {
        assert(!feedback_peer->syncobj && live_sync[draw->joint.out_syncobj]);
        assert(draw->joint.version == OPENGPU_TESS_JOINT_GEOMETRY_FEEDBACK_VERSION &&
            draw->feedback_id == feedback_peer->id &&
            draw->feedback_flags == (feedback_peer->expected.discard ? OPENGPU_TESS_JOINT_GEOMETRY_FEEDBACK_DISCARD : 0));
        assert(!native_kernel_syncobj_register(session, draw->joint.out_syncobj));
    } else if (ordinary_session) {
        assert(!ordinary_syncobj && live_sync[draw->joint.out_syncobj]);
        if (attachmentless_patch_sample_mode >= 0) {
            const struct opengpu_native_binned_frame *frame = (const void *)(uintptr_t)draw->joint.frame;
            const struct opengpu_native_frame_resource *resources = (const void *)(uintptr_t)draw->joint.resources;
            assert(frame->words[OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE_WORD] ==
                (unsigned)attachmentless_patch_sample_mode);
            for (unsigned i = 0; i < draw->joint.resource_count; ++i)
                assert(resources[i].role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE);
        }
        if (ordinary_indexed_blend)
            check_indexed_blend(&draw->joint);
        if (ordinary_advanced_blend)
            check_advanced_blend(&draw->joint, ordinary_advanced_blend);
        assert(!native_kernel_syncobj_register(session, draw->joint.out_syncobj));
        if (ordinary_minimum_sample_fragment) {
            const uint32_t *state = (const void *)(uintptr_t)draw->joint.states;
            const struct opengpu_protected_tessellation_state_plan *plan = (const void *)(uintptr_t)draw->joint.state_plans;
            assert(draw->joint.state_count == 1 && plan->fragment_program.handle == ordinary_minimum_sample_fragment &&
                state[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_WORD] == 7 &&
                !state[OPENGPU_TYPED_FRAGMENT_STATE_INTERPOLATIONPROGRAMVERSION_WORD]);
        } else if (ordinary_advanced_blend && getenv("OPENGPU_TEST_JOINT_SAMPLE_INPUTS"))
            check_joint_interpolation_admission(draw);
    }
    int ret = native_kernel_submit_joint_geometry(session, argument, NULL, NULL);
    if (ret) { errno = -ret; return -1; }
    if (feedback_peer) {
        feedback_peer->syncobj = draw->joint.out_syncobj;
        feedback_peer->submits++;
        assert(draw->joint.fence_seqno && native_kernel_syncobj_status(session, feedback_peer->syncobj) == 0);
    } else if (ordinary_session) {
        ordinary_syncobj = draw->joint.out_syncobj;
        assert(draw->joint.fence_seqno && native_kernel_syncobj_status(session, ordinary_syncobj) == 0);
    }
    return 0;
}

static int ordinary_wait(unsigned handle, int *status)
{
    assert(handle == ordinary_syncobj);
    assert(native_kernel_syncobj_status(session, handle) == 0);
    ++ordinary_waits;
    if (ordinary_preflight || (ordinary_blend_barrier && ordinary_waits == 1))
        return -ETIME;
    const bool fault = ordinary_compressed_fault || (ordinary_read_recovery && ordinary_waits == 1);
    if (ordinary_followup_sample || ordinary_blend_barrier) {
        joint_geometry_live_continuation_draw(session, ordinary_session, ordinary_draw_index, JOINT_CONTINUE_NORMAL);
    } else if (ordinary_read_recovery) {
        const enum joint_continuation_mode mode = !fault ? JOINT_CONTINUE_NORMAL :
            ordinary_cancel_read ? JOINT_CONTINUE_CANCEL : JOINT_CONTINUE_READ_FAULT;
        joint_geometry_live_continuation_draw(session, ordinary_session, ordinary_waits - 1, mode);
    } else {
        joint_geometry_live_export(session, ordinary_session);
        joint_geometry_live_run(session, 1, false, fault
            ? JOINT_GEOMETRY_LIVE_MESA_COMPRESSED_READ_FAULT : JOINT_GEOMETRY_LIVE_NORMAL, false);
    }
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == (!fault ? 1 : ordinary_cancel_read ? -ECANCELED : -EIO));
    return 0;
}

static int feedback_draw_wait(unsigned handle, int *status)
{
    assert(feedback_peer && handle == feedback_peer->syncobj);
    const struct feedback_draw_expectation expected = feedback_peer->expected;
    if (feedback_peer->live_directory)
        joint_geometry_feedback_live_run(session, handle, feedback_peer->live_directory, feedback_peer->live_append);
    else
        assert(!native_feedback_cpu_complete(session, handle, expected.restore, expected.discard, expected.error));
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == (expected.error ? expected.error : 1));
    feedback_peer->syncobj = 0;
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

struct feedback_link_case {
    const char *varyings[3];
    bool interleaved;
};
static const struct feedback_link_case feedback_links[] = {
    {{"capture_only", "gl_Position", "forwarded"}, true},
    {{"forwarded", "capture_only", "gl_Position"}, false},
    {{"gl_Position", "forwarded", "capture_only"}, true},
};

enum shader_mutation { MUTATE_VERTEX = 0, MUTATE_EVALUATION = 2, MUTATE_NONE = 5 };

static struct opengpu_native_five_source *compile_sources(struct pipe_context *pipe, const char *directory,
    unsigned domain, unsigned input_vertices, enum shader_mutation mutation, bool low_patch_endpoint,
    int level_index, void *bound_shaders[5], const struct feedback_link_case *feedback,
    enum joint_geometry_texture_recipe texture_recipe,
    struct opengpu_native_five_source **rebound_source)
{
    const bool checked_textures = texture_recipe != JOINT_GEOMETRY_TEXTURE_NONE;
    static const char *const suffixes[] = {"vert", "tesc", "tese", "geom", "frag"};
    char filenames[5][4096];
    const char *files[5];
    for (unsigned i = 0; i < 5; i++) {
        char name[32];
        snprintf(name, sizeof(name), "domain-%u%s.%s", domain, i == mutation ? "-mutated" : "",
            suffixes[i]);
        path(filenames[i], directory, name);
        files[i] = filenames[i];
    }
    struct pipe_stream_output_info stream_output = {0};
    assert(!checked_textures || (!feedback && !rebound_source));
    struct opengpu_native_five_link *link;
    if (checked_textures)
        link = bound_shaders ? opengpu_native_five_link_create_nir_textures(files) :
            opengpu_tess_frontend_texture_compile(files, NULL);
    else if (feedback)
        link = opengpu_native_five_link_create_nir_feedback(files, feedback->varyings, 3, feedback->interleaved,
            &stream_output);
    else
        link = opengpu_native_five_link_create_nir(files);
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
    pipe->set_patch_vertices(pipe, input_vertices);
    for (unsigned s = 0; s < 5 && (!checked_textures || bound_shaders); s++) {
        assert(callbacks[s].create && callbacks[s].bind && callbacks[s].destroy);
        struct pipe_shader_state state = {.type = PIPE_SHADER_IR_NIR};
        if (pipe_stages[s] == PIPE_SHADER_GEOMETRY)
            state.stream_output = stream_output;
        state.ir.nir = opengpu_native_five_link_take_nir(link, s);
        assert(state.ir.nir);
        assert(pipe->screen->get_shader_param(pipe->screen, pipe_stages[s], PIPE_SHADER_CAP_PREFERRED_IR) ==
            PIPE_SHADER_IR_NIR);
        shaders[s] = callbacks[s].create(pipe, &state);
        assert(shaders[s]);
        callbacks[s].bind(pipe, shaders[s]);
    }
    /* Reserve one additional data window for the new contents of API binding 71. */
    const unsigned windows = rebound_source ? REBOUND_FS_WINDOW + 1 : 72;
    struct opengpu_native_joint_view ubo = view(pipe->screen, windows * UBO_STRIDE + 256, 0);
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
        if (pipe_stages[s] == PIPE_SHADER_TESS_EVAL) {
            if (low_patch_endpoint)
                defaults[0] ^= 1u;
            if (level_index >= 0)
                defaults[2] = (defaults[2] & ~3u) | (unsigned)level_index;
        }
        assert(!opengpu_native_five_bind_defaults(link, pipe, stages[s], defaults, DEFAULT_WORDS));
        for (unsigned slot = 0; slot < 12; slot++) {
            unsigned binding = opengpu_native_five_binding(link, stages[s], slot);
            assert(binding < 72 && !buffers[binding]);
            buffers[binding] = ubo.resource;
            offsets[binding] = 4 + binding * UBO_STRIDE;
            /* Keep the seeded final W in the GEM but exclude it from
             * the last API block in each stage. */
            sizes[binding] = getenv("OPENGPU_TEST_JOINT_SHORT_UNIFORMS") && binding % 12 == 11 ?
                UBO_BYTES - 4 : UBO_BYTES;
            if (binding == 71) {
                rebound_stage = pipe_stages[s];
                rebound_slot = slot + 1;
            }
        }
    }
    assert(buffers[71] && rebound_slot && !opengpu_native_five_bind_ubos(link, pipe, buffers, offsets, sizes));
    if (checked_textures && !bound_shaders) {
        for (unsigned s = 0; s < 5; ++s) {
            struct opengpu_native_tess_texture_link sampler;
            assert(!opengpu_tess_frontend_texture_stage_link(link, stages[s], &sampler));
            if (texture_recipe == JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT) {
                assert(sampler.samplers == 0xffff);
                for (unsigned slot = 0; slot < 16; ++slot) {
                    assert(sampler.units[slot] == 80 + slot);
                    assert(sampler.array_remaining[slot] == 16 - slot);
                }
            } else assert(sampler.samplers == 1 && sampler.units[0] == 95);
        }
        struct opengpu_native_five_program *program = opengpu_native_five_program_create_driver(pipe, link, input_vertices);
        assert(program);
        struct opengpu_native_five_source *source = opengpu_native_five_source_create_bound(program);
        assert(source);
        opengpu_native_five_program_destroy(program);
        for (unsigned s = 0; s < 5; ++s)
            for (unsigned slot = 0; slot < 13; ++slot)
                pipe->set_constant_buffer(pipe, pipe_stages[s], slot, false, NULL);
        opengpu_native_five_link_destroy(link);
        pipe_resource_reference(&ubo.resource, NULL);
        return source;
    }
    struct opengpu_native_five_source *source = opengpu_native_five_context_source(pipe);
    assert(source);
    if (bound_shaders) {
        memcpy(bound_shaders, shaders, sizeof(shaders));
        opengpu_native_five_link_destroy(link);
        pipe_resource_reference(&ubo.resource, NULL);
        return source;
    }
    pipe->set_constant_buffer(pipe, rebound_stage, rebound_slot, false, NULL);
    assert(!opengpu_native_five_context_source(pipe) && errno == EINVAL);
    struct opengpu_native_joint_view rebound = {0};
    if (rebound_source) {
        assert(buffers[SHARED_TCS_BINDING] == ubo.resource && buffers[SHARED_TES_BINDING] == ubo.resource &&
            buffers[71] == ubo.resource);
        offsets[SHARED_TES_BINDING] = offsets[SHARED_TCS_BINDING];
        offsets[71] = 4 + REBOUND_FS_WINDOW * UBO_STRIDE;
    } else {
        rebound = view(pipe->screen, UBO_BYTES, 64);
        memset(map_view(&rebound), 0x5a, UBO_BYTES);
        buffers[71] = rebound.resource;
        offsets[71] = rebound.offset;
    }
    assert(!opengpu_native_five_bind_ubos(link, pipe, buffers, offsets, sizes));
    uint32_t replacement_defaults[DEFAULT_WORDS] = {0};
    assert(!opengpu_native_five_bind_defaults(link, pipe, 1, replacement_defaults, DEFAULT_WORDS));
    struct pipe_constant_buffer current;
    assert(!opengpu_native_joint_geometry_uniform_binding(pipe, rebound_stage, rebound_slot, &current));
    assert(current.buffer == buffers[71] && current.buffer_offset == offsets[71] &&
        current.buffer_size == sizes[71]);
    assert(!opengpu_native_joint_geometry_uniform_binding(pipe, PIPE_SHADER_FRAGMENT, 0, &current));
    assert(current.buffer_offset == 0 && current.buffer_size == sizeof(replacement_defaults));
    const void *current_defaults = pipe_opengpu_resource_map(opengpu_resource(current.buffer)->gpu);
    assert(current_defaults && !memcmp(current_defaults, replacement_defaults, sizeof(replacement_defaults)));
    if (rebound_source) {
        *rebound_source = opengpu_native_five_context_source(pipe);
        struct opengpu_native_five_description before, after;
        assert(*rebound_source && !opengpu_native_five_source_describe(source, &before) &&
            !opengpu_native_five_source_describe(*rebound_source, &after));
        for (unsigned s = 0; s < 5; ++s)
            assert(before.code[s].handle == after.code[s].handle);
    }
    /* Retain the captured inputs while releasing the caller's bindings. */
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

static void check_feedback_link(struct pipe_context *pipe, const char *sources)
{
    const unsigned raw[][3] = {{64, 0, 8}, {8, 64, 0}, {0, 8, 64}};
    for (unsigned domain = 0; domain < 3; domain++) {
        const struct feedback_link_case *link = &feedback_links[domain];
        struct opengpu_native_five_source *source = compile_sources(pipe, sources, domain, 2, MUTATE_NONE, false,
            -1, NULL, link, JOINT_GEOMETRY_TEXTURE_NONE, NULL);
        struct opengpu_native_five_description shader;
        assert(!opengpu_native_five_source_describe(source, &shader));
        assert(shader.fragment.metadata.abi_version == 10);
        assert(shader.fragment.metadata.varying_slots == 16);
        assert(shader.fragment.metadata.varying_mask == (UINT64_C(15) << 4));
        assert(shader.feedback.buffers == (link->interleaved ? 1 : 3));
        assert(shader.feedback.components[0] == (link->interleaved ? 12 : 4));
        assert(shader.feedback.components[1] == (link->interleaved ? 0 : 4));
        assert(shader.feedback.components[2] == (link->interleaved ? 0 : 4));
        for (unsigned v = 0; v < 3; v++)
            for (unsigned c = 0; c < 4; c++) {
                const unsigned selector = raw[domain][v] + c;
                assert(shader.feedback.selectors[4 * v + c] == selector);
                assert(shader.fragment_components[selector].valid);
                assert(shader.geometry.layout.output_sources[selector].valid);
                assert(shader.fragment_components[selector].component ==
                    shader.geometry.layout.output_sources[selector].source);
            }
        opengpu_native_five_source_destroy(source);
    }
    puts("ORIGINAL_MESA_JOINT_FEEDBACK_LINK domains=isoline,triangle,quad layouts=interleaved,separate");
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

static void write_image(FILE *layout, unsigned index, struct pipe_resource *resource,
                        uint64_t offset, uint64_t bytes)
{
    uint64_t physical, allocation;
    assert(!native_kernel_original_physical(session, handle_of(resource), &physical, &allocation));
    fprintf(layout, "%s{\"allocation\":%llu,\"allocationBytes\":%llu,\"imageOffset\":%llu,\"imageBytes\":%llu}",
        index ? "," : "", (unsigned long long)physical, (unsigned long long)allocation,
        (unsigned long long)offset, (unsigned long long)bytes);
}

static void feedback_capture_draw(struct pipe_context *pipe, const struct pipe_draw_info *info,
    const struct pipe_draw_start_count_bias *draw, void *fragment, void *raster,
    struct pipe_framebuffer_state *framebuffer, const struct pipe_resource *image_templ,
    const struct opengpu_native_five_description *shader)
{
    assert(pipe->create_stream_output_target && pipe->set_stream_output_targets &&
        pipe->stream_output_target_offset && pipe->stream_output_target_destroy);
    struct opengpu_native_joint_view output = view(pipe->screen, 256, 0);
    struct feedback_draw_peer peer = {.program = shader->code[3], .layout = shader->feedback,
        .target = handle_of(output.resource)};
    assert(peer.layout.buffers == 3);
    feedback_peer = &peer;
    native_sync_wait = feedback_draw_wait;
    assert(!pipe->create_stream_output_target(pipe, output.resource, 65, 64) && errno == EINVAL);
    struct pipe_stream_output_target *targets[3];
    const unsigned start[3] = {0}, append[3] = {UINT_MAX, UINT_MAX, UINT_MAX};
    for (unsigned i = 0; i < 3; i++) {
        targets[i] = pipe->create_stream_output_target(pipe, output.resource, 64 + i * 64, 64);
        assert(targets[i]);
    }
    pipe_resource_reference(&output.resource, NULL);
    pipe->set_stream_output_targets(pipe, 3, targets, start);
    assert(!pipe->create_query(pipe, PIPE_QUERY_PRIMITIVES_EMITTED, 1));
    struct pipe_query *written = pipe->create_query(pipe, PIPE_QUERY_PRIMITIVES_EMITTED, 0);
    union pipe_query_result primitives = {0};
    assert(written && pipe->begin_query(pipe, written));
    struct pipe_context *other = pipe->screen->context_create(pipe->screen, NULL, 0);
    assert(other && opengpu_gallium_context_id(other) != opengpu_gallium_context_id(pipe));
    assert(!other->begin_query(other, written) && !other->end_query(other, written));
    struct pipe_draw_info repeat = *info;
    repeat.take_index_buffer_ownership = false;
    pipe->draw_vbo(pipe, info, 0, NULL, draw, 1);
    assert(peer.submits == 1 && peer.operations[OPENGPU_JOINT_FEEDBACK_CREATE] == 1);
    const unsigned id = peer.id;
    for (unsigned i = 0; i < 3; i++)
        assert(pipe->stream_output_target_offset(targets[i]) == 16);
    assert(!pipe->get_query_result(pipe, written, false, &primitives));

    pipe->set_stream_output_targets(pipe, 0, NULL, NULL);
    assert(peer.operations[OPENGPU_JOINT_FEEDBACK_PAUSE] == 1);
    pipe->bind_fs_state(pipe, NULL);
    pipe->bind_fs_state(pipe, fragment);
    struct opengpu_native_five_source *rebound = opengpu_native_five_context_source(pipe);
    struct opengpu_native_five_description rebound_shader;
    assert(rebound && !opengpu_native_five_source_describe(rebound, &rebound_shader));
    assert(rebound_shader.code[3].handle == shader->code[3].handle &&
        rebound_shader.code[4].handle != shader->code[4].handle);
    opengpu_native_five_source_destroy(rebound);
    pipe->set_stream_output_targets(pipe, 3, targets, append);
    const struct pipe_rasterizer_state discard = {.rasterizer_discard = 1};
    void *discard_state = pipe->create_rasterizer_state(pipe, &discard);
    assert(discard_state);
    pipe->bind_rasterizer_state(pipe, discard_state);
    peer.expected = (struct feedback_draw_expectation){.restore = true, .discard = true};
    pipe->draw_vbo(pipe, &repeat, 0, NULL, draw, 1);
    assert(peer.submits == 2 && peer.id == id && peer.operations[OPENGPU_JOINT_FEEDBACK_RESUME] == 1);
    for (unsigned i = 0; i < 3; i++)
        assert(pipe->stream_output_target_offset(targets[i]) == 32);
    assert(pipe->end_query(pipe, written) &&
           pipe->get_query_result(pipe, written, false, &primitives) && primitives.u64 == 2);
    primitives.u64 = 31;
    assert(!other->get_query_result(other, written, true, &primitives) && primitives.u64 == 31);
    other->destroy_query(other, written);
    other->destroy(other);
    assert(pipe->get_query_result(pipe, written, true, &primitives) && primitives.u64 == 2);

    pipe->bind_rasterizer_state(pipe, raster);
    pipe->delete_rasterizer_state(pipe, discard_state);
    assert(pipe->begin_query(pipe, written));
    peer.expected = (struct feedback_draw_expectation){.restore = true, .error = -EIO};
    pipe->draw_vbo(pipe, &repeat, 0, NULL, draw, 1);
    assert(peer.submits == 3 && errno == EIO);
    assert(!pipe->end_query(pipe, written) && !pipe->get_query_result(pipe, written, true, &primitives));
    pipe->set_stream_output_targets(pipe, 0, NULL, NULL);
    assert(peer.operations[OPENGPU_JOINT_FEEDBACK_END] == 1);
    for (unsigned i = 0; i < 3; i++)
        assert(pipe->stream_output_target_offset(targets[i]) == 32);
    pipe->set_stream_output_targets(pipe, 3, targets, append);
    pipe->draw_vbo(pipe, &repeat, 0, NULL, draw, 1);
    assert(peer.submits == 3 && errno == EIO);

    /* Reuse the original GS and target views after explicitly starting over.
     * Fresh color GEMs avoid importing the previous failed frame producer. */
    const struct pipe_surface surface_templ = {.format = image_templ->format};
    for (unsigned i = 0; i < framebuffer->nr_cbufs; i++) {
        struct pipe_resource *image = pipe->screen->resource_create(pipe->screen, image_templ);
        assert(image);
        pipe_surface_reference(&framebuffer->cbufs[i], NULL);
        framebuffer->cbufs[i] = pipe->create_surface(pipe, image, &surface_templ);
        assert(framebuffer->cbufs[i]);
        pipe_resource_reference(&image, NULL);
    }
    pipe->set_framebuffer_state(pipe, framebuffer);
    pipe->set_stream_output_targets(pipe, 3, targets, start);
    peer.expected = (struct feedback_draw_expectation){0};
    assert(pipe->begin_query(pipe, written));
    pipe->draw_vbo(pipe, &repeat, 0, NULL, draw, 1);
    assert(peer.submits == 4 && peer.id == id && peer.operations[OPENGPU_JOINT_FEEDBACK_BEGIN] == 2);
    for (unsigned i = 0; i < 3; i++)
        assert(pipe->stream_output_target_offset(targets[i]) == 16);
    pipe->set_stream_output_targets(pipe, 0, NULL, NULL);
    assert(pipe->end_query(pipe, written) &&
           pipe->get_query_result(pipe, written, true, &primitives) && primitives.u64 == 1);
    assert(pipe->begin_query(pipe, written) && pipe->end_query(pipe, written) &&
           pipe->get_query_result(pipe, written, true, &primitives) && primitives.u64 == 0);
    pipe->destroy_query(pipe, written);
    for (unsigned i = 0; i < 3; i++)
        pipe_so_target_reference(&targets[i], NULL);
    assert(peer.operations[OPENGPU_JOINT_FEEDBACK_CREATE] == 1 &&
        peer.operations[OPENGPU_JOINT_FEEDBACK_DESTROY] == 1 && !references(peer.target));
    native_sync_wait = NULL;
    feedback_peer = NULL;
    puts("GALLIUM_JOINT_FEEDBACK_CPU_PREFLIGHT draws=4 same_gem=true pause_resume=true discard=true recovery=true");
}

static void feedback_capture_live(struct pipe_context *pipe, const struct pipe_draw_info *info,
    const struct pipe_draw_start_count_bias *draw, const struct opengpu_native_five_description *shader,
    const char *directory, unsigned domain, bool append)
{
    assert(pipe->create_stream_output_target && pipe->set_stream_output_targets &&
        pipe->stream_output_target_offset && pipe->stream_output_target_destroy);
    struct opengpu_native_joint_view output = view(pipe->screen, 256, 0);
    const bool discard = domain == 2;
    struct feedback_draw_peer peer = {.program = shader->code[3], .layout = shader->feedback,
        .target = handle_of(output.resource), .expected = {.discard = discard}, .live_directory = directory, .live_append = append};
    assert(peer.layout.buffers == (feedback_links[domain].interleaved ? 1 : 3));
    struct pipe_stream_output_target *targets[3] = {0};
    const unsigned offsets[3] = {0};
    const unsigned target_bytes = append && peer.layout.buffers == 1 ? 128 : 64;
    for (unsigned i = 0; i < peer.layout.buffers; i++) {
        targets[i] = pipe->create_stream_output_target(pipe, output.resource, 64 + i * 64, target_bytes);
        assert(targets[i]);
    }

    char filename[4096];
    path(filename, directory, "feedback-inputs.json");
    FILE *metadata = fopen(filename, "wx");
    uint64_t physical, allocation;
    assert(metadata && !native_kernel_original_physical(session, peer.target, &physical, &allocation));
    fprintf(metadata, "{\"domain\":%u,\"rasterDiscard\":%s,\"allocation\":%llu,\"allocationBytes\":%llu}\n",
        domain, discard ? "true" : "false", (unsigned long long)physical, (unsigned long long)allocation);
    assert(!fclose(metadata));
    pipe_resource_reference(&output.resource, NULL);

    void *discard_state = NULL;
    if (discard) {
        const struct pipe_rasterizer_state state = {.rasterizer_discard = 1};
        discard_state = pipe->create_rasterizer_state(pipe, &state);
        assert(discard_state);
        pipe->bind_rasterizer_state(pipe, discard_state);
    }
    feedback_peer = &peer;
    native_sync_wait = feedback_draw_wait;
    pipe->set_stream_output_targets(pipe, peer.layout.buffers, targets, offsets);
    pipe->draw_vbo(pipe, info, 0, NULL, draw, 1);
    assert(peer.submits == 1 && peer.operations[OPENGPU_JOINT_FEEDBACK_CREATE] == 1 &&
        peer.operations[OPENGPU_JOINT_FEEDBACK_QUERY] == 1);
    struct pipe_fence_handle *fence = NULL;
    pipe->flush(pipe, &fence, 0);
    assert(fence && pipe->screen->fence_finish(pipe->screen, pipe, fence, 0));
    pipe->screen->fence_reference(pipe->screen, &fence, NULL);
    for (unsigned i = 0; i < peer.layout.buffers; i++)
        assert(pipe->stream_output_target_offset(targets[i]) == 4 * peer.layout.components[i]);
    if (append) {
        const unsigned id = peer.id;
        const unsigned append_offsets[3] = {UINT_MAX, UINT_MAX, UINT_MAX};
        struct pipe_draw_info repeat = *info;
        repeat.take_index_buffer_ownership = false;
        pipe->set_stream_output_targets(pipe, 0, NULL, NULL);
        assert(peer.operations[OPENGPU_JOINT_FEEDBACK_PAUSE] == 1);
        pipe->set_stream_output_targets(pipe, peer.layout.buffers, targets, append_offsets);
        peer.expected.restore = true;
        pipe->draw_vbo(pipe, &repeat, 0, NULL, draw, 1);
        assert(peer.submits == 2 && peer.id == id && peer.operations[OPENGPU_JOINT_FEEDBACK_RESUME] == 1);
        pipe->flush(pipe, &fence, 0);
        assert(fence && pipe->screen->fence_finish(pipe->screen, pipe, fence, 0));
        pipe->screen->fence_reference(pipe->screen, &fence, NULL);
        for (unsigned i = 0; i < peer.layout.buffers; i++)
            assert(pipe->stream_output_target_offset(targets[i]) == 8 * peer.layout.components[i]);
    }
    pipe->set_stream_output_targets(pipe, 0, NULL, NULL);
    for (unsigned i = 0; i < peer.layout.buffers; i++)
        pipe_so_target_reference(&targets[i], NULL);
    assert(peer.operations[OPENGPU_JOINT_FEEDBACK_DESTROY] == 1);
    joint_geometry_feedback_live_cleanup(session);
    assert(!references(peer.target));
    native_sync_wait = NULL;
    feedback_peer = NULL;
    if (discard_state) {
        pipe->bind_rasterizer_state(pipe, NULL);
        pipe->delete_rasterizer_state(pipe, discard_state);
    }
    printf("ORIGINAL_MESA_JOINT_FEEDBACK_DUT_CLEANUP records=%u\n", peer.submits);
}

enum { PATCH_ARRAY_FIRST_VERTEX = 256 };

static unsigned last_patch_vertex(unsigned input_vertices, unsigned index_size)
{
    if (!index_size)
        return PATCH_ARRAY_FIRST_VERTEX + input_vertices - 1;
    return input_vertices + (index_size == 4 ? 65536u : index_size == 2 ? 256u : 0u);
}

static struct opengpu_native_joint_view extra_vertex_attributes(struct pipe_screen *screen, unsigned input_vertices,
                                                                unsigned index_size)
{
    const unsigned last = last_patch_vertex(input_vertices, index_size);
    const unsigned rows = index_size == 1 ? 256 : last + 1 + !index_size;
    struct opengpu_native_joint_view extra = view(screen, rows * AUX_VERTEX_BYTES, 64);
    uint32_t *words = map_view(&extra);
    for (unsigned i = 0; i < input_vertices; ++i) {
        const unsigned vertex = !index_size ? PATCH_ARRAY_FIRST_VERTEX + i :
            i == 0 ? 254 : i + 1 == input_vertices ? last : i + 1;
        uint32_t *row = words + vertex * AUX_VERTEX_BYTES / sizeof(*words);
        /* Keep the original vertex observable in the patch payload's low byte. */
        const uint32_t folded_vertex = vertex ^ (vertex >> 8) ^ (vertex >> 16);
        const uint32_t vertex_pattern = (vertex << 20) | (input_vertices > 2 ? folded_vertex : 0);
        for (unsigned slot = 1; slot < WIDE_ATTRIBUTES; ++slot)
            for (unsigned channel = 0; channel < 4; ++channel)
                row[(slot - 1) * 4 + channel] =
                    (0x11111111u * (channel + 1)) ^ vertex_pattern ^ (slot * 0x10203u);
    }
    return extra;
}

static void *bind_draw_attributes(struct pipe_context *pipe, const struct opengpu_native_joint_view *extra,
                                  unsigned divisor, bool split_bindings)
{
    struct pipe_vertex_element elements[WIDE_ATTRIBUTES] = {
        {.vertex_buffer_index = 15, .src_format = PIPE_FORMAT_R32G32B32A32_FLOAT, .instance_divisor = divisor},
    };
    if (extra) {
        struct pipe_vertex_buffer buffers[WIDE_ATTRIBUTES - 1];
        const unsigned count = split_bindings ? ARRAY_SIZE(buffers) : 1;
        for (unsigned binding = 0; binding < count; ++binding)
            buffers[binding] = (struct pipe_vertex_buffer){
                .stride = AUX_VERTEX_BYTES, .buffer_offset = extra->offset + binding * 16,
                .buffer.resource = extra->resource,
            };
        pipe->set_vertex_buffers(pipe, split_bindings ? 0 : 14, count, 0, false, buffers);
        for (unsigned slot = 1; slot < ARRAY_SIZE(elements); ++slot)
            elements[slot] = (struct pipe_vertex_element){
                .vertex_buffer_index = split_bindings ? slot - 1 : 14,
                .src_format = PIPE_FORMAT_R32G32B32A32_UINT,
                .src_offset = split_bindings ? 0 : (slot - 1) * 16,
            };
    }
    void *state = pipe->create_vertex_elements_state(pipe, extra ? ARRAY_SIZE(elements) : 1, elements);
    assert(state);
    pipe->bind_vertex_elements_state(pipe, state);
    return state;
}

static void check_patch_layout(const struct opengpu_native_five_description *shader,
    unsigned domain, enum patch_recipe patch, unsigned input_vertices)
{
    if (patch == PATCH_DEFAULT)
        return;
    const struct opengpu_native_tess_layout *tcs = &shader->tess[0].layout, *tes = &shader->tess[1].layout;
    const unsigned vertex_components = patch == PATCH_MIXED ? 60 : 64;
    const unsigned patch_components = patch == PATCH_MIXED ? 120 : 0;
    assert(tcs->input_vertices == input_vertices && tcs->output_vertices == 32 &&
        tcs->output_components == vertex_components && tcs->patch_components == patch_components);
    assert(tes->owned_patch_reads == 1 && tes->input_components == vertex_components &&
        tes->tes_patch_layout.output_vertices == 32 &&
        tes->tes_patch_layout.output_components == vertex_components &&
        tes->tes_patch_layout.patch_components == patch_components);
    assert(shader->tess[1].words && shader->tess[1].words <= 512);
    printf("Original Mesa %s patch domain=%u vertices=32 components=%u TES words=%u\n",
        patch == PATCH_MIXED ? "mixed" : "full", domain, vertex_components, shader->tess[1].words);
}

static void make_patch_inputs(struct pipe_screen *screen, unsigned input_vertices, bool pixel_mask,
    unsigned index_size, bool two_patches,
    struct opengpu_native_joint_view *vertices, struct opengpu_native_joint_view *indices)
{
    const unsigned last_vertex = last_patch_vertex(input_vertices, index_size);
    /* The array draw includes one trailing vertex and a guard after it. */
    *vertices = view(screen, (index_size == 1 ? 256 : last_vertex + 1 + 2 * !index_size) * 16, 64);
    char *positions = map_view(vertices);
    float center = pixel_mask ? -0.25f : -0.375f;
    const float first[4] = {center, center, 0, 1}, second[4] = {-0.75f, -0.75f, 0, 1};
    const unsigned first_vertex = index_size ? 254 : PATCH_ARRAY_FIRST_VERTEX;
    memcpy(positions + first_vertex * 16, first, sizeof(first));
    memcpy(positions + (index_size ? 2 : first_vertex + 1) * 16, second, sizeof(second));
    /* Payload from the last vertex affects the TCS result. */
    for (unsigned vertex = 3; vertex <= input_vertices; vertex++) {
        const uint32_t position[] = {0x3f000000u + 0x17u + vertex, 0xbf400000u, 0u, 0x3f800000u};
        const unsigned slot = !index_size ? first_vertex + vertex - 1 :
            vertex == input_vertices ? last_vertex : vertex;
        memcpy(positions + slot * 16, position, sizeof(position));
    }
    if (!index_size) {
        assert(!two_patches);
        *indices = (struct opengpu_native_joint_view){0};
        return;
    }
    const unsigned index_count = (two_patches ? 2 : 1) * input_vertices + 2;
    *indices = view(screen, index_count * index_size, 2 * index_size);
    uint8_t *index_data = map_view(indices);
    memset(index_data, 0, index_count * index_size);
    index_data[0] = 4;
    index_data[index_size] = 255;
    for (unsigned vertex = 2; vertex <= input_vertices; vertex++) {
        const unsigned index = (vertex == input_vertices ? last_vertex : vertex) + 1;
        for (unsigned byte = 0; byte < index_size; ++byte)
            index_data[vertex * index_size + byte] = index >> (8 * byte);
    }
    if (two_patches) {
        assert(input_vertices == PATCH_CONTROL_POINTS && index_size == 1);
        const float second_patch_first[4] = {0.25f, center, 0, 1};
        const uint32_t second_patch_last[4] = {0x3f000033u, 0xbf400000u, 0u, 0x3f800000u};
        memcpy(positions + 16, second_patch_first, sizeof(second_patch_first));
        memcpy(positions + (last_vertex + 1) * 16, second_patch_last, sizeof(second_patch_last));
        memcpy(index_data + 1 + input_vertices, index_data + 1, input_vertices);
        index_data[1 + input_vertices] = 2;
        index_data[2 * input_vertices] = last_vertex + 2;
    }
}

static void fill_multisample_texels(uint32_t *words, unsigned stage, unsigned planes,
    unsigned row_words, unsigned sample_words)
{
    for (unsigned plane = 0; plane < planes; ++plane) {
        for (unsigned y = 0; y < 2; ++y) {
            for (unsigned x = 0; x < 3; ++x) {
                const unsigned ramp = 6 * plane + 3 * y + x + stage;
                const unsigned red = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS
                    ? (plane + 1 == planes && y == 1 && x == 2 ? 255 : 0) : 16 + ramp;
                words[sample_words * plane + row_words * y + x] =
                    0xff000000u | ((130 + ramp) << 16) | ((70 + ramp) << 8) | red;
            }
        }
    }
}

static void fill_layered_texels(uint8_t *bytes, unsigned stage, unsigned domain,
    unsigned row_pitch, unsigned plane_pitch)
{
    const bool stencil = domain == 1;
    const unsigned planes = stencil ? 2 : 12;
    const unsigned control_face = domain == 0 ? 4 : 7;
    for (unsigned plane = 0; plane < planes; ++plane) {
        for (unsigned y = 0; y < 2; ++y) {
            for (unsigned x = 0; x < 2; ++x) {
                const unsigned i = 4 * plane + 2 * y + x;
                const bool control = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS;
                uint8_t *pixel = bytes + plane * plane_pitch + y * row_pitch;
                if (stencil) {
                    pixel[x] = control ? (i == 5) : 31 + 8 * stage + i;
                } else {
                    const unsigned red = control ? (plane == control_face ? 255 : 0) : 16 + i + stage;
                    uint32_t color = 0xff000000u | ((130 + i + stage) << 16) | ((70 + i + stage) << 8) | red;
                    memcpy(pixel + x * sizeof(color), &color, sizeof(color));
                }
            }
        }
    }
}

static void fill_gather_texels(uint32_t *words, unsigned stage, unsigned domain, unsigned row_words)
{
    const unsigned control_tap[] = {9, 4, 1};
    assert(domain < ARRAY_SIZE(control_tap));
    for (unsigned i = 0; i < 16; ++i) {
        const unsigned ramp = 3 * i + stage;
        const unsigned red = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS
            ? (i == control_tap[domain] ? 255 : 0) : 16 + ramp;
        words[(i / 4) * row_words + i % 4] = 0xff000000u | ((130 + ramp) << 16) | ((70 + ramp) << 8) | red;
    }
}

static void fill_shadow_gather_texels(uint16_t *texels, unsigned stage, unsigned planes,
    unsigned row_texels, unsigned plane_texels)
{
    for (unsigned plane = 0; plane < planes; ++plane) {
        for (unsigned y = 0; y < 4; ++y) {
            for (unsigned x = 0; x < 4; ++x) {
                const bool passes = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS ||
                    ((x + 2 * y + stage + plane) & 2u);
                texels[plane * plane_texels + y * row_texels + x] = passes ? 0xc000 : 0x4000;
            }
        }
    }
}

static const enum pipe_format compressed_catalog[] = {
    PIPE_FORMAT_ETC2_RGB8, PIPE_FORMAT_ETC2_SRGB8, PIPE_FORMAT_ETC2_RGB8A1, PIPE_FORMAT_ETC2_SRGB8A1,
    PIPE_FORMAT_ETC2_RGBA8, PIPE_FORMAT_ETC2_SRGBA8, PIPE_FORMAT_ETC2_R11_UNORM, PIPE_FORMAT_ETC2_R11_SNORM,
    PIPE_FORMAT_ETC2_RG11_UNORM, PIPE_FORMAT_ETC2_RG11_SNORM,
#define ASTC_PAIR(size) PIPE_FORMAT_ASTC_##size, PIPE_FORMAT_ASTC_##size##_SRGB
    ASTC_PAIR(4x4), ASTC_PAIR(5x4), ASTC_PAIR(5x5), ASTC_PAIR(6x5), ASTC_PAIR(6x6),
    ASTC_PAIR(8x5), ASTC_PAIR(8x6), ASTC_PAIR(8x8), ASTC_PAIR(10x5), ASTC_PAIR(10x6),
    ASTC_PAIR(10x8), ASTC_PAIR(10x10), ASTC_PAIR(12x10), ASTC_PAIR(12x12),
#undef ASTC_PAIR
};

static enum pipe_format compressed_stage_format(unsigned stage)
{
    static const enum pipe_format original[] = {
        PIPE_FORMAT_ASTC_5x4_SRGB, PIPE_FORMAT_ETC2_RGB8, PIPE_FORMAT_ASTC_12x12,
        PIPE_FORMAT_ETC2_RG11_SNORM, PIPE_FORMAT_ETC2_SRGBA8,
    };
    if (compressed_format_set < 0 || pipe_stages[stage] == PIPE_SHADER_TESS_CTRL)
        return original[stage];
    const unsigned slot = stage > 1 ? stage - 1 : stage;
    return compressed_catalog[(4 * compressed_format_set + slot) % ARRAY_SIZE(compressed_catalog)];
}

static void compressed_catalog_block(unsigned format, unsigned mip, uint8_t block[16])
{
    static const uint8_t endpoints[2][4] = {{0x22, 0x7c, 0xba, 0xe0}, {0xed, 0x39, 0x61, 0xb2}};
    if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 34) {
        /* Catalog blocks 34/35 (public block-modes fixture only): HDR
         * RGBA endpoints (CEM 15), unsupported like CEM 2/3/7/11/14. */
        static const uint8_t integers[2][8] = {{201, 88, 201, 88, 201, 88, 201, 88},
                                               {88, 201, 88, 201, 88, 201, 88, 201}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0xe0;
        block[2] = 1; /* CEM bit 3 lands on block bit 16. */
        for (unsigned i = 0; i < 8; ++i) {
            block[2 + i] |= (uint8_t)(integers[mip - 34][i] << 1);
            block[3 + i] |= (uint8_t)(integers[mip - 34][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 32) {
        /* Catalog blocks 32/33 (public block-modes fixture only): HDR
         * RGB endpoints (CEM 14), unsupported like CEM 2/3/7/11. */
        static const uint8_t integers[2][8] = {{201, 88, 201, 88, 201, 88, 201, 88},
                                               {88, 201, 88, 201, 88, 201, 88, 201}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0xc0;
        block[2] = 1; /* CEM bit 3 lands on block bit 16. */
        for (unsigned i = 0; i < 8; ++i) {
            block[2 + i] |= (uint8_t)(integers[mip - 32][i] << 1);
            block[3 + i] |= (uint8_t)(integers[mip - 32][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 30) {
        /* Catalog blocks 30/31 (public block-modes fixture only): HDR
         * scaled RGBA endpoints (CEM 11), unsupported like CEM 2/3/7. */
        static const uint8_t integers[2][6] = {{201, 88, 201, 88, 201, 88},
                                               {88, 201, 88, 201, 88, 201}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0x60;
        block[2] = 1; /* CEM bit 3 lands on block bit 16. */
        for (unsigned i = 0; i < 6; ++i) {
            block[2 + i] |= (uint8_t)(integers[mip - 30][i] << 1);
            block[3 + i] |= (uint8_t)(integers[mip - 30][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 28) {
        /* Catalog blocks 28/29 (public block-modes fixture only): HDR
         * scaled RGB endpoints (CEM 7), unsupported like CEM 2/3. */
        static const uint8_t integers[2][4] = {{201, 88, 201, 88}, {88, 201, 88, 201}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0xe0;
        for (unsigned i = 0; i < 4; ++i) {
            block[2 + i] |= (uint8_t)(integers[mip - 28][i] << 1);
            block[3 + i] |= (uint8_t)(integers[mip - 28][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 26) {
        /* Catalog blocks 26/27 (public block-modes fixture only): HDR
         * luminance+alpha endpoints (CEM 3), unsupported like CEM 2. */
        static const uint8_t lum[2] = {201, 88};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0x60;
        for (unsigned i = 0; i < 2; ++i) {
            block[2 + i] |= (uint8_t)(lum[mip - 26] << 1);
            block[3 + i] |= (uint8_t)(lum[mip - 26] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 24) {
        /* Catalog blocks 24/25 (public block-modes fixture only): HDR
         * luminance endpoints (CEM 2). The LDR decoder reports the mode
         * unsupported and supplies the error color. */
        static const uint8_t lum[2] = {201, 88};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0x40;
        for (unsigned i = 0; i < 2; ++i) {
            block[2 + i] |= (uint8_t)(lum[mip - 24] << 1);
            block[3 + i] |= (uint8_t)(lum[mip - 24] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 22) {
        /* Catalog blocks 22/23 (public block-modes fixture only): single
         * partition, scaled RGBA endpoints (CEM 10), 4x4 weight grid.
         * The fourth integer scales the first endpoint's RGB channels;
         * zero weights select it exactly. */
        static const uint8_t scaled[2][6] = {{201, 77, 145, 255, 60, 60}, {90, 180, 30, 128, 200, 200}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0x40;
        block[2] = 1;
        for (unsigned i = 0; i < 6; ++i) {
            block[2 + i] |= (uint8_t)(scaled[mip - 22][i] << 1);
            block[3 + i] |= (uint8_t)(scaled[mip - 22][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 20) {
        /* Catalog blocks 20/21 (public block-modes fixture only): single
         * partition, scaled luminance endpoints (CEM 6), 4x4 weight grid.
         * The fourth integer scales the first endpoint ((v*scale)>>8);
         * zero weights select it exactly. */
        static const uint8_t scaled[2][4] = {{201, 77, 145, 255}, {90, 180, 30, 128}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0xc0;
        for (unsigned i = 0; i < 4; ++i) {
            block[2 + i] |= (uint8_t)(scaled[mip - 20][i] << 1);
            block[3 + i] |= (uint8_t)(scaled[mip - 20][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 18) {
        /* Catalog blocks 18/19 (public block-modes fixture only): single
         * partition, LDR luminance+alpha endpoints (CEM 5), 4x4 weight
         * grid. Endpoint integers are base/offset pairs (QUANT_256) with
         * zero offsets, so both endpoints match. */
        static const uint8_t integers[2][4] = {{90, 128, 206, 128}, {104, 1, 180, 0}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0xa0;
        for (unsigned i = 0; i < 4; ++i) {
            block[2 + i] |= (uint8_t)(integers[mip - 18][i] << 1);
            block[3 + i] |= (uint8_t)(integers[mip - 18][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 16) {
        /* Catalog blocks 16/17 (public block-modes fixture only): two
         * partitions with per-partition formats (base class 3: partition 0
         * CEM 12, partition 1 CEM 8), 4x4 weight grid (mode 0x52, 38 weight
         * bits; 59 color bits select QUANT_16). Partition 0 is
         * (85,170,136,255), partition 1 is (34,221,119,255), endpoints
         * matching per partition. Seeds 0 and 3 place texel (2,2) in
         * partitions 0 and 1 respectively. */
        static const uint8_t quantized[14] = {5, 5, 10, 10, 8, 8, 15, 15, 2, 2, 13, 13, 7, 7};
        memset(block, 0, 16);
        unsigned pos = 0;
        const uint32_t fields[4] = {0x52, 1, mip == 16 ? 0u : 3u, 7u};
        const unsigned widths[4] = {11, 2, 10, 6};
        for (unsigned field = 0; field < 4; ++field)
            for (unsigned bit = 0; bit < widths[field]; ++bit, ++pos)
                if ((fields[field] >> bit) & 1)
                    block[pos / 8] |= (uint8_t)(1u << (pos % 8));
        for (unsigned i = 0; i < 14; ++i)
            for (unsigned bit = 0; bit < 4; ++bit, ++pos)
                if ((quantized[i] >> bit) & 1)
                    block[pos / 8] |= (uint8_t)(1u << (pos % 8));
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 14) {
        /* Catalog blocks 14/15 (public block-modes fixture only): HDR
         * general blocks (CEM 9 RGB and CEM 13 RGBA), decoded by the LDR
         * endpoint unit's base/offset + blue-contract rules. */
        static const uint8_t hdr_integers[2][8] = {{201, 77, 145, 201, 77, 145, 0, 0},
                                                  {201, 77, 145, 60, 201, 77, 145, 60}};
        const unsigned count = mip == 14 ? 6 : 8;
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = (uint8_t)(mip == 14 ? 0x20 : 0xa0);
        block[2] = 1;
        for (unsigned i = 0; i < count; ++i) {
            block[2 + i] |= (uint8_t)(hdr_integers[mip - 14][i] << 1);
            block[3 + i] |= (uint8_t)(hdr_integers[mip - 14][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 12) {
        /* Catalog blocks 12/13 (public block-modes fixture only): single
         * partition, LDR luminance endpoints (CEM 1), 4x4 weight grid.
         * The two QUANT_256 integers derive both endpoints (l0 from the
         * high bits, l1 = l0 + low delta); deltas are zero so both match. */
        static const uint8_t integers[2][2] = {{182, 128}, {98, 64}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0x20;
        for (unsigned i = 0; i < 2; ++i) {
            block[2 + i] |= (uint8_t)(integers[mip - 12][i] << 1);
            block[3 + i] |= (uint8_t)(integers[mip - 12][i] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 10) {
        /* Catalog blocks 10/11 (public block-modes fixture only): single
         * partition, LDR luminance endpoints (CEM 0), 4x4 weight grid.
         * Two 8-bit endpoint integers at bit 17 (QUANT_256), both equal. */
        static const uint8_t lum[2] = {201, 88};
        memset(block, 0, 16);
        block[0] = 0x42;
        for (unsigned i = 0; i < 2; ++i) {
            block[2 + i] |= (uint8_t)(lum[mip - 10] << 1);
            block[3 + i] |= (uint8_t)(lum[mip - 10] >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 8) {
        /* Catalog blocks 8/9 (public block-modes fixture only): single
         * partition, LDR luminance+alpha endpoints (CEM 4), 4x4 weight
         * grid. Four endpoint integers at bit 17 (QUANT_256), ordered
         * L0,L1,A0,A1 with both endpoints matching. */
        static const uint8_t la[2][2] = {{173, 64}, {52, 231}};
        memset(block, 0, 16);
        block[0] = 0x42;
        block[1] = 0x80;
        for (unsigned i = 0; i < 4; ++i) {
            const uint8_t value = la[mip - 8][i / 2];
            block[2 + i] |= (uint8_t)(value << 1);
            block[3 + i] |= (uint8_t)(value >> 7);
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 6) {
        /* Catalog blocks 6/7 (public block-modes fixture only): two
         * partitions sharing CEM 12, 4x4 weight grid. With 67 color bits
         * the endpoint integers use the QUANT_16 level (four bits each,
         * unquantized in steps of 17); partition 0 is (85,170,136,255) and
         * partition 1 is (34,221,119,255), endpoints matching per partition.
         * Seeds 0 and 3 place texel (2,2) in partitions 0 and 1. */
        static const uint8_t quantized[16] = {5, 5, 10, 10, 8, 8, 15, 15, 2, 2, 13, 13, 7, 7, 15, 15};
        memset(block, 0, 16);
        unsigned pos = 0;
        const uint32_t fields[5] = {0x42, 1, mip == 6 ? 0u : 3u, 12u << 2, 0};
        const unsigned widths[5] = {11, 2, 10, 6, 0};
        for (unsigned field = 0; field < 4; ++field)
            for (unsigned bit = 0; bit < widths[field]; ++bit, ++pos)
                if ((fields[field] >> bit) & 1)
                    block[pos / 8] |= (uint8_t)(1u << (pos % 8));
        for (unsigned i = 0; i < 16; ++i)
            for (unsigned bit = 0; bit < 4; ++bit, ++pos)
                if ((quantized[i] >> bit) & 1)
                    block[pos / 8] |= (uint8_t)(1u << (pos % 8));
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 4) {
        /* Catalog blocks 4/5 (public block-modes fixture only): single
         * partition, LDR RGB direct endpoints (CEM 8), 4x4 weight grid.
         * Six 8-bit endpoint integers at bit 17 (the QUANT_256 level);
         * both endpoints match, so every texel is the endpoint color. */
        static const uint8_t rgb[2][3] = {{212, 96, 48}, {37, 158, 203}};
        uint8_t integers[6];
        /* Endpoint integers alternate endpoints per channel: R0,R1,G0,G1,B0,B1. */
        for (unsigned channel = 0; channel < 3; ++channel)
            integers[2 * channel] = integers[2 * channel + 1] = rgb[mip - 4][channel];
        memset(block, 0, 16);
        block[0] = 0x42;
        block[2] = 1;
        for (unsigned i = 0; i < 6; ++i) {
            block[2 + i] |= integers[i] << 1;
            block[3 + i] |= integers[i] >> 7;
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR && mip >= 2) {
        /* Catalog blocks 2/3 (public block-modes fixture only): single
         * partition, direct RGBA (CEM 12), 2x2 dual-plane weight grid with
         * high-precision quantization (mode 0x71f, 37 weight bits). Both
         * endpoints match, so every interpolated texel is the endpoint color. */
        static const uint8_t dual_plane[2][4] = {{201, 77, 145, 60}, {90, 180, 33, 250}};
        static const uint8_t mode_bits[3] = {0x1f, 0x87, 1};
        uint8_t integers[8];
        for (unsigned channel = 0; channel < 4; ++channel)
            integers[2 * channel] = integers[2 * channel + 1] = dual_plane[mip - 2][channel];
        memset(block, 0, 16);
        memcpy(block, mode_bits, sizeof(mode_bits));
        for (unsigned i = 0; i < 8; ++i) {
            block[2 + i] |= integers[i] << 1;
            block[3 + i] |= integers[i] >> 7;
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR) {
        // Single partition, direct RGBA (CEM 12), four weight levels in a 4x4 grid.
        // The endpoint bytes start at bit 17, and the two endpoints match.
        block[0] = 0x42;
        block[1] = 0x80;
        block[2] = 1;
        for (unsigned i = 0; i < 8; ++i) {
            block[2 + i] |= endpoints[mip][i / 2] << 1;
            block[3 + i] |= endpoints[mip][i / 2] >> 7;
        }
    } else if (format >= OPENGPU_TEXTURE_FORMAT_R11_EAC) {
        const bool is_signed = format == OPENGPU_TEXTURE_FORMAT_SIGNED_R11_EAC ||
            format == OPENGPU_TEXTURE_FORMAT_SIGNED_RG11_EAC;
        block[0] = is_signed ? (mip ? 0xc0 : 0x33) : (mip ? 0x40 : 0xc0);
        block[8] = is_signed ? (mip ? 0x20 : 0xb0) : (mip ? 0x64 : 0x30);
    } else if (format == OPENGPU_TEXTURE_FORMAT_RGB8_PUNCHTHROUGH_ALPHA1_ETC2 ||
               format == OPENGPU_TEXTURE_FORMAT_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2) {
        block[0] = 0x40; block[1] = 0x60; block[2] = 0x80;
        block[3] = mip ? 0 : 2;
        if (mip)
            block[4] = block[5] = 0xff; // Non-opaque selector 2.
    } else {
        const bool has_alpha = format >= OPENGPU_TEXTURE_FORMAT_RGBA8_ETC2_EAC;
        const uint8_t colors[2][3] = {{0x44, 0x77, 0xaa}, {0xbb, 0x55, 0x11}};
        memcpy(block + (has_alpha ? 8 : 0), colors[mip], 3);
        if (has_alpha)
            block[0] = mip ? 0x9b : 0x6c;
    }
}

static void upload_compressed_texture(struct pipe_context *pipe, struct pipe_resource *texture, unsigned stage)
{
    static const uint8_t astc[2][16] = {
        {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x20, 0x20, 0xa0, 0xa0, 0, 0, 0xff, 0xff},
        {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x80, 0x80, 0x40, 0x40, 0, 0, 0xff, 0xff},
    };
    static const uint8_t etc2_rgb[8] = {0xff, 0xff, 0xff};
    static const uint8_t eac_rg[2][16] = {
        {0x7f, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
        {0x81, 0xf0, 0x6d, 0xb6, 0xdb, 0x6d, 0xb6, 0xdb},
    };
    static const uint8_t etc2_rgba[2][16] = {
        {0}, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0x44},
    };
    const struct opengpu_image_layout *layout = &opengpu_resource(texture)->image;
    assert(layout->levels == 2 && layout->block_width && layout->block_height);
    const int format = opengpu_gallium_compressed_sampler_format(texture->format);
    assert(format >= 0);
    const bool general = format >= OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_4x4_KHR;
    struct joint_compressed_view_expectation *expected = &compressed_views[stage];
    *expected = (struct joint_compressed_view_expectation){
        .stage = stages[stage], .format = format, .block_bytes = layout->block_bytes,
        .block_width = general ? layout->block_width : 0, .block_height = general ? layout->block_height : 0,
    };
    for (unsigned mip = 0; mip < layout->levels; ++mip) {
        const uint8_t *block;
        if (compressed_format_set >= 0 && pipe_stages[stage] != PIPE_SHADER_TESS_CTRL) {
            compressed_catalog_block(format, mip, expected->blocks[mip]);
            block = expected->blocks[mip];
        } else {
            switch (texture->format) {
            case PIPE_FORMAT_ASTC_5x4_SRGB:
            case PIPE_FORMAT_ASTC_12x12: block = astc[mip]; break;
            case PIPE_FORMAT_ETC2_RGB8: block = etc2_rgb; break;
            case PIPE_FORMAT_ETC2_RG11_SNORM: block = eac_rg[mip]; break;
            case PIPE_FORMAT_ETC2_SRGBA8: block = etc2_rgba[mip]; break;
            default: abort();
            }
            memcpy(expected->blocks[mip], block, layout->block_bytes);
        }
        const struct opengpu_image_level *level = &layout->level[mip];
        const unsigned columns = opengpu_gallium_block_count(level->width, layout->block_width);
        const unsigned rows = opengpu_gallium_block_count(level->height, layout->block_height);
        const struct pipe_box box = {.width = level->width, .height = level->height, .depth = 1};
        struct pipe_transfer *transfer = NULL;
        uint8_t *map = pipe->texture_map(pipe, texture, mip, PIPE_MAP_WRITE, &box, &transfer);
        assert(map && transfer && transfer->stride == level->row_pitch);
        for (unsigned row = 0; row < rows; ++row)
            for (unsigned column = 0; column < columns; ++column)
                memcpy(map + row * transfer->stride + column * layout->block_bytes, block, layout->block_bytes);
        pipe->texture_unmap(pipe, transfer);
    }
}

static void upload_texture_extent(struct pipe_context *pipe, struct pipe_resource *texture,
    unsigned last_layer, unsigned last_level, unsigned stage)
{
    static const uint8_t astc[2][16] = {
        {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x40, 0, 0x01, 0xff, 0xff},
        {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x20, 0, 0xc0, 0, 0x80, 0xff, 0xff},
    };
    static const uint8_t rgba8[2][4] = {{255, 64, 32, 255}, {32, 192, 128, 255}};
    const bool stencil = texture->format == PIPE_FORMAT_S8_UINT;
    const bool volume = texture->target == PIPE_TEXTURE_3D;
    const uint8_t stencil_byte = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS ? 1 : 128 + stage;
    const unsigned texel_bytes = stencil ? 1 : volume ? sizeof(rgba8[0]) : sizeof(astc[0]);
    const unsigned handle = handle_of(texture);
    memset(bos[handle].data, 0xa5, bos[handle].size);
    struct pipe_box box = {
        .x = stencil ? 1 : volume ? 255 : 2044, .y = stencil ? 1 : volume ? 255 : 2044, .z = last_layer,
        .width = stencil || volume ? 1 : 4, .height = stencil || volume ? 1 : 4, .depth = 1,
    };
    struct pipe_transfer *transfer = NULL;
    uint8_t *map = pipe->texture_map(pipe, texture, 0, PIPE_MAP_WRITE, &box, &transfer);
    assert(map && transfer);
    memcpy(map, stencil ? &stencil_byte : volume ? rgba8[0] : astc[0], texel_bytes);
    pipe->texture_unmap(pipe, transfer);
    if (last_level) {
        box.x = box.y = 0;
        if (volume)
            box.z = 0;
        box.width = box.height = 1;
        transfer = NULL;
        map = pipe->texture_map(pipe, texture, last_level, PIPE_MAP_WRITE, &box, &transfer);
        assert(map && transfer);
        memcpy(map, volume ? rgba8[1] : astc[1], texel_bytes);
        pipe->texture_unmap(pipe, transfer);
    }
}

static void upload_volume_texture(struct pipe_context *pipe, struct pipe_resource *texture, unsigned stage)
{
    const struct opengpu_image_layout *image = &opengpu_resource(texture)->image;
    for (unsigned mip = 0; mip < image->levels; ++mip) {
        const struct opengpu_image_level *level = &image->level[mip];
        const struct pipe_box box = {.width = level->width, .height = level->height, .depth = level->depth};
        struct pipe_transfer *transfer = NULL;
        uint8_t *map = pipe->texture_map(pipe, texture, mip, PIPE_MAP_WRITE, &box, &transfer);
        assert(map && transfer && transfer->stride == level->row_pitch && transfer->layer_stride == level->plane_pitch);
        for (unsigned z = 0; z < level->depth; ++z)
            for (unsigned y = 0; y < level->height; ++y)
                for (unsigned x = 0; x < level->width; ++x) {
                    const unsigned value = 2 + stage + mip * 43u + z * 11u + y * 7u + x;
                    const bool control = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS;
                    uint8_t *texel = map + z * transfer->layer_stride + y * transfer->stride + x * 4u;
                    texel[0] = control ? 255u * (mip == 1 && z == 0 && y == 1 && x == 1) : value;
                    texel[1] = value + 29u;
                    texel[2] = value + 59u;
                    texel[3] = 255;
                }
        pipe->texture_unmap(pipe, transfer);
    }
}

static unsigned bind_ordinary_texture_extent(struct pipe_context *pipe, unsigned domain, bool volume)
{
    const bool stencil = !volume && domain == 1;
    const bool cube = !volume && domain == 2;
    const enum pipe_texture_target target = volume ? PIPE_TEXTURE_3D :
        stencil ? PIPE_TEXTURE_2D_ARRAY : cube ? PIPE_TEXTURE_CUBE : PIPE_TEXTURE_2D;
    const enum pipe_format format = volume ? PIPE_FORMAT_R8G8B8A8_UNORM :
        stencil ? PIPE_FORMAT_S8_UINT : PIPE_FORMAT_ASTC_4x4;
    const unsigned extent = volume ? 256 : stencil ? 2 : 2048;
    const struct pipe_resource templ = {
        .target = target, .format = format, .bind = PIPE_BIND_SAMPLER_VIEW,
        .width0 = extent, .height0 = extent, .depth0 = volume ? extent : 1,
        .array_size = stencil ? 256 : cube ? 6 : 1, .last_level = volume ? 8 : stencil ? 0 : 11,
        .nr_samples = 1, .nr_storage_samples = 1,
    };
    assert(pipe->screen->is_format_supported(pipe->screen, format, target, 1, 1, templ.bind));
    struct pipe_resource oversized = templ;
    if (volume) {
        ++oversized.depth0;
    } else if (stencil) {
        ++oversized.array_size;
    } else {
        ++oversized.width0;
        ++oversized.height0;
    }
    assert(!pipe->screen->resource_create(pipe->screen, &oversized));

    struct pipe_sampler_view view_template = {
        .target = target, .format = format,
        .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y,
        .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
        .u.tex.last_level = templ.last_level, .u.tex.last_layer = templ.array_size - 1,
    };
    struct pipe_sampler_state sampler = {
        .wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .min_img_filter = PIPE_TEX_FILTER_NEAREST, .mag_img_filter = PIPE_TEX_FILTER_NEAREST,
        .min_mip_filter = stencil ? PIPE_TEX_MIPFILTER_NONE : PIPE_TEX_MIPFILTER_NEAREST,
        .max_lod = templ.last_level, .seamless_cube_map = cube,
    };
    void *state = pipe->create_sampler_state(pipe, &sampler);
    assert(state);
    struct pipe_resource *texture = NULL;
    for (unsigned stage = 0; stage < ARRAY_SIZE(pipe_stages); ++stage) {
        if (!texture) {
            texture = pipe->screen->resource_create(pipe->screen, &templ);
            assert(texture);
            upload_texture_extent(pipe, texture, (volume ? templ.depth0 : templ.array_size) - 1,
                                  templ.last_level, stages[stage]);
            struct pipe_sampler_view invalid = view_template;
            invalid.u.tex.last_layer = templ.array_size;
            assert(!pipe->create_sampler_view(pipe, texture, &invalid));
            invalid = view_template;
            invalid.u.tex.last_level = templ.last_level + 1;
            assert(!pipe->create_sampler_view(pipe, texture, &invalid));
        }
        struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &view_template);
        assert(view);
        pipe->bind_sampler_states(pipe, pipe_stages[stage], 0, 1, &state);
        pipe->set_sampler_views(pipe, pipe_stages[stage], 0, 1, 0, true, &view);
        if (stencil)
            pipe_resource_reference(&texture, NULL);
    }
    pipe_resource_reference(&texture, NULL);
    pipe->delete_sampler_state(pipe, state);
    return 1;
}

static unsigned bind_ordinary_textures(struct pipe_context *pipe, unsigned domain,
    enum joint_geometry_texture_recipe recipe)
{
    if (!recipe)
        return 0;
    if (recipe == JOINT_GEOMETRY_TEXTURE_EXTENTS || recipe == JOINT_GEOMETRY_TEXTURE_VOLUME_EXTENT)
        return bind_ordinary_texture_extent(pipe, domain, recipe == JOINT_GEOMETRY_TEXTURE_VOLUME_EXTENT);
    const bool buffer = recipe == JOINT_GEOMETRY_TEXTURE_BUFFER;
    const bool multisample = recipe == JOINT_GEOMETRY_TEXTURE_MULTISAMPLE;
    const bool sampler_array = recipe == JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT;
    const bool layered = recipe == JOINT_GEOMETRY_TEXTURE_LAYERED;
    const bool gather = recipe == JOINT_GEOMETRY_TEXTURE_GATHER;
    const bool compressed = recipe == JOINT_GEOMETRY_TEXTURE_COMPRESSED;
    const bool volume = recipe == JOINT_GEOMETRY_TEXTURE_VOLUME;
    const bool shadow_gather = recipe == JOINT_GEOMETRY_TEXTURE_SHADOW_GATHER;
    const bool shadow = shadow_gather || recipe == JOINT_GEOMETRY_TEXTURE_PROJECTIVE_SHADOW;
    const bool border = recipe == JOINT_GEOMETRY_TEXTURE_BORDER;
    const bool shared_exponent_border = border && domain == 0;
    const bool integer_border = border && domain == 1;
    const bool stencil = layered && domain == 1;
    const bool cube = (layered && !stencil) || (shadow_gather && domain == 2);
    const bool shadow_array = shadow_gather && domain == 1;
    assert(buffer || multisample || sampler_array || layered || gather || border || shadow || compressed || volume);
    const unsigned count = sampler_array ? 16 : 1;
    const unsigned samples = multisample ? (domain == 2 ? 4 : 2) : 1;
    const bool multisample_array = multisample && domain != 0;
    const bool linear = sampler_array || gather || shadow || (border && domain == 2);
    const bool repeat = gather || (shadow && !cube);
    struct pipe_sampler_state sampler = {
        .wrap_s = border ? PIPE_TEX_WRAP_CLAMP_TO_BORDER : repeat ? PIPE_TEX_WRAP_REPEAT : PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .wrap_t = repeat ? PIPE_TEX_WRAP_REPEAT : PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .wrap_r = volume ? PIPE_TEX_WRAP_MIRROR_REPEAT : PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .min_img_filter = linear ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST,
        .mag_img_filter = linear ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST,
        .min_mip_filter = layered || compressed || volume ? PIPE_TEX_MIPFILTER_NEAREST : PIPE_TEX_MIPFILTER_NONE,
        .max_lod = sampler_array ? 4.0f : compressed || volume ? 1.0f : 0, .seamless_cube_map = cube,
        .compare_mode = shadow ? PIPE_TEX_COMPARE_R_TO_TEXTURE : PIPE_TEX_COMPARE_NONE,
        .compare_func = PIPE_FUNC_LESS,
        .border_color_is_integer = integer_border,
    };
    const bool has_sampler = sampler_array || layered || gather || border || shadow || compressed || volume;
    const unsigned color_format = integer_border ? PIPE_FORMAT_R8G8B8A8_UINT :
        shared_exponent_border ? PIPE_FORMAT_R9G9B9E5_FLOAT : PIPE_FORMAT_R8G8B8A8_UNORM;
    for (unsigned stage = 0; stage < ARRAY_SIZE(pipe_stages); ++stage) {
        const unsigned format = compressed ? compressed_stage_format(stage) :
            shadow ? PIPE_FORMAT_Z16_UNORM : stencil ? PIPE_FORMAT_S8_UINT : color_format;
        if (border) {
            const bool control = stages[stage] == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS;
            if (integer_border)
                sampler.border_color = (union pipe_color_union){.ui = {
                    control ? 1 : 16 + stages[stage], 300 + stages[stage], 130 + stages[stage], 0xabc}};
            else if (shared_exponent_border)
                sampler.border_color = (union pipe_color_union){.f = {control ? 1.0f : 65536.0f, -0.0f, 0.37f, 0.25f}};
            else
                sampler.border_color = (union pipe_color_union){.f = {control ? 1.0f : 0.25f, 0.5f, 0.75f, 1.0f}};
        }
        void *state = has_sampler ? pipe->create_sampler_state(pipe, &sampler) : NULL;
        assert(!has_sampler || state);
        struct pipe_sampler_view *views[16] = {0};
        for (unsigned slot = 0; slot < count; ++slot) {
            const unsigned target = buffer ? PIPE_BUFFER : volume ? PIPE_TEXTURE_3D : cube ? PIPE_TEXTURE_CUBE_ARRAY :
                stencil || multisample_array || shadow_array ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
            const unsigned width = volume ? 9 : compressed ? 17 :
                buffer ? 72 : multisample ? 3 : gather || shadow ? 4 : border || slot ? 1 : 2;
            const unsigned height = volume ? 9 : compressed ? 13 : gather || shadow ? 4 :
                multisample || layered ? 2 : 1;
            const struct pipe_resource templ = {.target = target, .format = format,
                .width0 = width, .height0 = height, .depth0 = volume ? 5 : 1,
                .array_size = cube ? 18 : stencil || multisample_array || shadow_array ? 3 : 1,
                .last_level = layered || compressed || volume,
                .nr_samples = samples, .nr_storage_samples = samples, .bind = PIPE_BIND_SAMPLER_VIEW};
            assert(pipe->screen->is_format_supported(pipe->screen, format, target, samples, samples, templ.bind));
            if (multisample)
                assert(!pipe->screen->is_format_supported(pipe->screen, format, target, samples, 1, templ.bind));
            struct pipe_resource *texture = pipe->screen->resource_create(pipe->screen, &templ);
            assert(texture);
            struct pipe_sampler_view view_template = {.format = format, .target = target,
                .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y,
                .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W};
            const unsigned handle = handle_of(texture);
            uint32_t *words = (uint32_t *)bos[handle].data;
            if (compressed) {
                memset(words, 0xa5, bos[handle].size);
                view_template.u.tex.last_level = 1;
                upload_compressed_texture(pipe, texture, stage);
            } else if (volume) {
                memset(words, 0xa5, bos[handle].size);
                view_template.u.tex.last_level = 1;
                upload_volume_texture(pipe, texture, stages[stage]);
            } else if (buffer) {
                view_template.u.buf.offset = 64;
                view_template.u.buf.size = 8;
                words[16] = 0xff000000;
                words[17] = texture_colors[stages[stage]];
            } else if (multisample) {
                memset(words, 0xa5, bos[handle].size);
                const struct opengpu_image_level *level = &opengpu_resource(texture)->image.level[0];
                const unsigned row_words = level->row_pitch / 4;
                const unsigned sample_words = level->plane_pitch / (4 * samples);
                view_template.u.tex.first_layer = multisample_array ? 1 : 0;
                view_template.u.tex.last_layer = multisample_array ? 2 : 0;
                fill_multisample_texels(words + view_template.u.tex.first_layer * level->plane_pitch / 4,
                    stages[stage], (multisample_array ? 2 : 1) * samples, row_words, sample_words);
                struct pipe_sampler_view invalid = view_template;
                invalid.u.tex.last_layer = templ.array_size;
                assert(!pipe->create_sampler_view(pipe, texture, &invalid));
            } else if (layered) {
                view_template.u.tex.last_level = 1;
                view_template.u.tex.first_layer = cube ? 6 : 1;
                view_template.u.tex.last_layer = cube ? 17 : 2;
                memset(words, 0xa5, bos[handle].size);
                const struct opengpu_image_level *level = opengpu_resource(texture)->image.level;
                uint8_t *bytes = (uint8_t *)words;
                fill_layered_texels(bytes + view_template.u.tex.first_layer * level[0].plane_pitch,
                    stages[stage], domain, level[0].row_pitch, level[0].plane_pitch);
                for (unsigned i = view_template.u.tex.first_layer; i <= view_template.u.tex.last_layer; ++i) {
                    uint8_t *texel = bytes + level[1].offset + i * level[1].plane_pitch;
                    *texel = 128 + i + stages[stage];
                    if (cube) {
                        texel[1] = 16 + i;
                        texel[2] = 32 + stages[stage];
                        texel[3] = 255;
                    }
                }
                struct pipe_sampler_view invalid = view_template;
                invalid.u.tex.last_level = 2;
                assert(!pipe->create_sampler_view(pipe, texture, &invalid));
                if (cube) {
                    invalid = view_template;
                    --invalid.u.tex.first_layer;
                    assert(!pipe->create_sampler_view(pipe, texture, &invalid));
                }
            } else if (shadow) {
                const struct opengpu_image_level *level = &opengpu_resource(texture)->image.level[0];
                view_template.u.tex.first_layer = cube ? 6 : shadow_array ? 1 : 0;
                view_template.u.tex.last_layer = templ.array_size - 1;
                const unsigned planes = templ.array_size - view_template.u.tex.first_layer;
                memset(words, 0xa5, bos[handle].size);
                fill_shadow_gather_texels((uint16_t *)((uint8_t *)words +
                    view_template.u.tex.first_layer * level->plane_pitch), stages[stage], planes,
                    level->row_pitch / sizeof(uint16_t), level->plane_pitch / sizeof(uint16_t));
            } else if (gather) {
                const unsigned pitch = pipe_opengpu_resource_pitch(opengpu_resource(texture)->gpu);
                fill_gather_texels(words, stages[stage], domain, pitch / sizeof(*words));
            } else if (border) {
                // RGB9_E5 stores (0.25, 0.5, 0.75) with exponent 15.
                words[0] = shared_exponent_border ? 0x7e020080u : texture_colors[stages[stage]];
            } else {
                words[0] = slot == 0 ? first_array_colors[stages[stage]] :
                    slot == count - 1 ? texture_colors[stages[stage]] : 0xff000000;
                if (slot == 0)
                    words[1] = words[0];
            }
            views[slot] = pipe->create_sampler_view(pipe, texture, &view_template);
            assert(views[slot]);
            pipe_resource_reference(&texture, NULL);
        }
        void *samplers[16];
        for (unsigned slot = 0; slot < count; ++slot)
            samplers[slot] = state;
        pipe->bind_sampler_states(pipe, pipe_stages[stage], 0, count, samplers);
        pipe->set_sampler_views(pipe, pipe_stages[stage], 0, count, 0, true, views);
        if (state)
            pipe->delete_sampler_state(pipe, state);
    }
    return count;
}

static void unbind_ordinary_textures(struct pipe_context *pipe, unsigned count)
{
    for (unsigned stage = 0; count && stage < ARRAY_SIZE(pipe_stages); ++stage) {
        pipe->set_sampler_views(pipe, pipe_stages[stage], 0, 0, count, false, NULL);
        pipe->bind_sampler_states(pipe, pipe_stages[stage], 0, count, NULL);
    }
}

static unsigned joint_fragment_variant(struct pipe_context *pipe, unsigned abi, unsigned interpolation)
{
    struct opengpu_native_five_source *source = opengpu_native_five_context_source(pipe);
    struct opengpu_native_five_description shader;
    assert(source && !opengpu_native_five_source_describe(source, &shader));
    assert(shader.fragment.metadata.abi_version == abi &&
        !(shader.fragment.metadata.static_inputs & OPENGPU_FRAGMENT_V3_SAMPLE_INPUTS) &&
        shader.fragment.interpolation_version == interpolation);
    opengpu_native_five_source_destroy(source);
    return shader.code[4].handle;
}

static void submit_ordinary_draw(struct pipe_context *pipe, const char *sources, const char *directory,
                                 unsigned context, unsigned domain, bool cpu_preflight, bool attribute_capacity,
                                 enum patch_recipe patch, const struct feedback_link_case *feedback,
                                 bool feedback_append, enum joint_geometry_texture_recipe texture_recipe,
                                 bool indexed_blend, bool advanced_blend, bool varying_capacity,
                                 bool sample_inputs, bool minimum_samples, bool ordinary_gs_draw)
{
    const bool instanced_patches = getenv("OPENGPU_TEST_INSTANCED_PATCHES") != NULL;
    const unsigned advanced_mode = advanced_blend ? selected_advanced_blend_mode() : BLEND_NONE;
    const bool advanced_srgb = advanced_blend && getenv("OPENGPU_TEST_ADVANCED_BLEND_SRGB");
    const bool blend_barrier = advanced_blend && getenv("OPENGPU_TEST_ADVANCED_BLEND_BARRIER");
    const char *dither = getenv("OPENGPU_TEST_JOINT_DITHER");
    if (dither) {
        assert((!strcmp(dither, "on") || !strcmp(dither, "off")) && advanced_mode == BLEND_MULTIPLY);
        assert(!advanced_srgb && !blend_barrier && sample_inputs);
        assert(pipe->screen->get_param(pipe->screen, PIPE_CAP_DITHERING));
    }
    const bool polygon_offset = getenv("OPENGPU_TEST_POLYGON_OFFSET") != NULL;
    assert(!polygon_offset || (domain == 1 && texture_recipe == JOINT_GEOMETRY_TEXTURE_GATHER &&
        !getenv("OPENGPU_TEST_WIDE_RASTER_SHAPE")));
    /* The ordinary GS draw flips only the Gallium primitive mode; the
     * captured submission is identical to the PATCHES draw. */
    assert(!ordinary_gs_draw || !feedback);
    const unsigned attributes = attribute_capacity ? WIDE_ATTRIBUTES : instanced_patches ? 2 : 1;
    const unsigned input_vertices = patch == PATCH_DEFAULT ? 2 : PATCH_CONTROL_POINTS;
    const char *level_option = getenv("OPENGPU_TEST_TESS_LEVEL_INDEX");
    int level_index = -1;
    if (level_option) {
        assert(patch != PATCH_DEFAULT && !feedback && level_option[0] >= '0' && level_option[0] <= '3' &&
            !level_option[1]);
        level_index = level_option[0] - '0';
        assert((unsigned)level_index < domain + 2);
    }
    void *shaders[5];
    struct opengpu_native_five_source *source =
        compile_sources(pipe, sources, domain, input_vertices, MUTATE_NONE, false, level_index,
                        shaders, feedback, texture_recipe, NULL);
    struct opengpu_native_five_description shader;
    assert(!opengpu_native_five_source_describe(source, &shader) &&
        shader.fragment.metadata.abi_version == (sample_inputs ? 7u : 10u) &&
        shader.fragment.metadata.requires_sample_owner == sample_inputs);
    assert(shader.fragment.interpolation_version == (sample_inputs ?
        OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION : 0));
    assert(shader.advanced_blend_modes == (advanced_mode ? 1u << advanced_mode : 0));
    assert(shader.fragment.metadata.writes_sample_mask &&
        shader.vertex_layout.attributes == attributes);
    if (varying_capacity) {
        const uint64_t expected_varyings = UINT64_C(0xf0ffffffffffffff);
        struct pipe_screen *screen = pipe->screen;
        assert(shader.geometry.layout.output_components == 64 && !shader.geometry.layout.builtin_output_mask);
        assert(shader.fragment.metadata.varying_slots == 16 &&
            shader.fragment.metadata.varying_mask == expected_varyings &&
            shader.fragment.metadata.flat_mask == expected_varyings &&
            shader.fragment.metadata.output_color_mask == 15);
        assert(screen->get_param(screen, PIPE_CAP_MAX_VERTEX_BUFFERS) == WIDE_ATTRIBUTES);
        for (enum pipe_shader_type stage = PIPE_SHADER_TESS_CTRL; stage <= PIPE_SHADER_GEOMETRY; ++stage) {
            assert(screen->get_shader_param(screen, stage, PIPE_SHADER_CAP_MAX_INPUTS) == 16);
            assert(screen->get_shader_param(screen, stage, PIPE_SHADER_CAP_MAX_OUTPUTS) == 16);
            assert(screen->get_shader_param(screen, stage, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) == 16);
            assert(screen->get_shader_param(screen, stage, PIPE_SHADER_CAP_MAX_CONST_BUFFERS) == 13);
        }
    }
    check_patch_layout(&shader, domain, patch, input_vertices);
    opengpu_native_five_source_destroy(source);
    unsigned sampler_views = bind_ordinary_textures(pipe, domain, texture_recipe);

    struct pipe_screen *screen = pipe->screen;
    const struct pipe_resource image_templ = {.target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_R32G32B32A32_UINT,
        .width0 = WIDTH, .height0 = HEIGHT, .depth0 = 1, .array_size = 1, .nr_samples = 4,
        .nr_storage_samples = 4, .bind = PIPE_BIND_RENDER_TARGET};
    assert(screen->is_format_supported(screen, image_templ.format, image_templ.target, 4, 4, image_templ.bind));
    assert(!screen->is_format_supported(screen, image_templ.format, image_templ.target, 4, 2, image_templ.bind));
    assert(!screen->is_format_supported(screen, image_templ.format, image_templ.target, 4, 4,
        image_templ.bind | PIPE_BIND_SAMPLER_VIEW));
    struct pipe_resource mipmapped = image_templ;
    mipmapped.last_level = 1;
    assert(!screen->resource_create(screen, &mipmapped));
    const enum pipe_format blended_formats[] = {PIPE_FORMAT_R32G32B32A32_FLOAT, PIPE_FORMAT_R8G8B8A8_SRGB,
        PIPE_FORMAT_R32G32B32A32_UINT, signed_indexed_blend ? PIPE_FORMAT_R32G32B32A32_SINT : PIPE_FORMAT_R32G32B32A32_UINT};
    const bool attachmentless = attachmentless_patch_sample_mode >= 0;
    struct pipe_framebuffer_state framebuffers[2];
    const unsigned framebuffer_count = ordinary_read_recovery ? 2 : 1;
    char filename[4096];
    path(filename, directory, "original-inputs.json");
    FILE *layout = fopen(filename, "wx");
    assert(layout);
    /* The advanced blend probe rejects a mismatched first draw generation. */
    const unsigned pass = advanced_blend ? 2 : 1;
    fprintf(layout, "{\"context\":%u,\"cpuPreflight\":%s,\"galliumInputs\":true,\"ordinaryDraw\":true,",
        context, cpu_preflight ? "true" : "false");
    if (blend_barrier)
        fputs("\"framebufferBarrier\":true,", layout);
    if (ordinary_read_recovery)
        fprintf(layout, "\"%sRead%sRecovery\":true,",
            ordinary_precision_recovery ? "precision" : ordinary_volume_recovery ? "volume" : "compressed",
            ordinary_cancel_read ? "Cancel" : "Fault");
    fputs("\"records\":[", layout);
    for (unsigned record = 0; record < framebuffer_count; ++record) {
        struct pipe_framebuffer_state *framebuffer = &framebuffers[record];
        *framebuffer = (struct pipe_framebuffer_state){.width = WIDTH, .height = HEIGHT,
            .samples = attachmentless ? 1u << attachmentless_patch_sample_mode : image_templ.nr_samples,
            .nr_cbufs = attachmentless ? 0 : advanced_blend ? 1 : 4};
        fprintf(layout, "%s{\"record\":%u,\"domain\":%u,\"pass\":%u,\"generation\":%u,\"images\":[",
            record ? "," : "", record, domain, pass + record, pass + record);
        for (unsigned i = 0; i < framebuffer->nr_cbufs; ++i) {
            struct pipe_resource target = image_templ;
            if (dither)
                target.format = PIPE_FORMAT_R8G8B8A8_UNORM;
            else if (advanced_blend)
                target.format = advanced_srgb ? PIPE_FORMAT_R8G8B8A8_SRGB : PIPE_FORMAT_R32G32B32A32_FLOAT;
            else if (indexed_blend)
                target.format = blended_formats[i];
            const struct pipe_surface surface_templ = {.format = target.format};
            struct pipe_resource *texture = screen->resource_create(screen, &target);
            assert(texture);
            unsigned handle = handle_of(texture);
            memset(bos[handle].data, 0xa5, bos[handle].size);
            framebuffer->cbufs[i] = pipe->create_surface(pipe, texture, &surface_templ);
            assert(framebuffer->cbufs[i]);
            union pipe_color_union color;
            for (unsigned c = 0; c < 4; ++c)
                color.ui[c] = 0x10203040u + 16 * i + c;
            const uint8_t srgb[] = {0, 188, 255, 64};
            const uint8_t advanced_srgb_clear[] = {99, 137, 165, 159};
            const uint8_t advanced_rgba8_clear[] = {27, 59, 95, 159};
            unsigned sample_bytes = sizeof(color);
            const void *expected = &color;
            if (dither) {
                color = (union pipe_color_union){.f = {27.f / 256, 59.f / 256, 95.f / 256, 0.625f}};
                expected = advanced_rgba8_clear;
                sample_bytes = sizeof(advanced_rgba8_clear);
            } else if (advanced_srgb) {
                color = (union pipe_color_union){.f = {0.125f, 0.25f, 0.375f, 0.625f}};
                expected = advanced_srgb_clear;
                sample_bytes = sizeof(advanced_srgb_clear);
            } else if (advanced_blend)
                color = (union pipe_color_union){.f = {0.125f, 0.25f, 0.375f, 0.5f}};
            else if (target.format == PIPE_FORMAT_R32G32B32A32_FLOAT)
                color = (union pipe_color_union){.f = {0.125f, -0.25f, 0.5f, 0.375f}};
            else if (target.format == PIPE_FORMAT_R8G8B8A8_SRGB) {
                color = (union pipe_color_union){.f = {0.0f, 0.5f, 1.0f, 0.25f}};
                expected = srgb;
                sample_bytes = sizeof(srgb);
            }
            pipe->clear_render_target(pipe, framebuffer->cbufs[i], &color, 0, 0, WIDTH, HEIGHT, false);
            const unsigned image_bytes = WIDTH * HEIGHT * target.nr_samples * sample_bytes;
            for (unsigned byte = 0; byte < image_bytes; byte += sample_bytes)
                assert(!memcmp(bos[handle].data + byte, expected, sample_bytes));
            for (size_t byte = image_bytes; byte < bos[handle].size; ++byte)
                assert(((const uint8_t *)bos[handle].data)[byte] == 0xa5);
            write_image(layout, i, texture, 0, image_bytes);
            pipe_resource_reference(&texture, NULL);
        }
        fputc(']', layout);
        if (polygon_offset) {
            struct pipe_resource depth_templ = image_templ;
            depth_templ.format = PIPE_FORMAT_Z24_UNORM_S8_UINT;
            depth_templ.bind = PIPE_BIND_DEPTH_STENCIL;
            assert(screen->is_format_supported(screen, depth_templ.format, depth_templ.target, 4, 4, depth_templ.bind));
            assert(!screen->is_format_supported(screen, depth_templ.format, depth_templ.target, 4, 2, depth_templ.bind));
            struct pipe_resource *depth = screen->resource_create(screen, &depth_templ);
            const struct pipe_surface depth_surface = {.format = depth_templ.format};
            assert(depth);
            const unsigned handle = handle_of(depth);
            memset(bos[handle].data, 0xa5, bos[handle].size);
            framebuffer->zsbuf = pipe->create_surface(pipe, depth, &depth_surface);
            assert(framebuffer->zsbuf);
            fputs(",\"depth\":", layout);
            write_image(layout, 0, depth, 0, HEIGHT * 64);
            pipe_resource_reference(&depth, NULL);
        }
        fputc('}', layout);
    }
    if (blend_barrier) {
        fprintf(layout, ",{\"record\":1,\"domain\":%u,\"pass\":%u,\"generation\":%u,\"images\":[",
            domain, pass + 1, pass + 1);
        write_image(layout, 0, framebuffers[0].cbufs[0]->texture, 0, WIDTH * HEIGHT * 4 * (advanced_srgb ? 4 : 16));
        fputs("]}", layout);
    }
    fputs("]}\n", layout);
    assert(!fclose(layout));
    pipe->set_framebuffer_state(pipe, &framebuffers[0]);
    void *depth_state = NULL;
    if (polygon_offset) {
        pipe->clear(pipe, PIPE_CLEAR_STENCIL, NULL, NULL, 0, 0x6b);
        pipe->clear(pipe, PIPE_CLEAR_DEPTH, NULL, NULL, 0.421875, 0);
        const struct pipe_depth_stencil_alpha_state dsa = {
            .depth_enabled = 1, .depth_func = PIPE_FUNC_LESS, .depth_writemask = 1,
        };
        depth_state = pipe->create_depth_stencil_alpha_state(pipe, &dsa);
        assert(depth_state);
        pipe->bind_depth_stencil_alpha_state(pipe, depth_state);
    }

    struct pipe_blend_state blend = {.rt = {{.colormask = PIPE_MASK_RGBA}}};
    blend.dither = dither && !strcmp(dither, "on");
    blend.alpha_to_coverage = getenv("OPENGPU_TEST_JOINT_ALPHA_TO_COVERAGE") != NULL;
    if (advanced_blend)
        blend.advanced_blend_func = advanced_mode;
    if (indexed_blend) {
        blend = (struct pipe_blend_state){.independent_blend_enable = 1, .rt = {
            {.blend_enable = 1, .rgb_func = PIPE_BLEND_REVERSE_SUBTRACT, .alpha_func = PIPE_BLEND_ADD,
             .rgb_src_factor = PIPE_BLENDFACTOR_CONST_COLOR, .rgb_dst_factor = PIPE_BLENDFACTOR_ONE,
             .alpha_src_factor = PIPE_BLENDFACTOR_ONE, .alpha_dst_factor = PIPE_BLENDFACTOR_ZERO,
             .colormask = PIPE_MASK_R | PIPE_MASK_B | PIPE_MASK_A},
            {.blend_enable = 1, .rgb_func = PIPE_BLEND_ADD, .alpha_func = PIPE_BLEND_MAX,
             .rgb_src_factor = PIPE_BLENDFACTOR_SRC_ALPHA, .rgb_dst_factor = PIPE_BLENDFACTOR_INV_SRC_ALPHA,
             .alpha_src_factor = PIPE_BLENDFACTOR_ONE, .alpha_dst_factor = PIPE_BLENDFACTOR_ONE,
             .colormask = PIPE_MASK_G | PIPE_MASK_B | PIPE_MASK_A},
            {.blend_enable = 1, .rgb_func = PIPE_BLEND_ADD, .alpha_func = PIPE_BLEND_ADD,
             .rgb_src_factor = PIPE_BLENDFACTOR_ZERO, .rgb_dst_factor = PIPE_BLENDFACTOR_ONE,
             .alpha_src_factor = PIPE_BLENDFACTOR_ZERO, .alpha_dst_factor = PIPE_BLENDFACTOR_ONE,
             .colormask = PIPE_MASK_R | PIPE_MASK_G},
            {.colormask = PIPE_MASK_B | PIPE_MASK_A},
        }};
        pipe->set_blend_color(pipe, &indexed_blend_color);
    }
    void *blend_state = pipe->create_blend_state(pipe, &blend);
    assert(blend_state);
    pipe->bind_blend_state(pipe, blend_state);
    const char *wide_shape = getenv("OPENGPU_TEST_WIDE_RASTER_SHAPE");
    const bool wide_line = wide_shape && !strcmp(wide_shape, "line");
    const bool wide_point = wide_shape && !strcmp(wide_shape, "point");
    assert(!wide_shape || ((wide_line || wide_point) && texture_recipe == JOINT_GEOMETRY_TEXTURE_GATHER));
    const struct pipe_rasterizer_state rast = {.front_ccw = !wide_shape,
        .cull_face = wide_shape ? PIPE_FACE_FRONT : PIPE_FACE_NONE, .half_pixel_center = 1, .scissor = 1,
        .multisample = 1, .depth_clip_near = 1, .depth_clip_far = 1,
        .line_width = wide_line ? 3 : wide_point ? 7 : 1, .point_size = wide_point ? 3 : 1,
        .offset_tri = polygon_offset, .offset_scale = polygon_offset ? 0.5f : 0,
        .offset_units = polygon_offset ? -262144.0f : 0};
    void *rast_state = pipe->create_rasterizer_state(pipe, &rast);
    assert(rast_state);
    pipe->bind_rasterizer_state(pipe, rast_state);
    void *per_sample_rast = NULL;
    if (minimum_samples) {
        assert(pipe->set_min_samples && joint_fragment_variant(pipe, 10, 0) == shader.code[4].handle);
        pipe->set_min_samples(pipe, 2);
        const unsigned center = joint_fragment_variant(pipe, 7, OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION);
        assert(center != shader.code[4].handle);

        struct pipe_rasterizer_state per_sample = rast;
        per_sample.force_persample_interp = 1;
        per_sample_rast = pipe->create_rasterizer_state(pipe, &per_sample);
        assert(per_sample_rast);
        pipe->bind_rasterizer_state(pipe, per_sample_rast);
        ordinary_minimum_sample_fragment = joint_fragment_variant(pipe, 7, 0);
        assert(ordinary_minimum_sample_fragment != center && ordinary_minimum_sample_fragment != shader.code[4].handle);

        pipe->bind_rasterizer_state(pipe, rast_state);
        pipe->set_min_samples(pipe, 1);
        assert(joint_fragment_variant(pipe, 10, 0) == shader.code[4].handle);
        pipe->set_min_samples(pipe, 4);
        assert(joint_fragment_variant(pipe, 7, OPENGPU_NATIVE_SAMPLE_TRANSPORT_INTERPOLATION_PROGRAM_VERSION) == center);
        pipe->bind_rasterizer_state(pipe, per_sample_rast);
        assert(joint_fragment_variant(pipe, 7, 0) == ordinary_minimum_sample_fragment);
        source = opengpu_native_five_context_source(pipe);
        assert(source && !opengpu_native_five_source_describe(source, &shader) &&
            shader.code[4].handle == ordinary_minimum_sample_fragment);
        opengpu_native_five_source_destroy(source);
    }
    write_code(&shader, 0, directory);
    const struct pipe_viewport_state viewport = {
        .scale = {WIDTH / 2.0f, HEIGHT / 2.0f, 0.25f},
        .translate = {WIDTH / 2.0f, HEIGHT / 2.0f, 0.5f},
    };
    pipe->set_viewport_states(pipe, 0, 1, &viewport);
    const char *coordinate_scissor = getenv("OPENGPU_TEST_FULL_COORDINATE_SCISSOR");
    const bool full_scissor = coordinate_scissor && !strcmp(coordinate_scissor, "1");
    assert(!full_scissor || domain == 1 || domain == 2);
    const struct pipe_scissor_state scissor = full_scissor
        ? (struct pipe_scissor_state){.minx = 0, .miny = 0, .maxx = WIDTH, .maxy = HEIGHT}
        : (struct pipe_scissor_state){.minx = 1, .miny = 1, .maxx = 3, .maxy = 3};
    pipe->set_scissor_states(pipe, 0, 1, &scissor);

    struct opengpu_native_joint_view vertices, indices;
    const char *index_size_option = getenv("OPENGPU_TEST_PATCH_INDEX_BYTES");
    unsigned index_size = 1;
    if (index_size_option) {
        assert(!strcmp(index_size_option, "0") || !strcmp(index_size_option, "2") || !strcmp(index_size_option, "4"));
        index_size = (unsigned)(index_size_option[0] - '0');
    }
    const bool two_patches = getenv("OPENGPU_TEST_ORDINARY_TWO_PATCHES") != NULL;
    assert(!two_patches || (patch != PATCH_DEFAULT && index_size == 1 &&
        !feedback && !attribute_capacity && !full_scissor));
    assert(!instanced_patches || two_patches);
    assert(index_size || (patch != PATCH_DEFAULT && !feedback));
    make_patch_inputs(screen, input_vertices, true, index_size, two_patches, &vertices, &indices);
    const struct pipe_vertex_buffer vb = {.stride = 16, .buffer_offset = vertices.offset,
                                          .buffer.resource = vertices.resource};
    struct opengpu_native_joint_view extra = {0};
    if (attribute_capacity)
        extra = extra_vertex_attributes(screen, input_vertices, index_size);
    pipe->set_vertex_buffers(pipe, 15, 1, 0, false, &vb);
    void *elements;
    if (instanced_patches) {
        extra = view(screen, 9 * 16, 64);
        const float offsets[][4] = {{0, 0, 0, 0}, {0, 0.5f, 0, 0}};
        memcpy((char *)map_view(&extra) + 7 * 16, offsets, sizeof(offsets));
        const struct pipe_vertex_buffer instance_buffer = {
            .stride = 16, .buffer_offset = extra.offset, .buffer.resource = extra.resource,
        };
        const struct pipe_vertex_element attributes[] = {
            {.vertex_buffer_index = 15, .src_format = PIPE_FORMAT_R32G32B32A32_FLOAT},
            {.vertex_buffer_index = 14, .src_format = PIPE_FORMAT_R32G32B32A32_FLOAT, .instance_divisor = 2},
        };
        pipe->set_vertex_buffers(pipe, 14, 1, 0, false, &instance_buffer);
        elements = pipe->create_vertex_elements_state(pipe, ARRAY_SIZE(attributes), attributes);
        assert(elements);
        pipe->bind_vertex_elements_state(pipe, elements);
    } else {
        elements = bind_draw_attributes(pipe, attribute_capacity ? &extra : NULL, 0, varying_capacity);
    }
    struct pipe_resource *transferred_index = NULL;
    pipe_resource_reference(&transferred_index, indices.resource);
    const struct pipe_draw_info info = {.mode = ordinary_gs_draw ? PIPE_PRIM_TRIANGLES : PIPE_PRIM_PATCHES,
        .index_size = index_size,
        .primitive_restart = index_size != 0, .restart_index = index_size ? 255 : 0, .index.resource = transferred_index,
        .start_instance = 7, .instance_count = instanced_patches ? 3 : 1, .take_index_buffer_ownership = index_size != 0};
    const struct pipe_draw_start_count_bias draw = {
        .start = index_size ? indices.offset / index_size + 1 : PATCH_ARRAY_FIRST_VERTEX,
        .count = input_vertices * (two_patches ? 2 : 1) + !index_size, .index_bias = index_size ? -1 : 0,
    };
    if (feedback) {
        if (cpu_preflight)
            feedback_capture_draw(pipe, &info, &draw, shaders[4], rast_state, &framebuffers[0], &image_templ, &shader);
        else
            feedback_capture_live(pipe, &info, &draw, &shader, directory, domain, feedback_append);
    } else {
        ordinary_session = directory;
        ordinary_preflight = cpu_preflight;
        ordinary_indexed_blend = indexed_blend;
        ordinary_advanced_blend = advanced_mode;
        ordinary_blend_barrier = blend_barrier;
        native_sync_wait = ordinary_wait;
        if (advanced_blend) {
            struct pipe_blend_state mismatched = blend;
            mismatched.advanced_blend_func = advanced_mode == BLEND_MULTIPLY ? BLEND_SCREEN : BLEND_MULTIPLY;
            void *unqualified = pipe->create_blend_state(pipe, &mismatched);
            assert(unqualified && pipe->texture_barrier);
            pipe->bind_blend_state(pipe, unqualified);
            struct pipe_draw_info rejected = info;
            rejected.take_index_buffer_ownership = false;
            pipe->draw_vbo(pipe, &rejected, 0, NULL, &draw, 1);
            assert(!ordinary_syncobj && !ordinary_waits);
            pipe->bind_blend_state(pipe, blend_state);
            pipe->delete_blend_state(pipe, unqualified);
        }
        pipe->draw_vbo(pipe, &info, 0, NULL, &draw, 1);
        assert(ordinary_syncobj && ordinary_waits == 1 && (!index_size || indices.resource->reference.count == 1));
        const unsigned first_syncobj = ordinary_syncobj;
        if (blend_barrier) {
            assert(native_kernel_syncobj_status(session, first_syncobj) == 0);
            pipe->texture_barrier(pipe, 0);
            assert(ordinary_waits == 1 && native_kernel_syncobj_status(session, first_syncobj) == 0);
        }
        if (advanced_blend)
            pipe->texture_barrier(pipe, PIPE_TEXTURE_BARRIER_FRAMEBUFFER);
        if (blend_barrier && !cpu_preflight) {
            assert(ordinary_waits == 2 && native_kernel_syncobj_status(session, first_syncobj) == 1);
            ordinary_draw_index = 1;
            ordinary_syncobj = 0;
            struct pipe_draw_info second = info;
            second.take_index_buffer_ownership = false;
            pipe->draw_vbo(pipe, &second, 0, NULL, &draw, 1);
            assert(ordinary_syncobj && ordinary_syncobj != first_syncobj && ordinary_waits == 3 &&
                native_kernel_syncobj_status(session, ordinary_syncobj) == 1);
        }
        struct pipe_fence_handle *fence = NULL;
        pipe->flush(pipe, &fence, 0);
        assert(fence);
        if (cpu_preflight) {
            assert(!screen->fence_finish(screen, pipe, fence, 0) && errno == ETIME);
            struct pipe_transfer *transfer = NULL;
            const struct pipe_box box = {.width = 1, .height = 1, .depth = 1};
            assert(!pipe->buffer_map(pipe, index_size ? indices.resource : vertices.resource, 0, PIPE_MAP_READ, &box, &transfer));
            assert(!transfer && errno == ETIME && ordinary_waits == 3u + advanced_blend &&
                native_kernel_syncobj_status(session, ordinary_syncobj) == 0);
            if (texture_recipe == JOINT_GEOMETRY_TEXTURE_COMPRESSED)
                joint_geometry_live_check_compressed_preflight(session, compressed_views, ARRAY_SIZE(compressed_views));
            screen->fence_reference(screen, &fence, NULL);
            unbind_ordinary_textures(pipe, sampler_views);
            sampler_views = 0;
            joint_geometry_live_export(session, directory);
            joint_geometry_live_run(session, 1, true, ordinary_compressed_fault
                ? JOINT_GEOMETRY_LIVE_MESA_COMPRESSED_READ_FAULT : JOINT_GEOMETRY_LIVE_NORMAL, false);
        }
        assert(screen->fence_finish(screen, pipe, fence, 0));
        if (ordinary_compressed_fault || ordinary_read_recovery) {
            const int fd = pipe_opengpu_screen_fd(opengpu_screen_gpu(screen));
            assert(opengpu_sync_wait_success(fd, ordinary_syncobj, 0) == -1 && errno == EIO);
        }
        screen->fence_reference(screen, &fence, NULL);
        if (blend_barrier)
            joint_geometry_live_finish(session, 2);
        else if (ordinary_read_recovery) {
            const unsigned failed_syncobj = ordinary_syncobj;
            ordinary_syncobj = 0;
            /* The DRM reservation retains the failed writer on the first set of attachments. */
            pipe->set_framebuffer_state(pipe, &framebuffers[1]);
            struct pipe_draw_info repeat = info;
            repeat.take_index_buffer_ownership = false;
            pipe->draw_vbo(pipe, &repeat, 0, NULL, &draw, 1);
            assert(ordinary_syncobj && ordinary_syncobj != failed_syncobj && ordinary_waits == 2 &&
                native_kernel_syncobj_status(session, ordinary_syncobj) == 1);
            pipe->flush(pipe, &fence, 0);
            assert(fence && screen->fence_finish(screen, pipe, fence, 0));
            screen->fence_reference(screen, &fence, NULL);
            joint_geometry_live_finish(session, 2);
        }
    }
    unbind_ordinary_textures(pipe, sampler_views);
    pipe->bind_vertex_elements_state(pipe, NULL);
    pipe->delete_vertex_elements_state(pipe, elements);
    pipe->bind_blend_state(pipe, NULL);
    pipe->delete_blend_state(pipe, blend_state);
    if (depth_state) {
        pipe->bind_depth_stencil_alpha_state(pipe, NULL);
        pipe->delete_depth_stencil_alpha_state(pipe, depth_state);
        pipe_surface_reference(&framebuffers[0].zsbuf, NULL);
    }
    if (per_sample_rast) {
        pipe->set_min_samples(pipe, 1);
        pipe->bind_rasterizer_state(pipe, rast_state);
        pipe->delete_rasterizer_state(pipe, per_sample_rast);
        ordinary_minimum_sample_fragment = 0;
    }
    if (ordinary_followup_sample) {
        pipe->bind_rasterizer_state(pipe, NULL);
        pipe->bind_gs_state(pipe, NULL);
        pipe->bind_tes_state(pipe, NULL);
        pipe->bind_tcs_state(pipe, NULL);
        pipe->bind_fs_state(pipe, NULL);
        pipe->bind_vs_state(pipe, NULL);
    }
    pipe->delete_rasterizer_state(pipe, rast_state);
    void (*destroy[])(struct pipe_context *, void *) = {
        pipe->delete_vs_state, pipe->delete_tcs_state, pipe->delete_tes_state,
        pipe->delete_gs_state, pipe->delete_fs_state,
    };
    for (unsigned i = 0; i < ARRAY_SIZE(destroy); ++i)
        destroy[i](pipe, shaders[i]);
    for (unsigned record = 0; record < framebuffer_count; ++record)
        for (unsigned i = 0; i < framebuffers[record].nr_cbufs; ++i)
            pipe_surface_reference(&framebuffers[record].cbufs[i], NULL);
    pipe_resource_reference(&vertices.resource, NULL);
    pipe_resource_reference(&indices.resource, NULL);
    pipe_resource_reference(&extra.resource, NULL);
    if (!feedback && !ordinary_followup_sample)
        printf("ORDINARY_GALLIUM_JOINT_DRAW_DUT_CLEANUP records=%u\n",
            blend_barrier || ordinary_read_recovery ? 2u : 1u);
}

static struct opengpu_native_joint_catalog_draw capture_draw(struct pipe_context *pipe,
    const struct opengpu_native_joint_view *vertices, const struct opengpu_native_joint_view *indices,
    const struct opengpu_native_joint_view *extra, unsigned input_vertices, unsigned instances, unsigned divisor)
{
    struct pipe_vertex_buffer buffers[] = {
        {.stride = 16, .buffer_offset = vertices->offset + 16, .buffer.resource = vertices->resource},
        {.stride = 16, .buffer_offset = vertices->offset, .buffer.resource = vertices->resource},
    };
    struct pipe_vertex_element elements[WIDE_ATTRIBUTES] = {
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
    const struct pipe_draw_start_count_bias draw = {
        .start = indices->offset + 1, .count = input_vertices, .index_bias = -1,
    };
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
        captured.indices.bytes == input_vertices);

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

    if (extra) {
        pipe->bind_vertex_elements_state(pipe, NULL);
        pipe->delete_vertex_elements_state(pipe, ve);
        ve = bind_draw_attributes(pipe, extra, divisor, false);
    }
    assert(!opengpu_native_joint_capture_draw(pipe, &info, &draw, extra ? WIDE_ATTRIBUTES : 1, &captured));
    assert(captured.attributes[0].binding == 15 && captured.bindings[15].divisor == divisor &&
        captured.bindings[15].view.offset == vertices->offset && captured.bindings[15].view.bytes == vertices->bytes);
    pipe->bind_vertex_elements_state(pipe, NULL);
    pipe->delete_vertex_elements_state(pipe, ve);
    pipe->set_vertex_buffers(pipe, 14, 0, 2, false, NULL);
    return captured;
}

static struct opengpu_native_joint_view make_texture_bindings(struct pipe_screen *screen,
    struct opengpu_native_joint_texture_binding *bindings, unsigned domain, enum joint_geometry_texture_recipe recipe)
{
    const unsigned stages = OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT;
    const unsigned per_stage = OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS / stages;
    const bool stencil = recipe == JOINT_GEOMETRY_TEXTURE_LAYERED && domain == 1;
    const bool cube_array = recipe == JOINT_GEOMETRY_TEXTURE_LAYERED && !stencil;
    const bool buffer = recipe == JOINT_GEOMETRY_TEXTURE_BUFFER;
    const bool multisample = recipe == JOINT_GEOMETRY_TEXTURE_MULTISAMPLE;
    const bool sampler_array = recipe == JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT;
    const unsigned sample_count = domain == 2 ? 4 : 2;
    const unsigned ms_layers = domain == 0 ? 1 : 2;
    const unsigned sample_pitch = 32;
    const unsigned stride = multisample ? ms_layers * sample_count * sample_pitch : cube_array ? 192 : 64;
    struct opengpu_native_joint_view original = view(screen, (stages + 1 + (sampler_array ? stages : 0)) * stride, 64);
    uint32_t *texels = map_view(&original);
    texels[0] = 0xff000000;
    for (unsigned stage = 0; stage < stages; ++stage) {
        uint32_t *selected_texels = texels + (stage + 1) * stride / sizeof(*texels);
        selected_texels[0] = buffer ? texels[0] : texture_colors[stage];
        if (sampler_array) {
            uint32_t *first = selected_texels + stages * stride / sizeof(*texels);
            first[0] = first[1] = first_array_colors[stage];
        }
        if (buffer)
            selected_texels[1] = texture_colors[stage];
        if (recipe == JOINT_GEOMETRY_TEXTURE_GATHER) {
            fill_gather_texels(selected_texels, stage, domain, 4);
        } else if (cube_array || stencil) {
            const unsigned row_pitch = stencil ? 2 : 8;
            fill_layered_texels((uint8_t *)selected_texels, stage, domain, row_pitch, 2 * row_pitch);
        } else if (multisample) {
            /* 3x2 RGBA8 at a 16-byte row pitch and a 32-byte sample pitch. */
            fill_multisample_texels(selected_texels, stage, ms_layers * sample_count, 4, 8);
        }
        for (unsigned slot = 0; slot < per_stage; ++slot) {
            const bool selected = slot == per_stage - 1;
            const bool first_element = sampler_array && slot == 0;
            struct opengpu_native_joint_texture_binding *binding = bindings + stage * per_stage + slot;
            *binding = (struct opengpu_native_joint_texture_binding) {
                .stage = stage, .unit = sampler_array ? 80 + slot : selected ? 95 : slot,
                .texels = {original.resource, original.offset + (selected ? (stage + 1) * stride : 0), 64},
                .view = {.format = OPENGPU_TEXTURE_FORMAT_RGBA8, .width = 1, .height = 1, .depth = 1,
                    .layers = 1, .min_filter = 1, .mag_filter = 1, .level_count = 1,
                    .levels = {{.width = 1, .height = 1, .depth = 1, .layers = 1,
                        .row_pitch = 4, .block_bytes = 4}}},
            };
            if (first_element) {
                binding->texels.offset = original.offset + (stages + stage + 1) * stride;
                binding->texels.bytes = 8;
                binding->view.width = binding->view.levels[0].width = 2;
                binding->view.levels[0].row_pitch = 8;
            }
            if (!selected)
                continue;
            if (buffer) {
                binding->texels.bytes = 2 * sizeof(*texels);
                assert(opengpu_buffer_texture_view_init(&binding->view, 1, OPENGPU_TEXTURE_FORMAT_RGBA8,
                    binding->texels.bytes, 0, binding->texels.bytes));
                binding->view.slot = 0;
            } else if (recipe == JOINT_GEOMETRY_TEXTURE_GATHER) {
                binding->view.width = binding->view.height = 4;
                binding->view.levels[0].width = binding->view.levels[0].height = 4;
                binding->view.levels[0].row_pitch = 16;
            } else if (cube_array || stencil) {
                const unsigned target = stencil ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY :
                    OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY;
                const unsigned texel_bytes = stencil ? 1 : 4;
                binding->texels.bytes = stencil ? 8 : stride;
                binding->view.target = target;
                binding->view.format = stencil ? OPENGPU_TEXTURE_FORMAT_STENCIL_INDEX8 : OPENGPU_TEXTURE_FORMAT_RGBA8;
                binding->view.width = binding->view.height = binding->view.layers = 2;
                binding->view.min_filter = binding->view.mag_filter = 0;
                binding->view.levels[0] = (struct drm_opengpu_compute_texture_level){
                    .width = 2, .height = 2, .depth = 1, .layers = 2, .row_pitch = 2 * texel_bytes,
                    .layer_pitch = 4 * texel_bytes, .block_bytes = texel_bytes,
                };
            } else if (multisample) {
                binding->texels.bytes = stride - sizeof(*texels); /* Ends at the final texel, before row padding. */
                binding->view.target = domain == 0 ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS :
                    OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY;
                binding->view.width = 3;
                binding->view.height = 2;
                binding->view.layers = ms_layers;
                binding->view.levels[0] = (struct drm_opengpu_compute_texture_level){
                    .width = 3, .height = 2, .depth = 1, .layers = ms_layers, .row_pitch = 16,
                    .layer_pitch = domain != 0 ? sample_pitch * sample_count : 0,
                    .block_bytes = 4, .samples = sample_count, .sample_pitch = sample_pitch,
                };
            } else if (recipe == JOINT_GEOMETRY_TEXTURE_BORDER) {
                const bool control = stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_TCS;
                binding->texels.bytes = sizeof(*texels);
                binding->view.format = domain == 1 ? OPENGPU_TEXTURE_FORMAT_RGBA8UI : OPENGPU_TEXTURE_FORMAT_RGBA8;
                binding->view.min_filter = binding->view.mag_filter = domain == 2;
                binding->view.wrap_s = OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER;
                binding->view.wrap_t = OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_EDGE;
                binding->has_border_color = true;
                const uint32_t border_float[] = {control ? 0x3f800000 : 0x3e800000, 0x3f000000, 0x3f400000, 0x3f800000};
                const uint32_t border_int[] = {control ? 1 : 16 + stage, 300 + stage, 130 + stage, 0xabc};
                memcpy(binding->border_float, border_float, sizeof(border_float));
                memcpy(binding->border_int, border_int, sizeof(border_int));
            }
        }
    }
    return original;
}

/* Exercise the optional ioctl flag on the CPU fixture only. Never forward
 * this synthetic capability to a live owner or create an extra fence. */
static int uniform_bounds_parameter(unsigned param, uint64_t *value)
{
    if (param != OPENGPU_PARAM_GRAPHICS_UNIFORM_BOUNDS && param != OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS &&
        param != OPENGPU_PARAM_GRAPHICS_TEXEL_FETCH_BOUNDS)
        return parameter(param, value);
    *value = 1;
    return 0;
}
static int reject_bounded_joint(unsigned long request, void *argument)
{
    struct drm_opengpu_submit_tessellation_joint_geometry *job = argument;
    assert(request == DRM_IOCTL_OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY);
    assert(job->joint.flags == (OPENGPU_GRAPHICS_UNIFORM_BOUNDS | OPENGPU_VERTEX_ATTRIBUTE_BOUNDS |
        OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS) && job->joint.range_count && !job->joint.fence_seqno);
    errno = EIO;
    return -1;
}
static void check_joint_uniform_flags(struct pipe_context *pipe,
    const struct opengpu_native_joint_build_source *owner)
{
    int (*saved_parameter)(unsigned, uint64_t *) = native_parameter_query;
    int (*saved_ioctl)(unsigned long, void *) = resource_ioctl;
    uint64_t fence = 0xabcd;

    native_parameter_query = uniform_bounds_parameter;
    resource_ioctl = reject_bounded_joint;
    assert(!opengpu_pipe_set_graphics_uniform_bounds(pipe, 1));
    assert(!opengpu_pipe_set_vertex_attribute_bounds(pipe, 1));
    assert(!opengpu_pipe_set_graphics_texel_fetch_bounds(pipe, 1));
    assert(opengpu_native_joint_build_source_submit(owner, 0, 1, &fence) < 0);
    assert(errno == EIO && fence == 0xabcd);
    assert(!opengpu_pipe_set_graphics_texel_fetch_bounds(pipe, 0));
    assert(!opengpu_pipe_set_vertex_attribute_bounds(pipe, 0));
    assert(!opengpu_pipe_set_graphics_uniform_bounds(pipe, 0));
    resource_ioctl = saved_ioctl;
    native_parameter_query = saved_parameter;
}

static void submit_domain(struct pipe_context *pipe,
    struct opengpu_native_five_source *source, const char *directory, unsigned record, unsigned domain,
    enum patch_recipe patch, unsigned input_vertices, bool instance_divisor, bool pixel_mask, bool attribute_capacity,
    unsigned fragment_abi, bool report_context, enum joint_geometry_texture_recipe texture_recipe,
    bool check_uniform_flags, FILE *layout)
{
    struct opengpu_native_five_description shader;
    assert(!opengpu_native_five_source_describe(source, &shader));
    assert(shader.vertex_layout.attributes == (attribute_capacity ? WIDE_ATTRIBUTES : 1) &&
        shader.vertex_layout.varyings == 16);
    if (attribute_capacity)
        printf("Original Mesa domain=%u VS slots=%u words=%u\n", domain, shader.vertex_layout.attributes,
            shader.vertex.words);
    assert(shader.fragment.metadata.abi_version == fragment_abi &&
        shader.fragment.metadata.writes_sample_mask == pixel_mask &&
        shader.fragment.metadata.color_slots == 4);
    check_patch_layout(&shader, domain, patch, input_vertices);
    write_code(&shader, record, directory);

    struct pipe_screen *screen = pipe->screen;
    struct opengpu_native_joint_view vertices, indices;
    make_patch_inputs(screen, input_vertices, pixel_mask, 1, false, &vertices, &indices);
    const unsigned instances = instance_divisor ? 5 : 1;
    if (instance_divisor) {
        const float positions[][4] = {
            {-0.375f, -0.375f, 0, 1}, {0.125f, -0.375f, 0, 1}, {0.625f, -0.375f, 0, 1},
        };
        memcpy((char *)map_view(&vertices) + 7 * 16, positions, sizeof(positions));
    }
    struct opengpu_native_joint_view extra = {0};
    if (attribute_capacity)
        extra = extra_vertex_attributes(screen, input_vertices, 1);
    struct opengpu_native_joint_catalog_draw draw =
        capture_draw(pipe, &vertices, &indices, extra.resource ? &extra : NULL, input_vertices, instances,
            instance_divisor ? 2 : 0);
    draw.token = 41 + record;
    draw.scratch = view(screen, (7 + 4 * shader.vertex_layout.attributes + 4 * shader.vertex_layout.varyings) * 512, 64);
    struct opengpu_native_joint_invocation invocation = {(UINT64_C(1) << 32) + record + 3, 0, input_vertices};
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
    struct opengpu_native_joint_texture_binding *textures = NULL;
    unsigned texture_handle = 0;
    struct opengpu_native_joint_view texels = {0};
    if (texture_recipe != JOINT_GEOMETRY_TEXTURE_NONE) {
        request.texture_count = OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS;
        textures = calloc(request.texture_count, sizeof(*textures));
        assert(textures);
        texels = make_texture_bindings(screen, textures, domain, texture_recipe);
        texture_handle = handle_of(texels.resource);
        request.textures = textures;
    }
    struct opengpu_native_joint_build_source *owner =
        opengpu_native_joint_geometry_build_source_create_driver(&request, source);
    assert(owner);
    free(textures);
    pipe_resource_reference(&texels.resource, NULL);

    struct opengpu_native_joint_build_description original;
    assert(!opengpu_native_joint_build_source_describe(owner, &original));
    assert(original.domain == domain && original.geometry->program.handle == shader.code[3].handle);
    opengpu_native_five_source_destroy(source);
    /* The linked bundle alone holds all five original program objects. */
    for (unsigned i = 0; i < 5; i++) assert(bos[shader.code[i].handle].handle);
    uint64_t fence = 0;
    if (check_uniform_flags)
        check_joint_uniform_flags(pipe, owner);
    int status = opengpu_native_joint_build_source_submit(owner, 0, 1, &fence);
    if (status) fprintf(stderr, "Original Mesa geometry domain %u DRM submission: %d\n", domain, errno);
    assert(!status && fence);

    fprintf(layout, "%s{\"record\":%u,\"domain\":%u,\"pass\":%u,\"generation\":%u",
        record ? "," : "", record, domain, request.pass, request.generation);
    if (report_context)
        fprintf(layout, ",\"context\":%u", opengpu_gallium_context_id(pipe));
    fputs(",\"images\":[", layout);
    for (unsigned i = 0; i < 4; i++) {
        struct opengpu_native_joint_view *image = &frame->attachments[i].image.view;
        write_image(layout, i, image->resource, image->offset, image->bytes);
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
    pipe_resource_reference(&extra.resource, NULL);
    opengpu_native_joint_build_source_destroy(owner);
    for (unsigned i = 0; i < 5; i++) assert(references(shader.code[i].handle) > 0);
    if (texture_recipe != JOINT_GEOMETRY_TEXTURE_NONE) {
        assert(references(texture_handle) > 0);
        joint_geometry_live_check_textures(session, record, texture_recipe);
    }
}

static int draw_option_domain(const char *option, const char *prefix)
{
    size_t prefix_length = strlen(prefix);
    if (strlen(option) != prefix_length + 1 || strncmp(option, prefix, prefix_length))
        return -1;
    unsigned domain = (unsigned char)option[prefix_length] - '0';
    return domain < JOINT_GEOMETRY_LIVE_RECORDS ? (int)domain : -1;
}

static int sample_preflight_parameter(unsigned param, uint64_t *value)
{
    if (profile)
        return native_kernel_profile_query(profile, param, value);
    if (param >= OPENGPU_PARAM_NATIVE_SAMPLE_BASE &&
        param < OPENGPU_PARAM_NATIVE_SAMPLE_BASE + OPENGPU_PARAM_NATIVE_SAMPLE_WORDS)
        *value = sample_profile.observed[param - OPENGPU_PARAM_NATIVE_SAMPLE_BASE].value;
    else if (param == OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS || param == OPENGPU_PARAM_NATIVE_FRAGMENT_IMAGES)
        *value = sample_profile.limits.fragment_buffers;
    else if (param == OPENGPU_PARAM_CAPABILITIES)
        *value = sample_profile.capabilities;
    else if (param == OPENGPU_PARAM_SHADER_CONFIG)
        *value = sample_profile.shader_config;
    else if (param == OPENGPU_PARAM_DRIVER_FEATURES)
        *value = OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_TEXTURES;
    else if (param == OPENGPU_PARAM_NATIVE_LAYOUT)
        *value = 0;
    else
        return -EINVAL;
    return 0;
}

static void sample_preflight_load(const char *path)
{
    assert(!native_sample_preflight_profile(path, &sample_profile, &profile));
    native_parameter_query = sample_preflight_parameter;
}

/* GSS6 fixtures predate fragment storage. A combined device must
 * negotiate its version directly from the observed tables. */
static void sample_es32_fixture(void)
{
    assert(!getenv("OPENGPU_ES32_VERSION"));
    if (!sample_profile.limits.fragment_buffers)
        assert(!setenv("OPENGPU_ES32_VERSION", "test-gss6", 1));
}

static struct pipe_screen *sample_preflight_screen(void)
{
    struct pipe_screen *screen = opengpu_drm_screen_create(7, NULL);
    assert(screen);
    if (profile) {
        assert(opengpu_screen_sample_runtime(screen) && opengpu_screen_joint_textures(screen) &&
            opengpu_screen_joint_advanced_blend(screen) && opengpu_screen_fragment_textures(screen));
    }
    return screen;
}

static struct native_kernel_session *sample_preflight_open_session(unsigned context)
{
    if (profile)
        return native_kernel_session_create_profile(context, profile);
    return native_sample_preflight_session(context, &sample_profile);
}

static void verify_sample_resolve_submit(const struct drm_opengpu_submit_native_binned *request)
{
    const struct opengpu_native_layered_job *job = (const void *)(uintptr_t)request->job;
    const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
    const struct opengpu_native_frame_resource *views = (const void *)(uintptr_t)request->resources;
    assert(job->words[OPENGPU_NATIVE_LAYERED_JOB_JOB_DRAWCOUNT_WORD] == 0 &&
        !request->draws && !request->draws_bytes && !request->plans);
    assert(frame->words[OPENGPU_NATIVE_BINNED_FRAME_FRAME_BINS_PRODUCER_SCREENWIDTH_WORD] == resolve_expected.width &&
        frame->words[OPENGPU_NATIVE_BINNED_FRAME_FRAME_BINS_PRODUCER_SCREENHEIGHT_WORD] == resolve_expected.height &&
        frame->words[OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_COLORS_SAMPLEMODE_WORD] == resolve_expected.sample_mode);
    const unsigned format_word = resolve_expected.slot == 5 ? OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_STENCIL_FORMAT_WORD
        : resolve_expected.slot == 4 ? OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_DEPTH_FORMAT_WORD
        : OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT_WORD;
    assert(frame->words[format_word] == resolve_expected.format);
    unsigned found = 0;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        const struct opengpu_native_frame_resource *view = &views[i];
        if (view->role == OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE) {
            assert(view->index == resolve_expected.slot && view->gem_handle == resolve_expected.source &&
                view->offset == resolve_expected.source_offset && view->bytes == resolve_expected.source_bytes &&
                view->access == OPENGPU_NATIVE_FRAME_RESOURCE_READ);
            found |= 1;
        } else if (view->role == OPENGPU_NATIVE_FRAME_RESOURCE_RESOLVE) {
            assert(view->index == resolve_expected.slot && view->gem_handle == resolve_expected.destination &&
                view->offset == resolve_expected.destination_offset && view->bytes == resolve_expected.destination_bytes &&
                view->access == OPENGPU_NATIVE_FRAME_RESOURCE_WRITE);
            found |= 2;
        }
    }
    assert(found == 3);
    resolve_expected.source_offset += resolve_expected.source_step;
    resolve_expected.destination_offset += resolve_expected.destination_step;
}

static const unsigned sample_array_units[] = {2, 9};
static const enum pipe_format sample_array_formats[] = {PIPE_FORMAT_R10G10B10A2_UNORM, PIPE_FORMAT_Z16_UNORM};

static void verify_sample_array_views(const struct drm_opengpu_submit_native_binned *request)
{
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == ARRAY_SIZE(sample_array_units) &&
           list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    unsigned seen = 0;
    for (unsigned entry = 0; entry < list->count; ++entry) {
        const struct drm_opengpu_joint_texture_binding *binding = &entries[entry].binding;
        const struct drm_opengpu_compute_texture_view *view = &binding->view;
        const struct drm_opengpu_compute_uniform_view *texels = &binding->texels;
        const unsigned i = binding->unit == sample_expected.array_slots[0] ? 0 : 1;
        const unsigned bytes = i ? 2 : 4;
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT &&
               binding->unit == sample_expected.array_slots[i] && !(seen & (1u << i)));
        seen |= 1u << i;
        assert(view->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY && view->layers == 2 &&
               view->width == 2 && view->height == 2 && !view->base_level && view->max_level == 1 &&
               view->level_count == 2 && view->format == (i ? OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16 :
                                                         OPENGPU_TEXTURE_FORMAT_RGB10_A2));
        assert(view->compare_enable == !!i && view->compare_function == (i ? PIPE_FUNC_LESS : PIPE_FUNC_NEVER) &&
               view->mag_filter == PIPE_TEX_FILTER_LINEAR &&
               view->min_filter == OPENGPU_TEXTURE_SAMPLER_MIN_LINEAR_MIPMAP_NEAREST);
        assert(texels->handle == sample_expected.arrays[i] && texels->offset == 128 && texels->bytes == 512 + bytes);
        for (unsigned mip = 0; mip < 2; ++mip) {
            const struct drm_opengpu_compute_texture_level *level = &view->levels[mip];
            const unsigned size = 2 >> mip;
            assert(level->level == mip && level->width == size && level->height == size && level->layers == 2 &&
                   level->row_pitch == 64 && level->layer_pitch == size * 64 && level->block_bytes == bytes &&
                   level->offset == (mip ? 448 : 0));
            for (unsigned layer = 0; layer < 2; ++layer) {
                const uint8_t expected = mip && layer + 1 == ARRAY_RENDER_LAYER ? 0 :
                    16 * mip + 64 * i + layer + 1;
                const uint8_t *data = (const void *)(bos[texels->handle].data + texels->offset +
                                                    level->offset + layer * level->layer_pitch);
                for (unsigned y = 0; y < size; ++y)
                    for (unsigned x = 0; x < size * bytes; ++x)
                        assert(data[y * level->row_pitch + x] == expected);
            }
        }
    }
}

static void verify_sample_format_views(const struct drm_opengpu_submit_native_binned *request)
{
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == ARRAY_SIZE(sample_format_views) &&
           list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    unsigned seen = 0;
    for (unsigned entry = 0; entry < list->count; ++entry) {
        const struct drm_opengpu_joint_texture_binding *binding = &entries[entry].binding;
        const struct drm_opengpu_compute_texture_view *view = &binding->view;
        const struct drm_opengpu_compute_uniform_view *texels = &binding->texels;
        const unsigned i = binding->unit == sample_format_views[0].slot ? 0 :
            binding->unit == sample_format_views[1].slot ? 1 : 2;
        const bool volume = i == 1, shadow_cube = i == 2;
        const unsigned bytes = sample_format_views[i].bytes;
        const unsigned base_depth = volume ? 2 : 1, faces = shadow_cube ? 6 : 1;
        const unsigned target = volume ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_3D :
            shadow_cube ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE : OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D;
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT &&
               binding->unit == sample_format_views[i].slot && !(seen & (1u << i)));
        seen |= 1u << i;
        assert(view->target == target &&
               view->format == sample_format_views[i].format && view->depth == base_depth &&
               view->width == 2 && view->height == 2 && view->layers == 1 && !view->base_level &&
               view->max_level == 1 && view->level_count == 2 && view->compare_enable == shadow_cube &&
               view->compare_function == (shadow_cube ? PIPE_FUNC_LEQUAL : PIPE_FUNC_NEVER) &&
               view->mag_filter == PIPE_TEX_FILTER_LINEAR &&
               view->min_filter == OPENGPU_TEXTURE_SAMPLER_MIN_LINEAR_MIPMAP_LINEAR);
        assert(texels->handle == sample_format_views[i].handle && !texels->offset &&
               texels->bytes == 128 * base_depth * faces + 64 * (faces - 1) + bytes);
        for (unsigned mip = 0; mip < 2; ++mip) {
            const struct drm_opengpu_compute_texture_level *level = &view->levels[mip];
            const unsigned extent = 2 >> mip, depth = mip ? 1 : base_depth;
            assert(level->level == mip && level->width == extent && level->height == extent &&
                   level->depth == depth && level->layers == 1 && level->block_bytes == bytes &&
                   level->row_pitch == 64 && level->layer_pitch == (shadow_cube ? extent * 64 : 0) &&
                   level->slice_pitch == (volume ? extent * 64 : 0) &&
                   level->offset == (mip ? 128 * base_depth * faces : 0));
            const uint8_t *map = (const void *)(bos[texels->handle].data + level->offset);
            for (unsigned z = 0; z < depth * faces; ++z)
                for (unsigned y = 0; y < extent; ++y)
                    for (unsigned x = 0; x < extent * bytes; ++x)
                        assert(map[z * extent * 64 + y * 64 + x] == 0x80 + 16 * mip + z);
        }
    }
}

static void verify_sample_sampler_array(const struct drm_opengpu_submit_native_binned *request,
    const struct drm_opengpu_native_layered_draw_plan *plan)
{
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 2 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    for (unsigned i = 0; i < list->count; ++i) {
        const struct drm_opengpu_joint_texture_binding *binding = &entries[i].binding;
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT &&
            binding->unit == sample_expected.sampler_slots[i] &&
            binding->texels.handle == sample_expected.sampler_handles[i] &&
            binding->view.width == 2 && binding->view.height == 2 &&
            binding->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 &&
            binding->view.level_count == 1 && binding->view.levels[0].row_pitch == 8 &&
            binding->texels.bytes == 16);
        sample_sampler_views[i] = binding->texels;
    }
    const struct drm_opengpu_native_program_view *program = &plan->draw.fragment_program;
    const uint32_t *code = (const void *)(bos[program->handle].data + program->offset);
    bool selected = false;
    for (unsigned i = program->entry_offset / 4; i < program->bytes / 4; ++i)
        selected |= (code[i] & 0xfe00707fu) ==
            ((OPENGPU_SIX_STAGE_TEXTURE_ARRAY_SELECT_FUNCTION << 26) | (1u << 25) | 0x2bu);
    assert(selected);
    const struct drm_opengpu_compute_uniform_view *defaults = &plan->draw.fragment_uniforms.defaults;
    uint32_t index;
    assert(defaults->handle && defaults->bytes >= sizeof(index));
    memcpy(&index, bos[defaults->handle].data + defaults->offset, sizeof(index));
    assert(index == sample_expected.sampler_index);
}

static void verify_sample_special_views(const struct drm_opengpu_submit_native_binned *request)
{
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    const unsigned vertex_count = sample_special_views.vertex_buffer;
    assert(list && list->count == ARRAY_SIZE(sample_special_textures) + vertex_count &&
           list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entries = (const void *)(uintptr_t)list->bindings;
    if (vertex_count) {
        const struct drm_opengpu_joint_texture_binding *binding = &entries[0].binding;
        const struct drm_opengpu_compute_uniform_view *expected = &sample_special_views.texels[0];
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_VERTEX && binding->unit == 0 &&
               binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_BUFFER &&
               binding->view.format == OPENGPU_TEXTURE_FORMAT_RGB32F &&
               binding->view.buffer_texels == SAMPLE_BUFFER_TEXELS &&
               binding->texels.handle == expected->handle && binding->texels.offset == expected->offset &&
               binding->texels.bytes == expected->bytes);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(sample_special_textures); ++i) {
        const struct drm_opengpu_joint_texture_binding *binding = &entries[vertex_count + i].binding;
        const struct drm_opengpu_compute_uniform_view *expected = &sample_special_views.texels[i];
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT &&
               binding->unit == sample_special_views.slots[i] &&
               binding->view.format == sample_special_views.formats[i] &&
               binding->view.target == sample_special_views.targets[i] &&
               binding->view.level_count == 1 && binding->view.levels[0].samples == sample_special_views.samples[i] &&
               binding->texels.handle == expected->handle && binding->texels.offset == expected->offset &&
               binding->texels.bytes == expected->bytes);
    }
}

static struct drm_opengpu_compute_uniform_view sample_msaa_texture_range(void)
{
    return (struct drm_opengpu_compute_uniform_view){
        .handle = handle_of(sample_msaa_attachment.texture), .offset = HEIGHT * 64,
        .bytes = (HEIGHT * 2 - 1) * 64 + WIDTH * 4 * sample_msaa_attachment.samples,
    };
}

static struct drm_opengpu_compute_uniform_view sample_cube_texture_range(void)
{
    return (struct drm_opengpu_compute_uniform_view){
        .handle = handle_of(sample_cube_attachment.texture),
        .bytes = CUBE_ARRAY_MIP_OFFSET + (CUBE_ARRAY_FACES * HEIGHT - 1) * CUBE_ARRAY_ROW_PITCH + WIDTH * 4,
    };
}

static void verify_sample_cube_texture(const struct drm_opengpu_submit_native_binned *request)
{
    const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
    assert(list && list->count == 1 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
    const struct drm_opengpu_joint_texture_binding_v2 *entry = (const void *)(uintptr_t)list->bindings;
    const struct drm_opengpu_joint_texture_binding *binding = &entry->binding;
    const struct drm_opengpu_compute_texture_view *view = &binding->view;
    const struct drm_opengpu_compute_uniform_view original = sample_cube_texture_range();
    assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && binding->unit == sample_cube_attachment.slot &&
           view->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY && view->format == OPENGPU_TEXTURE_FORMAT_RGBA8 &&
           view->width == WIDTH * 2 && view->height == HEIGHT * 2 && view->layers == CUBE_ARRAY_FACES / 6 &&
           !view->base_level && view->max_level == 1 && view->level_count == 2);
    assert(binding->texels.handle == original.handle && !binding->texels.offset && binding->texels.bytes == original.bytes);
    for (unsigned mip = 0; mip < 2; ++mip) {
        const struct drm_opengpu_compute_texture_level *level = &view->levels[mip];
        assert(level->offset == mip * CUBE_ARRAY_MIP_OFFSET && level->layers == CUBE_ARRAY_FACES / 6 &&
               level->row_pitch == CUBE_ARRAY_ROW_PITCH &&
               level->layer_pitch == (HEIGHT * 2 >> mip) * CUBE_ARRAY_ROW_PITCH);
    }
}

static void verify_sample_draw_submit(const struct drm_opengpu_submit_native_binned *request)
{
    const struct opengpu_native_binned_draw *draw = (const void *)(uintptr_t)request->draws;
    const struct opengpu_typed_fragment_state *state = (const void *)(uintptr_t)request->states;
    const struct opengpu_native_layered_frame *frame = (const void *)(uintptr_t)request->frame;
    const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
    const struct opengpu_native_frame_resource *images = (const void *)(uintptr_t)request->resources;
    const bool has_textures = sample_expected.arrays[0] || sample_format_views[0].handle ||
        sample_expected.sampler_handles[0] || sample_special_views.texels[0].handle ||
        (sample_msaa_attachment.texture && !sample_msaa_attachment.rendering) ||
        (sample_cube_attachment.texture && !sample_cube_attachment.rendering);
    const unsigned version = sample_expected.counter ? OPENGPU_NATIVE_LAYERED_BUFFER_SUBMIT_VERSION :
        has_textures ? OPENGPU_NATIVE_LAYERED_TEXTURE_SUBMIT_VERSION : OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION;
    assert(request->version == version && request->plan_count == 1 && request->out_syncobj);
    if (sample_expected.counter) {
        const struct drm_opengpu_native_fragment_buffers *b = (const void *)(uintptr_t)request->reserved[1];
        const unsigned flags = sample_expected.submits == 1 ? OPENGPU_FRAGMENT_BUFFER_BOUNDS : 0;
        assert(!has_textures && request->flags == flags && b && b->readable == 3 && b->writable == 2);
        assert(b->counter.handle == sample_expected.counter && b->counter.offset == 16 && b->counter.bytes == 32);
        for (unsigned i = 0; i < 2; ++i)
            assert(b->storage[i].handle == sample_expected.storage[i] &&
                b->storage[i].offset == 256 && b->storage[i].bytes == (i ? 20 : 4));
        const unsigned program = plan->draw.fragment_program.handle;
        if (!sample_expected.buffer_program)
            sample_expected.buffer_program = program;
        assert(program && program == sample_expected.buffer_program);
    }
    if (sample_expected.buffer_program && !sample_expected.counter)
        assert(!request->flags && !request->reserved[1]);
    if (sample_expected.arrays[0])
        verify_sample_array_views(request);
    if (sample_format_views[0].handle)
        verify_sample_format_views(request);
    if (sample_expected.sampler_handles[0])
        verify_sample_sampler_array(request, plan);
    if (sample_special_views.texels[0].handle)
        verify_sample_special_views(request);
    if (sample_cube_attachment.texture && !sample_cube_attachment.rendering)
        verify_sample_cube_texture(request);
    if (sample_msaa_attachment.texture && !sample_msaa_attachment.rendering) {
        const struct drm_opengpu_joint_texture_bindings *list = (const void *)(uintptr_t)request->reserved[1];
        assert(list && list->count == 2 && list->version == OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION);
        const struct drm_opengpu_joint_texture_binding_v2 *entry = (const void *)(uintptr_t)list->bindings;
        const struct drm_opengpu_joint_texture_binding *binding = &entry->binding;
        const struct drm_opengpu_compute_texture_level *level = &binding->view.levels[0];
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT && binding->unit == sample_msaa_attachment.slot &&
               binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY &&
               binding->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 && binding->view.level_count == 1);
        assert(level->layers == 2 && level->samples == sample_msaa_attachment.samples && !level->sample_pitch &&
               level->block_bytes == 4 && level->row_pitch == 64 && level->layer_pitch == HEIGHT * 64);
        const struct drm_opengpu_compute_uniform_view original = sample_msaa_texture_range();
        assert(binding->texels.handle == original.handle && binding->texels.offset == original.offset &&
               binding->texels.bytes == original.bytes);
        binding = &entry[1].binding;
        level = &binding->view.levels[0];
        const struct drm_opengpu_compute_uniform_view planar = sample_msaa_attachment.planar_view;
        assert(binding->stage == OPENGPU_SIX_STAGE_TEXTURE_STAGE_FRAGMENT &&
               binding->unit == sample_msaa_attachment.planar_slot &&
               binding->view.target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS &&
               binding->view.format == OPENGPU_TEXTURE_FORMAT_RGBA8 && binding->view.level_count == 1);
        assert(level->width == 2 && level->height == 2 && level->layers == 1 && level->samples == 2 &&
               level->sample_pitch == 128 && level->row_pitch == 64 && !level->layer_pitch && level->block_bytes == 4);
        assert(binding->texels.handle == planar.handle && binding->texels.offset == planar.offset &&
               binding->texels.bytes == planar.bytes && planar.handle != original.handle);
    }
    const unsigned linear = OPENGPU_NATIVE_BINNED_DRAW_LINEARMASK_WORD;
    assert(((uint64_t)draw->words[linear] | (uint64_t)draw->words[linear + 1] << 32) == sample_expected.linear_mask);
    assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_WORD] == sample_expected.fragment_version &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_SAMPLEMODE_WORD] == sample_expected.sample_mode &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_VERSION_WORD] ==
               (sample_expected.coverage && sample_expected.sample_mode ? 2u : 1u) &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_INTERPOLATIONPROGRAMVERSION_WORD] ==
               sample_expected.interpolation_version &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_RASTERMASK_WORD] == sample_expected.raster_mask);
    assert(state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_DEPTHENABLE_WORD] == !!sample_expected.depth &&
           state->words[OPENGPU_TYPED_FRAGMENT_STATE_TESTS_DEPTHWRITE_WORD] == !!sample_expected.depth &&
           frame->words[OPENGPU_NATIVE_BINNED_FRAME_FRAME_IMAGE_PIXELS_DEPTH_FORMAT_WORD] ==
               (sample_expected.array_attachments ? 1u : sample_expected.depth ? 4u : 0u));
    assert(plan->draw.bindings[0].handle == sample_expected.vertex &&
           plan->draw.bindings[0].offset == 64 &&
           plan->draw.indices.handle == sample_expected.indices && plan->draw.indices.offset == 2 &&
           draw->words[OPENGPU_NATIVE_BINNED_DRAW_DRAW_VERTEX_GEOMETRY_VERTEX_INPUT_BASEVERTEX_WORD] == UINT32_MAX);
    if (sample_expected.qualifiers) {
        const struct drm_opengpu_native_program_view *program = &plan->draw.fragment_program;
        const uint32_t *code = (const void *)(bos[program->handle].data + program->offset);
        bool uses_center = false;
        for (unsigned i = 0; i < program->bytes / sizeof(*code); ++i)
            uses_center |= (code[i] & 0xfc00707fu) == 0x8800002bu;
        assert(uses_center == !sample_expected.forced_interpolation);
    }
    if (sample_expected.extended_multiply) {
        const struct drm_opengpu_native_program_view *program = &plan->draw.fragment_program;
        const uint32_t *code = (const void *)(bos[program->handle].data + program->offset);
        bool signed_high = false, unsigned_high = false;
        for (unsigned i = 0; i < program->bytes / sizeof(*code); ++i) {
            const uint32_t opcode = code[i] & 0xfc00707fu;
            signed_high |= opcode == 0x9c002057u; /* vmulh.vv */
            unsigned_high |= opcode == 0x90002057u; /* vmulhu.vv */
        }
        assert(signed_high && unsigned_high);
    }
    unsigned found = 0;
    for (unsigned i = 0; i < request->resource_count; ++i) {
        const struct opengpu_native_frame_resource *image = &images[i];
        if (image->role != OPENGPU_NATIVE_FRAME_RESOURCE_IMAGE)
            continue;
        assert(image->index == 4 || image->index < ARRAY_SIZE(sample_expected.color));
        const unsigned expected = image->index == 4 ? sample_expected.depth : sample_expected.color[image->index];
        assert(expected && image->gem_handle == expected && image->access == 3);
        if (sample_expected.array_attachments) {
            /* Mip 0 contains three 8x8 planes; mip 1 selects the last 4x4 plane. */
            const bool depth = image->index == 4;
            assert(image->offset == (depth ? 2048u : 3584u));
            assert(image->bytes == (HEIGHT - 1) * 64 + WIDTH * (depth ? 2u : 16u));
        }
        if (sample_msaa_attachment.rendering) {
            assert(image->index == 0 && image->offset == ARRAY_RENDER_LAYER * HEIGHT * 64 &&
                   image->bytes == (HEIGHT - 1) * 64 + WIDTH * 4 * sample_msaa_attachment.samples);
        }
        if (sample_cube_attachment.rendering) {
            const unsigned face = CUBE_ARRAY_RENDER_FACE * HEIGHT * CUBE_ARRAY_ROW_PITCH;
            assert(image->index == 0 && image->offset == CUBE_ARRAY_MIP_OFFSET + face &&
                   image->bytes == (HEIGHT - 1) * CUBE_ARRAY_ROW_PITCH + WIDTH * 4);
        }
        found++;
    }
    if (sample_expected.color[3]) {
        const unsigned storage[] = {2, 32, 33, 35};
        const unsigned first = OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS0_FORMAT_WORD;
        const unsigned stride = OPENGPU_NATIVE_LAYERED_FRAME_FRAME_IMAGE_PIXELS_COLORS_COLORS1_FORMAT_WORD - first;
        for (unsigned i = 0; i < ARRAY_SIZE(storage); ++i)
            assert(frame->words[first + stride * i] == storage[i]);
        assert(found == 4 && !sample_expected.depth);
    } else {
        assert(found == 1u + !!sample_expected.color[1] + !!sample_expected.depth);
    }
}

static int sample_preflight_submit(unsigned long ioctl, void *arg)
{
    assert(ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED);
    struct drm_opengpu_submit_native_binned *request = arg;
    assert(request->out_syncobj);
    if (resolve_expected.source) {
        assert(request->version == OPENGPU_NATIVE_LAYERED_SUBMIT_VERSION && !request->plan_count);
        verify_sample_resolve_submit(request);
    } else {
        verify_sample_draw_submit(request);
        if (sample_live_directory) {
            const struct drm_opengpu_native_layered_draw_plan *plan = (const void *)(uintptr_t)request->plans;
            sample_live_plan = plan->draw;
        }
    }
    assert(!native_kernel_syncobj_register(session, request->out_syncobj));
    int error = native_kernel_submit(session, request, NULL, NULL);
    if (error) {
        errno = -error;
        return -1;
    }
    assert(request->fence_seqno && native_kernel_syncobj_status(session, request->out_syncobj) == 0);
    sample_expected.syncobj = request->out_syncobj;
    sample_expected.submits++;
    resolve_expected.submits += !!resolve_expected.source;
    return 0;
}

static int submit_joint_or_sample(unsigned long ioctl, void *arg)
{
    if (ioctl == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED)
        return sample_preflight_submit(ioctl, arg);
    return submit_geometry(ioctl, arg);
}

static int sample_fixture_wait(unsigned handle, int *status)
{
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    if (resolve_expected.release_source) {
        const unsigned h = resolve_expected.source;
        assert(bos[h].native_owned && bos[h].handle && bos[h].maps && !resolve_expected.source_step);
        assert(native_kernel_original_refcount(session, h) == 2);
        pipe_resource_reference(&resolve_expected.release_source, NULL);
        assert(!bos[h].handle && !bos[h].maps && native_kernel_original_refcount(session, h) == 1);
        native_sample_recycle_resolve(session, sample_live_directory, h, resolve_expected.destination);
        maybe_free(h);
        assert(!bos[h].data);
    } else if (!sample_live_directory)
        assert(!native_kernel_retire(session, 0, 0));
    else if (resolve_expected.source) {
        const bool columns = resolve_expected.source_step != 0;
        if (columns && resolve_expected.submits == 2)
            native_sample_gl_resolve_live(session, sample_live_directory, resolve_expected.source,
                                          resolve_expected.destination);
        else
            native_sample_resolve_live(session, sample_live_directory, resolve_expected.source,
                                       resolve_expected.destination, columns);
    } else if (sample_expected.color[3]) {
        native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, 1,
            sample_expected.color, ARRAY_SIZE(sample_expected.color), false);
    } else if (sample_msaa_attachment.texture || sample_cube_attachment.texture) {
        if (sample_msaa_attachment.rendering || sample_cube_attachment.rendering) {
            native_sample_gl_vertex_live(session, sample_live_directory, &sample_live_plan, 1,
                sample_expected.color, 1, true);
        } else {
            const struct drm_opengpu_compute_uniform_view original = sample_msaa_attachment.texture ?
                sample_msaa_texture_range() : sample_cube_texture_range();
            if (sample_msaa_attachment.texture)
                native_sample_gl_textures_live(session, sample_live_directory, &sample_msaa_attachment.planar_view, 1);
            native_sample_gl_continue_draw_live(session, sample_live_directory, &sample_live_plan, &original,
                "colorTexture", sample_expected.color, 1);
        }
    } else {
        if (sample_expected.sampler_handles[0])
            native_sample_gl_textures_live(session, sample_live_directory,
                sample_sampler_views, ARRAY_SIZE(sample_sampler_views));
        if (sample_special_views.texels[0].handle)
            native_sample_gl_textures_live(session, sample_live_directory,
                sample_special_views.texels, ARRAY_SIZE(sample_special_views.texels));
        native_sample_draw_live(session, sample_live_directory, &sample_live_plan, sample_expected.color,
            sample_expected.depth, ordinary_followup_sample ? 1 : 0);
    }
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    sample_expected.waits++;
    return 0;
}

#include "gallium_texture_inventory.h"
#include "util/u_pack_color.h"

struct sample_resolve_fixture {
    const char *name;
    enum pipe_format format;
    unsigned samples;
    bool sample_zero;
    unsigned depth_format;
    unsigned color_format;
};

static const struct sample_resolve_fixture sample_resolves[] = {
    {"rgba8", PIPE_FORMAT_R8G8B8A8_UNORM, 4, false, 0, OPENGPU_TEXTURE_FORMAT_RGBA8},
    {"rgba8-srgb", PIPE_FORMAT_R8G8B8A8_SRGB, 4, false, 0, OPENGPU_TEXTURE_FORMAT_SRGB8_ALPHA8},
    {"r8-sample0", PIPE_FORMAT_R8_UNORM, 4, true, 0, OPENGPU_TEXTURE_FORMAT_R8UI},
    {"rg8-sample0", PIPE_FORMAT_R8G8_UNORM, 4, true, 0, OPENGPU_TEXTURE_FORMAT_R16UI},
    {"rgb8-sample0", PIPE_FORMAT_R8G8B8_UNORM, 4, true, 0, OPENGPU_TEXTURE_FORMAT_RGB8},
    {"rgb16f-sample0", PIPE_FORMAT_R16G16B16_FLOAT, 4, true, 0, OPENGPU_TEXTURE_FORMAT_RGB16F},
    {"rgb32f-sample0", PIPE_FORMAT_R32G32B32_FLOAT, 4, true, 0, OPENGPU_TEXTURE_FORMAT_RGB32F},
    {"rgba8-srgb-sample0", PIPE_FORMAT_R8G8B8A8_SRGB, 4, true, 0, OPENGPU_TEXTURE_FORMAT_RGBA8UI},
    {"rgba16f-sample0", PIPE_FORMAT_R16G16B16A16_FLOAT, 2, true, 0, OPENGPU_TEXTURE_FORMAT_RGBA16UI},
    {"rgba32f", PIPE_FORMAT_R32G32B32A32_FLOAT, 2, false, 0, OPENGPU_TEXTURE_FORMAT_RGBA32F},
    {"rgba32f-sample0", PIPE_FORMAT_R32G32B32A32_FLOAT, 2, true, 0, OPENGPU_TEXTURE_FORMAT_RGBA32UI},
    {"d24s8", PIPE_FORMAT_Z24_UNORM_S8_UINT, 4, false, 4, 0},
    {"s8", PIPE_FORMAT_S8_UINT, 4, false, 6, 0},
};

static bool typed_color_resolve(const struct sample_resolve_fixture *fixture)
{
    return fixture->name && !strncmp(fixture->name, "color-", 6);
}

static void seed_resolve_source(uint8_t *dst, const struct sample_resolve_fixture *fixture,
    unsigned x, unsigned y, unsigned sample)
{
    if (typed_color_resolve(fixture)) {
        const unsigned bytes = util_format_get_blocksize(fixture->format);
        if (util_format_is_pure_integer(fixture->format)) {
            for (unsigned i = 0; i < bytes; ++i)
                dst[i] = 53 * x + 29 * y + 17 * i + 19 * sample;
        } else {
            /* One or three high samples per component. Mesa supplies
             * the format packing, independently checked by the oracle. */
            float rgba[4];
            for (unsigned i = 0; i < 4; ++i)
                rgba[i] = (sample == ((x + 2 * y + i) & 3)) ^ ((x + y + i) & 1);
            union util_color color;
            util_pack_color(rgba, fixture->format, &color);
            memcpy(dst, &color, bytes);
        }
    } else if (fixture->format == PIPE_FORMAT_R8_UNORM || fixture->format == PIPE_FORMAT_R8G8_UNORM ||
        fixture->format == PIPE_FORMAT_R8G8B8_UNORM || fixture->format == PIPE_FORMAT_R8G8B8A8_UNORM) {
        for (unsigned c = 0; c < util_format_get_blocksize(fixture->format); ++c)
            dst[c] = x + 3 * y + 11 * c + 4 * sample;
    } else if (fixture->format == PIPE_FORMAT_R8G8B8A8_SRGB) {
        const unsigned phase = ((x ^ y) + sample) & 3u;
        dst[0] = (phase & 1u) ? 255 : 0;
        dst[1] = phase == 0 ? 255 : 0;
        dst[2] = phase != 3 ? 255 : 0;
        dst[3] = x + 3 * y + 4 * sample;
    } else if (fixture->format == PIPE_FORMAT_S8_UINT) {
        dst[0] = 0x53u + 5 * x + 7 * y + 11 * sample;
    } else if (fixture->format == PIPE_FORMAT_Z16_UNORM) {
        const uint16_t depth = 0x2900u + 257 * x + 109 * y + 7 * sample;
        memcpy(dst, &depth, sizeof(depth));
    } else if (opengpu_fp32_depth_format(fixture->format)) {
        const float depth = (1 + x + 32 * y + 3 * sample) / 1024.f;
        const uint32_t stencil = 0xbaddad00u | ((0x53u + 5 * x + 7 * y + 11 * sample) & 255u);
        memcpy(dst, &depth, sizeof(depth));
        if (fixture->format == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT)
            memcpy(dst + sizeof(depth), &stencil, sizeof(stencil));
    } else if (fixture->format == PIPE_FORMAT_Z24_UNORM_S8_UINT || fixture->format == PIPE_FORMAT_Z24X8_UNORM) {
        const uint32_t depth = 0x290000u + 257 * x + 65537 * y + 7 * sample;
        const uint32_t stencil = (0x53u + 5 * x + 7 * y + 11 * sample) & 255u;
        const uint32_t packed = depth | (stencil << 24);
        memcpy(dst, &packed, sizeof(packed));
    } else if (fixture->format == PIPE_FORMAT_R16G16B16A16_FLOAT || fixture->format == PIPE_FORMAT_R16G16B16_FLOAT) {
        const unsigned index = (y * 20 + x) * fixture->samples + sample;
        const uint16_t halves[] = {sample ? 0 : 0x8000, 0x7e00 | (index & 511u), 1 + index, 0xbc00 + index};
        memcpy(dst, halves, util_format_get_blocksize(fixture->format));
    } else if (fixture->sample_zero) {
        const uint32_t index = (y * 20 + x) * fixture->samples + sample;
        const uint32_t words[] = { (index & 1) << 31, 0x7fc00000u | index, 1 + 31 * index, 0xbf800000u + index };
        memcpy(dst, words, util_format_get_blocksize(fixture->format));
    } else {
        float components[4];
        for (unsigned c = 0; c < 4; ++c)
            components[c] = ((int)(x + 3 * y + 11 * c + sample * (3 + 2 * c)) - 57) * 0.25f;
        memcpy(dst, components, sizeof(components));
    }
}

static void check_packed_resolve_masks(struct pipe_context *pipe, const struct pipe_blit_info *both,
    unsigned width, unsigned height, unsigned src_pitch, unsigned dst_pitch)
{
    const unsigned bytes = util_format_get_blocksize(both->src.format);
    const unsigned samples = both->src.resource->nr_samples;
    const unsigned depth_bytes = bytes == 4 ? 3 : 4;
    const unsigned src = handle_of(both->src.resource), dst = handle_of(both->dst.resource);
    uint8_t *expected = malloc(bos[dst].size), *original = malloc(bos[src].size);
    assert(expected && original && (bytes == 4 || bytes == 8));
    memcpy(original, bos[src].data, bos[src].size);
    for (unsigned depth = 0; depth <= 1; ++depth) {
        struct pipe_blit_info partial = *both;
        partial.mask = depth ? PIPE_MASK_Z : PIPE_MASK_S;
        memset(expected, 0x5a, bos[dst].size);
        memset(bos[dst].data, 0x5a, bos[dst].size);
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                const unsigned aspect = depth ? 0 : depth_bytes;
                const unsigned from = (2 + y) * src_pitch + (1 + x) * samples * bytes;
                const unsigned to = (3 + y) * dst_pitch + (3 + x) * bytes;
                memcpy(expected + to + aspect, original + from + aspect, depth ? depth_bytes : 1);
            }
        const unsigned submits = resolve_expected.submits, publishes = invalidates;
        pipe->blit(pipe, &partial);
        assert(resolve_expected.submits == submits && invalidates == publishes + 3);
        assert(!memcmp(expected, bos[dst].data, bos[dst].size));
        assert(!memcmp(original, bos[src].data, bos[src].size));
    }
    memset(bos[dst].data, 0x5a, bos[dst].size);
    free(original);
    free(expected);
}

static void sample_resolve_case(struct pipe_context *pipe, const struct sample_resolve_fixture *fixture)
{
    const enum pipe_format format = fixture->format;
    const unsigned samples = fixture->samples;
    const bool depth = fixture->depth_format != 0;
    const unsigned bytes_per_sample = util_format_get_blocksize(format);
    struct pipe_resource image = {.target = PIPE_TEXTURE_2D, .format = format,
        .width0 = 20, .height0 = 19, .depth0 = 1, .array_size = 1,
        .nr_samples = samples, .nr_storage_samples = samples,
        .bind = depth ? PIPE_BIND_DEPTH_STENCIL : PIPE_BIND_RENDER_TARGET};
    struct pipe_resource *source = pipe->screen->resource_create(pipe->screen, &image);
    image.width0 = 22;
    image.height0 = 21;
    image.nr_samples = image.nr_storage_samples = 1;
    struct pipe_resource *destination = pipe->screen->resource_create(pipe->screen, &image);
    assert(source && destination);
    const unsigned source_pitch = (20 * samples * bytes_per_sample + 63u) & ~63u;
    const unsigned destination_pitch = (!depth && format != PIPE_FORMAT_R8G8B8A8_UNORM) ||
        format == PIPE_FORMAT_Z16_UNORM || opengpu_fp32_depth_format(format) ?
        (22 * bytes_per_sample + 63u) & ~63u : pipe_opengpu_resource_pitch(opengpu_resource(destination)->gpu);
    assert(destination_pitch >= 22 * bytes_per_sample);
    const bool columns = fixture->sample_zero &&
        (bytes_per_sample == 3 || bytes_per_sample == 6 || bytes_per_sample == 12);
    const bool typed = typed_color_resolve(fixture) || (depth && fixture->depth_format != 4);
    const unsigned width = typed ? 3 : columns ? 1 : 17, height = typed ? 2 : 17;
    /* Reuse the two-record live bridge to observe adjacent columns on
     * one device. CPU preflight also checks a third column. */
    const unsigned passes = columns ? (sample_live_directory ? 2 : 3) : 1;
    resolve_expected.source = handle_of(source);
    resolve_expected.destination = handle_of(destination);
    resolve_expected.width = width;
    resolve_expected.height = height;
    resolve_expected.sample_mode = columns ? 0 : samples == 4 ? 2 : 1;
    const bool stencil_only = format == PIPE_FORMAT_S8_UINT;
    resolve_expected.slot = stencil_only ? 5 : depth ? 4 : 0;
    resolve_expected.format = depth ? fixture->depth_format : fixture->color_format;
    resolve_expected.source_offset = 2 * source_pitch + samples * bytes_per_sample;
    resolve_expected.destination_offset = 3 * destination_pitch + 3 * bytes_per_sample;
    resolve_expected.source_step = columns ? samples * bytes_per_sample : 0;
    resolve_expected.destination_step = columns ? bytes_per_sample : 0;
    resolve_expected.source_bytes = (height - 1) * source_pitch + width * (columns ? 1 : samples) * bytes_per_sample;
    resolve_expected.destination_bytes = (height - 1) * destination_pitch + width * bytes_per_sample;
    const bool packed = depth && !stencil_only && util_format_has_stencil(util_format_description(format));
    if (stencil_only) {
        assert(pipe->screen->is_format_supported(pipe->screen, format, PIPE_TEXTURE_2D, 2, 2, image.bind));
        assert(!pipe->screen->is_format_supported(pipe->screen, format, PIPE_TEXTURE_2D, 4, 2, image.bind));
        assert(!pipe->screen->is_format_supported(pipe->screen, format, PIPE_TEXTURE_2D, 8, 8, image.bind));
        const struct pipe_surface templ = {.format = format};
        struct pipe_surface *surface = pipe->create_surface(pipe, source, &templ);
        assert(surface);
        uint8_t *pixels = bos[resolve_expected.source].data;
        memset(pixels, 0xa5, bos[resolve_expected.source].size);
        pipe->clear_depth_stencil(pipe, surface, PIPE_CLEAR_STENCIL, 0, 0x63, 1, 2, 3, 2, false);
        for (size_t i = 0; i < bos[resolve_expected.source].size; ++i) {
            const unsigned row = i / source_pitch, byte = i % source_pitch;
            const bool covered = row >= 2 && row < 4 && byte >= samples && byte < 4 * samples;
            assert(pixels[i] == (covered ? 0x63 : 0xa5));
        }
        pipe_surface_reference(&surface, NULL);
    }
    if (sample_live_directory || packed) {
        uint8_t *pixels = (uint8_t *)bos[resolve_expected.source].data;
        memset(pixels, 0xa5, bos[resolve_expected.source].size);
        memset(bos[resolve_expected.destination].data, 0x5a, bos[resolve_expected.destination].size);
        for (unsigned y = 0; y < source->height0; ++y)
            for (unsigned x = 0; x < source->width0; ++x)
                for (unsigned sample = 0; sample < samples; ++sample)
                    seed_resolve_source(pixels + y * source_pitch + (x * samples + sample) * bytes_per_sample,
                        fixture, x, y, sample);
    }
    const struct pipe_blit_info blit = {
        .src = {.resource = source, .format = format, .box = {.x = -1, .y = 1, .width = 19, .height = 18, .depth = 1}},
        .dst = {.resource = destination, .format = format, .box = {.x = 1, .y = 2, .width = 19, .height = 18, .depth = 1}},
        .mask = stencil_only ? PIPE_MASK_S : depth ? (packed ? PIPE_MASK_ZS : PIPE_MASK_Z) :
            PIPE_MASK_RGBA, .filter = PIPE_TEX_FILTER_NEAREST, .sample0_only = fixture->sample_zero,
        .scissor_enable = true, .scissor = {.minx = 3, .miny = 3,
            .maxx = typed ? 6 : columns ? 3 + passes : 21, .maxy = 3 + height},
    };
    if (packed)
        check_packed_resolve_masks(pipe, &blit, width, height, source_pitch, destination_pitch);
    const unsigned before = resolve_expected.submits;
    struct pipe_blit_info empty = blit;
    empty.scissor.maxx = empty.scissor.minx;
    pipe->blit(pipe, &empty);
    assert(resolve_expected.submits == before);
    if (fixture->name && !strcmp(fixture->name, "color-3-reuse")) {
        /* Transfer the sole Gallium reference to the wait callback. It
         * drops the mapping and closes the handle after the real ioctl. */
        resolve_expected.release_source = source;
        source = NULL;
    }
    pipe->blit(pipe, &blit);
    assert(!resolve_expected.release_source);
    assert(resolve_expected.submits == before + passes && sample_expected.waits == sample_expected.submits);
    if (columns && sample_live_directory) {
        const uint8_t *pixels = (const uint8_t *)bos[resolve_expected.destination].data;
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < passes; ++x) {
                uint8_t expected[16];
                seed_resolve_source(expected, fixture, x + 1, y + 2, 0);
                const uint8_t *pixel = pixels + (y + 3) * destination_pitch + (x + 3) * bytes_per_sample;
                assert(!memcmp(pixel, expected, bytes_per_sample));
            }
    }
    struct pipe_fence_handle *fence = NULL;
    pipe->flush(pipe, &fence, 0);
    assert(fence && pipe->screen->fence_finish(pipe->screen, pipe, fence, 0));
    pipe->screen->fence_reference(pipe->screen, &fence, NULL);
    resolve_expected.source = 0;
    pipe_resource_reference(&source, NULL);
    pipe_resource_reference(&destination, NULL);
}

enum sample_draw_variant {
    SAMPLE_DRAW_RATE,
    SAMPLE_DRAW_COVERAGE,
    SAMPLE_DRAW_RASTER_MASK,
    SAMPLE_DRAW_PIXEL_MASK,
    SAMPLE_DRAW_DISCARD,
    SAMPLE_DRAW_QUALIFIERS,
    SAMPLE_DRAW_FORCED_QUALIFIERS,
    SAMPLE_DRAW_SCREEN_LINEAR,
    SAMPLE_DRAW_TEXTURE_ARRAYS,
    SAMPLE_DRAW_TEXTURE_FORMATS,
    SAMPLE_DRAW_SAMPLER_ARRAY,
    SAMPLE_DRAW_NESTED_SAMPLER_ARRAY,
    SAMPLE_DRAW_SPECIAL_TEXTURES,
    SAMPLE_DRAW_PACKED_STENCIL,
    SAMPLE_DRAW_MSAA_ATTACHMENT,
    SAMPLE_DRAW_SAMPLE_MSAA_ATTACHMENT,
    SAMPLE_DRAW_CUBE_ATTACHMENT,
    SAMPLE_DRAW_SAMPLE_CUBE_ATTACHMENT,
    SAMPLE_DRAW_EXTENDED_MULTIPLY,
    SAMPLE_DRAW_FRAGMENT_BUFFERS,
    SAMPLE_DRAW_HALF_PACKING,
    SAMPLE_DRAW_VERTEX_NORMALIZED_PACKING,
    SAMPLE_DRAW_FRAGMENT_NORMALIZED_PACKING,
    SAMPLE_DRAW_VERTEX_BITFIELDS,
    SAMPLE_DRAW_FRAGMENT_BITFIELDS,
    SAMPLE_DRAW_TYPED_RGB,
    SAMPLE_COLOR_RESOLVES,
};

static void bind_sample_sampler_array(struct pipe_context *pipe, void *linked, bool nested)
{
    const unsigned slots[] = {nested ? 6u : 0u, nested ? 9u : 15u};
    const uint32_t colors[] = {0xff0000ff, 0xffff0000};
    const struct pipe_resource shape = {.target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_R8G8B8A8_UNORM,
        .width0 = 2, .height0 = 2, .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_SAMPLER_VIEW};
    const struct pipe_sampler_view template = {.format = shape.format, .target = shape.target,
        .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z,
        .swizzle_a = PIPE_SWIZZLE_W};
    const struct pipe_sampler_state sampler = {.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .min_img_filter = PIPE_TEX_FILTER_NEAREST, .mag_img_filter = PIPE_TEX_FILTER_NEAREST,
        .min_mip_filter = PIPE_TEX_MIPFILTER_NEAREST};
    const struct pipe_box box = {.width = 2, .height = 2, .depth = 1};
    void *state = pipe->create_sampler_state(pipe, &sampler);
    assert(state);
    for (unsigned i = 0; i < ARRAY_SIZE(slots); ++i) {
        const int slot = graphics_uniform_sampler_slot(linked, 1, 23 + slots[i]);
        struct pipe_resource *texture = pipe->screen->resource_create(pipe->screen, &shape);
        assert(slot == (int)slots[i] && texture);
        const uint32_t pixels[] = {colors[i], colors[i], colors[i], colors[i]};
        pipe->texture_subdata(pipe, texture, 0, 0, &box, pixels, 8, 16);
        struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &template);
        assert(view);
        sample_expected.sampler_handles[i] = handle_of(texture);
        sample_expected.sampler_slots[i] = slot;
        pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, slot, 1, &state);
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 1, 0, true, &view);
        pipe_resource_reference(&texture, NULL);
    }
    pipe->delete_sampler_state(pipe, state);
}

static void bind_sample_special_textures(struct pipe_context *pipe, void *linked)
{
    struct pipe_sampler_state sampler = {.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .min_img_filter = PIPE_TEX_FILTER_NEAREST, .mag_img_filter = PIPE_TEX_FILTER_NEAREST,
        .min_mip_filter = PIPE_TEX_MIPFILTER_NONE, .seamless_cube_map = true};
    void *state = pipe->create_sampler_state(pipe, &sampler);
    sampler.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_BORDER;
    sampler.border_color_is_integer = true;
    sampler.border_color.ui[0] = 73;
    void *border = pipe->create_sampler_state(pipe, &sampler);
    assert(state && border);
    for (unsigned i = 0; i < ARRAY_SIZE(sample_special_textures); ++i) {
        const struct pipe_resource shape = {.target = sample_special_textures[i].pipe_target,
            .format = sample_special_textures[i].pipe_format, .width0 = sample_special_textures[i].width,
            .height0 = sample_special_textures[i].height, .depth0 = 1, .array_size = sample_special_textures[i].layers,
            .nr_samples = sample_special_textures[i].samples, .nr_storage_samples = sample_special_textures[i].samples,
            .bind = PIPE_BIND_SAMPLER_VIEW};
        const unsigned offset = sample_special_textures[i].offset, bytes = sample_special_textures[i].bytes;
        struct pipe_resource *texture = pipe->screen->resource_create(pipe->screen, &shape);
        const int slot = graphics_uniform_sampler_slot(linked, 1, sample_special_textures[i].unit);
        const bool stencil = shape.format == PIPE_FORMAT_S8_UINT;
        /* The stencil array starts at slot three and only [1][0] is bound. */
        assert(texture && slot == (int)i + (stencil ? 2 : 0));
        const unsigned handle = handle_of(texture);
        uint8_t *data = (uint8_t *)bos[handle].data;
        memset(data, 0xa5, bos[handle].size);
        struct pipe_sampler_view template = {.format = shape.format, .target = shape.target,
            .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z,
            .swizzle_a = PIPE_SWIZZLE_W};
        if (shape.target == PIPE_BUFFER) {
            const float first[] = {0.25f, 2.0f, 3.0f};
            const float last[] = {0.75f, 5.0f, 6.0f};
            memcpy(data + offset, first, sizeof(first));
            memcpy(data + offset + bytes - sizeof(last), last, sizeof(last));
            template.u.buf.offset = offset;
            template.u.buf.size = shape.width0 - offset + 1;
            assert(!pipe->create_sampler_view(pipe, texture, &template));
            template.u.buf.size = bytes;
        } else {
            template.u.tex.first_layer = sample_special_textures[i].first_layer;
            template.u.tex.last_layer = sample_special_textures[i].last_layer;
            const struct opengpu_image_level *level = &opengpu_resource(texture)->image.level[0];
            if (shape.target == PIPE_TEXTURE_CUBE_ARRAY) {
                for (unsigned face = 0; face < shape.array_size; ++face) {
                    const uint8_t texel[] = {0, face == SAMPLE_CUBE_ARRAY_FACES - 1 ? 255 : face, 0, 255};
                    memcpy(data + face * level->plane_pitch, texel, sizeof(texel));
                }
            } else if (shape.nr_samples) {
                const unsigned sample_pitch = level->plane_pitch / shape.nr_samples;
                for (unsigned layer = 0; layer < shape.array_size; ++layer)
                    for (unsigned sample = 0; sample < shape.nr_samples; ++sample)
                        for (unsigned y = 0; y < shape.height0; ++y)
                            for (unsigned x = 0; x < shape.width0; ++x) {
                                const uint8_t blue = layer + 17 * sample + 2 * y + x;
                                const uint8_t texel[] = {0, 0, blue, 255};
                                memcpy(data + layer * level->plane_pitch + sample * sample_pitch +
                                       y * level->row_pitch + x * 4, texel, sizeof(texel));
                            }
            } else {
                for (unsigned layer = 0; layer < shape.array_size; ++layer)
                    for (unsigned y = 0; y < shape.height0; ++y)
                        for (unsigned x = 0; x < shape.width0; ++x)
                            data[layer * level->plane_pitch + y * level->row_pitch + x] = 16 * layer + 4 * y + x;
            }
        }
        struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &template);
        assert(view);
        sample_special_views.slots[i] = slot;
        sample_special_views.formats[i] = sample_special_textures[i].format;
        sample_special_views.targets[i] = sample_special_textures[i].target;
        sample_special_views.samples[i] = sample_special_textures[i].samples;
        sample_special_views.texels[i] = (struct drm_opengpu_compute_uniform_view){
            .handle = handle, .offset = offset, .bytes = bytes};
        if (shape.target == PIPE_BUFFER) {
            const int vertex_slot = graphics_uniform_sampler_slot(linked, 0, sample_special_textures[i].unit);
            assert(vertex_slot == 0);
            pipe->set_sampler_views(pipe, PIPE_SHADER_VERTEX, vertex_slot, 1, 0, false, &view);
            sample_special_views.vertex_buffer = true;
        }
        pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, slot, 1, stencil ? &border : &state);
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 1, 0, true, &view);
        pipe_resource_reference(&texture, NULL);
    }
    pipe->delete_sampler_state(pipe, border);
    pipe->delete_sampler_state(pipe, state);
}

static void bind_sample_packed_stencil(struct pipe_context *pipe, void *linked)
{
    const struct {
        enum pipe_format depth, stencil;
        unsigned native_depth, native_stencil, bytes;
        uint32_t texel[2];
    } formats[] = {
        {PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_X24S8_UINT,
            OPENGPU_TEXTURE_FORMAT_DEPTH24_STENCIL8, OPENGPU_TEXTURE_FORMAT_X24_STENCIL8, 4, {0x40ffffff}},
        {PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, PIPE_FORMAT_X32_S8X24_UINT,
            OPENGPU_TEXTURE_FORMAT_DEPTH32F_STENCIL8, OPENGPU_TEXTURE_FORMAT_X32_STENCIL8_X24, 8,
            {0x3f000000, 0xa5b6c7c0}},
    };
    const unsigned units[][2] = {{3, 7}, {11, 15}};
    const struct pipe_sampler_state sampler = {.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .min_img_filter = PIPE_TEX_FILTER_NEAREST, .mag_img_filter = PIPE_TEX_FILTER_NEAREST,
        .min_mip_filter = PIPE_TEX_MIPFILTER_NONE};
    void *state = pipe->create_sampler_state(pipe, &sampler);
    assert(state);
    for (unsigned f = 0; f < ARRAY_SIZE(formats); ++f) {
        const struct pipe_resource shape = {.target = PIPE_TEXTURE_2D_ARRAY, .format = formats[f].depth,
            .width0 = 2, .height0 = 2, .depth0 = 1, .array_size = 3,
            .bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_DEPTH_STENCIL};
        struct pipe_resource *texture = pipe->screen->resource_create(pipe->screen, &shape);
        assert(texture);
        const unsigned handle = handle_of(texture), bytes = formats[f].bytes;
        const struct opengpu_image_level *level = &opengpu_resource(texture)->image.level[0];
        assert(level->plane_pitch == 128 && level->row_pitch == 64);
        memset(bos[handle].data, 0xa5, bos[handle].size);
        memcpy(bos[handle].data + 2 * level->plane_pitch + level->row_pitch + bytes, formats[f].texel, bytes);
        for (unsigned stencil = 0; stencil < 2; ++stencil) {
            const unsigned i = 2 * f + stencil;
            const int slot = graphics_uniform_sampler_slot(linked, 1, units[f][stencil]);
            assert(slot == (int)i);
            const struct pipe_sampler_view template = {
                .target = shape.target, .format = stencil ? formats[f].stencil : formats[f].depth,
                .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y,
                .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
                .u.tex = {.first_layer = 1, .last_layer = 2},
            };
            struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &template);
            assert(view);
            sample_special_views.slots[i] = slot;
            sample_special_views.formats[i] = stencil ? formats[f].native_stencil : formats[f].native_depth;
            sample_special_views.targets[i] = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY;
            sample_special_views.texels[i] = (struct drm_opengpu_compute_uniform_view){
                .handle = handle, .offset = 128, .bytes = 192 + 2 * bytes,
            };
            pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, slot, 1, &state);
            pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 1, 0, true, &view);
        }
        pipe_resource_reference(&texture, NULL);
    }
    pipe->delete_sampler_state(pipe, state);
}

static void bind_sample_format_views(struct pipe_context *pipe, void *linked)
{
    static const enum pipe_format packed[] = {PIPE_FORMAT_R11G11B10_FLOAT, PIPE_FORMAT_R9G9B9E5_FLOAT};
    static const unsigned packed_native[] = {OPENGPU_TEXTURE_FORMAT_R11F_G11F_B10F, OPENGPU_TEXTURE_FORMAT_RGB9_E5};
    static const enum pipe_format snorm[] = {
        PIPE_FORMAT_R8_SNORM, PIPE_FORMAT_R8G8_SNORM, PIPE_FORMAT_R8G8B8_SNORM, PIPE_FORMAT_R8G8B8A8_SNORM,
    };
    static const unsigned snorm_native[] = {
        OPENGPU_TEXTURE_FORMAT_R8_SNORM, OPENGPU_TEXTURE_FORMAT_RG8_SNORM,
        OPENGPU_TEXTURE_FORMAT_RGB8_SNORM, OPENGPU_TEXTURE_FORMAT_RGBA8_SNORM,
    };
    static const struct {
        enum pipe_format pipe;
        unsigned native, bytes;
    } depth_formats[] = {
        {PIPE_FORMAT_Z16_UNORM, OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16, 2},
        {PIPE_FORMAT_Z24X8_UNORM, OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT24, 4},
        {PIPE_FORMAT_Z24_UNORM_S8_UINT, OPENGPU_TEXTURE_FORMAT_DEPTH24_STENCIL8, 4},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(sample_format_views); ++i) {
        const unsigned c = sample_format_case;
        const unsigned d = c % ARRAY_SIZE(depth_formats);
        const bool volume = i == 1, shadow_cube = i == 2;
        const enum pipe_format format = volume ? snorm[c] :
            shadow_cube ? depth_formats[d].pipe : packed[c % ARRAY_SIZE(packed)];
        const unsigned native = volume ? snorm_native[c] :
            shadow_cube ? depth_formats[d].native : packed_native[c % ARRAY_SIZE(packed_native)];
        const unsigned bytes = volume ? c + 1 : shadow_cube ? depth_formats[d].bytes : 4;
        const enum pipe_texture_target target = volume ? PIPE_TEXTURE_3D :
            shadow_cube ? PIPE_TEXTURE_CUBE : PIPE_TEXTURE_2D;
        const struct pipe_resource shape = {.target = target, .format = format,
            .width0 = 2, .height0 = 2, .depth0 = volume ? 2 : 1, .array_size = shadow_cube ? 6 : 1, .last_level = 1,
            .bind = PIPE_BIND_SAMPLER_VIEW};
        struct pipe_resource *texture = pipe->screen->resource_create(pipe->screen, &shape);
        assert(texture);
        for (unsigned mip = 0; mip < 2; ++mip) {
            const unsigned extent = 2 >> mip, pitch = extent * bytes;
            const unsigned depth = mip ? 1 : shape.depth0;
            struct pipe_box box = {.width = extent, .height = extent, .depth = 1};
            for (unsigned z = 0; z < depth * shape.array_size; ++z) {
                uint8_t texels[16];
                memset(texels, 0x80 + 16 * mip + z, sizeof(texels));
                box.z = z;
                pipe->texture_subdata(pipe, texture, mip, 0, &box, texels, pitch, pitch * extent);
            }
        }
        const struct pipe_sampler_view template = {.format = format, .target = shape.target,
            .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y,
            .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
            .u.tex = {.last_level = 1, .last_layer = shape.array_size - 1}};
        struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &template);
        const struct pipe_sampler_state sampler = {.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
            .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
            .min_img_filter = PIPE_TEX_FILTER_LINEAR, .mag_img_filter = PIPE_TEX_FILTER_LINEAR,
            .min_mip_filter = PIPE_TEX_MIPFILTER_LINEAR, .max_lod = 1.0f, .seamless_cube_map = shadow_cube,
            .compare_mode = shadow_cube ? PIPE_TEX_COMPARE_R_TO_TEXTURE : PIPE_TEX_COMPARE_NONE,
            .compare_func = PIPE_FUNC_LEQUAL};
        void *state = pipe->create_sampler_state(pipe, &sampler);
        const int slot = graphics_uniform_sampler_slot(linked, 1, volume ? 9 : shadow_cube ? 11 : 2);
        assert(view && state && slot >= 0);
        sample_format_views[i].handle = handle_of(texture);
        sample_format_views[i].slot = slot;
        sample_format_views[i].format = native;
        sample_format_views[i].bytes = bytes;
        pipe_resource_reference(&texture, NULL);
        pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, slot, 1, &state);
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 1, 0, true, &view);
        pipe->delete_sampler_state(pipe, state);
    }
}

static void bind_sample_texture_arrays(struct pipe_context *pipe, void *linked)
{
    for (unsigned i = 0; i < ARRAY_SIZE(sample_array_units); ++i) {
        const enum pipe_format format = sample_array_formats[i];
        const struct pipe_resource shape = {.target = PIPE_TEXTURE_2D_ARRAY, .format = format,
            .width0 = 2, .height0 = 2, .depth0 = 1, .array_size = 4, .last_level = 1,
            .bind = PIPE_BIND_SAMPLER_VIEW | (i ? PIPE_BIND_DEPTH_STENCIL : PIPE_BIND_RENDER_TARGET)};
        struct pipe_resource *texture = pipe->screen->resource_create(pipe->screen, &shape);
        assert(texture);
        sample_expected.arrays[i] = handle_of(texture);
        struct bo *backing = &bos[sample_expected.arrays[i]];
        memset(backing->data, 0xa5, backing->size);
        const unsigned bytes = i ? 2 : 4;
        for (unsigned mip = 0; mip < 2; ++mip) {
            const unsigned size = 2 >> mip, pitch = size * bytes;
            struct pipe_box box = {.width = size, .height = size, .depth = 1};
            for (unsigned layer = 0; layer < shape.array_size; ++layer) {
                uint8_t data[16];
                memset(data, 16 * mip + 64 * i + layer, sizeof(data));
                box.z = layer;
                pipe->texture_subdata(pipe, texture, mip, 0, &box, data, pitch, pitch * size);
            }
        }
        struct pipe_surface attachment = {.format = format,
            .u.tex = {.level = 1, .first_layer = ARRAY_RENDER_LAYER - 1, .last_layer = ARRAY_RENDER_LAYER}};
        assert(!pipe->create_surface(pipe, texture, &attachment));
        attachment.u.tex.first_layer = ARRAY_RENDER_LAYER;
        struct pipe_surface *surface = pipe->create_surface(pipe, texture, &attachment);
        assert(surface);
        if (i) {
            pipe->clear_depth_stencil(pipe, surface, PIPE_CLEAR_DEPTH, 0, 0, 0, 0, 1, 1, false);
        } else {
            const union pipe_color_union black = {0};
            pipe->clear_render_target(pipe, surface, &black, 0, 0, 1, 1, false);
        }
        pipe_surface_reference(&surface, NULL);
        for (unsigned mip = 0; mip < 2; ++mip) {
            const unsigned size = 2 >> mip;
            for (unsigned layer = 0; layer < shape.array_size; ++layer) {
                const uint8_t expected = mip && layer == ARRAY_RENDER_LAYER ? 0 : 16 * mip + 64 * i + layer;
                for (unsigned row = 0; row < size; ++row) {
                    const unsigned offset = mip * 512 + (layer * size + row) * 64;
                    for (unsigned x = 0; x < 64; ++x)
                        assert((uint8_t)backing->data[offset + x] == (x < size * bytes ? expected : 0xa5));
                }
            }
        }
        const struct pipe_sampler_view template = {.format = format, .target = PIPE_TEXTURE_2D_ARRAY,
            .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y,
            .swizzle_b = PIPE_SWIZZLE_Z, .swizzle_a = PIPE_SWIZZLE_W,
            .u.tex = {.last_level = 1, .first_layer = 1, .last_layer = 2}};
        struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &template);
        assert(view);
        pipe_resource_reference(&texture, NULL);
        const struct pipe_sampler_state sampler = {.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
            .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .min_img_filter = PIPE_TEX_FILTER_LINEAR,
            .mag_img_filter = PIPE_TEX_FILTER_LINEAR, .min_mip_filter = PIPE_TEX_MIPFILTER_NEAREST,
            .max_lod = 1.0f, .compare_mode = i ? PIPE_TEX_COMPARE_R_TO_TEXTURE : PIPE_TEX_COMPARE_NONE,
            .compare_func = PIPE_FUNC_LESS};
        void *state = pipe->create_sampler_state(pipe, &sampler);
        assert(state);
        const int slot = graphics_uniform_sampler_slot(linked, 1, sample_array_units[i]);
        assert(slot >= 0);
        sample_expected.array_slots[i] = slot;
        pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, slot, 1, &state);
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 1, 0, true, &view);
        pipe->delete_sampler_state(pipe, state);
    }
}

static void upload_cube_attachment(struct pipe_context *pipe, struct pipe_resource *texture)
{
    uint32_t face_texels[WIDTH * HEIGHT * 4];
    for (unsigned mip = 0; mip < 2; ++mip) {
        const unsigned size = WIDTH * 2 >> mip;
        for (unsigned face = 0; face < CUBE_ARRAY_FACES; ++face) {
            const uint32_t pixel = (21u + 7u * face + 48u * mip) |
                (32u + 9u * face + 64u * mip) << 8 | (48u + 11u * face + 32u * mip) << 16 | 0xff000000u;
            for (unsigned i = 0; i < size * size; ++i)
                face_texels[i] = pixel;
            const struct pipe_box box = {.z = face, .width = size, .height = size, .depth = 1};
            pipe->texture_subdata(pipe, texture, mip, 0, &box, face_texels,
                size * sizeof(pixel), size * size * sizeof(pixel));
        }
    }
}

static void *bind_sample_cube_attachment(struct pipe_context *pipe, void *linked)
{
    struct pipe_resource *texture = sample_cube_attachment.texture;
    const struct pipe_sampler_view template = {.format = texture->format, .target = texture->target,
        .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z,
        .swizzle_a = PIPE_SWIZZLE_W, .u.tex = {.last_layer = CUBE_ARRAY_FACES - 1, .last_level = 1}};
    const struct pipe_sampler_state sampler = {.wrap_s = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .wrap_t = PIPE_TEX_WRAP_CLAMP_TO_EDGE, .wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE,
        .min_img_filter = PIPE_TEX_FILTER_NEAREST, .mag_img_filter = PIPE_TEX_FILTER_NEAREST,
        .min_mip_filter = PIPE_TEX_MIPFILTER_NEAREST, .max_lod = 1.0f};
    const int slot = graphics_uniform_sampler_slot(linked, 1, 11);
    struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &template);
    void *state = pipe->create_sampler_state(pipe, &sampler);
    assert(slot >= 0 && view && state);
    sample_cube_attachment.slot = slot;
    pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 1, 0, true, &view);
    pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, slot, 1, &state);
    return state;
}

static void sample_draw_case(struct pipe_context *pipe, const char *directory, unsigned samples, enum sample_draw_variant variant,
    unsigned raster_mask)
{
    struct pipe_screen *screen = pipe->screen;
    const bool texture_arrays = variant == SAMPLE_DRAW_TEXTURE_ARRAYS;
    const bool texture_formats = variant == SAMPLE_DRAW_TEXTURE_FORMATS;
    const bool nested_sampler_array = variant == SAMPLE_DRAW_NESTED_SAMPLER_ARRAY;
    const bool sampler_array = variant == SAMPLE_DRAW_SAMPLER_ARRAY || nested_sampler_array;
    const bool special_textures = variant == SAMPLE_DRAW_SPECIAL_TEXTURES;
    const bool packed_stencil = variant == SAMPLE_DRAW_PACKED_STENCIL;
    const bool render_msaa = variant == SAMPLE_DRAW_MSAA_ATTACHMENT;
    const bool sample_msaa = variant == SAMPLE_DRAW_SAMPLE_MSAA_ATTACHMENT;
    const bool render_cube = variant == SAMPLE_DRAW_CUBE_ATTACHMENT;
    const bool sample_cube = variant == SAMPLE_DRAW_SAMPLE_CUBE_ATTACHMENT;
    const bool typed_rgb = variant == SAMPLE_DRAW_TYPED_RGB;
    const bool extended_multiply = variant == SAMPLE_DRAW_EXTENDED_MULTIPLY;
    const bool vertex_bitfields = variant == SAMPLE_DRAW_VERTEX_BITFIELDS;
    const bool vertex_normalized_packing = variant == SAMPLE_DRAW_VERTEX_NORMALIZED_PACKING;
    const bool normalized_packing = vertex_normalized_packing || variant == SAMPLE_DRAW_FRAGMENT_NORMALIZED_PACKING;
    const bool bitfields = vertex_bitfields || variant == SAMPLE_DRAW_FRAGMENT_BITFIELDS;
    const bool buffered = variant == SAMPLE_DRAW_FRAGMENT_BUFFERS;
    const bool integer_output = buffered || extended_multiply || bitfields || normalized_packing ||
        variant == SAMPLE_DRAW_HALF_PACKING;
    const bool coverage = variant != SAMPLE_DRAW_RATE && !typed_rgb && !texture_arrays && !texture_formats && !sampler_array &&
        !special_textures && !packed_stencil && !render_msaa && !sample_msaa && !render_cube && !sample_cube &&
        !integer_output;
    const bool array_attachments = texture_arrays && samples == 1;
    const bool has_depth = coverage || array_attachments;
    const bool pixel_mask = variant == SAMPLE_DRAW_PIXEL_MASK;
    const bool forced_interpolation = variant == SAMPLE_DRAW_FORCED_QUALIFIERS;
    const bool screen_linear = variant == SAMPLE_DRAW_SCREEN_LINEAR;
    const bool qualifiers = variant == SAMPLE_DRAW_QUALIFIERS || forced_interpolation || screen_linear;
    const float locations[3][4][2] = {
        {{.5f, .5f}}, {{.25f, .25f}, {.75f, .75f}},
        {{.25f, .25f}, {.75f, .25f}, {.25f, .75f}, {.75f, .75f}},
    };
    const unsigned sample_mode = samples == 4 ? 2 : samples == 2 ? 1 : 0;
    const unsigned full_mask = (1u << samples) - 1u;
    sample_expected.raster_mask = (raster_mask & full_mask) == full_mask ? 0 : 16u | (raster_mask & full_mask);
    pipe->set_sample_mask(pipe, raster_mask);
    assert(pipe->get_sample_position);
    for (unsigned sample = 0; sample < samples; ++sample) {
        float position[2] = {-1.0f, -1.0f};
        pipe->get_sample_position(pipe, samples, sample, position);
        assert(position[0] == locations[sample_mode][sample][0] && position[1] == locations[sample_mode][sample][1]);
    }
    char vertex[4096], fragment[4096];
    const bool linked_nir = sampler_array || special_textures || packed_stencil || render_msaa || sample_msaa ||
        render_cube || sample_cube || integer_output || typed_rgb;
    path(vertex, directory, buffered ? "buffers.vert" : bitfields ? "integer-bitfields.vert" :
        normalized_packing ? "normalized-packing.vert" :
        integer_output || typed_rgb ? "extended-multiply.vert" : special_textures ? "special-textures.vert" :
        linked_nir ? "sampler-array.vert" :
        screen_linear ? "screen-linear-locations.vert" : qualifiers ? "sample-qualifier-locations.vert" :
        "sample-qualifier.vert");
    const char *const fragments[] = {
        [SAMPLE_DRAW_RATE] = "minimum-sample-rate.frag",
        [SAMPLE_DRAW_COVERAGE] = "alpha-to-coverage.frag",
        [SAMPLE_DRAW_RASTER_MASK] = "raster-sample-mask.frag",
        [SAMPLE_DRAW_PIXEL_MASK] = "pixel-sample-output.frag",
        [SAMPLE_DRAW_DISCARD] = "discard-depth.frag",
        [SAMPLE_DRAW_TEXTURE_ARRAYS] = "texture-arrays.frag",
        [SAMPLE_DRAW_TEXTURE_FORMATS] = "texture-formats.frag",
        [SAMPLE_DRAW_SAMPLER_ARRAY] = "sampler-array.frag",
        [SAMPLE_DRAW_NESTED_SAMPLER_ARRAY] = "nested-sampler-array.frag",
        [SAMPLE_DRAW_SPECIAL_TEXTURES] = "special-textures.frag",
        [SAMPLE_DRAW_PACKED_STENCIL] = "packed-stencil.frag",
        [SAMPLE_DRAW_MSAA_ATTACHMENT] = "msaa-attachment.frag",
        [SAMPLE_DRAW_SAMPLE_MSAA_ATTACHMENT] = "msaa-attachment-fetch.frag",
        [SAMPLE_DRAW_CUBE_ATTACHMENT] = "cube-array-attachment.frag",
        [SAMPLE_DRAW_SAMPLE_CUBE_ATTACHMENT] = "cube-array-attachment-fetch.frag",
        [SAMPLE_DRAW_TYPED_RGB] = "typed-rgb.frag",
        [SAMPLE_DRAW_EXTENDED_MULTIPLY] = "extended-multiply.frag",
        [SAMPLE_DRAW_FRAGMENT_BUFFERS] = "buffers.frag",
        [SAMPLE_DRAW_HALF_PACKING] = "half-packing.frag",
        [SAMPLE_DRAW_VERTEX_NORMALIZED_PACKING] = "normalized-packing.frag",
        [SAMPLE_DRAW_FRAGMENT_NORMALIZED_PACKING] = "normalized-packing.frag",
        [SAMPLE_DRAW_VERTEX_BITFIELDS] = "integer-bitfields.frag",
        [SAMPLE_DRAW_FRAGMENT_BITFIELDS] = "integer-bitfields.frag",
    };
    path(fragment, directory, screen_linear ? "screen-linear-locations.frag" :
        qualifiers ? "sample-qualifier-locations.frag" : fragments[variant]);
    void *linked = buffered ? graphics_uniform_compile_buffers(vertex, fragment, NULL) :
        linked_nir ? graphics_uniform_compile_linked_nir(vertex, fragment) :
        graphics_uniform_compile(vertex, fragment, NULL);
    assert(linked);
    struct pipe_shader_state vs_state = {.type = PIPE_SHADER_IR_TGSI, .tokens = graphics_uniform_tokens(linked, 0)};
    struct pipe_shader_state fs_state = {.type = PIPE_SHADER_IR_TGSI, .tokens = graphics_uniform_tokens(linked, 1)};
    if (linked_nir) {
        vs_state.type = fs_state.type = PIPE_SHADER_IR_NIR;
        vs_state.ir.nir = graphics_uniform_take_nir(linked, 0);
        fs_state.ir.nir = graphics_uniform_take_nir(linked, 1);
        assert(vs_state.ir.nir && fs_state.ir.nir);
    }
    void *vs = pipe->create_vs_state(pipe, &vs_state), *fs = pipe->create_fs_state(pipe, &fs_state);
    assert(vs && fs);
    pipe->bind_vs_state(pipe, vs);
    pipe->bind_fs_state(pipe, fs);
    if (texture_arrays)
        bind_sample_texture_arrays(pipe, linked);
    if (texture_formats)
        bind_sample_format_views(pipe, linked);
    if (sampler_array)
        bind_sample_sampler_array(pipe, linked, nested_sampler_array);
    if (special_textures) {
        bind_sample_special_textures(pipe, linked);
        const unsigned components = graphics_uniform_components(linked, 1);
        const unsigned selection[4] = {1};
        assert(components && components <= ARRAY_SIZE(selection));
        graphics_uniform_defaults(linked, pipe, 1, selection, components);
    }
    if (packed_stencil)
        bind_sample_packed_stencil(pipe, linked);
    void *cube_sampler = sample_cube ? bind_sample_cube_attachment(pipe, linked) : NULL;
    if (sample_msaa) {
        struct pipe_resource *texture = sample_msaa_attachment.texture;
        const struct pipe_sampler_view template = {.format = texture->format, .target = texture->target,
            .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z,
            .swizzle_a = PIPE_SWIZZLE_W, .u.tex = {.first_layer = 1, .last_layer = ARRAY_RENDER_LAYER}};
        const int slot = graphics_uniform_sampler_slot(linked, 1, 11);
        struct pipe_sampler_view *view = pipe->create_sampler_view(pipe, texture, &template);
        assert(slot >= 0 && view);
        sample_msaa_attachment.slot = slot;
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 1, 0, true, &view);

        const struct pipe_resource planar_template = {.target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_R8G8B8A8_UNORM,
            .width0 = 2, .height0 = 2, .depth0 = 1, .array_size = 1, .nr_samples = 2, .nr_storage_samples = 2,
            .bind = PIPE_BIND_SAMPLER_VIEW};
        struct pipe_resource *planar = screen->resource_create(screen, &planar_template);
        const int planar_slot = graphics_uniform_sampler_slot(linked, 1, 12);
        assert(planar && planar_slot > slot);
        const unsigned handle = handle_of(planar);
        const unsigned last_texel = 128 + 64 + 4;
        const uint8_t blue[] = {0, 0, 211, 255};
        assert(bos[handle].size >= last_texel + sizeof(blue));
        memset(bos[handle].data, 0xa5, bos[handle].size);
        memcpy((uint8_t *)bos[handle].data + last_texel, blue, sizeof(blue));
        const struct pipe_sampler_view planar_view = {.format = planar->format, .target = planar->target,
            .swizzle_r = PIPE_SWIZZLE_X, .swizzle_g = PIPE_SWIZZLE_Y, .swizzle_b = PIPE_SWIZZLE_Z,
            .swizzle_a = PIPE_SWIZZLE_W};
        view = pipe->create_sampler_view(pipe, planar, &planar_view);
        assert(view);
        sample_msaa_attachment.planar_slot = planar_slot;
        sample_msaa_attachment.planar_view = (struct drm_opengpu_compute_uniform_view){
            .handle = handle, .bytes = last_texel + sizeof(blue),
        };
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, planar_slot, 1, 0, true, &view);
        pipe_resource_reference(&planar, NULL);
        unsigned values[4] = {sample_msaa_attachment.samples - 1};
        const unsigned components = graphics_uniform_components(linked, 1);
        assert(components && components <= ARRAY_SIZE(values));
        graphics_uniform_defaults(linked, pipe, 1, values, components);
    }

    /* Mesa stores GLES RGB8 as RGBX8. Ask Gallium directly for three-channel
     * storage at all three widths and keep the adjacent bytes guarded. */
    const enum pipe_format rgb_formats[] = {PIPE_FORMAT_R8G8B8_UNORM, PIPE_FORMAT_R16G16B16_FLOAT,
        PIPE_FORMAT_R32G32B32_FLOAT, PIPE_FORMAT_R32G32B32A32_FLOAT};
    struct pipe_framebuffer_state fb = {.width = WIDTH, .height = HEIGHT, .samples = samples,
        .nr_cbufs = typed_rgb ? ARRAY_SIZE(rgb_formats) : coverage ? 2 : 1};
    struct pipe_resource templ = {.target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_R32G32B32A32_FLOAT,
        .width0 = WIDTH, .height0 = HEIGHT, .depth0 = 1, .array_size = 1,
        .nr_samples = samples, .nr_storage_samples = samples, .bind = PIPE_BIND_RENDER_TARGET};
    struct pipe_surface surface = {0};
    if (array_attachments) {
        templ.target = PIPE_TEXTURE_2D_ARRAY;
        templ.width0 *= 2;
        templ.height0 *= 2;
        templ.array_size = 3;
        templ.last_level = 1;
        surface.u.tex.level = 1;
        surface.u.tex.first_layer = surface.u.tex.last_layer = ARRAY_RENDER_LAYER;
    }
    sample_msaa_attachment.rendering = render_msaa;
    if (render_msaa) {
        templ.target = PIPE_TEXTURE_2D_ARRAY;
        templ.array_size = ARRAY_RENDER_LAYER + 1;
        templ.bind |= PIPE_BIND_SAMPLER_VIEW;
        surface.u.tex.first_layer = surface.u.tex.last_layer = ARRAY_RENDER_LAYER;
    }
    sample_cube_attachment.rendering = render_cube;
    if (render_cube) {
        templ.target = PIPE_TEXTURE_CUBE_ARRAY;
        templ.width0 *= 2;
        templ.height0 *= 2;
        templ.array_size = CUBE_ARRAY_FACES;
        templ.last_level = surface.u.tex.level = 1;
        templ.bind |= PIPE_BIND_SAMPLER_VIEW;
        surface.u.tex.first_layer = surface.u.tex.last_layer = CUBE_ARRAY_RENDER_FACE;
    }
    for (unsigned i = 0; i < fb.nr_cbufs; ++i) {
        templ.format = typed_rgb ? rgb_formats[i] : integer_output ? PIPE_FORMAT_R32G32B32A32_UINT :
            (coverage && i == 0) || render_msaa || render_cube ?
            PIPE_FORMAT_R8G8B8A8_UNORM : PIPE_FORMAT_R32G32B32A32_FLOAT;
        struct pipe_resource *image = screen->resource_create(screen, &templ);
        surface.format = templ.format;
        assert(image);
        if (render_msaa) {
            assert(!sample_msaa_attachment.texture);
            pipe_resource_reference(&sample_msaa_attachment.texture, image);
            sample_msaa_attachment.samples = samples;
        }
        sample_expected.color[i] = handle_of(image);
        memset(bos[sample_expected.color[i]].data, 0xa5, bos[sample_expected.color[i]].size);
        if (render_cube) {
            assert(!sample_cube_attachment.texture);
            pipe_resource_reference(&sample_cube_attachment.texture, image);
            upload_cube_attachment(pipe, image);
        }
        fb.cbufs[i] = pipe->create_surface(pipe, image, &surface);
        assert(fb.cbufs[i]);
        pipe_resource_reference(&image, NULL);
    }
    sample_expected.depth = 0;
    if (has_depth) {
        templ.format = coverage ? PIPE_FORMAT_Z24_UNORM_S8_UINT : PIPE_FORMAT_Z16_UNORM;
        templ.bind = PIPE_BIND_DEPTH_STENCIL;
        assert(!screen->is_format_supported(screen, templ.format, templ.target, 4, 2, templ.bind));
        struct pipe_resource *image = screen->resource_create(screen, &templ);
        surface.format = templ.format;
        assert(image);
        sample_expected.depth = handle_of(image);
        memset(bos[sample_expected.depth].data, 0xa5, bos[sample_expected.depth].size);
        fb.zsbuf = pipe->create_surface(pipe, image, &surface);
        assert(fb.zsbuf);
        pipe_resource_reference(&image, NULL);
    }
    pipe->set_framebuffer_state(pipe, &fb);
    union pipe_color_union color = integer_output ? (union pipe_color_union){.ui = {7, 11, 13, 17}} :
        (union pipe_color_union){.f = {0.25f, 0.5f, 0.75f, 1}};
    if (typed_rgb)
        color = (union pipe_color_union){0};
    const unsigned clear_flags = (PIPE_CLEAR_COLOR0 * ((1u << fb.nr_cbufs) - 1)) |
        (has_depth ? PIPE_CLEAR_DEPTHSTENCIL : 0);
    pipe->clear(pipe, clear_flags, NULL, &color, 0.75, 0x5a);
    if (coverage) {
        const uint32_t rgba8 = 0xffbf8040u, packed_depth = 0x5abfffffu;
        for (unsigned sample = 0; sample < samples; ++sample) {
            assert(!memcmp(bos[sample_expected.color[0]].data + sample * 4, &rgba8, sizeof(rgba8)));
            assert(!memcmp(bos[sample_expected.depth].data + sample * 4, &packed_depth, sizeof(packed_depth)));
        }
        if (samples > 1) {
            const struct bo *color_image = &bos[sample_expected.color[0]];
            const struct bo *depth_image = &bos[sample_expected.depth];
            assert((unsigned char)color_image->data[color_image->size - 1] == 0xa5);
            assert((unsigned char)depth_image->data[depth_image->size - 1] == 0xa5);
        }
    }
    const struct pipe_blend_state blend = {.rt = {{.colormask = PIPE_MASK_RGBA}}, .alpha_to_coverage = coverage};
    const struct pipe_rasterizer_state rast = {.front_ccw = 1, .half_pixel_center = 1, .multisample = 1,
        .scissor = typed_rgb || buffered, .force_persample_interp = forced_interpolation,
        .depth_clip_near = 1, .depth_clip_far = 1};
    const struct pipe_depth_stencil_alpha_state dsa = {.depth_enabled = has_depth, .depth_func = PIPE_FUNC_LESS,
        .depth_writemask = has_depth};
    void *bs = pipe->create_blend_state(pipe, &blend), *rs = pipe->create_rasterizer_state(pipe, &rast);
    void *ds = pipe->create_depth_stencil_alpha_state(pipe, &dsa);
    assert(bs && rs && ds);
    pipe->bind_blend_state(pipe, bs);
    pipe->bind_rasterizer_state(pipe, rs);
    pipe->bind_depth_stencil_alpha_state(pipe, ds);

    if (typed_rgb) {
        const struct pipe_scissor_state rect = {.minx = 1, .miny = 1, .maxx = 4, .maxy = 3};
        pipe->set_scissor_states(pipe, 0, 1, &rect);
    }
    if (buffered) {
        const struct pipe_scissor_state rect = {.maxx = 2, .maxy = 2};
        pipe->set_scissor_states(pipe, 0, 1, &rect);
        struct opengpu_native_joint_view result = view(screen, 20, 256), counter = view(screen, 32, 16);
        const struct pipe_shader_buffer output = {result.resource, result.offset, result.bytes};
        const struct pipe_shader_buffer atomics = {counter.resource, counter.offset, counter.bytes};
        memset(map_view(&result), 0, result.bytes);
        memset(map_view(&counter), 0, counter.bytes);
        pipe->set_shader_buffers(pipe, PIPE_SHADER_FRAGMENT, 1, 1, &output, 1);
        pipe->set_hw_atomic_buffers(pipe, 0, 1, &atomics);
        sample_expected.storage[1] = handle_of(result.resource);
        sample_expected.counter = handle_of(counter.resource);
        pipe_resource_reference(&result.resource, NULL);
        pipe_resource_reference(&counter.resource, NULL);
    }
    struct opengpu_native_joint_view vertices = view(screen, 48, 64), indices = view(screen, 8, 0);
    const float triangle[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    const float qualifier_triangle[] = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 0, 0, 1};
    const float screen_linear_triangle[] = {-3, -1, 0, 1, 2, -2, 0, 2, -12, 4, 0, 4};
    const uint16_t elements[] = {0xbeef, 1, 2, 3};
    memcpy(map_view(&vertices), screen_linear ? screen_linear_triangle :
        qualifiers ? qualifier_triangle : triangle, sizeof(triangle));
    memcpy(map_view(&indices), elements, sizeof(elements));
    const struct pipe_vertex_buffer vb = {.stride = 16, .buffer_offset = vertices.offset,
        .buffer.resource = vertices.resource};
    const struct pipe_vertex_element ve = {.src_format = PIPE_FORMAT_R32G32B32A32_FLOAT};
    pipe->set_vertex_buffers(pipe, 0, 1, 0, false, &vb);
    void *elements_state = pipe->create_vertex_elements_state(pipe, 1, &ve);
    assert(elements_state);
    pipe->bind_vertex_elements_state(pipe, elements_state);
    sample_expected.vertex = handle_of(vertices.resource);
    sample_expected.indices = handle_of(indices.resource);
    sample_expected.coverage = coverage;
    sample_expected.array_attachments = array_attachments;
    sample_expected.extended_multiply = extended_multiply;
    sample_expected.qualifiers = qualifiers;
    sample_expected.linear_mask = screen_linear ? (UINT64_C(3) << 52) | (UINT64_C(1) << 56) : 0;
    sample_expected.forced_interpolation = forced_interpolation;
    sample_expected.sample_mode = sample_mode;
    sample_expected.interpolation_version = qualifiers ? 1 : 0;
    const struct pipe_draw_info info = {.mode = PIPE_PRIM_TRIANGLES, .instance_count = 1,
        .index_size = 2, .index.resource = indices.resource};
    const struct pipe_draw_start_count_bias draw = {.start = 1, .count = 3, .index_bias = -1};
    const unsigned last_minimum = special_textures || packed_stencil || render_msaa || sample_msaa || render_cube || sample_cube ||
        (integer_output && !buffered) || typed_rgb ||
        (sampler_array && sample_live_directory) ? 1u :
        !coverage || (pixel_mask && !sample_live_directory) ? 2u : 1u;
    for (unsigned minimum = 1; minimum <= last_minimum; ++minimum) {
        if (buffered) {
            if (minimum == 2) assert(!opengpu_pipe_set_fragment_buffer_bounds(pipe, 1));
            struct opengpu_native_joint_view src = view(screen, 4, 256);
            const struct pipe_shader_buffer storage = {src.resource, src.offset, src.bytes};
            *(uint32_t *)map_view(&src) = minimum + 2;
            pipe->set_shader_buffers(pipe, PIPE_SHADER_FRAGMENT, 0, 1, &storage, 0);
            assert(sample_expected.storage[0] != handle_of(src.resource));
            sample_expected.storage[0] = handle_of(src.resource);
            pipe_resource_reference(&src.resource, NULL);
        }
        if (sampler_array) {
            if (!sample_live_directory) {
                /* The nested shader puts selected's low bits in the outer dimension. */
                const unsigned selectors[] = {nested_sampler_array ? 9u : 0u, nested_sampler_array ? 6u : 15u};
                sample_expected.sampler_index = selectors[minimum - 1];
            }
            const unsigned components = graphics_uniform_components(linked, 1);
            unsigned values[4] = {sample_expected.sampler_index};
            assert(components && components <= ARRAY_SIZE(values));
            graphics_uniform_defaults(linked, pipe, 1, values, components);
        }
        pipe->set_min_samples(pipe, minimum);
        sample_expected.fragment_version = pixel_mask ? 8 : 4;
        if (typed_rgb || render_cube || vertex_bitfields || vertex_normalized_packing)
            sample_expected.fragment_version = OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_CENTER;
        if (variant == SAMPLE_DRAW_COVERAGE || variant == SAMPLE_DRAW_DISCARD || qualifiers || render_msaa ||
            (samples > 1 && minimum > 1))
            sample_expected.fragment_version = 6;
        const unsigned before = sample_expected.submits;
        pipe->draw_vbo(pipe, &info, 0, NULL, &draw, 1);
        assert(sample_expected.submits == before + 1 && sample_expected.waits == sample_expected.submits);
        struct pipe_fence_handle *fence = NULL;
        pipe->flush(pipe, &fence, 0);
        assert(fence && screen->fence_finish(screen, pipe, fence, 0));
        screen->fence_reference(screen, &fence, NULL);
    }
    if (texture_arrays) {
        for (unsigned i = 0; i < ARRAY_SIZE(sample_array_units); ++i) {
            pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, sample_expected.array_slots[i], 0, 1, false, NULL);
            pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, sample_expected.array_slots[i], 1, NULL);
        }
        memset(sample_expected.arrays, 0, sizeof(sample_expected.arrays));
    }
    if (texture_formats) {
        for (unsigned i = 0; i < ARRAY_SIZE(sample_format_views); ++i) {
            pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, sample_format_views[i].slot, 0, 1, false, NULL);
            pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, sample_format_views[i].slot, 1, NULL);
        }
        memset(sample_format_views, 0, sizeof(sample_format_views));
    }
    if (sampler_array) {
        for (unsigned i = 0; i < ARRAY_SIZE(sample_expected.sampler_slots); ++i) {
            const unsigned slot = sample_expected.sampler_slots[i];
            pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 0, 1, false, NULL);
            pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, slot, 1, NULL);
        }
        memset(sample_expected.sampler_handles, 0, sizeof(sample_expected.sampler_handles));
    }
    if (special_textures || packed_stencil) {
        if (sample_special_views.vertex_buffer)
            pipe->set_sampler_views(pipe, PIPE_SHADER_VERTEX, 0, 0, 1, false, NULL);
        for (unsigned i = 0; i < ARRAY_SIZE(sample_special_views.slots); ++i) {
            const unsigned slot = sample_special_views.slots[i];
            pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, slot, 0, 1, false, NULL);
            pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, slot, 1, NULL);
        }
        memset(&sample_special_views, 0, sizeof(sample_special_views));
    }
    if (sample_msaa) {
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, sample_msaa_attachment.slot, 0, 1, false, NULL);
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, sample_msaa_attachment.planar_slot, 0, 1, false, NULL);
        pipe_resource_reference(&sample_msaa_attachment.texture, NULL);
    }
    if (sample_cube) {
        pipe->set_sampler_views(pipe, PIPE_SHADER_FRAGMENT, sample_cube_attachment.slot, 0, 1, false, NULL);
        pipe->bind_sampler_states(pipe, PIPE_SHADER_FRAGMENT, sample_cube_attachment.slot, 1, NULL);
        pipe->delete_sampler_state(pipe, cube_sampler);
        pipe_resource_reference(&sample_cube_attachment.texture, NULL);
    }
    pipe->set_sample_mask(pipe, ~0u);
    pipe->set_vertex_buffers(pipe, 0, 0, 1, false, NULL);
    pipe_resource_reference(&vertices.resource, NULL);
    pipe_resource_reference(&indices.resource, NULL);
    pipe->bind_vertex_elements_state(pipe, NULL);
    pipe->delete_vertex_elements_state(pipe, elements_state);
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
    pipe_surface_reference(&fb.zsbuf, NULL);
    graphics_uniform_destroy(linked);
}

#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
#include "native_rendered_attachment_compute.inc"
#endif

static int sample_fixture(const char *sources, const char *profile_path, const char *live_directory,
    enum sample_draw_variant variant, const struct sample_resolve_fixture *live_resolve, unsigned live_samples)
{
    sample_preflight_load(profile_path);
    assert(opengpu_native_sample_fragment_interpolation(&sample_profile.limits));
    assert(variant != SAMPLE_DRAW_RASTER_MASK || opengpu_native_sample_raster_mask(&sample_profile.limits));
    assert(variant != SAMPLE_DRAW_PIXEL_MASK || opengpu_native_sample_pixel_mask(&sample_profile.limits));
    struct pipe_screen *screen = sample_preflight_screen();
    assert(screen && opengpu_screen_sample_runtime(screen));
    const bool sampler_array = variant == SAMPLE_DRAW_SAMPLER_ARRAY || variant == SAMPLE_DRAW_NESTED_SAMPLER_ARRAY;
    if (sampler_array)
        assert(pipe_opengpu_screen_native_fragment_sampler_arrays(opengpu_screen_gpu(screen)));
    if (variant == SAMPLE_DRAW_PACKED_STENCIL)
        assert(pipe_opengpu_screen_native_packed_stencil(opengpu_screen_gpu(screen)));
    struct pipe_context *pipe = screen->context_create(screen, NULL, 0);
    assert(pipe && pipe->set_min_samples);
    session = sample_preflight_open_session(opengpu_gallium_context_id(pipe));
    assert(session);
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    resource_ioctl = sample_preflight_submit;
    native_sync_wait = sample_fixture_wait;
    sample_live_directory = live_directory;
#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
    if (rendered_compute.host) {
        assert(variant == SAMPLE_DRAW_MSAA_ATTACHMENT &&
            pipe_opengpu_screen_native_interleaved_multisample(opengpu_screen_gpu(screen)));
        sample_draw_case(pipe, sources, live_samples, variant, ~0u);
        assert(sample_expected.submits == 1 && sample_expected.waits == 1);
        run_rendered_attachment_compute(pipe, sources);
        puts("Original Mesa draw and compute attachment ownership retired and cleaned up.");
        return 0;
    }
#endif
    if (variant == SAMPLE_DRAW_MSAA_ATTACHMENT) {
        assert(pipe_opengpu_screen_native_interleaved_multisample(opengpu_screen_gpu(screen)));
        const unsigned first = live_directory ? live_samples : 2, last = live_directory ? live_samples : 4;
        for (unsigned samples = first; samples <= last; samples *= 2) {
            sample_draw_case(pipe, sources, samples, SAMPLE_DRAW_MSAA_ATTACHMENT, ~0u);
            sample_draw_case(pipe, sources, 1, SAMPLE_DRAW_SAMPLE_MSAA_ATTACHMENT, ~0u);
        }
        assert(sample_expected.submits == (live_directory ? 2u : 4u) && sample_expected.waits == sample_expected.submits);
    } else if (variant == SAMPLE_DRAW_CUBE_ATTACHMENT) {
        sample_draw_case(pipe, sources, 1, variant, ~0u);
        sample_draw_case(pipe, sources, 1, SAMPLE_DRAW_SAMPLE_CUBE_ATTACHMENT, ~0u);
        assert(sample_expected.submits == 2 && sample_expected.waits == 2);
    } else if (variant == SAMPLE_DRAW_TYPED_RGB) {
        sample_draw_case(pipe, sources, 1, variant, ~0u);
        assert(sample_expected.submits == 1 && sample_expected.waits == 1);
    } else if (live_directory && sources) {
        const unsigned raster_mask = variant == SAMPLE_DRAW_PIXEL_MASK ? 11u :
            variant == SAMPLE_DRAW_RASTER_MASK ? 5u : ~0u;
        sample_draw_case(pipe, sources, live_samples, variant, raster_mask);
    } else if (variant == SAMPLE_COLOR_RESOLVES) {
        assert(!live_directory && (live_samples == 2 || live_samples == 4));
        for (unsigned id = 0; id < ARRAY_SIZE(test_sample_zero_ids); ++id) {
            const int raw = test_sample_zero_ids[id];
            const struct sample_resolve_fixture fixture = {
                .format = test_image_formats[id].pipe, .samples = live_samples,
                .sample_zero = true, .color_format = raw < 0 ? id : (unsigned)raw,
            };
            assert(util_format_get_blocksize(fixture.format) == test_image_formats[id].bytes);
            assert(opengpu_native_color_format(fixture.format) == (int)id);
            sample_resolve_case(pipe, &fixture);
        }
        assert(resolve_expected.submits == ARRAY_SIZE(test_sample_zero_ids) + 6 &&
            sample_expected.submits == resolve_expected.submits && sample_expected.waits == sample_expected.submits);
    } else if (live_resolve) {
        sample_resolve_case(pipe, live_resolve);
    } else if (sampler_array) {
        sample_draw_case(pipe, sources, 1, variant, ~0u);
        assert(sample_expected.submits == 2 && sample_expected.waits == 2);
    } else if (variant == SAMPLE_DRAW_FRAGMENT_BUFFERS) {
        assert(!live_directory && sample_profile.limits.fragment_buffers);
        sample_draw_case(pipe, sources, 1, variant, ~0u);
        assert(sample_expected.submits == 2 && sample_expected.waits == 2);
        /* The next shader does not use the still-bound fragment resources. */
        sample_expected.counter = 0;
        sample_draw_case(pipe, "userspace/tests/native_sample_essl", 1, SAMPLE_DRAW_EXTENDED_MULTIPLY, ~0u);
        assert(sample_expected.submits == 3 && sample_expected.waits == 3);
    } else if (variant == SAMPLE_DRAW_SPECIAL_TEXTURES || variant == SAMPLE_DRAW_PACKED_STENCIL ||
               variant == SAMPLE_DRAW_EXTENDED_MULTIPLY || variant == SAMPLE_DRAW_HALF_PACKING ||
               variant == SAMPLE_DRAW_VERTEX_NORMALIZED_PACKING || variant == SAMPLE_DRAW_FRAGMENT_NORMALIZED_PACKING ||
               variant == SAMPLE_DRAW_VERTEX_BITFIELDS || variant == SAMPLE_DRAW_FRAGMENT_BITFIELDS) {
        sample_draw_case(pipe, sources, 1, variant, ~0u);
        assert(sample_expected.submits == 1 && sample_expected.waits == 1);
    } else if (variant == SAMPLE_DRAW_TEXTURE_FORMATS) {
        for (sample_format_case = 0; sample_format_case < 4; ++sample_format_case)
            sample_draw_case(pipe, sources, 4, variant, ~0u);
        assert(sample_expected.submits == 8 && sample_expected.waits == 8);
    } else if (variant == SAMPLE_DRAW_SCREEN_LINEAR || variant == SAMPLE_DRAW_TEXTURE_ARRAYS) {
        for (unsigned samples = 1; samples <= 4; samples *= 2)
            sample_draw_case(pipe, sources, samples, variant, ~0u);
        const unsigned draws = variant == SAMPLE_DRAW_TEXTURE_ARRAYS ? 6 : 3;
        assert(sample_expected.submits == draws && sample_expected.waits == draws);
    } else {
        sample_draw_case(pipe, sources, 1, SAMPLE_DRAW_RATE, ~0u);
        sample_draw_case(pipe, sources, 2, SAMPLE_DRAW_RATE, ~0u);
        sample_draw_case(pipe, sources, 4, SAMPLE_DRAW_COVERAGE, ~0u);
        assert(sample_expected.submits == 5 && sample_expected.waits == 5);
        if (opengpu_native_sample_raster_mask(&sample_profile.limits)) {
            sample_draw_case(pipe, sources, 4, SAMPLE_DRAW_RASTER_MASK, 5u);
            sample_draw_case(pipe, sources, 4, SAMPLE_DRAW_RASTER_MASK, 0);
            assert(sample_expected.submits == 7 && sample_expected.waits == 7);
            puts("Gallium sparse and empty raster masks passed protected admission.");
        }
        if (opengpu_native_sample_pixel_mask(&sample_profile.limits)) {
            sample_draw_case(pipe, sources, 4, SAMPLE_DRAW_PIXEL_MASK, 11u);
            assert(sample_expected.submits == 9 && sample_expected.waits == 9);
            puts("Gallium fragment sample mask output passed protected admission at pixel and sample rates.");
        }
        const unsigned before_discard = sample_expected.submits;
        sample_draw_case(pipe, sources, 4, SAMPLE_DRAW_DISCARD, ~0u);
        assert(sample_expected.submits == before_discard + 1 && sample_expected.waits == sample_expected.submits);
        puts("Gallium per-sample discard with alpha-to-coverage, shader masks, MRT and depth passed protected admission.");
        const unsigned before_qualifiers = sample_expected.submits;
        for (unsigned samples = 1; samples <= 4; samples *= 2)
            sample_draw_case(pipe, sources, samples, SAMPLE_DRAW_QUALIFIERS, ~0u);
        sample_draw_case(pipe, sources, 4, SAMPLE_DRAW_FORCED_QUALIFIERS, ~0u);
        assert(sample_expected.submits == before_qualifiers + 4 && sample_expected.waits == sample_expected.submits);
        puts("Gallium mixed interpolation and forced sample locations passed protected admission.");
        const unsigned draws = sample_expected.submits;
        const unsigned resolves = sizeof(sample_resolves) / sizeof(sample_resolves[0]);
        for (unsigned i = 0; i < resolves; ++i)
            sample_resolve_case(pipe, &sample_resolves[i]);
        /* The three packed RGB formats each emit two extra columns. */
        assert(resolve_expected.submits == resolves + 6 && sample_expected.submits == draws + resolve_expected.submits &&
            sample_expected.waits == sample_expected.submits);
    }
    pipe->destroy(pipe);
    screen->destroy(screen);
    for (unsigned h = 1; h < next_bo; ++h)
        if (bos[h].native_owned)
            maybe_free(h);
    assert(!native_kernel_session_destroy(session));
    native_kernel_profile_destroy(profile);
    no_leaks();
    if (variant == SAMPLE_DRAW_TYPED_RGB) {
        puts(live_directory ? "Gallium typed RGB passed device readback." :
                              "Gallium typed RGB passed modeled retirement.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_CUBE_ATTACHMENT) {
        puts(live_directory ? "Gallium cube-array face draw and sampling retired with observed GPU mapping cleanup." :
                              "Gallium cube-array face draw and sampling passed protected admission.");
        return 0;
    }
    if (variant == SAMPLE_COLOR_RESOLVES) {
        printf("All 36 Gallium color attachments passed %ux sample-zero resolve admission.\n", live_samples);
        return 0;
    }
    if (live_resolve) {
        printf("Gallium %s resolve %s.\n", live_resolve->name,
               live_directory ? "retired with observed GPU mapping cleanup" : "passed protected admission");
        return 0;
    }
    if (live_directory) {
        if (variant == SAMPLE_DRAW_MSAA_ATTACHMENT)
            printf("Gallium %ux layered draws retired with observed GPU mapping cleanup.\n", live_samples);
        else
            printf("Gallium %ux sample draw retired with observed GPU mapping cleanup.\n", live_samples);
        return 0;
    }
    if (variant == SAMPLE_DRAW_SCREEN_LINEAR) {
        puts("Gallium screen-linear draws preserved the linked mask through protected admission at 1x, 2x and 4x.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_TEXTURE_ARRAYS) {
        puts("Gallium array layer clears preserved neighboring layers and pitches; protected draw and sampling admission passed.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_TEXTURE_FORMATS) {
        puts("Gallium packed LOD, SNORM volume gradients and biased depth cube comparisons passed protected admission.");
        return 0;
    }
    if (sampler_array) {
        puts("Original Mesa sampler array draws passed ordinary Gallium submission and protected CPU snapshot.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_SPECIAL_TEXTURES) {
        puts("Original Mesa buffer, cube-array, multisample-array and runtime stencil border gathers passed protected admission.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_PACKED_STENCIL) {
        puts("Original Mesa depth and stencil views of both packed attachments passed ordinary protected admission.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_MSAA_ATTACHMENT) {
        puts("Gallium submitted 2x and 4x layered draws followed by texture fetches from the same protected GEM.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_FRAGMENT_BUFFERS) {
        puts("Gallium draw_vbo passed two protected fragment buffer submissions and a plain draw.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_EXTENDED_MULTIPLY) {
        puts("Original ESSL extended integer multiplication passed protected Gallium submission.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_HALF_PACKING) {
        puts("Original ESSL half packing passed protected Gallium submission.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_VERTEX_NORMALIZED_PACKING || variant == SAMPLE_DRAW_FRAGMENT_NORMALIZED_PACKING) {
        puts("Original ESSL normalized packing passed protected Gallium submission.");
        return 0;
    }
    if (variant == SAMPLE_DRAW_VERTEX_BITFIELDS || variant == SAMPLE_DRAW_FRAGMENT_BITFIELDS) {
        puts("Original ESSL bitfields passed protected Gallium submission.");
        return 0;
    }
    puts("Gallium indexed sample draws passed DRM discovery, protected submission and modeled retirement at 1x, 2x and 4x.");
    puts("Gallium sample resolves passed clipped 2x and 4x read-only source and write-only destination admission.");
    return 0;
}

static int image_extent_preflight(void)
{
    /* A sampled 2D chain can also be a render target. Its two smaller
     * levels still own complete, independently pitched rows. */
    struct pipe_resource rgba = {
        .target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_R8G8B8A8_UNORM, .last_level = 2,
        .width0 = 5, .height0 = 3, .depth0 = 1, .array_size = 1, .bind = PIPE_BIND_SAMPLER_VIEW,
    };
    struct opengpu_image_layout layout;
    assert(opengpu_gallium_sampled_mip_layout(&rgba, &layout));
    assert(layout.levels == 3 && layout.bytes == 320 && layout.level[0].row_pitch == 64 &&
        layout.level[1].offset == 192 && layout.level[1].width == 2 && layout.level[1].height == 1 &&
        layout.level[2].offset == 256 && layout.level[2].width == 1 && layout.level[2].height == 1);
    rgba.bind |= PIPE_BIND_RENDER_TARGET;
    assert(opengpu_gallium_sampled_mip_layout(&rgba, &layout));
    const struct pipe_box texel = {.width = 1, .height = 1, .depth = 1};
    uint64_t first = 0, end = 0;
    assert(opengpu_gallium_image_region(&layout, &layout.level[2], &texel, &first, &end));
    assert(first == 256 && end == 260);
    rgba.last_level++;
    assert(!opengpu_gallium_sampled_mip_layout(&rgba, &layout));
    rgba.last_level--;
    rgba.array_size = 2;
    assert(!opengpu_gallium_sampled_mip_layout(&rgba, &layout));
    rgba.array_size = 1;
    rgba.nr_samples = rgba.nr_storage_samples = 2;
    assert(!opengpu_gallium_sampled_mip_layout(&rgba, &layout));

    struct pipe_resource image = {
        .target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_ASTC_4x4,
        .width0 = 2048, .height0 = 2048, .depth0 = 1, .array_size = 1,
        .bind = PIPE_BIND_SAMPLER_VIEW,
    };
    assert(opengpu_gallium_sampled_mip_layout(&image, &layout));
    assert(layout.levels == 1 && layout.level[0].row_pitch == 8192 &&
        layout.level[0].plane_pitch == 4194304 && layout.bytes == 4194304);
    image.width0 = 2049;
    assert(!opengpu_gallium_sampled_mip_layout(&image, &layout));
    image.width0 = 2048;
    image.target = PIPE_TEXTURE_CUBE;
    image.array_size = 6;
    assert(opengpu_gallium_sampled_mip_layout(&image, &layout));
    assert(layout.level[0].layers == 1 && layout.level[0].planes == 6 &&
        layout.level[0].plane_pitch == 4194304 && layout.bytes == 25165824);
    image.last_level = 11;
    assert(opengpu_gallium_sampled_mip_layout(&image, &layout));
    const struct opengpu_image_level *tail = &layout.level[11];
    assert(layout.levels == 12 && layout.bytes == 33555840 && tail->offset == 33555456 &&
        tail->width == 1 && tail->height == 1 && tail->planes == 6 && tail->plane_pitch == 64);
    struct pipe_box last_face = {.z = 5, .width = 1, .height = 1, .depth = 1};
    assert(opengpu_gallium_image_region(&layout, tail, &last_face, &first, &end));
    assert(first == 33555776 && end == 33555792);
    last_face.z = 6;
    assert(!opengpu_gallium_image_region(&layout, tail, &last_face, &first, &end));
    image.last_level = 12;
    assert(!opengpu_gallium_sampled_mip_layout(&image, &layout));
    image.last_level = 0;
    image.height0 = 2047;
    assert(!opengpu_gallium_sampled_mip_layout(&image, &layout));

    image.target = PIPE_TEXTURE_2D_ARRAY;
    image.format = PIPE_FORMAT_S8_UINT;
    image.width0 = image.height0 = 64;
    image.array_size = 256;
    assert(opengpu_gallium_sampled_mip_layout(&image, &layout));
    assert(layout.level[0].layers == 256 && layout.level[0].planes == 256 &&
        layout.level[0].row_pitch == 64 && layout.level[0].plane_pitch == 4096 &&
        layout.bytes == 1048576);
    image.width0 = image.height0 = 2048;
    assert(!opengpu_gallium_sampled_mip_layout(&image, &layout));
    image.width0 = image.height0 = 64;
    image.array_size = 257;
    assert(!opengpu_gallium_sampled_mip_layout(&image, &layout));

    image.format = PIPE_FORMAT_R8G8B8A8_UNORM;
    image.width0 = 128;
    image.height0 = image.array_size = 256;
    image.nr_samples = image.nr_storage_samples = 4;
    assert(opengpu_gallium_sampled_multisample_layout(&image, &layout));
    assert(layout.bytes == 128u * 1024u * 1024u && layout.levels == 1 &&
        layout.level[0].layers == 256 && layout.level[0].row_pitch == 512 &&
        layout.level[0].plane_pitch == 524288);
    image.height0 = 257;
    assert(!opengpu_gallium_sampled_multisample_layout(&image, &layout));
    image.height0 = 256;
    image.nr_storage_samples = 2;
    assert(!opengpu_gallium_sampled_multisample_layout(&image, &layout));
    image.nr_samples = image.nr_storage_samples = 0;

    image.target = PIPE_TEXTURE_3D;
    image.bind = PIPE_BIND_SHADER_IMAGE;
    image.width0 = image.height0 = image.depth0 = 256;
    image.array_size = 1;
    assert(opengpu_gallium_image_layout(&image, &layout));
    assert(layout.level[0].depth == 256 && layout.level[0].planes == 256 &&
        layout.level[0].row_pitch == 1024 && layout.level[0].plane_pitch == 262144 &&
        layout.bytes == 67108864);
    image.depth0 = 257;
    assert(!opengpu_gallium_image_layout(&image, &layout));

    puts("Gallium image extent and backing metadata preflight PASS (no allocation or rendering).");
    return 0;
}

#ifdef OPENGPU_TEST_GL_VERTEX_RESOURCES
#include "native_gl_vertex_resources.inc"
#else
int main(int argc, char **argv)
{
#ifdef OPENGPU_TEST_RENDERED_ATTACHMENT_COMPUTE
    if (argc == 7 && (!strcmp(argv[1], "--rendered-attachment-compute-live") ||
                      !strcmp(argv[1], "--rendered-attachment-compute-preflight"))) {
        assert(!strcmp(argv[6], "2") || !strcmp(argv[6], "4"));
        char graphics[4096], compute[4096];
        int n = snprintf(graphics, sizeof(graphics), "%s/graphics", argv[5]);
        assert(n > 0 && (size_t)n < sizeof(graphics));
        n = snprintf(compute, sizeof(compute), "%s/compute", argv[5]);
        assert(n > 0 && (size_t)n < sizeof(compute));
        rendered_compute.directory = compute;
        rendered_compute.capture_only = !strcmp(argv[1], "--rendered-attachment-compute-preflight");
        rendered_compute.host = native_rendered_compute_open(argv[4]);
        native_compute_ioctl = rendered_compute_request;
        return sample_fixture(argv[2], argv[3], rendered_compute.capture_only ? NULL : graphics,
            SAMPLE_DRAW_MSAA_ATTACHMENT, NULL, argv[6][0] - '0');
    }
#endif
    if (argc == 2 && !strcmp(argv[1], "--image-extent-preflight"))
        return image_extent_preflight();
    if (argc == 4 && !strcmp(argv[1], "--sample-draw-preflight"))
        return sample_fixture(argv[2], argv[3], NULL, SAMPLE_DRAW_COVERAGE, NULL, 0);
    if (argc == 4 && !strcmp(argv[1], "--sample-color-resolves-preflight") &&
        (!strcmp(argv[3], "2") || !strcmp(argv[3], "4")))
        return sample_fixture(NULL, argv[2], NULL, SAMPLE_COLOR_RESOLVES, NULL, argv[3][0] - '0');
    if (argc == 4 && !strcmp(argv[1], "--sample-screen-linear-preflight"))
        return sample_fixture(argv[2], argv[3], NULL, SAMPLE_DRAW_SCREEN_LINEAR, NULL, 0);
    if (argc == 4 && !strcmp(argv[1], "--sample-texture-arrays-preflight"))
        return sample_fixture(argv[2], argv[3], NULL, SAMPLE_DRAW_TEXTURE_ARRAYS, NULL, 0);
    if (argc == 4 && !strcmp(argv[1], "--sample-texture-formats-preflight"))
        return sample_fixture(argv[2], argv[3], NULL, SAMPLE_DRAW_TEXTURE_FORMATS, NULL, 0);
    if (argc == 4 && !strcmp(argv[1], "--sample-sampler-array-preflight"))
        return sample_fixture(argv[2], argv[3], NULL, SAMPLE_DRAW_SAMPLER_ARRAY, NULL, 0);
    if (argc == 4 && !strcmp(argv[1], "--sample-nested-sampler-array-preflight"))
        return sample_fixture(argv[2], argv[3], NULL, SAMPLE_DRAW_NESTED_SAMPLER_ARRAY, NULL, 0);
    if (argc == 4 && !strcmp(argv[1], "--sample-rendered-msaa-preflight"))
        return sample_fixture(argv[2], argv[3], NULL, SAMPLE_DRAW_MSAA_ATTACHMENT, NULL, 0);
    if (argc == 6 && !strcmp(argv[1], "--sample-rendered-msaa-live")) {
        assert(!strcmp(argv[5], "2") || !strcmp(argv[5], "4"));
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_MSAA_ATTACHMENT, NULL, argv[5][0] - '0');
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--sample-rendered-cube-array"))
        return sample_fixture(argv[2], argv[3], argc == 5 ? argv[4] : NULL, SAMPLE_DRAW_CUBE_ATTACHMENT, NULL, 1);
    if (argc == 4 && !strcmp(argv[1], "--sample-fragment-buffers-preflight"))
        return sample_fixture(argv[2], argv[3], NULL, SAMPLE_DRAW_FRAGMENT_BUFFERS, NULL, 1);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--sample-extended-multiply"))
        return sample_fixture(argv[2], argv[3], argc == 5 ? argv[4] : NULL, SAMPLE_DRAW_EXTENDED_MULTIPLY, NULL, 1);
    if ((argc == 4 && !strcmp(argv[1], "--sample-half-packing-preflight")) ||
        (argc == 5 && !strcmp(argv[1], "--sample-half-packing-live")))
        return sample_fixture(argv[2], argv[3], argc == 5 ? argv[4] : NULL, SAMPLE_DRAW_HALF_PACKING, NULL, 1);
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "--sample-normalized-packing")) {
        assert(!strcmp(argv[2], "vertex") || !strcmp(argv[2], "fragment"));
        enum sample_draw_variant variant = !strcmp(argv[2], "vertex")
            ? SAMPLE_DRAW_VERTEX_NORMALIZED_PACKING : SAMPLE_DRAW_FRAGMENT_NORMALIZED_PACKING;
        return sample_fixture(argv[3], argv[4], argc == 6 ? argv[5] : NULL, variant, NULL, 1);
    }
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "--sample-integer-bitfields")) {
        assert(!strcmp(argv[2], "vertex") || !strcmp(argv[2], "fragment"));
        enum sample_draw_variant variant = !strcmp(argv[2], "vertex")
            ? SAMPLE_DRAW_VERTEX_BITFIELDS : SAMPLE_DRAW_FRAGMENT_BITFIELDS;
        return sample_fixture(argv[3], argv[4], argc == 6 ? argv[5] : NULL, variant, NULL, 1);
    }
    if ((argc == 4 && !strcmp(argv[1], "--sample-special-textures-preflight")) ||
        (argc == 5 && !strcmp(argv[1], "--sample-special-textures-live")))
        return sample_fixture(argv[2], argv[3], argc == 5 ? argv[4] : NULL, SAMPLE_DRAW_SPECIAL_TEXTURES, NULL, 1);
    if ((argc == 4 && !strcmp(argv[1], "--sample-packed-stencil-preflight")) ||
        (argc == 5 && !strcmp(argv[1], "--sample-packed-stencil-live")))
        return sample_fixture(argv[2], argv[3], argc == 5 ? argv[4] : NULL, SAMPLE_DRAW_PACKED_STENCIL, NULL, 1);
    if (argc == 6 && !strcmp(argv[1], "--sample-sampler-array-live")) {
        assert(!strcmp(argv[5], "first") || !strcmp(argv[5], "last"));
        sample_expected.sampler_index = !strcmp(argv[5], "first") ? 0 : 15;
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_SAMPLER_ARRAY, NULL, 1);
    }
    if (argc == 6 && !strcmp(argv[1], "--sample-nested-sampler-array-live")) {
        assert(!strcmp(argv[5], "6") || !strcmp(argv[5], "9"));
        sample_expected.sampler_index = !strcmp(argv[5], "6") ? 9 : 6;
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_NESTED_SAMPLER_ARRAY, NULL, 1);
    }
    if (((argc == 4 || argc == 5) && !strcmp(argv[1], "--sample-resolve-live")) ||
        (argc == 4 && !strcmp(argv[1], "--sample-resolve-preflight"))) {
        const bool live = !strcmp(argv[1], "--sample-resolve-live");
        const char *name = !live ? argv[3] : argc == 4 ? "rgba8" : argv[4];
        /* These cases use the combined sample and texture profile. */
        static const struct sample_resolve_fixture texture_depth_resolves[] = {
            {"d16", PIPE_FORMAT_Z16_UNORM, 4, false, 1, 0},
            {"d24", PIPE_FORMAT_Z24X8_UNORM, 2, false, 2, 0},
            {"d32f", PIPE_FORMAT_Z32_FLOAT, 2, false, 3, 0},
            {"d32fs8", PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, 4, false, 5, 0},
        };
        if (!strcmp(name, "color-3-reuse")) {
            const struct sample_resolve_fixture fixture = {
                .name = name, .format = PIPE_FORMAT_R8G8B8A8_UNORM, .samples = 4,
                .color_format = OPENGPU_TEXTURE_FORMAT_RGBA8,
            };
            return sample_fixture(NULL, argv[2], live ? argv[3] : NULL, SAMPLE_DRAW_COVERAGE, &fixture, 0);
        }
        for (unsigned id = 0; id <= OPENGPU_TEXTURE_FORMAT_RGBA32F; ++id) {
            char key[16];
            snprintf(key, sizeof(key), "color-%u", id);
            if (!strcmp(name, key)) {
                const struct sample_resolve_fixture fixture = {
                    .name = name, .format = test_image_formats[id].pipe, .samples = 4, .color_format = id,
                };
                return sample_fixture(NULL, argv[2], live ? argv[3] : NULL, SAMPLE_DRAW_COVERAGE, &fixture, 0);
            }
        }
        for (unsigned i = 0; i < sizeof(sample_resolves) / sizeof(sample_resolves[0]); ++i)
            if (!strcmp(name, sample_resolves[i].name))
                return sample_fixture(NULL, argv[2], live ? argv[3] : NULL, SAMPLE_DRAW_COVERAGE, &sample_resolves[i], 0);
        for (unsigned i = 0; i < ARRAY_SIZE(texture_depth_resolves); ++i)
            if (!strcmp(name, texture_depth_resolves[i].name))
                return sample_fixture(NULL, argv[2], live ? argv[3] : NULL, SAMPLE_DRAW_COVERAGE,
                                      &texture_depth_resolves[i], 0);
        fprintf(stderr, "unknown Gallium resolve case %s\n", name);
        return 2;
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "--gallium-typed-rgb"))
        return sample_fixture(argv[2], argv[3], argc == 5 ? argv[4] : NULL, SAMPLE_DRAW_TYPED_RGB, NULL, 1);
    if (argc == 5 && !strcmp(argv[1], "--sample-draw-live"))
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_COVERAGE, NULL, 4);
    if (argc == 5 && !strcmp(argv[1], "--sample-draw-mask-live"))
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_RASTER_MASK, NULL, 4);
    if (argc == 5 && !strcmp(argv[1], "--sample-draw-pixel-mask-live"))
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_PIXEL_MASK, NULL, 4);
    if (argc == 5 && !strcmp(argv[1], "--sample-draw-discard-live"))
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_DISCARD, NULL, 4);
    if (argc == 6 && !strcmp(argv[1], "--sample-qualifiers-live")) {
        assert(!strcmp(argv[5], "1") || !strcmp(argv[5], "2") || !strcmp(argv[5], "4"));
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_QUALIFIERS, NULL, argv[5][0] - '0');
    }
    if (argc == 6 && !strcmp(argv[1], "--sample-screen-linear-live")) {
        assert(!strcmp(argv[5], "1") || !strcmp(argv[5], "2") || !strcmp(argv[5], "4"));
        return sample_fixture(argv[2], argv[3], argv[4], SAMPLE_DRAW_SCREEN_LINEAR, NULL, argv[5][0] - '0');
    }
    enum joint_geometry_live_recipe patch_failure = JOINT_GEOMETRY_LIVE_NORMAL;
    if (argc > 4) {
        const char *last = argv[argc - 1];
        if (!strcmp(last, "--patch-evaluator-fault")) patch_failure = JOINT_GEOMETRY_LIVE_MESA_PATCH_EVALUATOR_FAULT;
        if (!strcmp(last, "--patch-vertex-fault")) patch_failure = JOINT_GEOMETRY_LIVE_MESA_PATCH_VERTEX_FAULT;
        if (!strcmp(last, "--patch-cancel")) patch_failure = JOINT_GEOMETRY_LIVE_MESA_PATCH_CANCEL;
    }
    if (patch_failure != JOINT_GEOMETRY_LIVE_NORMAL)
        --argc;
    const bool pair_recovery = argc > 4 && !strcmp(argv[argc - 1], "--paired-recovery");
    if (pair_recovery)
        --argc;
    const bool geometry_first = argc > 4 && !strcmp(argv[argc - 1], "--hold-companion-read");
    if (geometry_first)
        --argc;
    const bool gjp3_profile = argc > 4 && !strcmp(argv[argc - 1], "--gjp3-profile");
    const bool gjp4_profile = argc > 4 && !strcmp(argv[argc - 1], "--gjp4-profile");
    if (gjp3_profile || gjp4_profile)
        --argc;
    const char *option = argc == 5 ? argv[4] : "";
    const bool varying_capacity = !strcmp(option, "--ordinary-varying-capacity");
    enum joint_geometry_texture_recipe texture_recipe = JOINT_GEOMETRY_TEXTURE_NONE;
    if (!strcmp(option, "--checked-textures")) texture_recipe = JOINT_GEOMETRY_TEXTURE_2D;
    if (!strcmp(option, "--buffer-textures")) texture_recipe = JOINT_GEOMETRY_TEXTURE_BUFFER;
    if (!strcmp(option, "--gather-textures")) texture_recipe = JOINT_GEOMETRY_TEXTURE_GATHER;
    if (!strcmp(option, "--layered-textures")) texture_recipe = JOINT_GEOMETRY_TEXTURE_LAYERED;
    if (!strcmp(option, "--multisample-textures")) texture_recipe = JOINT_GEOMETRY_TEXTURE_MULTISAMPLE;
    if (!strcmp(option, "--border-textures")) texture_recipe = JOINT_GEOMETRY_TEXTURE_BORDER;
    if (!strcmp(option, "--sampler-arrays")) texture_recipe = JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT;
    const int ordinary_array_attributes = draw_option_domain(option, "--ordinary-sampler-array-attributes-");
    const int ordinary_arrays = ordinary_array_attributes >= 0 ? ordinary_array_attributes :
        draw_option_domain(option, "--ordinary-sampler-arrays-");
    const int ordinary_buffer = draw_option_domain(option, "--ordinary-buffer-textures-");
    const int ordinary_ms = draw_option_domain(option, "--ordinary-multisample-textures-");
    const int ordinary_layered = draw_option_domain(option, "--ordinary-layered-textures-");
    const int ordinary_extents = draw_option_domain(option, "--ordinary-texture-extents-");
    const bool volume_extent = !strcmp(option, "--ordinary-volume-extent");
    const int ordinary_gather = draw_option_domain(option, "--ordinary-gather-textures-");
    const int ordinary_compressed = draw_option_domain(option, "--ordinary-compressed-textures-");
    const int ordinary_volume = draw_option_domain(option, "--ordinary-volume-textures-");
    const int ordinary_projective_shadow = draw_option_domain(option, "--ordinary-projective-shadow-textures-");
    const int ordinary_shadow = draw_option_domain(option, "--ordinary-shadow-gather-textures-");
    const int ordinary_border = draw_option_domain(option, "--ordinary-border-textures-");
    const int blend_domain = draw_option_domain(option, "--ordinary-indexed-blend-");
    signed_indexed_blend = getenv("OPENGPU_TEST_JOINT_SIGNED_MRT") != NULL;
    if (signed_indexed_blend && blend_domain < 0)
        return 2;
    const int advanced_domain = draw_option_domain(option, "--ordinary-advanced-blend-");
    const bool advanced_blend = advanced_domain >= 0;
    if (ordinary_arrays >= 0 || varying_capacity) texture_recipe = JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT;
    if (ordinary_buffer >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_BUFFER;
    if (ordinary_ms >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_MULTISAMPLE;
    if (ordinary_layered >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_LAYERED;
    if (ordinary_extents >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_EXTENTS;
    if (volume_extent) texture_recipe = JOINT_GEOMETRY_TEXTURE_VOLUME_EXTENT;
    if (ordinary_gather >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_GATHER;
    if (ordinary_compressed >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_COMPRESSED;
    if (ordinary_volume >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_VOLUME;
    if (ordinary_projective_shadow >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_PROJECTIVE_SHADOW;
    if (ordinary_shadow >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_SHADOW_GATHER;
    if (ordinary_border >= 0) texture_recipe = JOINT_GEOMETRY_TEXTURE_BORDER;
    const bool checked_textures = texture_recipe != JOINT_GEOMETRY_TEXTURE_NONE;
    enum joint_geometry_live_recipe recipe = JOINT_GEOMETRY_LIVE_NORMAL;
    if (!strcmp(option, "--uniform-recovery")) recipe = JOINT_GEOMETRY_LIVE_MESA_RECOVERY;
    if (!strcmp(option, "--vertex-uniform-recovery")) recipe = JOINT_GEOMETRY_LIVE_MESA_VERTEX_RECOVERY;
    if (!strcmp(option, "--fragment-uniform-recovery")) recipe = JOINT_GEOMETRY_LIVE_MESA_FRAGMENT_RECOVERY;
    const bool uniform_recovery = recipe != JOINT_GEOMETRY_LIVE_NORMAL;
    const bool uniform_rebind = !strcmp(option, "--uniform-rebind");
    const bool vertex_mutation = !strcmp(option, "--vertex-mutation");
    const bool paired_full_patch = !strcmp(option, "--paired-full-patch");
    const bool paired_mixed_patch = !strcmp(option, "--paired-mixed-patch");
    const bool paired_full_endpoints = !strcmp(option, "--paired-full-patch-endpoints");
    const bool paired_mixed_endpoints = !strcmp(option, "--paired-mixed-patch-endpoints");
    const bool cross_full = !strcmp(option, "--cross-context-full-patch-endpoints");
    const bool cross_mixed = !strcmp(option, "--cross-context-mixed-patch-endpoints");
    const bool cross_context = cross_full || cross_mixed;
    int ordinary_full = draw_option_domain(option, "--ordinary-full-patch-attributes-");
    int ordinary_mixed = draw_option_domain(option, "--ordinary-mixed-patch-attributes-");
    const bool patch_attributes = ordinary_full >= 0 || ordinary_mixed >= 0;
    if (!patch_attributes) {
        ordinary_full = draw_option_domain(option, "--ordinary-full-patch-");
        ordinary_mixed = draw_option_domain(option, "--ordinary-mixed-patch-");
    }
    const bool full_patch_endpoints = !strcmp(option, "--full-patch-endpoints") || paired_full_endpoints ||
        cross_full || ordinary_full >= 0;
    const bool mixed_patch_endpoints = !strcmp(option, "--mixed-patch-endpoints") || paired_mixed_endpoints ||
        cross_mixed || ordinary_mixed >= 0;
    const bool patch_endpoints = full_patch_endpoints || mixed_patch_endpoints;
    const bool full_patch_run = !strcmp(option, "--full-patch") || paired_full_patch || full_patch_endpoints;
    const bool mixed_patch_run = !strcmp(option, "--mixed-patch") || paired_mixed_patch || mixed_patch_endpoints;
    attachmentless_patch_sample_mode = draw_option_domain(option, "--attachmentless-patch-sample-mode-");
    int ordinary_domain = attachmentless_patch_sample_mode >= 0 ? 1 : draw_option_domain(option, "--ordinary-draw-");
    if (ordinary_arrays >= 0)
        ordinary_domain = ordinary_arrays;
    if (ordinary_buffer >= 0)
        ordinary_domain = ordinary_buffer;
    if (ordinary_ms >= 0)
        ordinary_domain = ordinary_ms;
    if (ordinary_layered >= 0)
        ordinary_domain = ordinary_layered;
    if (ordinary_extents >= 0)
        ordinary_domain = ordinary_extents;
    if (volume_extent || varying_capacity)
        ordinary_domain = 1;
    if (ordinary_gather >= 0)
        ordinary_domain = ordinary_gather;
    if (ordinary_compressed >= 0)
        ordinary_domain = ordinary_compressed;
    if (ordinary_volume >= 0)
        ordinary_domain = ordinary_volume;
    if (ordinary_projective_shadow >= 0)
        ordinary_domain = ordinary_projective_shadow;
    if (ordinary_shadow >= 0)
        ordinary_domain = ordinary_shadow;
    if (ordinary_border >= 0)
        ordinary_domain = ordinary_border;
    if (blend_domain >= 0)
        ordinary_domain = blend_domain;
    if (advanced_blend)
        ordinary_domain = advanced_domain;
    if (ordinary_full >= 0)
        ordinary_domain = ordinary_full;
    if (ordinary_mixed >= 0)
        ordinary_domain = ordinary_mixed;
    const int attribute_domain = draw_option_domain(option, "--ordinary-attribute-capacity-");
    if (attribute_domain >= 0)
        ordinary_domain = attribute_domain;
    const int ordinary_gs_domain = draw_option_domain(option, "--ordinary-gs-draw-");
    const bool ordinary_gs_draw = ordinary_gs_domain >= 0;
    if (ordinary_gs_draw)
        ordinary_domain = ordinary_gs_domain;
    const bool feedback_link = !strcmp(option, "--feedback-link");
    const bool feedback_draw = !strcmp(option, "--feedback-draw");
    if (feedback_draw)
        ordinary_domain = 1;
    int feedback_live = -1;
    if (!strcmp(option, "--feedback-live-0")) feedback_live = 0;
    if (!strcmp(option, "--feedback-live-1")) feedback_live = 1;
    if (!strcmp(option, "--feedback-live-2")) feedback_live = 2;
    const bool feedback_append = !strcmp(option, "--feedback-append-0") ||
        !strcmp(option, "--feedback-append-1") || !strcmp(option, "--feedback-append-2");
    if (feedback_append)
        feedback_live = option[strlen("--feedback-append-")] - '0';
    if (feedback_live >= 0)
        ordinary_domain = feedback_live;
    const bool pixel_mask = !strcmp(option, "--pixel-mask") || ordinary_domain >= 0 || feedback_link || checked_textures;
    const bool paired = !strcmp(option, "--paired") || paired_full_patch || paired_mixed_patch ||
        paired_full_endpoints || paired_mixed_endpoints;
    const bool instance_divisor = !strcmp(option, "--instance-divisor");
    const bool attribute_capacity = varying_capacity || patch_attributes || attribute_domain >= 0 || ordinary_array_attributes >= 0 ||
        !strcmp(option, "--attribute-capacity");
    if (geometry_first && !paired)
        return 2;
    if (pair_recovery && !(geometry_first && patch_endpoints && gjp4_profile))
        return 2;
    if (patch_failure != JOINT_GEOMETRY_LIVE_NORMAL && !(paired && patch_endpoints && gjp4_profile && !pair_recovery))
        return 2;
    if (paired) recipe = JOINT_GEOMETRY_LIVE_MESA_PAIRED;
    if (cross_context) recipe = JOINT_GEOMETRY_LIVE_MESA_CONTEXT_SWITCH;
    if (pair_recovery) recipe = JOINT_GEOMETRY_LIVE_MESA_PAIRED_RECOVERY;
    if (patch_failure != JOINT_GEOMETRY_LIVE_NORMAL) recipe = patch_failure;
    if (argc != 4 && (argc != 5 ||
        (!uniform_recovery && !uniform_rebind && !vertex_mutation && !full_patch_run && !mixed_patch_run &&
         !paired && !instance_divisor && !pixel_mask && !attribute_capacity))) {
        fputs("usage: native-five-geometry SOURCES PROFILE_OR_--cpu-preflight_OR_--full-patch-preflight SESSION_DIR "
              "[--uniform-recovery|--vertex-uniform-recovery|--fragment-uniform-recovery|--uniform-rebind|--vertex-mutation|"
              "--full-patch|--mixed-patch|--paired|--paired-full-patch|--paired-mixed-patch|"
              "--full-patch-endpoints|--mixed-patch-endpoints|--paired-full-patch-endpoints|--paired-mixed-patch-endpoints|"
              "--cross-context-full-patch-endpoints|--cross-context-mixed-patch-endpoints|"
              "--instance-divisor|--attribute-capacity|--pixel-mask|--ordinary-draw-N|--attachmentless-patch-sample-mode-N|--ordinary-attribute-capacity-N|"
              "--ordinary-full-patch-N|--ordinary-mixed-patch-N|"
              "--ordinary-full-patch-attributes-N|--ordinary-mixed-patch-attributes-N|"
              "--ordinary-sampler-arrays-N|--ordinary-sampler-array-attributes-N|"
              "--ordinary-buffer-textures-N|--ordinary-multisample-textures-N|"
              "--ordinary-layered-textures-N|--ordinary-gather-textures-N|--ordinary-shadow-gather-textures-N|"
              "--ordinary-compressed-textures-N|--ordinary-texture-extents-N|--ordinary-volume-extent|"
              "--ordinary-volume-textures-N|--ordinary-projective-shadow-textures-N|--ordinary-varying-capacity|"
              "--ordinary-border-textures-N|"
              "--ordinary-indexed-blend-N|--ordinary-advanced-blend-N|"
              "--feedback-link|--feedback-draw|--feedback-live-N|--feedback-append-N|"
              "--checked-textures|--buffer-textures|--gather-textures|--layered-textures|--multisample-textures|--border-textures|--sampler-arrays] "
              "[--gjp3-profile|--gjp4-profile] [--hold-companion-read [--paired-recovery]]\n",
              stderr);
        return 2;
    }
    const bool full_patch_preflight = !strcmp(argv[2], "--full-patch-preflight");
    if ((full_patch_preflight && argc != 4) || (patch_endpoints && !gjp4_profile)) return 2;
    const bool gjp5_profile = checked_textures || blend_domain >= 0 || advanced_blend || varying_capacity ||
        ordinary_gs_draw ||
        (attachmentless_patch_sample_mode >= 0 && !gjp4_profile);
    if (gjp5_profile && (gjp3_profile || gjp4_profile)) return 2;
    const bool use_fixture_profile = full_patch_preflight || !strcmp(argv[2], "--cpu-preflight");
    const bool cpu_preflight = use_fixture_profile || getenv("OPENGPU_TEST_JOINT_CPU_PREFLIGHT") != NULL;
    const char *sample_recipe = getenv("OPENGPU_TEST_JOINT_SAMPLE_INPUTS");
    const bool minimum_samples = sample_recipe && !strcmp(sample_recipe, "minimum");
    const bool sample_inputs = sample_recipe && !minimum_samples;
    if (getenv("OPENGPU_TEST_JOINT_ALPHA_TO_COVERAGE") &&
        (!sample_inputs || strcmp(sample_recipe, "qualifiers") || selected_advanced_blend_mode() != BLEND_MULTIPLY))
        return 2;
    if (sample_recipe && (ordinary_domain < 0 || !advanced_blend || use_fixture_profile ||
        getenv("OPENGPU_TEST_ADVANCED_BLEND_BARRIER") || getenv("OPENGPU_TEST_ADVANCED_BLEND_SRGB")))
        return 2;
    ordinary_compressed_fault = getenv("OPENGPU_TEST_COMPRESSED_READ_FAULT") != NULL;
    const bool compressed_recovery = getenv("OPENGPU_TEST_COMPRESSED_READ_FAULT_RECOVERY") != NULL;
    ordinary_precision_recovery = getenv("OPENGPU_TEST_PRECISION_READ_FAULT_RECOVERY") != NULL;
    ordinary_volume_recovery = getenv("OPENGPU_TEST_VOLUME_READ_FAULT_RECOVERY") != NULL;
    ordinary_read_recovery = compressed_recovery || ordinary_precision_recovery || ordinary_volume_recovery;
    ordinary_cancel_read = getenv("OPENGPU_TEST_CANCEL_HELD_READ") != NULL;
    if (ordinary_cancel_read && !ordinary_read_recovery)
        return 2;
    const char *format_set = getenv("OPENGPU_TEST_COMPRESSED_FORMAT_SET");
    if (format_set) {
        char *end;
        const long value = strtol(format_set, &end, 10);
        if (end == format_set || *end || value < 0 || value >= (long)((ARRAY_SIZE(compressed_catalog) + 3) / 4) ||
            ordinary_compressed < 0 || ordinary_compressed_fault || ordinary_read_recovery)
            return 2;
        compressed_format_set = value;
    }
    if (((ordinary_compressed_fault || compressed_recovery) && ordinary_compressed < 0) ||
        (ordinary_volume_recovery && (ordinary_volume < 0 || compressed_recovery || ordinary_precision_recovery)) ||
        (ordinary_precision_recovery && (ordinary_buffer < 0 || compressed_recovery)) ||
        (ordinary_read_recovery && (cpu_preflight || ordinary_compressed_fault)))
        return 2;
    const bool feedback = feedback_draw || feedback_live >= 0;
    if ((feedback_draw && !cpu_preflight) || (feedback_live >= 0 && cpu_preflight) || (feedback && gjp3_profile))
        return 2;
    ordinary_followup_sample = getenv("OPENGPU_TEST_JOINT_THEN_SAMPLE") != NULL;
    if (ordinary_followup_sample && (cpu_preflight || ordinary_domain < 0 || !advanced_blend || feedback ||
        getenv("OPENGPU_TEST_ADVANCED_BLEND_BARRIER")))
        return 2;
    enum patch_recipe patch = PATCH_DEFAULT;
    if (full_patch_preflight || full_patch_run)
        patch = PATCH_FULL;
    else if (mixed_patch_run)
        patch = PATCH_MIXED;
    const bool abi10 = pixel_mask || gjp3_profile || gjp4_profile;
    const unsigned version = sample_recipe || signed_indexed_blend ? OPENGPU_JOINT_GEOMETRY_PROFILE_SAMPLE_INPUT_VERSION :
        gjp5_profile ? OPENGPU_JOINT_GEOMETRY_PROFILE_CHECKED_TEXTURE_VERSION :
        gjp4_profile || feedback ? OPENGPU_JOINT_GEOMETRY_PROFILE_FEEDBACK_VERSION :
        abi10 ? OPENGPU_JOINT_GEOMETRY_PROFILE_PIXEL_MASK_VERSION : 1;
    profile = joint_geometry_live_profile(use_fixture_profile ? NULL : argv[2], version, paired,
        advanced_blend, ordinary_compressed >= 0 || (ordinary_extents >= 0 && ordinary_extents != 1));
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
    struct pipe_context *alternate = NULL;
    unsigned alternate_context = 0;
    if (cross_context) {
        alternate = screen->context_create(screen, NULL, 0);
        assert(alternate);
        alternate_context = opengpu_gallium_context_id(alternate);
        assert(!native_kernel_session_add_context(session, alternate_context));
    }
    native_original_allocate = allocate;
    native_original_close = close_original;
    native_original_refcount = references;
    if (getenv("OPENGPU_TEST_JOINT_BOUNDED_DRAW")) {
        assert(ordinary_buffer >= 0);
        assert(!opengpu_pipe_set_graphics_uniform_bounds(pipe, 1));
        assert(!opengpu_pipe_set_vertex_attribute_bounds(pipe, 1));
        assert(!opengpu_pipe_set_graphics_texel_fetch_bounds(pipe, 1));
    }
    resource_ioctl = ordinary_followup_sample ? submit_joint_or_sample : submit_geometry;
    if (ordinary_domain >= 0 || feedback_link) {
        if (feedback_link)
            check_feedback_link(pipe, argv[1]);
        else
            submit_ordinary_draw(pipe, argv[1], argv[3], context, ordinary_domain, cpu_preflight, attribute_capacity,
                patch, feedback ? &feedback_links[ordinary_domain] : NULL, feedback_append, texture_recipe,
                blend_domain >= 0, advanced_blend, varying_capacity, sample_inputs, minimum_samples,
                ordinary_gs_draw);
        if (ordinary_followup_sample) {
            const struct opengpu_native_sample_runtime *runtime = opengpu_screen_sample_runtime(screen);
            assert(runtime && opengpu_native_sample_center_coverage(&runtime->limits) && pipe->set_min_samples);
            sample_live_directory = argv[3];
            native_sync_wait = sample_fixture_wait;
            sample_draw_case(pipe, "userspace/tests/native_sample_essl", 4, SAMPLE_DRAW_QUALIFIERS, ~0u);
            assert(sample_expected.submits == 1 && sample_expected.waits == 1);
            puts("GALLIUM_JOINT_THEN_SAMPLE_DUT_CLEANUP records=2");
        }
        pipe->destroy(pipe);
        screen->destroy(screen);
        assert(!native_kernel_session_destroy(session));
        native_kernel_profile_destroy(profile);
        return 0;
    }

    char filename[4096];
    path(filename, argv[3], "original-inputs.json");
    FILE *layout = fopen(filename, "wx");
    assert(layout);
    fprintf(layout, "{\"context\":%u,\"cpuPreflight\":%s,\"galliumInputs\":true",
        context, cpu_preflight ? "true" : "false");
    if (cross_context)
        fprintf(layout, ",\"alternateContext\":%u", alternate_context);
    fputs(",\"records\":[", layout);
    const unsigned per_domain = cross_context ? JOINT_GEOMETRY_MESA_CONTEXT_PER_DOMAIN :
        pair_recovery ? JOINT_GEOMETRY_MESA_PAIRED_RECOVERY_PER_DOMAIN :
        uniform_recovery ? JOINT_GEOMETRY_MESA_RECOVERY_PER_DOMAIN :
        patch_endpoints ? JOINT_GEOMETRY_MESA_PATCH_ENDPOINTS_PER_DOMAIN : vertex_mutation || uniform_rebind ? 2 : 1;
    const unsigned count = per_domain * JOINT_GEOMETRY_LIVE_RECORDS;
    const unsigned fragment_abi = abi10 ? 10 : 5;
    const unsigned input_vertices = patch_endpoints ? PATCH_CONTROL_POINTS : 2;
    struct opengpu_native_five_source *rebound_source = NULL;
    for (unsigned record = 0; record < count; record++) {
        const unsigned domain = record / per_domain;
        const unsigned variant = record % per_domain;
        struct pipe_context *row_pipe = cross_context && variant % 2 ? alternate : pipe;
        const bool low_endpoint = patch_endpoints &&
            (pair_recovery ? variant == 1 || variant == 2 : cross_context ? variant % 2 : variant == 1);
        const bool mutate_endpoint = patch_endpoints &&
            (pair_recovery ? variant >= 3 : variant == 2 || (cross_context && variant == 4));
        struct opengpu_native_five_source *source = rebound_source;
        rebound_source = NULL;
        if (!source) {
            const enum shader_mutation mutation = vertex_mutation && variant != 0 ? MUTATE_VERTEX :
                mutate_endpoint ? MUTATE_EVALUATION : MUTATE_NONE;
            source = compile_sources(row_pipe, argv[1], domain, input_vertices, mutation, low_endpoint,
                -1, NULL, NULL, texture_recipe, uniform_rebind ? &rebound_source : NULL);
        }
        submit_domain(row_pipe, source, argv[3], record, domain, patch, input_vertices, instance_divisor, pixel_mask,
            attribute_capacity, fragment_abi, cross_context, texture_recipe, use_fixture_profile && !record, layout);
    }
    assert(!rebound_source);
    fputs("]}\n", layout);
    assert(!fclose(layout));

    if (paired)
        for (unsigned record = 0; record < count; ++record)
            assert(!native_kernel_prepare_geometry_pair(session, record, geometry_first));
    joint_geometry_live_export(session, argv[3]);
    joint_geometry_live_run(session, count, cpu_preflight, recipe, geometry_first);
    assert(!native_kernel_session_destroy(session));
    if (alternate) alternate->destroy(alternate);
    pipe->destroy(pipe);
    screen->destroy(screen);
    native_kernel_profile_destroy(profile);
    if (cross_context)
        printf("ORIGINAL_MESA_PRIVATE_GEOMETRY_CONTEXT_SWITCH_DUT_CLEANUP records=%u domains=isoline,triangle,quad\n",
            JOINT_GEOMETRY_MESA_CONTEXT_RECORDS);
    else if (pair_recovery)
        printf("ORIGINAL_MESA_PRIVATE_GEOMETRY_PAIRED_RECOVERY_DUT_CLEANUP records=%u domains=isoline,triangle,quad\n",
            count);
    else if (uniform_recovery)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_UNIFORM_RECOVERY_DUT_CLEANUP records=27 domains=isoline,triangle,quad");
    else if (uniform_rebind)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_UNIFORM_REBIND_DUT_CLEANUP records=6 domains=isoline,triangle,quad");
    else if (vertex_mutation)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_VERTEX_MUTATION_DUT_CLEANUP records=6 domains=isoline,triangle,quad");
    else if (patch_endpoints)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_PATCH_ENDPOINTS_DUT_CLEANUP records=9 domains=isoline,triangle,quad");
    else if (full_patch_run)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_FULL_PATCH_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (mixed_patch_run)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_MIXED_PATCH_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (paired)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_PAIRED_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (instance_divisor)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_INSTANCE_DIVISOR_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (attribute_capacity)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_ATTRIBUTE_CAPACITY_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (texture_recipe == JOINT_GEOMETRY_TEXTURE_BUFFER)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_BUFFER_TEXTURE_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (texture_recipe == JOINT_GEOMETRY_TEXTURE_LAYERED)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_LAYERED_TEXTURE_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (texture_recipe == JOINT_GEOMETRY_TEXTURE_MULTISAMPLE)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_MULTISAMPLE_TEXTURE_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (texture_recipe == JOINT_GEOMETRY_TEXTURE_BORDER)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_BORDER_TEXTURE_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (texture_recipe == JOINT_GEOMETRY_TEXTURE_ARRAY_SELECT)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_SAMPLER_ARRAY_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (checked_textures)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_CHECKED_TEXTURE_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else if (pixel_mask)
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_PIXEL_MASK_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    else
        puts("ORIGINAL_MESA_PRIVATE_GEOMETRY_DUT_CLEANUP records=3 domains=isoline,triangle,quad");
    return 0;
}
#endif
