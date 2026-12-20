/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENGPU_IMAGE_VIEW_DESCRIPTOR_H
#define OPENGPU_IMAGE_VIEW_DESCRIPTOR_H
#include "opengpu_drm.h"
#include "opengpu_compute_image_descriptor.h"
#include "opengpu_buffer_view.h"

/* The caller retains and authorizes the original binding. The optional end
 * is the exclusive end of the entire addressed level, including pitches. */
static inline bool opengpu_build_image_view_descriptor(
    u32 out[OPENGPU_COMPUTE_IMAGE_DESCRIPTOR_WORDS],
    const struct drm_opengpu_compute_image_view *v,
    u32 context, u32 pass, u32 generation, u32 stage, u32 unit,
    u32 base, unsigned long long bytes, unsigned long long *end)
{
    const bool buffer = v->target == OPENGPU_TEXTURE_BUFFER_TARGET;
    struct opengpu_compute_image_descriptor d = {
        .context=context, .pass=pass, .generation=generation, .unit=unit,
        .storage_format=v->storage_format, .image_format=v->image_format,
        .level=v->level, .base_level=v->level, .max_level=v->level, .layer=v->layer,
        .readable=!!(v->flags & OPENGPU_COMPUTE_IMAGE_READ),
        .writable=!!(v->flags & OPENGPU_COMPUTE_IMAGE_WRITE),
        .compatible_by_size=!!(v->flags & OPENGPU_COMPUTE_IMAGE_BY_SIZE),
        .layered=!!(v->flags & OPENGPU_COMPUTE_IMAGE_LAYERED),
        .view={
            .target=v->target, .level=v->level, .base=(u32)v->offset,
            .width=buffer ? 1u : v->width, .height=v->height, .depth=v->depth,
            .layers=v->layers, .row_pitch=buffer ? 0u : v->row_pitch,
            .slice_pitch=v->slice_pitch, .layer_pitch=v->layer_pitch,
            .block_bytes=buffer ? opengpu_texture_buffer_format_bytes(v->storage_format) :
                opengpu_compute_image_format_bytes(v->storage_format),
        },
    };
    if (!v->slot || v->pad || v->offset > 0xffffffffu ||
        (v->flags & ~(OPENGPU_COMPUTE_IMAGE_READ | OPENGPU_COMPUTE_IMAGE_WRITE |
                      OPENGPU_COMPUTE_IMAGE_BY_SIZE | OPENGPU_COMPUTE_IMAGE_LAYERED)))
        return false;
    if (buffer) {
        u32 count;
        if (!opengpu_buffer_view_count(base, bytes, v->offset, v->buffer_bytes,
                d.view.block_bytes, &count) || v->buffer_texels != count)
            return false;
        d.view.buffer_texels=count;
        d.view.buffer_bytes=v->buffer_bytes;
    }
    return opengpu_build_stage_image_descriptor(out, &d, base, bytes, stage, end);
}
#endif
