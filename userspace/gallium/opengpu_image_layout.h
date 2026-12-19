/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_GALLIUM_IMAGE_LAYOUT_H
#define OPENGPU_GALLIUM_IMAGE_LAYOUT_H
#include "opengpu_buffer_views.h"

/* Private linear image storage. These layouts do not enable a GL capability
 * or reinterpret a render/scanout allocation. The retained image window is
 * the existing 128-MiB compute backing window. */
struct opengpu_image_level {
    uint32_t offset, width, height, depth, layers, planes, row_pitch, plane_pitch;
};
struct opengpu_image_layout {
    uint32_t bytes, format, block_bytes, target, levels;
    uint32_t block_width, block_height;
    bool block_4x4;
    struct opengpu_image_level level[16];
};

static inline uint32_t opengpu_gallium_block_count(uint32_t texels, uint32_t footprint)
{
    return footprint ? (texels + footprint - 1u) / footprint : texels;
}

static inline uint64_t opengpu_gallium_image_plane_offset(const struct opengpu_image_level *level, unsigned plane)
{
    return level->offset + (uint64_t)plane * level->plane_pitch;
}

enum { OPENGPU_GALLIUM_TEXTURE_ARRAY_LAYERS = 256 };

static inline bool opengpu_gallium_texture_array_target(enum pipe_texture_target target)
{
    return target == PIPE_TEXTURE_1D_ARRAY || target == PIPE_TEXTURE_2D_ARRAY;
}

static inline bool opengpu_gallium_layer_attachment_target(enum pipe_texture_target target)
{
    return target == PIPE_TEXTURE_CUBE || target == PIPE_TEXTURE_CUBE_ARRAY ||
        opengpu_gallium_texture_array_target(target);
}

/* Transfers use texel coordinates. Interior edges align to complete blocks,
 * and the outer edges may include the last partial block. */
static inline bool opengpu_gallium_image_region(const struct opengpu_image_layout *image,
    const struct opengpu_image_level *level, const struct pipe_box *box, uint64_t *offset, uint64_t *end)
{
    const unsigned bw = image->block_width ? image->block_width : 1u;
    const unsigned bh = image->block_height ? image->block_height : 1u;
    const uint64_t right = (uint64_t)box->x + box->width;
    const uint64_t bottom = (uint64_t)box->y + box->height;
    if (right > level->width || bottom > level->height || (uint64_t)box->z + box->depth > level->planes ||
        box->x % bw || box->y % bh || (box->width % bw && right != level->width) ||
        (box->height % bh && bottom != level->height))
        return false;
    const unsigned columns = opengpu_gallium_block_count(box->width, bw);
    const unsigned rows = opengpu_gallium_block_count(box->height, bh);
    *offset = opengpu_gallium_image_plane_offset(level, box->z) + (uint64_t)(box->y / bh) * level->row_pitch +
        (uint64_t)(box->x / bw) * image->block_bytes;
    *end = *offset + (uint64_t)(box->depth - 1) * level->plane_pitch +
        (uint64_t)(rows - 1) * level->row_pitch + (uint64_t)columns * image->block_bytes;
    return true;
}

static inline int opengpu_gallium_depth_texture_format(enum pipe_format format)
{
    switch (format) {
    case PIPE_FORMAT_Z16_UNORM: return OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16;
    case PIPE_FORMAT_Z24X8_UNORM: return OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT24;
    case PIPE_FORMAT_Z24_UNORM_S8_UINT: return OPENGPU_TEXTURE_FORMAT_DEPTH24_STENCIL8;
    case PIPE_FORMAT_Z32_FLOAT: return OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT32F;
    case PIPE_FORMAT_Z32_FLOAT_S8X24_UINT: return OPENGPU_TEXTURE_FORMAT_DEPTH32F_STENCIL8;
    default: return -1;
    }
}

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
#include "util/format/u_format.h"
#include "opengpu_compute_texture_format_info.h"
#include "opengpu_texture_image_level_abi.h"

/* Integer color resolves select the raw first sample. Keep the exact pixel
 * width so that clipping, row pitches and the protected spans stay intact. */
static inline int opengpu_gallium_sample_zero_format(unsigned format)
{
    if (format > OPENGPU_TEXTURE_FORMAT_RGBA32F)
        return -1;
    const struct opengpu_compute_texture_format_info *info = &opengpu_compute_texture_formats[format];
    if (info->kind)
        return format;
    switch (info->block_bytes) {
    case 1: return OPENGPU_TEXTURE_FORMAT_R8UI;
    case 2: return OPENGPU_TEXTURE_FORMAT_R16UI;
    case 4: return OPENGPU_TEXTURE_FORMAT_RGBA8UI;
    case 8: return OPENGPU_TEXTURE_FORMAT_RGBA16UI;
    case 16: return OPENGPU_TEXTURE_FORMAT_RGBA32UI;
    default: return -1;
    }
}

static inline unsigned opengpu_gallium_multisample_target(enum pipe_texture_target target)
{
    return target == PIPE_TEXTURE_2D_ARRAY ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY :
        OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS;
}

static inline int opengpu_gallium_compressed_sampler_format(enum pipe_format format)
{
    switch (format) {
    case PIPE_FORMAT_ETC2_RGB8: return OPENGPU_TEXTURE_FORMAT_RGB8_ETC2;
    case PIPE_FORMAT_ETC2_SRGB8: return OPENGPU_TEXTURE_FORMAT_SRGB8_ETC2;
    case PIPE_FORMAT_ETC2_RGB8A1: return OPENGPU_TEXTURE_FORMAT_RGB8_PUNCHTHROUGH_ALPHA1_ETC2;
    case PIPE_FORMAT_ETC2_SRGB8A1: return OPENGPU_TEXTURE_FORMAT_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2;
    case PIPE_FORMAT_ETC2_RGBA8: return OPENGPU_TEXTURE_FORMAT_RGBA8_ETC2_EAC;
    case PIPE_FORMAT_ETC2_SRGBA8: return OPENGPU_TEXTURE_FORMAT_SRGB8_ALPHA8_ETC2_EAC;
    case PIPE_FORMAT_ETC2_R11_UNORM: return OPENGPU_TEXTURE_FORMAT_R11_EAC;
    case PIPE_FORMAT_ETC2_R11_SNORM: return OPENGPU_TEXTURE_FORMAT_SIGNED_R11_EAC;
    case PIPE_FORMAT_ETC2_RG11_UNORM: return OPENGPU_TEXTURE_FORMAT_RG11_EAC;
    case PIPE_FORMAT_ETC2_RG11_SNORM: return OPENGPU_TEXTURE_FORMAT_SIGNED_RG11_EAC;
#define ASTC_FORMAT(size) \
    case PIPE_FORMAT_ASTC_##size: return OPENGPU_TEXTURE_FORMAT_COMPRESSED_RGBA_ASTC_##size##_KHR; \
    case PIPE_FORMAT_ASTC_##size##_SRGB: return OPENGPU_TEXTURE_FORMAT_COMPRESSED_SRGB8_ALPHA8_ASTC_##size##_KHR
    ASTC_FORMAT(4x4);
    ASTC_FORMAT(5x4);
    ASTC_FORMAT(5x5);
    ASTC_FORMAT(6x5);
    ASTC_FORMAT(6x6);
    ASTC_FORMAT(8x5);
    ASTC_FORMAT(8x6);
    ASTC_FORMAT(8x8);
    ASTC_FORMAT(10x5);
    ASTC_FORMAT(10x6);
    ASTC_FORMAT(10x8);
    ASTC_FORMAT(10x10);
    ASTC_FORMAT(12x10);
    ASTC_FORMAT(12x12);
#undef ASTC_FORMAT
    default: return -1;
    }
}

static inline bool opengpu_gallium_color_mip_format(enum pipe_format format)
{
    switch (format) {
    case PIPE_FORMAT_R8_UNORM:
    case PIPE_FORMAT_R8G8_UNORM:
    case PIPE_FORMAT_R8G8B8_UNORM:
    case PIPE_FORMAT_R10G10B10A2_UNORM:
    case PIPE_FORMAT_R8G8B8A8_SRGB:
    case PIPE_FORMAT_R16_FLOAT:
    case PIPE_FORMAT_R16G16_FLOAT:
    case PIPE_FORMAT_R16G16B16_FLOAT:
    case PIPE_FORMAT_R16G16B16A16_FLOAT:
    case PIPE_FORMAT_R32_FLOAT:
    case PIPE_FORMAT_R32G32_FLOAT:
    case PIPE_FORMAT_R32G32B32_FLOAT:
    case PIPE_FORMAT_R32G32B32A32_FLOAT:
        return true;
    default:
        return false;
    }
}

static inline bool opengpu_gallium_sample_only_color_mip_format(enum pipe_format format)
{
    switch (format) {
    case PIPE_FORMAT_B5G6R5_UNORM:
    case PIPE_FORMAT_A4B4G4R4_UNORM:
    case PIPE_FORMAT_A1B5G5R5_UNORM:
    case PIPE_FORMAT_R8G8B8_SRGB:
    case PIPE_FORMAT_R8_SNORM:
    case PIPE_FORMAT_R8G8_SNORM:
    case PIPE_FORMAT_R8G8B8_SNORM:
    case PIPE_FORMAT_R8G8B8A8_SNORM:
    case PIPE_FORMAT_R11G11B10_FLOAT:
    case PIPE_FORMAT_R9G9B9E5_FLOAT:
        return true;
    default:
        break;
    }
    /* Integer color mips use the checked nearest-only sampler. Stencil
     * and depth have separate target and filtering restrictions. */
    const int native = opengpu_buffer_sampler_format(format);
    return (unsigned)native < OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16 &&
        opengpu_compute_texture_formats[native].kind != 0;
}

static inline bool opengpu_gallium_fragment_mip_format(enum pipe_format format, enum pipe_texture_target target)
{
    const bool color = opengpu_gallium_color_mip_format(format) ||
        opengpu_gallium_sample_only_color_mip_format(format);
    const bool depth = opengpu_gallium_depth_texture_format(format) >= 0;
    const bool rgba8 = format == PIPE_FORMAT_R8G8B8A8_UNORM;
    if (format == PIPE_FORMAT_S8_UINT)
        return opengpu_gallium_texture_array_target(target) || target == PIPE_TEXTURE_CUBE_ARRAY;
    if (target == PIPE_TEXTURE_3D)
        return color || rgba8;
    if (opengpu_gallium_layer_attachment_target(target))
        return color || depth || rgba8;
    return (target == PIPE_TEXTURE_2D && rgba8) ||
        ((target == PIPE_TEXTURE_1D || target == PIPE_TEXTURE_2D) && (color || depth));
}

static inline int opengpu_gallium_mip_sampler_format(enum pipe_format format)
{
    if (format == PIPE_FORMAT_X24S8_UINT)
        return OPENGPU_TEXTURE_FORMAT_X24_STENCIL8;
    int native = opengpu_gallium_compressed_sampler_format(format);
    if (native < 0)
        native = opengpu_gallium_depth_texture_format(format);
    return native >= 0 ? native : opengpu_buffer_sampler_format(format);
}

static inline int opengpu_gallium_multisample_native_format(enum pipe_format format)
{
    const int native = opengpu_gallium_mip_sampler_format(format);
    /* The typed multisample descriptor covers the uncompressed color/depth
     * formats. Gallium and the descriptor must agree on the texel width. */
    if (native < 0 || native >= OPENGPU_TEXTURE_FORMAT_RGB8_ETC2 ||
        util_format_get_blocksize(format) != opengpu_compute_texture_formats[native].block_bytes)
        return -1;
    return native;
}

static inline bool opengpu_gallium_sampled_multisample_format(enum pipe_format format,
    enum pipe_texture_target target, unsigned samples, unsigned storage_samples, unsigned bindings)
{
    return samples == storage_samples && (samples == 2 || samples == 4) &&
        (target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY) &&
        (bindings & PIPE_BIND_SAMPLER_VIEW) && !(bindings & ~(PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR)) &&
        opengpu_gallium_multisample_native_format(format) >= 0;
}

static inline bool opengpu_gallium_sampled_multisample_layout(const struct pipe_resource *r,
    struct opengpu_image_layout *out)
{
    if (!opengpu_gallium_sampled_multisample_format(r->format, r->target, r->nr_samples, r->nr_storage_samples, r->bind) ||
        !r->width0 || r->width0 > 2048 || !r->height0 || r->height0 > 2048 ||
        r->depth0 != 1 || r->last_level || !r->array_size ||
        (r->target == PIPE_TEXTURE_2D ? r->array_size != 1 : r->array_size > OPENGPU_GALLIUM_TEXTURE_ARRAY_LAYERS))
        return false;
    const unsigned format = (unsigned)opengpu_gallium_mip_sampler_format(r->format);
    const unsigned texel_bytes = opengpu_compute_texture_formats[format].block_bytes;
    const unsigned row_pitch = (r->width0 * texel_bytes + 63u) & ~63u;
    const unsigned layer_pitch = row_pitch * r->height0 * r->nr_samples;
    const uint64_t bytes = (uint64_t)layer_pitch * r->array_size;
    if (bytes > 128u * 1024u * 1024u)
        return false;
    *out = (struct opengpu_image_layout){
        .bytes = bytes, .format = format, .block_bytes = texel_bytes,
        .target = opengpu_gallium_multisample_target(r->target),
        .levels = 1,
        .level = {{.width = r->width0, .height = r->height0, .depth = 1, .layers = r->array_size,
            .planes = r->array_size, .row_pitch = row_pitch, .plane_pitch = layer_pitch}},
    };
    return true;
}

static inline bool opengpu_gallium_depth_texture_attachment_format(enum pipe_format format,
    enum pipe_texture_target target, unsigned samples, unsigned storage_samples, unsigned bindings)
{
    return opengpu_gallium_depth_texture_format(format) >= 0 &&
        (target == PIPE_TEXTURE_1D || target == PIPE_TEXTURE_2D ||
         opengpu_gallium_layer_attachment_target(target)) &&
        samples <= 1 && storage_samples <= 1 && (bindings & PIPE_BIND_DEPTH_STENCIL) &&
        !(bindings & ~(PIPE_BIND_DEPTH_STENCIL | PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR));
}

static inline bool opengpu_gallium_color_texture_attachment_format(enum pipe_format format,
    enum pipe_texture_target target, unsigned samples, unsigned storage_samples, unsigned bindings)
{
    const bool typed = opengpu_gallium_color_mip_format(format);
    const bool sampled_rgba8 = target == PIPE_TEXTURE_2D && format == PIPE_FORMAT_R8G8B8A8_UNORM &&
        (bindings & PIPE_BIND_SAMPLER_VIEW);
    const bool renderable = opengpu_gallium_layer_attachment_target(target) ?
        (typed || format == PIPE_FORMAT_R8G8B8A8_UNORM) :
        (sampled_rgba8 || (typed && (target == PIPE_TEXTURE_1D || target == PIPE_TEXTURE_2D)));
    return renderable &&
        samples <= 1 && storage_samples <= 1 && (bindings & PIPE_BIND_RENDER_TARGET) &&
        !(bindings & ~(PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR));
}

static inline bool opengpu_gallium_sampled_mip_format(enum pipe_format format,
    enum pipe_texture_target target, unsigned samples, unsigned storage_samples, unsigned bindings)
{
    if ((bindings & PIPE_BIND_SAMPLER_VIEW) &&
        (opengpu_gallium_depth_texture_attachment_format(format, target, samples, storage_samples, bindings) ||
         opengpu_gallium_color_texture_attachment_format(format, target, samples, storage_samples, bindings)))
        return true;
    if (samples > 1 || storage_samples > 1 || !(bindings & PIPE_BIND_SAMPLER_VIEW) ||
        (bindings & ~(PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR)))
        return false;
    if (opengpu_gallium_compressed_sampler_format(format) >= 0)
        return target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY ||
            target == PIPE_TEXTURE_CUBE || target == PIPE_TEXTURE_CUBE_ARRAY;
    return ((target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY) &&
            (format == PIPE_FORMAT_S8_UINT || format == PIPE_FORMAT_X24S8_UINT)) ||
        opengpu_gallium_fragment_mip_format(format, target);
}

static inline unsigned opengpu_gallium_sampled_mip_target(enum pipe_texture_target target)
{
    switch (target) {
    case PIPE_TEXTURE_CUBE: return OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE;
    case PIPE_TEXTURE_CUBE_ARRAY: return OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY;
    case PIPE_TEXTURE_3D: return OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_3D;
    case PIPE_TEXTURE_1D_ARRAY:
    case PIPE_TEXTURE_2D_ARRAY: return OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY;
    default: return OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D;
    }
}

static inline bool opengpu_gallium_sampled_mip_layout(const struct pipe_resource *r,
    struct opengpu_image_layout *out)
{
    if ((!opengpu_gallium_sampled_mip_format(r->format, r->target, r->nr_samples, r->nr_storage_samples, r->bind) &&
         !opengpu_gallium_depth_texture_attachment_format(r->format, r->target, r->nr_samples,
             r->nr_storage_samples, r->bind) &&
         !opengpu_gallium_color_texture_attachment_format(r->format, r->target, r->nr_samples,
             r->nr_storage_samples, r->bind)) ||
        !r->width0 || r->width0 > 2048 || !r->height0 || r->height0 > 2048 ||
        !r->array_size || r->array_size > OPENGPU_GALLIUM_TEXTURE_ARRAY_LAYERS || r->last_level >= 16)
        return false;
    const bool cube = r->target == PIPE_TEXTURE_CUBE;
    const bool cube_array = r->target == PIPE_TEXTURE_CUBE_ARRAY;
    const bool volume = r->target == PIPE_TEXTURE_3D;
    if (volume ? (!r->depth0 || r->depth0 > 256 || r->width0 > 256 || r->height0 > 256 ||
                  r->array_size != 1) : r->depth0 != 1)
        return false;
    if ((r->target == PIPE_TEXTURE_1D && (r->height0 != 1 || r->array_size != 1)) ||
        (r->target == PIPE_TEXTURE_1D_ARRAY && r->height0 != 1) ||
        (r->target == PIPE_TEXTURE_2D && r->array_size != 1) ||
        (cube && r->array_size != 6) ||
        ((cube || cube_array) && (r->width0 != r->height0 || r->array_size % 6)))
        return false;
    const int format = opengpu_gallium_mip_sampler_format(r->format);
    if (format < 0 || (unsigned)format >= OPENGPU_TEXTURE_FORMAT_COUNT)
        return false;
    const struct opengpu_compute_texture_format_info *storage = &opengpu_compute_texture_formats[format];
    struct opengpu_image_layout layout = {
        .format = format, .block_bytes = storage->block_bytes, .block_4x4 = storage->block_4x4,
        .block_width = storage->block_4x4 ? 4 : storage->block_width,
        .block_height = storage->block_4x4 ? 4 : storage->block_height,
        .target = opengpu_gallium_sampled_mip_target(r->target), .levels = r->last_level + 1,
    };
    for (unsigned i = 0; i < layout.levels; ++i) {
        unsigned width = r->width0 >> i, height = r->height0 >> i, depth = r->depth0 >> i;
        if (!width && !height && !depth)
            return false;
        if (!width) width = 1;
        if (!height) height = 1;
        if (!depth) depth = 1;
        const unsigned columns = opengpu_gallium_block_count(width, layout.block_width);
        const unsigned rows = opengpu_gallium_block_count(height, layout.block_height);
        const unsigned row = (columns * layout.block_bytes + 63u) & ~63u;
        const unsigned plane = row * rows;
        const unsigned planes = volume ? depth : r->array_size;
        const uint64_t bytes = (uint64_t)plane * planes;
        if (bytes > 128u * 1024u * 1024u - layout.bytes)
            return false;
        layout.level[i] = (struct opengpu_image_level){
            .offset = layout.bytes, .width = width, .height = height, .depth = depth,
            .layers = (cube || cube_array) ? r->array_size / 6u : r->array_size, .planes = planes,
            .row_pitch = row, .plane_pitch = plane,
        };
        layout.bytes += bytes;
    }
    *out = layout;
    return true;
}
#endif

static inline int opengpu_gallium_image_layout(const struct pipe_resource *r,
    struct opengpu_image_layout *out)
{
    struct opengpu_image_layout layout = {0};
    uint32_t target, maximum, last = 0;
    uint64_t cursor = 0;
    int format;
    if (!r || !out || !(r->bind & PIPE_BIND_SHADER_IMAGE) ||
        !r->width0 || !r->height0 || !r->depth0 || !r->array_size ||
        r->last_level >= 16 || r->nr_samples > 1 || r->nr_storage_samples > 1 ||
        (format = opengpu_buffer_image_format(r->format)) < 0) return 0;
    switch (r->target) {
    case PIPE_TEXTURE_2D:
        target = 0; if (r->depth0 != 1 || r->array_size != 1) return 0; break;
    case PIPE_TEXTURE_2D_ARRAY:
        target = 1; if (r->depth0 != 1 || r->array_size > 256) return 0; break;
    case PIPE_TEXTURE_CUBE:
        target = 2; if (r->width0 != r->height0 || r->depth0 != 1 || r->array_size != 6) return 0; break;
    case PIPE_TEXTURE_3D:
        target = 3; if (r->array_size != 1 || r->width0 > 256 || r->height0 > 256 || r->depth0 > 256) return 0; break;
    default: return 0;
    }
    if (r->width0 > 2048 || r->height0 > 2048) return 0;
    maximum = r->width0 > r->height0 ? r->width0 : r->height0;
    if (r->depth0 > maximum) maximum = r->depth0;
    while (maximum > 1) { maximum >>= 1; ++last; }
    if (r->last_level > last) return 0;
    layout.format = (uint32_t)format;
    layout.block_bytes = opengpu_compute_image_format_bytes((unsigned)format);
    layout.target = target; layout.levels = r->last_level + 1;
    for (unsigned i = 0; i < layout.levels; ++i) {
        uint32_t w = r->width0 >> i, h = r->height0 >> i, d = r->depth0 >> i;
        uint32_t layers = target == 1 ? r->array_size : 1;
        if (!w) w = 1;
        if (!h) h = 1;
        if (!d) d = 1;
        uint32_t planes = target == 2 ? 6 : target == 1 ? layers : target == 3 ? d : 1;
        uint64_t row = ((uint64_t)w * layout.block_bytes + 63) & ~UINT64_C(63);
        uint64_t plane = row * h, bytes = plane * planes;
        if (bytes > 128u * 1024u * 1024u - cursor) return 0;
        layout.level[i] = (struct opengpu_image_level){(uint32_t)cursor, w, h, d, layers, planes,
                                                     (uint32_t)row, (uint32_t)plane};
        cursor += bytes;
    }
    layout.bytes = (uint32_t)cursor;
    *out = layout; return 1;
}
#endif
