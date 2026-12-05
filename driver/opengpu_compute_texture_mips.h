/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_COMPUTE_TEXTURE_MIPS_H
#define OPENGPU_COMPUTE_TEXTURE_MIPS_H
#include "opengpu_compute_texture_records.h"
#include "opengpu_compute_texture_format_info.h"
#include "opengpu_texture_image_format_abi.h"

/* Inputs are already kernel-owned snapshots. This does not pin resources or
 * enforce device-specific extent limits and must not be called on user pointers. */
static inline bool opengpu_validate_compute_texture_levels(
    const struct opengpu_compute_texture_image_config *image,
    const struct opengpu_compute_texture_level_config *levels, u32 count,
    u32 selected_level, bool require_mip_chain)
{
    const struct opengpu_compute_texture_format_info *format;
    unsigned long long starts[16], ends[16], last_handle, table_end;
    u32 scratch[OPENGPU_COMPUTE_TEXTURE_IMAGE_WORDS];
    u32 largest, natural = 0, last, first, needed;
    if (!image || !levels || image->format >= OPENGPU_TEXTURE_FORMAT_COUNT ||
        !opengpu_encode_compute_texture_image(scratch, image))
        return false;
    format = &opengpu_compute_texture_formats[image->format];
    largest = image->width > image->height ? image->width : image->height;
    if (image->target == 3u && image->depth > largest)
        largest = image->depth;
    while (largest > 1u) { largest >>= 1; ++natural; }
    if (natural < image->base_level) natural = image->base_level;
    last = image->max_level < natural ? image->max_level : natural;
    if (selected_level < image->base_level || selected_level > last)
        return false;
    first = require_mip_chain ? image->base_level : selected_level;
    if (!require_mip_chain) last = selected_level;
    needed = last - first + 1u;
    if (count != needed || count > 16u) return false;
    last_handle = (unsigned long long)image->first_level_handle + last;
    table_end = (unsigned long long)image->levels_base + last_handle * 128ULL + 128ULL;
    if (last_handle > 0xffffffffULL || table_end > image->levels_limit) return false;
    for (u32 i = 0; i < count; ++i) {
        const struct opengpu_compute_texture_level_config *level = &levels[i];
        u32 n = first + i, w = image->width >> n, h = image->height >> n;
        u32 d = image->target == 3u ? image->depth >> n : 1u;
        unsigned long long columns, rows, planes, end;
        if (!w) w = 1;
        if (!h) h = 1;
        if (!d) d = 1;
        if (!opengpu_encode_compute_texture_level(scratch, level) ||
            level->context != image->context || level->pass != image->pass ||
            level->generation != image->generation ||
            level->handle != image->first_level_handle + n || level->level != n ||
            level->target != image->target || level->width != w || level->height != h ||
            level->buffer_texels != image->buffer_texels || level->buffer_bytes != image->buffer_bytes ||
            level->depth != d || level->layers != image->layers ||
            level->allocation_base != image->allocation_base ||
            level->allocation_limit != image->allocation_limit ||
            level->block_bytes != format->block_bytes || level->block_4x4 != !!format->block_4x4 ||
            level->block_width != format->block_width || level->block_height != format->block_height)
            return false;
        columns = opengpu_compute_texture_level_columns(level);
        rows = opengpu_compute_texture_level_rows(level);
        planes = opengpu_compute_texture_plane_count(level->target, level->layers);
        end = (unsigned long long)level->base + (rows - 1u) * level->row_pitch +
              columns * level->block_bytes + (level->depth - 1u) * level->slice_pitch +
              (planes - 1u) * level->layer_pitch;
        if (image->target == OPENGPU_TEXTURE_BUFFER_TARGET)
            end = (unsigned long long)level->base + level->buffer_bytes;
        if (level->samples)
            end += (unsigned long long)(level->samples - 1u) * level->sample_pitch;
        for (u32 j = 0; j < i; ++j)
            if (level->base < ends[j] && end > starts[j]) return false;
        starts[i] = level->base; ends[i] = end;
    }
    return true;
}
#endif
