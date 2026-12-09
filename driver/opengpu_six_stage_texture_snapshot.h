/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENGPU_SIX_STAGE_TEXTURE_SNAPSHOT_H
#define OPENGPU_SIX_STAGE_TEXTURE_SNAPSHOT_H
#include "opengpu_drm.h"
#include "opengpu_native_frame_snapshot.h"
#include "opengpu_six_stage_texture_records.h"

struct opengpu_six_stage_texture_binding_source {
    struct drm_opengpu_compute_uniform_view texels;
    struct opengpu_compute_texture_image_config image;
    struct opengpu_compute_texture_sampler_config sampler;
    /* The level bases are relative to texels.offset. */
    const struct opengpu_compute_texture_level_config *levels;
    u32 level_count;
};

struct opengpu_six_stage_texture_stage_source {
    const struct opengpu_six_stage_texture_binding_source *bindings;
    u32 binding_count;
};

struct opengpu_six_stage_texture_source {
    struct opengpu_six_stage_texture_map maps[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT];
    struct opengpu_six_stage_texture_stage_source stages[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT];
};

struct opengpu_six_stage_texture_snapshot_roots {
    u32 stage_mask;
    u32 segments[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT];
};

typedef int (*opengpu_six_stage_texture_resolve)(void *context,
    const struct drm_opengpu_compute_uniform_view *view, struct opengpu_native_frame_backing *backing);

/* BUILD takes stable kernel metadata and a resolver for retained original GEMs.
 * The enclosing source lease covers physical cache-line aliases, producer
 * visibility and CPU-write exclusion through owner retirement. On failure the
 * enclosing caller retires the unpublished whole owner. */
int opengpu_six_stage_texture_snapshot_append(struct opengpu_private_snapshot *owner,
    const struct opengpu_six_stage_texture_map maps[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT],
    const struct opengpu_six_stage_texture_stage_source stages[OPENGPU_SIX_STAGE_TEXTURE_STAGE_COUNT],
    u32 context, u32 pass, u32 generation, opengpu_six_stage_texture_resolve resolve,
    void *resolve_context, struct opengpu_six_stage_texture_snapshot_roots *roots);

/* Ordinary vertex and fragment shaders index each GXR1 root directly by
 * bound pipe sampler slot. Original GEMs have the same read-only lease. */
int opengpu_native_draw_texture_snapshot_append(struct opengpu_private_snapshot *owner,
    const struct opengpu_six_stage_texture_source *source, u32 context, u32 pass, u32 generation,
    opengpu_six_stage_texture_resolve resolve, void *resolve_context,
    struct opengpu_six_stage_texture_snapshot_roots *roots);
#endif
