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
    uint32_t bytes, format, texel_bytes, target, levels;
    struct opengpu_image_level level[16];
};

#ifdef OPENGPU_GALLIUM_JOINT_GEOMETRY
#include "opengpu_texture_image_level_abi.h"

static inline bool opengpu_gallium_sampled_multisample_format(enum pipe_format format,
    enum pipe_texture_target target, unsigned samples, unsigned storage_samples, unsigned bindings)
{
    return format == PIPE_FORMAT_R8G8B8A8_UNORM && samples == storage_samples &&
        (samples == 2 || samples == 4) && (target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY) &&
        (bindings & PIPE_BIND_SAMPLER_VIEW) && !(bindings & ~(PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR));
}

static inline bool opengpu_gallium_sampled_multisample_layout(const struct pipe_resource *r,
    struct opengpu_image_layout *out)
{
    if (!opengpu_gallium_sampled_multisample_format(r->format, r->target, r->nr_samples, r->nr_storage_samples, r->bind) ||
        !r->width0 || r->width0 > 2048 || !r->height0 || r->height0 > 2048 ||
        r->depth0 != 1 || r->last_level || !r->array_size ||
        (r->target == PIPE_TEXTURE_2D ? r->array_size != 1 : r->array_size > 256))
        return false;
    const unsigned texel_bytes = OPENGPU_TEXTURE_FORMAT_RGBA8_BYTES;
    const unsigned row_pitch = (r->width0 * texel_bytes + 63u) & ~63u;
    const unsigned layer_pitch = row_pitch * r->height0 * r->nr_samples;
    const uint64_t bytes = (uint64_t)layer_pitch * r->array_size;
    if (bytes > 128u * 1024u * 1024u)
        return false;
    *out = (struct opengpu_image_layout){
        .bytes = bytes, .format = OPENGPU_TEXTURE_FORMAT_RGBA8, .texel_bytes = texel_bytes,
        .target = r->target == PIPE_TEXTURE_2D ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS :
            OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY,
        .levels = 1,
        .level = {{.width = r->width0, .height = r->height0, .depth = 1, .layers = r->array_size,
            .planes = r->array_size, .row_pitch = row_pitch, .plane_pitch = layer_pitch}},
    };
    return true;
}

static inline bool opengpu_gallium_sampled_mip_format(enum pipe_format format,
    enum pipe_texture_target target, unsigned samples, unsigned storage_samples, unsigned bindings)
{
    if (samples > 1 || storage_samples > 1 || !(bindings & PIPE_BIND_SAMPLER_VIEW) ||
        (bindings & ~(PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_LINEAR)))
        return false;
    return (target == PIPE_TEXTURE_CUBE_ARRAY && format == PIPE_FORMAT_R8G8B8A8_UNORM) ||
        (target == PIPE_TEXTURE_2D && (format == PIPE_FORMAT_R8G8B8A8_UINT || format == PIPE_FORMAT_R9G9B9E5_FLOAT)) ||
        ((target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY) && format == PIPE_FORMAT_S8_UINT) ||
        ((target == PIPE_TEXTURE_2D || target == PIPE_TEXTURE_2D_ARRAY || target == PIPE_TEXTURE_CUBE_ARRAY) &&
            format == PIPE_FORMAT_Z16_UNORM);
}

static inline bool opengpu_gallium_sampled_mip_layout(const struct pipe_resource *r,
    struct opengpu_image_layout *out)
{
    if (!opengpu_gallium_sampled_mip_format(r->format, r->target, r->nr_samples, r->nr_storage_samples, r->bind) ||
        !r->width0 || r->width0 > 2048 || !r->height0 || r->height0 > 2048 || r->depth0 != 1 ||
        !r->array_size || r->array_size > 256 || r->last_level >= 16)
        return false;
    const bool cube = r->target == PIPE_TEXTURE_CUBE_ARRAY;
    if ((r->target == PIPE_TEXTURE_2D && r->array_size != 1) ||
        (cube && (r->width0 != r->height0 || r->array_size % 6)))
        return false;
    const unsigned target = cube ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY :
        r->target == PIPE_TEXTURE_2D_ARRAY ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY :
        OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D;
    const bool depth = r->format == PIPE_FORMAT_Z16_UNORM;
    const unsigned texel_bytes = depth ? OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16_BYTES :
        r->format == PIPE_FORMAT_S8_UINT ? OPENGPU_TEXTURE_FORMAT_STENCIL_INDEX8_BYTES :
            OPENGPU_TEXTURE_FORMAT_RGBA8_BYTES;
    struct opengpu_image_layout layout = {
        .format = depth ? OPENGPU_TEXTURE_FORMAT_DEPTH_COMPONENT16 : opengpu_buffer_sampler_format(r->format),
        .texel_bytes = texel_bytes, .target = target, .levels = r->last_level + 1,
    };
    for (unsigned i = 0; i < layout.levels; ++i) {
        unsigned width = r->width0 >> i, height = r->height0 >> i;
        if (!width && !height)
            return false;
        if (!width) width = 1;
        if (!height) height = 1;
        const unsigned row = (width * texel_bytes + 63u) & ~63u;
        const unsigned plane = row * height;
        const uint64_t bytes = (uint64_t)plane * r->array_size;
        if (bytes > 128u * 1024u * 1024u - layout.bytes)
            return false;
        layout.level[i] = (struct opengpu_image_level){
            .offset = layout.bytes, .width = width, .height = height, .depth = 1,
            .layers = cube ? r->array_size / 6u : r->array_size, .planes = r->array_size,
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
    layout.texel_bytes = opengpu_compute_image_format_bytes((unsigned)format);
    layout.target = target; layout.levels = r->last_level + 1;
    for (unsigned i = 0; i < layout.levels; ++i) {
        uint32_t w = r->width0 >> i, h = r->height0 >> i, d = r->depth0 >> i;
        uint32_t layers = target == 1 ? r->array_size : 1;
        if (!w) w = 1;
        if (!h) h = 1;
        if (!d) d = 1;
        uint32_t planes = target == 2 ? 6 : target == 1 ? layers : target == 3 ? d : 1;
        uint64_t row = ((uint64_t)w * layout.texel_bytes + 63) & ~UINT64_C(63);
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
