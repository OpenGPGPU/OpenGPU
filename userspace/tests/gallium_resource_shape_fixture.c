/* Actual Gallium screen callbacks with mocked GEM allocations; no GPU. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define OPENGPU_GALLIUM_JOINT_GEOMETRY 1
#include "../gallium/opengpu_screen.c"
#include "opengpu_image_views.h"
#include "gallium_texture_inventory.h"

struct pipe_opengpu_resource { uint32_t bytes, pitch; };
static unsigned allocations;
static unsigned buffer_allocations, image_allocations, linear_allocations;
static unsigned fd_exports;
static int typed_images;
static bool fragment_buffers, fragment_images;
int pipe_opengpu_screen_fd(const struct pipe_opengpu_screen *s) { (void)s; return 19; }
int opengpu_has_native_fragment_buffers(int fd) { assert(fd == 19); return fragment_buffers; }
int opengpu_has_native_fragment_images(int fd) { assert(fd == 19); return fragment_images; }
static bool compute_limits_available, compute_uniforms_available;
static bool compute_multisample, native_gather, native_interleaved_multisample;
static bool compressed_textures, fragment_textures, fp32_filtering, vertex_feedback;
static struct pipe_opengpu_resource backing;
struct pipe_opengpu_resource *pipe_opengpu_resource_create(struct pipe_opengpu_screen *s, uint32_t bytes)
{ (void)s; ++allocations; ++buffer_allocations; backing.bytes=bytes; backing.pitch=0; return &backing; }
struct pipe_opengpu_resource *pipe_opengpu_resource_create_2d(struct pipe_opengpu_screen *s, uint32_t w, uint32_t h)
{ (void)s; ++allocations; ++image_allocations; backing.bytes=w*h*4; backing.pitch=w*4; return &backing; }
struct pipe_opengpu_resource *pipe_opengpu_resource_create_linear(struct pipe_opengpu_screen *s, uint32_t w, uint32_t h)
{
    (void)s; ++allocations; ++linear_allocations;
    /* The real linear allocator owns the final cache line while keeping rows packed. */
    backing.bytes=(uint32_t)(((uint64_t)w*h*4+63u)&~UINT64_C(63));
    backing.pitch=w*4;
    return &backing;
}
struct pipe_opengpu_resource *pipe_opengpu_resource_from_handle(struct pipe_opengpu_screen *s, uint32_t w, uint32_t h, uint32_t pitch, uint32_t fd, int is_fd)
{ (void)s; (void)w; (void)h; (void)fd; (void)is_fd; ++allocations; backing.pitch=pitch; return &backing; }
void pipe_opengpu_resource_destroy(struct pipe_opengpu_screen *s, struct pipe_opengpu_resource *r)
{ (void)s; assert(r==&backing); }
int pipe_opengpu_resource_set_format(struct pipe_opengpu_screen *s, struct pipe_opengpu_resource *r, uint32_t f)
{ (void)s; (void)r; (void)f; return 0; }
uint32_t pipe_opengpu_resource_pitch(const struct pipe_opengpu_resource *r) { return r->pitch; }
uint32_t pipe_opengpu_resource_handle(const struct pipe_opengpu_resource *r) { (void)r; return 17; }
int pipe_opengpu_resource_export_fd(struct pipe_opengpu_screen *s, struct pipe_opengpu_resource *r)
{ (void)s; (void)r; ++fd_exports; return 9; }
int pipe_opengpu_screen_compute_buffer_textures(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_buffer_images(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_image_backings(const struct pipe_opengpu_screen *s) { (void)s; return typed_images; }
uint32_t pipe_opengpu_screen_storage_alignment(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_limits(const struct pipe_opengpu_screen *s, uint32_t *items, uint32_t *axis)
{
    (void)s;
    if (!compute_limits_available)
        return -1;
    *items = *axis = 128;
    return 0;
}
int pipe_opengpu_screen_compute_uniforms(const struct pipe_opengpu_screen *s)
{ (void)s; return compute_uniforms_available; }
int pipe_opengpu_screen_compute_checked_textures(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_checked_texture_resources(const struct pipe_opengpu_screen *s)
{ (void)s; return 0; }
int pipe_opengpu_screen_compute_counter_source(const struct pipe_opengpu_screen *s)
{ (void)s; return 0; }
int pipe_opengpu_screen_compute_gather(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_shared_atomics(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_storage_atomics(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_image_float_exchange(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_indirect(const struct pipe_opengpu_screen *s) { (void)s; return 0; }
int pipe_opengpu_screen_compute_multisample_textures(const struct pipe_opengpu_screen *s)
{ (void)s; return compute_multisample; }

int pipe_opengpu_screen_native_compressed_textures(const struct pipe_opengpu_screen *s)
{ (void)s; return compressed_textures; }
int pipe_opengpu_screen_native_fragment_textures(const struct pipe_opengpu_screen *s)
{ (void)s; return fragment_textures; }
int pipe_opengpu_screen_native_vertex_textures(const struct pipe_opengpu_screen *s)
{ (void)s; return 0; }
int pipe_opengpu_screen_native_interleaved_multisample(const struct pipe_opengpu_screen *s)
{ (void)s; return native_interleaved_multisample; }
int pipe_opengpu_screen_native_fixed_depth_filtering(const struct pipe_opengpu_screen *s)
{ (void)s; return 0; }
int pipe_opengpu_screen_native_texture_gather(const struct pipe_opengpu_screen *s)
{ (void)s; return native_gather; }
int pipe_opengpu_screen_native_packed_stencil(const struct pipe_opengpu_screen *s)
{ (void)s; return 0; }

int pipe_opengpu_screen_native_fp32_filtering(const struct pipe_opengpu_screen *s)
{ (void)s; return fp32_filtering; }
int pipe_opengpu_screen_native_indexed_blend(const struct pipe_opengpu_screen *s)
{ (void)s; return 0; }
int pipe_opengpu_screen_reset_status(const struct pipe_opengpu_screen *s)
{ (void)s; return 0; }

int pipe_opengpu_screen_native_visibility_query(const struct pipe_opengpu_screen *s)
{ (void)s; return 0; }
int pipe_opengpu_screen_native_vertex_feedback(const struct pipe_opengpu_screen *s)
{ (void)s; return vertex_feedback; }

const struct util_format_description *util_format_description(enum pipe_format format)
{
    static const struct util_format_description rgba8 = {.block = {.width = 1, .height = 1, .bits = 32}};
    static const struct util_format_description rgba32 = {.block = {.width = 1, .height = 1, .bits = 128}};
    static const struct util_format_description r8 = {.block = {.width = 1, .height = 1, .bits = 8}};
    if (format == PIPE_FORMAT_R8G8B8A8_UNORM || format == PIPE_FORMAT_R8G8B8A8_UINT)
        return &rgba8;
    if (format == PIPE_FORMAT_R32G32B32A32_UINT)
        return &rgba32;
    if (format == PIPE_FORMAT_R8_SRGB)
        return &r8;
    fprintf(stderr, "unexpected native attachment format query: %u\n", (unsigned)format);
    abort();
}

static void check_private_image_handle_queries(struct pipe_resource *resource, unsigned layer, unsigned level)
{
    unsigned before = fd_exports;
    uint64_t kms = UINT64_MAX, fd = UINT64_MAX;
    bool got_kms = resource_get_param(resource->screen, NULL, resource, 0, layer, level,
        PIPE_RESOURCE_PARAM_HANDLE_TYPE_KMS, 0, &kms);
    bool got_fd = resource_get_param(resource->screen, NULL, resource, 0, layer, level,
        PIPE_RESOURCE_PARAM_HANDLE_TYPE_FD, 0, &fd);
    assert(!got_kms && !got_fd && kms == UINT64_MAX && fd == UINT64_MAX && fd_exports == before);
}

static void check_native_gather_caps(void)
{
    struct opengpu_screen screen = {.sample_frame.width = 640, .joint_frame.width = 640};
    const enum pipe_cap caps[] = {PIPE_CAP_MAX_TEXTURE_GATHER_COMPONENTS,
                                  PIPE_CAP_MIN_TEXTURE_GATHER_OFFSET, PIPE_CAP_MAX_TEXTURE_GATHER_OFFSET};
    const int limits[] = {4, -8, 7};
    for (unsigned features = 0; features < 8; features++) {
        fragment_textures = features & 1u;
        screen.joint_textures = features & 2u;
        native_gather = features & 4u;
        for (unsigned cap = 0; cap < sizeof(caps) / sizeof(caps[0]); cap++)
            assert(screen_get_param(&screen.base, caps[cap]) == (features == 7 ? limits[cap] : 0));
    }
    screen.sample_frame.width = 0;
    assert(!screen_get_param(&screen.base, PIPE_CAP_MAX_TEXTURE_GATHER_COMPONENTS));
    fragment_textures = native_gather = false;
}

static void check_public_multisample_texture_cap(void)
{
    struct opengpu_screen screen = {
        .sample_frame = {.width = 640, .samples = 4},
        .joint_frame = {.width = 640, .samples = 4},
        .joint_textures = true,
    };
    fragment_textures = true;
    assert(!screen_get_param(&screen.base, PIPE_CAP_TEXTURE_MULTISAMPLE));
    native_interleaved_multisample = true;
    assert(screen_get_param(&screen.base, PIPE_CAP_TEXTURE_MULTISAMPLE));
    screen.joint_frame.samples = 1;
    assert(!screen_get_param(&screen.base, PIPE_CAP_TEXTURE_MULTISAMPLE));
    screen.joint_frame.samples = 4;
    screen.sample_frame.samples = 1;
    assert(!screen_get_param(&screen.base, PIPE_CAP_TEXTURE_MULTISAMPLE));
    fragment_textures = native_interleaved_multisample = false;
}

static void check_compute_uniform_caps(void)
{
    struct opengpu_screen screen = {0};
    compute_limits_available = true;
    assert(!screen_get_shader_param(&screen.base, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_INDIRECT_CONST_ADDR));
    compute_uniforms_available = true;
    assert(screen_get_shader_param(&screen.base, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_INDIRECT_CONST_ADDR));
    compute_limits_available = false;
    assert(!screen_get_shader_param(&screen.base, PIPE_SHADER_COMPUTE, PIPE_SHADER_CAP_INDIRECT_CONST_ADDR));
    compute_uniforms_available = false;
}

static void check_graphics_resource_limits(void)
{
    struct opengpu_screen legacy = {0};
    struct opengpu_screen sample = {.sample_frame = {.width = 640, .colors = 4}};
    struct opengpu_screen joint = {.joint_frame = {.width = 640, .colors = 4}};
    const unsigned triangles = (1u << PIPE_PRIM_TRIANGLES) | (1u << PIPE_PRIM_TRIANGLE_STRIP) |
                               (1u << PIPE_PRIM_TRIANGLE_FAN);
    assert(screen_get_param(&legacy.base, PIPE_CAP_SUPPORTED_PRIM_MODES) == triangles);
    assert(screen_get_param(&sample.base, PIPE_CAP_SUPPORTED_PRIM_MODES) == triangles);
    assert(screen_get_param(&joint.base, PIPE_CAP_SUPPORTED_PRIM_MODES) == (triangles | (1u << PIPE_PRIM_PATCHES)));
    assert(screen_get_param(&joint.base, PIPE_CAP_SUPPORTED_PRIM_MODES_WITH_RESTART) == triangles);
    assert(!screen_get_param(&legacy.base, PIPE_CAP_NIR_COMPACT_ARRAYS));
    assert(!screen_get_param(&sample.base, PIPE_CAP_NIR_COMPACT_ARRAYS));
    assert(screen_get_param(&joint.base, PIPE_CAP_NIR_COMPACT_ARRAYS));
    assert(screen_get_param(&joint.base, PIPE_CAP_GLSL_TESS_LEVELS_AS_INPUTS));
    const enum pipe_format ms_format = PIPE_FORMAT_R8G8B8A8_UNORM;
    assert(!screen_is_format_supported(&legacy.base, ms_format, PIPE_TEXTURE_2D_ARRAY, 2, 2, PIPE_BIND_SAMPLER_VIEW));
    compute_multisample = true;
    assert(screen_is_format_supported(&legacy.base, ms_format, PIPE_TEXTURE_2D_ARRAY, 2, 2, PIPE_BIND_SAMPLER_VIEW));
    assert(screen_is_format_supported(&legacy.base, ms_format, PIPE_TEXTURE_2D, 4, 4, PIPE_BIND_SAMPLER_VIEW));
    assert(screen_is_format_supported(&legacy.base, PIPE_FORMAT_R8G8B8A8_UINT,
        PIPE_TEXTURE_2D, 4, 4, PIPE_BIND_SAMPLER_VIEW));
    assert(!screen_is_format_supported(&legacy.base, PIPE_FORMAT_R8_SRGB,
        PIPE_TEXTURE_2D, 4, 4, PIPE_BIND_SAMPLER_VIEW));
    struct pipe_resource typed_ms = {.format=PIPE_FORMAT_R32G32B32A32_UINT, .target=PIPE_TEXTURE_2D_ARRAY,
        .width0=5, .height0=2, .depth0=1, .array_size=3, .nr_samples=4, .nr_storage_samples=4,
        .bind=PIPE_BIND_SAMPLER_VIEW};
    struct opengpu_image_layout ms_layout;
    assert(opengpu_gallium_sampled_multisample_layout(&typed_ms, &ms_layout));
    assert(ms_layout.format==OPENGPU_TEXTURE_FORMAT_RGBA32UI && ms_layout.block_bytes==16 &&
           ms_layout.level[0].row_pitch==128 && ms_layout.level[0].plane_pitch==1024 && ms_layout.bytes==3072);
    assert(!screen_is_format_supported(&legacy.base, ms_format, PIPE_TEXTURE_2D, 4, 2, PIPE_BIND_SAMPLER_VIEW));
    assert(!screen_is_format_supported(&legacy.base, ms_format, PIPE_TEXTURE_CUBE, 4, 4, PIPE_BIND_SAMPLER_VIEW));
    compute_multisample = false;
    for (unsigned mask = 0; mask < 8; ++mask) {
        sample.sample_runtime.limits.fragment_buffers = mask & 1;
        fragment_buffers = !!(mask & 2);
        fragment_images = !!(mask & 4);
        assert(screen_get_shader_param(&sample.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_SHADER_IMAGES) ==
               (mask == 7 ? 4 : 0));
        assert(!screen_get_shader_param(&sample.base, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_SHADER_IMAGES));
    }
    sample.sample_runtime.limits.fragment_buffers = fragment_buffers = fragment_images = false;
    sample.sample_runtime.limits.frame.words[OPENGPU_NATIVE_BINNED_HOST_VARYINGS_WORD] =
        16u << OPENGPU_NATIVE_BINNED_HOST_VARYINGS_SHIFT;
    assert(screen_get_param(&legacy.base, PIPE_CAP_MAX_VARYINGS) == 8);
    assert(screen_get_param(&joint.base, PIPE_CAP_MAX_VARYINGS) == 8);
    sample.base.get_shader_param = screen_get_shader_param;
    assert(screen_get_param(&sample.base, PIPE_CAP_MAX_VARYINGS) == 16);
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_OUTPUTS) == 16);
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_INPUTS) == 16);
    assert(screen_get_shader_param(&joint.base, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_OUTPUTS) == 4);
    assert(screen_get_shader_param(&joint.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_INPUTS) == 4);
    assert(screen_get_param(&sample.base, PIPE_CAP_MAX_RENDER_TARGETS) == 4);
    compressed_textures = false;
    assert(!screen_get_param(&sample.base, PIPE_CAP_COPY_BETWEEN_COMPRESSED_AND_PLAIN_FORMATS));
    compressed_textures = true;
    assert(screen_get_param(&sample.base, PIPE_CAP_COPY_BETWEEN_COMPRESSED_AND_PLAIN_FORMATS));
    assert(!screen_get_param(&joint.base, PIPE_CAP_COPY_BETWEEN_COMPRESSED_AND_PLAIN_FORMATS));
    assert(!screen_get_param(&legacy.base, PIPE_CAP_COPY_BETWEEN_COMPRESSED_AND_PLAIN_FORMATS));
    compressed_textures = false;
    assert(screen_get_param(&joint.base, PIPE_CAP_MAX_RENDER_TARGETS) == 1);
    assert(screen_get_param(&sample.base, PIPE_CAP_MIXED_COLORBUFFER_FORMATS));
    assert(!screen_get_param(&joint.base, PIPE_CAP_MIXED_COLORBUFFER_FORMATS));
    assert(!screen_get_param(&legacy.base, PIPE_CAP_MIXED_COLORBUFFER_FORMATS));
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_OUTPUTS) == 4);
    assert(screen_get_shader_param(&joint.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_OUTPUTS) == 1);
    sample.sample_frame.colors = 2;
    assert(screen_get_param(&sample.base, PIPE_CAP_MAX_RENDER_TARGETS) == 2);
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_OUTPUTS) == 2);
    sample.sample_frame.colors = 4;
    assert(screen_get_param(&legacy.base, PIPE_CAP_MAX_VERTEX_BUFFERS) == 8);
    assert(screen_get_param(&sample.base, PIPE_CAP_MAX_VERTEX_BUFFERS) == 16);
    assert(screen_get_param(&joint.base, PIPE_CAP_MAX_VERTEX_BUFFERS) == 16);
    assert(!screen_get_param(&legacy.base, PIPE_CAP_MAX_SHADER_PATCH_VARYINGS));
    assert(!screen_get_param(&sample.base, PIPE_CAP_MAX_SHADER_PATCH_VARYINGS));
    assert(screen_get_param(&joint.base, PIPE_CAP_MAX_SHADER_PATCH_VARYINGS) == 30);
    assert(screen_get_shader_param(&legacy.base, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_INPUTS) == 8);
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_INPUTS) == 16);
    assert(screen_get_shader_param(&joint.base, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_INPUTS) == 8);
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_CONST_BUFFERS) == 13);
    for (enum pipe_shader_type stage = PIPE_SHADER_TESS_CTRL; stage <= PIPE_SHADER_GEOMETRY; ++stage) {
        assert(!screen_get_shader_param(&legacy.base, stage, PIPE_SHADER_CAP_MAX_INPUTS));
        assert(!screen_get_shader_param(&sample.base, stage, PIPE_SHADER_CAP_MAX_CONST_BUFFERS));
        assert(screen_get_shader_param(&joint.base, stage, PIPE_SHADER_CAP_MAX_INPUTS) == 16);
        assert(screen_get_shader_param(&joint.base, stage, PIPE_SHADER_CAP_MAX_OUTPUTS) == 16);
        assert(screen_get_shader_param(&joint.base, stage, PIPE_SHADER_CAP_MAX_CONST_BUFFERS) == 13);
        assert(!screen_get_shader_param(&joint.base, stage, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS));
        joint.joint_textures = true;
        assert(screen_get_shader_param(&joint.base, stage, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) == 16);
        assert(screen_get_shader_param(&joint.base, stage, PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS) == 16);
        joint.joint_textures = false;
    }
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) == 8);
    fragment_textures = true;
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) == 16);
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_SAMPLER_VIEWS) == 16);
    assert(screen_get_shader_param(&sample.base, PIPE_SHADER_VERTEX, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) == 8);
    assert(screen_get_shader_param(&joint.base, PIPE_SHADER_FRAGMENT, PIPE_SHADER_CAP_MAX_TEXTURE_SAMPLERS) == 8);
    fragment_textures = false;
    vertex_feedback = true;
    joint.joint_feedback = true;
    assert(!screen_get_param(&legacy.base, PIPE_CAP_MAX_STREAM_OUTPUT_BUFFERS));
    assert(!screen_get_param(&sample.base, PIPE_CAP_MAX_STREAM_OUTPUT_BUFFERS));
    assert(!screen_get_param(&joint.base, PIPE_CAP_MAX_STREAM_OUTPUT_BUFFERS));
    sample.joint_frame = joint.joint_frame;
    sample.joint_feedback = true;
    assert(screen_get_param(&sample.base, PIPE_CAP_MAX_STREAM_OUTPUT_BUFFERS) == 4);
    assert(screen_get_param(&sample.base, PIPE_CAP_MAX_STREAM_OUTPUT_SEPARATE_COMPONENTS) == 4);
    assert(screen_get_param(&sample.base, PIPE_CAP_MAX_STREAM_OUTPUT_INTERLEAVED_COMPONENTS) == 64);
    assert(screen_get_param(&sample.base, PIPE_CAP_ESSL_FEATURE_LEVEL) == 300);
    vertex_feedback = false;
    assert(!screen_get_param(&sample.base, PIPE_CAP_MAX_STREAM_OUTPUT_BUFFERS));
    assert(screen_get_param(&sample.base, PIPE_CAP_ESSL_FEATURE_LEVEL) == 100);
}

static void check_color_mip_layouts(void)
{
    struct opengpu_screen screen = {.sample_frame = {.width = 640}};
    struct pipe_resource info = {
        .target = PIPE_TEXTURE_1D,
        .bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_RENDER_TARGET,
        .width0 = 4, .height0 = 1, .depth0 = 1, .array_size = 1, .last_level = 1,
    };
    const struct {
        enum pipe_format format;
        unsigned native, bytes;
    } cases[] = {
        {PIPE_FORMAT_R8_UNORM, OPENGPU_TEXTURE_FORMAT_R8, 1},
        {PIPE_FORMAT_R8G8_UNORM, OPENGPU_TEXTURE_FORMAT_RG8, 2},
        {PIPE_FORMAT_R8G8B8_UNORM, OPENGPU_TEXTURE_FORMAT_RGB8, 3},
        {PIPE_FORMAT_R10G10B10A2_UNORM, OPENGPU_TEXTURE_FORMAT_RGB10_A2, 4},
        {PIPE_FORMAT_R8G8B8A8_SRGB, OPENGPU_TEXTURE_FORMAT_SRGB8_ALPHA8, 4},
        {PIPE_FORMAT_R16_FLOAT, OPENGPU_TEXTURE_FORMAT_R16F, 2},
        {PIPE_FORMAT_R16G16_FLOAT, OPENGPU_TEXTURE_FORMAT_RG16F, 4},
        {PIPE_FORMAT_R16G16B16_FLOAT, OPENGPU_TEXTURE_FORMAT_RGB16F, 6},
        {PIPE_FORMAT_R16G16B16A16_FLOAT, OPENGPU_TEXTURE_FORMAT_RGBA16F, 8},
        {PIPE_FORMAT_R32_FLOAT, OPENGPU_TEXTURE_FORMAT_R32F, 4},
        {PIPE_FORMAT_R32G32_FLOAT, OPENGPU_TEXTURE_FORMAT_RG32F, 8},
        {PIPE_FORMAT_R32G32B32_FLOAT, OPENGPU_TEXTURE_FORMAT_RGB32F, 12},
        {PIPE_FORMAT_R32G32B32A32_FLOAT, OPENGPU_TEXTURE_FORMAT_RGBA32F, 16},
    };
    const struct {
        enum pipe_texture_target target;
        unsigned height, planes;
    } shapes[] = {
        {PIPE_TEXTURE_1D, 1, 1},
        {PIPE_TEXTURE_1D_ARRAY, 1, 3},
        {PIPE_TEXTURE_2D, 4, 1},
        {PIPE_TEXTURE_CUBE, 4, 6},
        {PIPE_TEXTURE_2D_ARRAY, 4, 3},
    };
    assert(!screen_get_param(&screen.base, PIPE_CAP_TEXTURE_FLOAT_LINEAR));
    assert(!screen_get_param(&screen.base, PIPE_CAP_TEXTURE_HALF_FLOAT_LINEAR));
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        info.format = cases[i].format;
        fragment_textures = false;
        assert(!screen_is_format_supported(&screen.base, info.format, info.target, 0, 0, info.bind));
        assert(!resource_create(&screen.base, &info));
        fragment_textures = true;
        assert(!screen_is_format_supported(&screen.base, info.format, PIPE_TEXTURE_2D, 2, 2, info.bind));
        for (unsigned shape = 0; shape < sizeof(shapes) / sizeof(shapes[0]); ++shape) {
            info.target = shapes[shape].target;
            info.height0 = shapes[shape].height;
            info.array_size = shapes[shape].planes;
            assert(screen_is_format_supported(&screen.base, info.format, info.target, 0, 0, info.bind));
            struct pipe_resource *resource = resource_create(&screen.base, &info);
            assert(resource && opengpu_resource(resource)->joint_color);
            const struct opengpu_image_layout *layout = &opengpu_resource(resource)->image;
            assert(layout->format == cases[i].native && layout->block_bytes == cases[i].bytes &&
                layout->levels == 2 && layout->level[1].offset == 64 * info.height0 * info.array_size &&
                layout->level[1].row_pitch == 64 && layout->level[1].planes == info.array_size);
            check_private_image_handle_queries(resource, 0, 1);
            resource_destroy(&screen.base, resource);
        }
    }
    info.target = PIPE_TEXTURE_CUBE;
    info.height0 = 4;
    info.array_size = 5;
    assert(!resource_create(&screen.base, &info));
    assert(!screen_get_param(&screen.base, PIPE_CAP_TEXTURE_FLOAT_LINEAR));
    assert(screen_get_param(&screen.base, PIPE_CAP_TEXTURE_HALF_FLOAT_LINEAR));
    fp32_filtering = true;
    assert(screen_get_param(&screen.base, PIPE_CAP_TEXTURE_FLOAT_LINEAR));
    fragment_textures = false;
    assert(!screen_get_param(&screen.base, PIPE_CAP_TEXTURE_FLOAT_LINEAR));
    fp32_filtering = false;
}

static void check_sample_only_color_mips(void)
{
    struct opengpu_screen screen = {.sample_frame = {.width = 640}};
    const struct {
        enum pipe_format format;
        unsigned native, bytes;
    } cases[] = {
        {PIPE_FORMAT_R8_SNORM, OPENGPU_TEXTURE_FORMAT_R8_SNORM, 1},
        {PIPE_FORMAT_R8G8_SNORM, OPENGPU_TEXTURE_FORMAT_RG8_SNORM, 2},
        {PIPE_FORMAT_R8G8B8_SNORM, OPENGPU_TEXTURE_FORMAT_RGB8_SNORM, 3},
        {PIPE_FORMAT_R8G8B8A8_SNORM, OPENGPU_TEXTURE_FORMAT_RGBA8_SNORM, 4},
        {PIPE_FORMAT_R11G11B10_FLOAT, OPENGPU_TEXTURE_FORMAT_R11F_G11F_B10F, 4},
        {PIPE_FORMAT_R9G9B9E5_FLOAT, OPENGPU_TEXTURE_FORMAT_RGB9_E5, 4},
    };
    const enum pipe_texture_target targets[] = {
        PIPE_TEXTURE_1D_ARRAY, PIPE_TEXTURE_2D, PIPE_TEXTURE_2D_ARRAY, PIPE_TEXTURE_CUBE, PIPE_TEXTURE_3D,
    };
    fragment_textures = true;
    assert(screen_get_param(&screen.base, PIPE_CAP_MAX_TEXTURE_3D_LEVELS) == 9);
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (unsigned j = 0; j < sizeof(targets) / sizeof(targets[0]); ++j) {
            const enum pipe_texture_target target = targets[j];
            const unsigned layers = target == PIPE_TEXTURE_CUBE ? 6 :
                opengpu_gallium_texture_array_target(target) ? 3 : 1;
            const struct pipe_resource info = {.format = cases[i].format, .target = target,
                .width0 = 4, .height0 = target == PIPE_TEXTURE_1D_ARRAY ? 1 : 4,
                .depth0 = target == PIPE_TEXTURE_3D ? 4 : 1,
                .array_size = layers, .last_level = 1, .bind = PIPE_BIND_SAMPLER_VIEW};
            assert(screen_is_format_supported(&screen.base, info.format, target, 0, 0, info.bind));
            assert(!screen_is_format_supported(&screen.base, info.format, target, 0, 0,
                info.bind | PIPE_BIND_RENDER_TARGET));
            struct pipe_resource *image = resource_create(&screen.base, &info);
            assert(image && !opengpu_resource(image)->joint_color);
            const struct opengpu_image_layout *layout = &opengpu_resource(image)->image;
            assert(layout->format == cases[i].native && layout->block_bytes == cases[i].bytes &&
                layout->levels == 2 && layout->level[1].row_pitch == 64 &&
                layout->level[1].offset == 64 * info.height0 * layers * info.depth0 &&
                layout->level[1].planes == (target == PIPE_TEXTURE_3D ? 2 : layers));
            resource_destroy(&screen.base, image);
        }
    }
    fragment_textures = false;
}

static void check_pixel_buffer_layout(void)
{
    struct opengpu_screen screen = {.sample_frame = {.width = 640, .height = 480, .samples = 4}};
    struct pipe_resource info = {
        .target = PIPE_BUFFER, .format = PIPE_FORMAT_R8_UNORM, .usage = PIPE_USAGE_STAGING,
        .bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW,
        .width0 = 165, .height0 = 1, .depth0 = 1, .array_size = 1,
    };
    const unsigned before = buffer_allocations;
    struct pipe_resource *r = resource_create(&screen.base, &info);
    assert(r && buffer_allocations == before + 1 && r->width0 == 165 && backing.bytes == 192);
    assert(!opengpu_resource(r)->image.levels && !opengpu_resource(r)->joint_color &&
           !opengpu_resource(r)->joint_depth);
    resource_destroy(&screen.base, r);
    info.nr_samples = info.nr_storage_samples = 2;
    assert(!resource_create(&screen.base, &info) && buffer_allocations == before + 1);
}

static void check_uncompressed_sampler_layouts(void)
{
    const enum pipe_texture_target targets[] = {
        PIPE_TEXTURE_2D, PIPE_TEXTURE_2D_ARRAY, PIPE_TEXTURE_CUBE, PIPE_TEXTURE_3D,
    };
    struct opengpu_screen screen = {.sample_frame = {.width = 640}};
    fragment_textures = fp32_filtering = true;
    for (unsigned id = 0; id < ARRAY_SIZE(test_image_formats); ++id) {
        assert(opengpu_native_color_format(test_image_formats[id].pipe) ==
            (id < ARRAY_SIZE(test_sample_zero_ids) ? (int)id : -1));
        for (unsigned t = 0; t < ARRAY_SIZE(targets); ++t) {
            const enum pipe_texture_target target = targets[t];
            const bool volume = target == PIPE_TEXTURE_3D;
            const unsigned layers = target == PIPE_TEXTURE_CUBE ? 6 : target == PIPE_TEXTURE_2D_ARRAY ? 3 : 1;
            const struct pipe_resource info = {.target=target, .format=test_image_formats[id].pipe, .width0=9, .height0=9,
                .depth0=volume ? 5 : 1, .array_size=layers, .last_level=3, .bind=PIPE_BIND_SAMPLER_VIEW};
            bool supported = screen_is_format_supported(&screen.base, info.format, target, 0, 0, info.bind);
            if (volume && id >= 49) {
                assert(!supported && !resource_create(&screen.base, &info));
                continue;
            }
            assert(supported);
            struct pipe_resource *r = resource_create(&screen.base, &info);
            assert(r);
            const struct opengpu_image_layout *layout = &opengpu_resource(r)->image;
            assert(layout->format == id && layout->block_bytes == test_image_formats[id].bytes && layout->levels == 4);
            unsigned offset = 0;
            for (unsigned level = 0; level < 4; ++level) {
                const unsigned edge = 9 >> level;
                const unsigned row = (edge * test_image_formats[id].bytes + 63) & ~63u;
                const unsigned planes = volume ? (level < 2 ? 5 >> level : 1) : layers;
                const struct opengpu_image_level *view = &layout->level[level];
                assert(view->offset == offset && view->width == edge && view->height == edge &&
                       view->row_pitch == row && view->plane_pitch == row * edge && view->planes == planes);
                offset += row * edge * planes;
            }
            assert(layout->bytes == offset);
            resource_destroy(&screen.base, r);
            struct pipe_resource renderable = info;
            renderable.bind |= PIPE_BIND_RENDER_TARGET;
            const bool attachment = id < ARRAY_SIZE(test_sample_zero_ids);
            assert(screen_is_format_supported(&screen.base, info.format, target, 0, 0, renderable.bind) == attachment);
            r = resource_create(&screen.base, &renderable);
            assert(!!r == attachment);
            if (r) {
                const struct opengpu_resource *res = opengpu_resource(r);
                assert(res->joint_color && res->image.format == id && res->image.levels == 4);
                assert(res->image.bytes == offset && res->image.block_bytes == test_image_formats[id].bytes);
                resource_destroy(&screen.base, r);
            }
        }
    }
    assert(opengpu_gallium_mip_sampler_format(PIPE_FORMAT_R8_SRGB) < 0);
    assert(!opengpu_gallium_fragment_mip_format(PIPE_FORMAT_R8_SRGB, PIPE_TEXTURE_2D));
    assert(!opengpu_gallium_fragment_mip_format(PIPE_FORMAT_R5G6B5_UNORM, PIPE_TEXTURE_2D));
    assert(!opengpu_gallium_fragment_mip_format(PIPE_FORMAT_B4G4R4A4_UNORM, PIPE_TEXTURE_2D));
    fragment_textures = fp32_filtering = false;
}

static void check_array_layer_limit(void)
{
    struct opengpu_screen screen = {.sample_frame = {.width = 640}};
    const enum pipe_texture_target targets[] = {PIPE_TEXTURE_1D_ARRAY, PIPE_TEXTURE_2D_ARRAY};
    assert(!screen_get_param(&screen.base, PIPE_CAP_MAX_TEXTURE_ARRAY_LAYERS));
    assert(!screen_get_param(&screen.base, PIPE_CAP_FRAGMENT_SHADER_TEXTURE_LOD));
    fragment_textures = true;
    assert(screen_get_param(&screen.base, PIPE_CAP_MAX_TEXTURE_ARRAY_LAYERS) == 256);
    assert(screen_get_param(&screen.base, PIPE_CAP_FRAGMENT_SHADER_TEXTURE_LOD));
    for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        struct pipe_resource info = {.format = PIPE_FORMAT_R32_UINT, .target = targets[i],
            .width0 = 2, .height0 = i + 1, .depth0 = 1, .array_size = 256,
            .last_level = 1, .bind = PIPE_BIND_SAMPLER_VIEW};
        assert(screen_is_format_supported(&screen.base, info.format, info.target, 0, 0,
            info.bind | PIPE_BIND_RENDER_TARGET));
        struct pipe_resource *resource = resource_create(&screen.base, &info);
        assert(resource && !opengpu_resource(resource)->joint_color);
        const struct opengpu_image_layout *layout = &opengpu_resource(resource)->image;
        assert(layout->format == OPENGPU_TEXTURE_FORMAT_R32UI && layout->levels == 2 &&
            layout->level[1].planes == 256 && layout->level[1].plane_pitch == 64 &&
            opengpu_gallium_image_plane_offset(&layout->level[1], 255) ==
                64 * (256 * info.height0 + 255));
        resource_destroy(&screen.base, resource);
        info.bind |= PIPE_BIND_RENDER_TARGET;
        resource = resource_create(&screen.base, &info);
        assert(resource && opengpu_resource(resource)->joint_color);
        assert(opengpu_resource(resource)->image.level[1].planes == 256);
        resource_destroy(&screen.base, resource);
        ++info.array_size;
        assert(!resource_create(&screen.base, &info));
        info.bind = PIPE_BIND_SAMPLER_VIEW;
        assert(!resource_create(&screen.base, &info));
    }
    fragment_textures = false;
}

static void check_cube_array_attachment_layouts(void)
{
    struct opengpu_screen screen = {.sample_frame.width = 640, .joint_frame.width = 640};
    struct pipe_resource info = {.target = PIPE_TEXTURE_CUBE_ARRAY, .format = PIPE_FORMAT_R8G8B8A8_UNORM,
        .bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW,
        .width0 = 8, .height0 = 8, .depth0 = 1, .array_size = 12, .last_level = 1};
    fragment_textures = true;
    assert(!resource_create(&screen.base, &info));
    screen.joint_textures = true;

    for (unsigned depth = 0; depth < 2; ++depth) {
        info.format = depth ? PIPE_FORMAT_Z24_UNORM_S8_UINT : PIPE_FORMAT_R8G8B8A8_UNORM;
        info.bind = PIPE_BIND_SAMPLER_VIEW | (depth ? PIPE_BIND_DEPTH_STENCIL : PIPE_BIND_RENDER_TARGET);
        assert(screen_is_format_supported(&screen.base, info.format, info.target, 1, 1, info.bind));
        assert(!screen_is_format_supported(&screen.base, info.format, info.target, 4, 4, info.bind));
        struct pipe_resource *resource = resource_create(&screen.base, &info);
        assert(resource && opengpu_resource(resource)->joint_depth == depth &&
               opengpu_resource(resource)->joint_color == !depth);
        const struct opengpu_image_layout *layout = &opengpu_resource(resource)->image;
        const struct opengpu_image_level *mip = &layout->level[1];
        assert(layout->target == OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY && layout->levels == 2 &&
               layout->bytes == 9216 && mip->layers == 2 && mip->planes == 12 &&
               mip->row_pitch == 64 && mip->plane_pitch == 256 &&
               opengpu_gallium_image_plane_offset(mip, 9) == 8448);
        resource_destroy(&screen.base, resource);
    }

    info.format = PIPE_FORMAT_R8G8B8A8_SINT;
    info.bind = PIPE_BIND_SAMPLER_VIEW;
    info.array_size = 252;
    struct pipe_resource *resource = resource_create(&screen.base, &info);
    assert(resource && opengpu_resource(resource)->image.level[1].layers == 42);
    resource_destroy(&screen.base, resource);
    info.array_size = 258;
    assert(!resource_create(&screen.base, &info));
    info.array_size = 11;
    assert(!resource_create(&screen.base, &info));
    fragment_textures = false;
}

static void check_compressed_layouts(struct opengpu_screen *screen)
{
    const struct {
        enum pipe_format format;
        unsigned native, width, height, bytes;
        bool fixed_4x4;
    } cases[] = {
        {PIPE_FORMAT_ASTC_5x4_SRGB, 68, 5, 4, 16, false},
        {PIPE_FORMAT_ASTC_12x12, 91, 12, 12, 16, false},
        {PIPE_FORMAT_ETC2_R11_SNORM, 61, 4, 4, 8, true},
        {PIPE_FORMAT_ETC2_SRGBA8, 59, 4, 4, 16, true},
    };
    screen->joint_frame.width = 640;
    screen->joint_textures = true;
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const unsigned bw = cases[i].width, bh = cases[i].height, bytes = cases[i].bytes;
        const struct pipe_resource info = {
            .format = cases[i].format, .target = PIPE_TEXTURE_2D_ARRAY, .bind = PIPE_BIND_SAMPLER_VIEW,
            .width0 = 2 * bw + 1, .height0 = bh + 1, .depth0 = 1, .array_size = 2, .last_level = 1,
        };
        unsigned before = allocations;
        compressed_textures = false;
        assert(!screen_is_format_supported(&screen->base, info.format, info.target, 0, 0, info.bind));
        assert(!resource_create(&screen->base, &info) && allocations == before);
        compressed_textures = true;
        assert(screen_is_format_supported(&screen->base, info.format, info.target, 0, 0, info.bind));
        assert(!screen_is_format_supported(&screen->base, info.format, PIPE_TEXTURE_3D, 0, 0, info.bind));
        assert(!screen_is_format_supported(&screen->base, info.format, info.target, 4, 4, info.bind));
        assert(!screen_is_format_supported(&screen->base, info.format, info.target, 0, 0, PIPE_BIND_SHADER_IMAGE));
        struct pipe_resource *resource = resource_create(&screen->base, &info);
        assert(resource && allocations == before + 1);
        const struct opengpu_image_layout *layout = &opengpu_resource(resource)->image;
        assert(layout->format == cases[i].native && layout->bytes == 384 && backing.bytes == 384);
        assert(layout->block_bytes == bytes && layout->block_width == bw && layout->block_height == bh);
        assert(layout->block_4x4 == cases[i].fixed_4x4);
        assert(layout->level[0].row_pitch == 64 && layout->level[0].plane_pitch == 128);
        assert(layout->level[1].offset == 256 && layout->level[1].plane_pitch == 64);
        check_private_image_handle_queries(resource, 1, 1);
        struct pipe_box edge = {.x = bw, .y = bh, .z = 1, .width = bw + 1, .height = 1, .depth = 1};
        uint64_t first, end;
        assert(opengpu_gallium_image_region(layout, &layout->level[0], &edge, &first, &end));
        assert(first == 192 + bytes && end == 192 + 3 * bytes);
        edge.width = 1;
        assert(!opengpu_gallium_image_region(layout, &layout->level[0], &edge, &first, &end));
        edge.width = bw;
        edge.x++;
        assert(!opengpu_gallium_image_region(layout, &layout->level[0], &edge, &first, &end));
        resource_destroy(&screen->base, resource);
    }
}

static void check_sample_zero_formats(void)
{
    for (unsigned id = 0; id < ARRAY_SIZE(test_sample_zero_ids); ++id) {
        int raw = opengpu_gallium_sample_zero_format(id);
        assert(raw == test_sample_zero_ids[id]);
        if (raw >= 0) {
            assert(opengpu_compute_texture_formats[raw].kind);
            assert(opengpu_compute_texture_formats[raw].block_bytes == opengpu_compute_texture_formats[id].block_bytes);
        }
    }
    assert(opengpu_gallium_sample_zero_format(OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16) < 0);
    assert(opengpu_gallium_sample_zero_format(UINT32_MAX) < 0);
}

int main(void)
{
    check_sample_zero_formats();
    check_compute_uniform_caps();
    struct opengpu_screen screen={0};
    struct pipe_resource t={0}, bad;
    struct pipe_resource *r;
    struct winsys_handle wh={0};
    uint64_t value;
    check_native_gather_caps();
    check_public_multisample_texture_cap();
    check_graphics_resource_limits();
    assert(screen_get_param(&screen.base, PIPE_CAP_MAX_RENDER_TARGETS)==1);
    assert(screen_get_param(&screen.base, PIPE_CAP_CLEAR_SCISSORED)==1);
    assert(screen_get_param(&screen.base, PIPE_CAP_PRIMITIVE_RESTART)==1);
    assert(screen_get_param(&screen.base, PIPE_CAP_PRIMITIVE_RESTART_FIXED_INDEX)==1);
    assert(screen_get_param(&screen.base, PIPE_CAP_SUPPORTED_PRIM_MODES_WITH_RESTART)==
           screen_get_param(&screen.base, PIPE_CAP_SUPPORTED_PRIM_MODES));
    assert(screen_is_format_supported(&screen.base, PIPE_FORMAT_Z24_UNORM_S8_UINT,
        PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_DEPTH_STENCIL));
    assert(!screen_is_format_supported(&screen.base, PIPE_FORMAT_Z24_UNORM_S8_UINT,
        PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_DEPTH_STENCIL | PIPE_BIND_SAMPLER_VIEW));
    assert(!screen_is_format_supported(&screen.base, PIPE_FORMAT_R8G8B8A8_UNORM,
        PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_SHADER_IMAGE));
    assert(!screen_is_format_supported(&screen.base, PIPE_FORMAT_R8G8B8A8_UNORM,
        PIPE_TEXTURE_RECT, 0, 0, PIPE_BIND_SAMPLER_VIEW));
    assert(screen_is_format_supported(&screen.base, PIPE_FORMAT_R8G8B8A8_UNORM,
        PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW));
    assert(screen_is_format_supported(&screen.base, PIPE_FORMAT_R8G8B8A8_UNORM,
        PIPE_TEXTURE_RECT, 0, 0, PIPE_BIND_RENDER_TARGET));
    assert(screen_is_format_supported(&screen.base, PIPE_FORMAT_B8G8R8A8_UNORM,
        PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_RENDER_TARGET));
    assert(!screen_is_format_supported(&screen.base, PIPE_FORMAT_B8G8R8A8_UNORM,
        PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_RENDER_TARGET | PIPE_BIND_VERTEX_BUFFER));
    for (unsigned f=1; f<PIPE_FORMAT_COUNT; f++)
        assert(screen_is_format_supported(&screen.base, f, PIPE_BUFFER, 0, 0,
                   PIPE_BIND_VERTEX_BUFFER) == opengpu_vertex_format_supported(f));
    t.target=PIPE_TEXTURE_2D; t.format=PIPE_FORMAT_Z24_UNORM_S8_UINT;
    t.width0=17; t.height0=3; t.depth0=t.array_size=1; t.bind=PIPE_BIND_DEPTH_STENCIL;
    bad=t; bad.bind |= PIPE_BIND_SAMPLER_VIEW;
    assert(!resource_create(&screen.base, &bad) && allocations==0);
    bad=t; bad.format=PIPE_FORMAT_R8G8B8A8_UNORM; bad.bind=PIPE_BIND_SHADER_IMAGE;
    assert(!resource_create(&screen.base, &bad) && allocations==0);
    bad=t; bad.target=PIPE_TEXTURE_RECT; bad.format=PIPE_FORMAT_R8G8B8A8_UNORM;
    bad.bind=PIPE_BIND_SAMPLER_VIEW;
    assert(!resource_create(&screen.base, &bad) && allocations==0);
    r=resource_create(&screen.base,&t); assert(r && allocations==1 && backing.bytes==256);
    assert(linear_allocations==1 && buffer_allocations==0 && image_allocations==0);
    assert(resource_get_param(&screen.base,NULL,r,0,0,0,PIPE_RESOURCE_PARAM_STRIDE,0,&value) && value==68);
    assert(!resource_get_param(&screen.base,NULL,r,0,1,0,PIPE_RESOURCE_PARAM_STRIDE,0,&value));
    assert(!resource_get_param(&screen.base,NULL,r,0,0,1,PIPE_RESOURCE_PARAM_STRIDE,0,&value));
    resource_destroy(&screen.base,r);
#define REJECT(field, n) do { bad=t; bad.field=(n); assert(!resource_create(&screen.base,&bad)); assert(allocations==1); } while (0)
    REJECT(width0, 0); REJECT(height0, 0); REJECT(depth0, 2); REJECT(array_size, 2);
    REJECT(last_level, 1); REJECT(nr_samples, 2); REJECT(nr_storage_samples, 2);
    bad=t; bad.width0=0x40000010u; bad.height0=1; assert(!resource_create(&screen.base,&bad) && allocations==1);
    bad=t; bad.width0=65537; bad.height0=65535; assert(!resource_create(&screen.base,&bad) && allocations==1);
    bad=t; bad.width0=0x3ffffff0u; bad.height0=1; assert(image_shape_supported(&bad));
    bad=t; bad.width0=0x3ffffff1u; bad.height0=1; assert(!resource_create(&screen.base,&bad) && allocations==1);
    t.format=PIPE_FORMAT_R8G8B8A8_UNORM; t.bind=PIPE_BIND_RENDER_TARGET;
    bad=t; bad.last_level=1; assert(!resource_create(&screen.base,&bad) && allocations==1);
    wh.type=WINSYS_HANDLE_TYPE_FD; wh.handle=4; wh.stride=68;
    bad=t; bad.bind=PIPE_BIND_SHADER_IMAGE;
    assert(!resource_from_handle(&screen.base,&bad,&wh,0) && allocations==1);
    bad=t; bad.nr_storage_samples=2; assert(!resource_from_handle(&screen.base,&bad,&wh,0) && allocations==1);
    bad=t; bad.width0=0x40000000u; bad.height0=1; assert(!resource_from_handle(&screen.base,&bad,&wh,0) && allocations==1);
    r=resource_from_handle(&screen.base,&t,&wh,0); assert(r && allocations==2); resource_destroy(&screen.base,r);
    assert(screen_is_format_supported(&screen.base,t.format,t.target,0,0,t.bind));
    assert(!screen_is_format_supported(&screen.base,t.format,t.target,1,2,t.bind));
    t.target=PIPE_BUFFER; t.width0=65; t.height0=t.depth0=t.array_size=1; t.bind=PIPE_BIND_SHADER_BUFFER;
    r=resource_create(&screen.base,&t); assert(r && backing.bytes==128 && allocations==3);
    assert(resource_get_param(&screen.base, NULL, r, 0, 0, 0, PIPE_RESOURCE_PARAM_HANDLE_TYPE_KMS, 0, &value) && value == 17);
    assert(resource_get_param(&screen.base, NULL, r, 0, 0, 0, PIPE_RESOURCE_PARAM_HANDLE_TYPE_FD, 0, &value) && value == 9);
    assert(fd_exports == 1);
    resource_destroy(&screen.base,r);
    assert(buffer_allocations==1 && linear_allocations==1 && image_allocations==0);
    bad=t; bad.last_level=1; assert(!resource_create(&screen.base,&bad) && allocations==3);
    bad=t; bad.height0=2; assert(!resource_create(&screen.base,&bad) && allocations==3);
    bad=t; bad.nr_storage_samples=2; assert(!resource_create(&screen.base,&bad) && allocations==3);
    t.target=PIPE_TEXTURE_2D; t.width0=17; t.height0=3;
    t.bind=PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
    r=resource_create(&screen.base,&t); assert(r && allocations==4);
    assert(backing.bytes==256 && backing.pitch==68 && linear_allocations==2 &&
           buffer_allocations==1 && image_allocations==0);
    resource_destroy(&screen.base,r);
    {
        static const struct {enum pipe_format format;unsigned native,bytes;} formats[]={
            {PIPE_FORMAT_R32G32B32A32_FLOAT,35,16},{PIPE_FORMAT_R16G16B16A16_FLOAT,34,8},
            {PIPE_FORMAT_R32_FLOAT,29,4},{PIPE_FORMAT_R32G32B32A32_UINT,26,16},
            {PIPE_FORMAT_R16G16B16A16_UINT,24,8},{PIPE_FORMAT_R8G8B8A8_UINT,22,4},
            {PIPE_FORMAT_R32_UINT,14,4},{PIPE_FORMAT_R32G32B32A32_SINT,25,16},
            {PIPE_FORMAT_R16G16B16A16_SINT,23,8},{PIPE_FORMAT_R8G8B8A8_SINT,21,4},
            {PIPE_FORMAT_R32_SINT,13,4},{PIPE_FORMAT_R8G8B8A8_UNORM,3,4},{PIPE_FORMAT_R8G8B8A8_SNORM,39,4}};
        static const enum pipe_texture_target targets[]={PIPE_TEXTURE_2D,PIPE_TEXTURE_2D_ARRAY,PIPE_TEXTURE_CUBE,PIPE_TEXTURE_3D};
        typed_images=1;
        for(unsigned f=0;f<13;f++)for(unsigned target=0;target<4;target++){
            t=(struct pipe_resource){.target=targets[target],.format=formats[f].format,
                .width0=8,.height0=target==2?8:4,.depth0=target==3?4:1,
                .array_size=target==1?3:target==2?6:1,.last_level=2,.bind=PIPE_BIND_SHADER_IMAGE};
            unsigned before=allocations;
            assert(screen_is_format_supported(&screen.base,t.format,t.target,0,0,t.bind));
            bad=t;bad.last_level=4;assert(!resource_create(&screen.base,&bad) && allocations==before);
            bad=t;bad.nr_samples=2;assert(!resource_create(&screen.base,&bad) && allocations==before);
            bad=t;bad.bind|=PIPE_BIND_SAMPLER_VIEW;assert(!resource_create(&screen.base,&bad) && allocations==before);
            r=resource_create(&screen.base,&t);assert(r && allocations==before+1);
            const struct opengpu_image_layout *layout=&opengpu_resource(r)->image;
            unsigned height=target==2?8:4,planes=target==1?3:target==2?6:target==3?4:1;
            unsigned row0=formats[f].bytes==16?128:64;
            unsigned planes1=target==3?2:planes,planes2=target==3?1:planes;
            unsigned first_bytes=row0*height*planes;
            assert(layout->bytes==first_bytes+64*(height/2)*planes1+64*(height/4)*planes2);
            assert(layout->levels==3 && layout->format==formats[f].native && layout->block_bytes==formats[f].bytes);
            assert(layout->level[1].offset==first_bytes && layout->level[1].row_pitch==64 &&
                layout->level[1].plane_pitch==64*height/2 && layout->level[1].planes==planes1);
            struct pipe_image_view v={.resource=r,.format=t.format,.access=PIPE_IMAGE_ACCESS_READ_WRITE,
                                      .shader_access=PIPE_IMAGE_ACCESS_READ_WRITE};
            v.u.tex.level=1;v.u.tex.last_layer=planes1-1;
            struct drm_opengpu_compute_image_view native;
            assert(opengpu_gallium_image_init(&native,42,&v));
            assert(opengpu_compute_image_view_valid(&native,42,layout->bytes));
            assert(native.target==target && native.width==4 && native.height==height/2 && native.offset==first_bytes &&
                native.storage_format==formats[f].native && native.image_format==formats[f].native);
            assert(resource_get_param(&screen.base,NULL,r,0,0,1,PIPE_RESOURCE_PARAM_STRIDE,0,&value) && value==64);
            assert(resource_get_param(&screen.base,NULL,r,0,planes1-1,1,PIPE_RESOURCE_PARAM_OFFSET,0,&value) &&
                value==first_bytes+(planes1-1)*64*height/2);
            struct drm_opengpu_compute_image_view saved=native,wrong=native;
            wrong.offset=layout->bytes-1;assert(!opengpu_compute_image_view_valid(&wrong,42,layout->bytes));
            wrong=native;wrong.row_pitch=1;assert(!opengpu_compute_image_view_valid(&wrong,42,layout->bytes));
            wrong=native;wrong.pad=1;assert(!opengpu_compute_image_view_valid(&wrong,42,layout->bytes));
            v.u.tex.level=3;assert(!opengpu_gallium_image_init(&native,42,&v) && !memcmp(&native,&saved,sizeof(native)));
            v.u.tex.level=1;v.u.tex.first_layer=v.u.tex.last_layer=planes1-1;
            assert(opengpu_gallium_image_init(&native,42,&v) && native.layer==planes1-1 &&
                !(native.flags&OPENGPU_COMPUTE_IMAGE_LAYERED) && opengpu_compute_image_view_valid(&native,42,layout->bytes));
            assert(!resource_get_handle(&screen.base,NULL,r,&wh,0));
            check_private_image_handle_queries(r, 0, 0);
            assert(!resource_from_handle(&screen.base,&t,&wh,0));
            if(target==1 || target==3){
                v.u.tex.first_layer=v.u.tex.last_layer=0;
                assert(opengpu_gallium_image_for_shader(&native,42,&v,target) &&
                    (native.flags&OPENGPU_COMPUTE_IMAGE_LAYERED) && native.layers==1 && native.depth==1 &&
                    opengpu_compute_image_view_valid(&native,42,layout->bytes));
                assert(opengpu_gallium_image_for_shader(&native,42,&v,0) &&
                    !(native.flags&OPENGPU_COMPUTE_IMAGE_LAYERED) &&
                    opengpu_compute_image_view_valid(&native,42,layout->bytes));
            }
            resource_destroy(&screen.base,r);
        }
        t=(struct pipe_resource){.target=PIPE_TEXTURE_2D_ARRAY,.format=PIPE_FORMAT_R32_UINT,
            .width0=8,.height0=4,.depth0=1,.array_size=4,.bind=PIPE_BIND_SHADER_IMAGE};
        r=resource_create(&screen.base,&t);assert(r);
        struct pipe_image_view sub={.resource=r,.format=t.format,.access=PIPE_IMAGE_ACCESS_READ};
        sub.u.tex.first_layer=1;sub.u.tex.last_layer=2;
        struct drm_opengpu_compute_image_view view;
        assert(opengpu_gallium_image_init(&view,39,&sub) && view.offset==256 && view.layers==2 &&
            view.layer==0 && (view.flags&OPENGPU_COMPUTE_IMAGE_LAYERED) &&
            opengpu_compute_image_view_valid(&view,39,opengpu_resource(r)->image.bytes));
        resource_destroy(&screen.base,r);
    }
    check_compressed_layouts(&screen);
    check_color_mip_layouts();
    check_sample_only_color_mips();
    check_pixel_buffer_layout();
    check_uncompressed_sampler_layouts();
    check_array_layer_limit();
    check_cube_array_attachment_layouts();
    puts("Gallium resource shape fixture: legacy, typed, color and compressed mip/layer layouts PASS");
    return 0;
}
