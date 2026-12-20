/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENGPU_NATIVE_JOB_SNAPSHOT_H
#define OPENGPU_NATIVE_JOB_SNAPSHOT_H
#include <linux/types.h>
#include "opengpu_native_frame_snapshot.h"
#include "opengpu_drm.h"
struct opengpu_private_snapshot;
struct opengpu_six_stage_texture_source;
struct opengpu_native_feedback_source;

static inline bool opengpu_native_fragment_buffers_active(const struct drm_opengpu_native_fragment_buffers *b)
{
    return b->readable || b->writable || b->counter.handle;
}
/* One-time kernel copies. Original GEMs are retained and all producer fences
 * have completed before build; callbacks resolve/copy only those local refs.
 * Metadata may contain no raw GPU address. Identity comes from the accepted
 * context and must agree across the graph. No buffer/VA escapes this builder. */
struct opengpu_native_job_source {
    const void *job, *frame, *draws, *states;
    size_t draws_bytes, states_bytes;
    const struct drm_opengpu_native_draw_plan *plans;
    u32 plan_count;
    const struct opengpu_native_frame_resource *resources;
    u32 resource_count;
    u32 context, pass, generation, capacity, engines;
    bool scalar_fpu, advanced_blend;
    /* Only initialized from validated kernel sample discovery. */
    bool sample_inputs, alpha_to_coverage, fragment_interpolation, raster_sample_mask, fragment_pixel_mask;
    bool raster_center_coverage, ordered_dither;
    bool screen_linear;
    /* Separate explicit GNJ2/GNF3 publication. These fields are unused and
     * must stay zero for version 1; the old contiguous 792-byte plans remain
     * unchanged. Typed original completion backing is leased RW until drain. */
    bool layered;
    const struct drm_opengpu_native_layered_draw_plan *layered_plans;
    struct drm_opengpu_compute_uniform_view completion;
    const struct opengpu_six_stage_texture_source *direct_textures;
    bool fragment_sampler_arrays;
    const struct opengpu_native_feedback_source *feedback;
    const struct drm_opengpu_native_fragment_buffers *fragment_buffers;
    const struct drm_opengpu_native_fragment_resources *fragment_resources;
    u32 fragment_buffer_count;
    /* GCR1 optional image operations come only from kernel discovery. */
    u32 fragment_image_features;
    bool fragment_buffer_bounds;
};
static inline const struct drm_opengpu_native_fragment_buffers *
opengpu_native_job_fragment_buffers(const struct opengpu_native_job_source *s,u32 i)
{
    return s->fragment_resources ? &s->fragment_resources[i].buffers : &s->fragment_buffers[i];
}
static inline u32 opengpu_native_job_image_mask(const struct opengpu_native_job_source *s,u32 i,u32 access)
{
    u32 mask=0;
    if(s->fragment_resources)
        for(unsigned j=0;j<4;j++)
            if(s->fragment_resources[i].images[j].flags & access)mask|=1u<<j;
    return mask;
}
static inline const struct drm_opengpu_native_draw_plan *
opengpu_native_job_draw_plan(const struct opengpu_native_job_source *s,u32 i)
{
    return s->layered ? &s->layered_plans[i].draw : &s->plans[i];
}
struct opengpu_native_job_copy {
    int (*copy)(void *,const struct drm_opengpu_compute_uniform_view *,void *);
    opengpu_native_frame_resolve resolve;
    void *context;
};
/* BUILD only: append code/UBO/metadata copies and typed resource relocations.
 * Output unchanged on failure. Discard the entire unpublished owner on error.
 * Mapping, publication, native enqueue and drain retirement remain explicit. */
int opengpu_native_job_snapshot_build(struct opengpu_private_snapshot *owner,
    const struct opengpu_native_job_source *source,
    const struct opengpu_native_job_copy *copy,u32 *job_segment);
#endif
