/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_GALLIUM_NATIVE_SAMPLE_GRAPHICS_H
#define OPENGPU_GALLIUM_NATIVE_SAMPLE_GRAPHICS_H
#include "opengpu_native_sample_graphics.h"
#include "opengpu_native_draw.h"
/* Query the immutable protected sample-submit discovery cached by the DRM
 * driver. The bootstrap also accepts checked observations in replay fixtures. */
int opengpu_native_sample_runtime_query(int fd, struct opengpu_native_sample_runtime *);
int opengpu_native_sample_context_bootstrap(struct pipe_context *,const struct opengpu_native_sample_runtime *);
int opengpu_native_sample_context_runtime(struct pipe_context *,struct opengpu_native_sample_runtime *,unsigned *);
struct opengpu_native_sample_program;
struct opengpu_native_tess_texture_link;
struct opengpu_native_sample_program *opengpu_native_sample_program_create(struct pipe_context *,const void *,const void *);
struct opengpu_native_sample_program *opengpu_native_sample_program_create_buffers(
    struct pipe_context *,const void *,const void *);
struct opengpu_native_sample_program *opengpu_native_sample_program_create_textured(struct pipe_context *,
    const void *,const void *,const struct opengpu_native_tess_texture_link *, bool allow_vertex_textures);
void opengpu_native_sample_program_destroy(struct opengpu_native_sample_program *);
/* Capture the code selected by the bound Gallium minimum for this raster
 * sample mode. The program and context own the views through submission. */
int opengpu_native_sample_program_sources(struct pipe_context *,struct opengpu_native_sample_program *,
    unsigned sample_mode,struct opengpu_native_graphics_sources *);
/* Multisampled draws capture the bound Gallium alpha-to-coverage state.
 * An enabled state requires GSS2. Failure leaves the encoding untouched. */
int opengpu_native_sample_draw_encode(const struct opengpu_native_draw_request *,struct opengpu_native_draw_encoding *);
struct opengpu_native_sample_submit_sources {
    const struct opengpu_native_sample_runtime *runtime;
    const struct opengpu_native_sample_job_encoding *job;
    const struct opengpu_native_frame_encoding *frame;
    const struct opengpu_native_binned_draw *draws;
    const struct opengpu_typed_fragment_state *states;
    const struct drm_opengpu_native_layered_draw_plan *plans;
    const struct drm_opengpu_joint_texture_bindings *textures;
    unsigned draw_count,state_count,in_syncobj,out_syncobj;
    unsigned feedback_id, feedback_flags;
    const struct drm_opengpu_native_fragment_buffers *fragment_buffers;
    const struct drm_opengpu_native_fragment_resources *fragment_resources;
    bool fragment_buffer_bounds;
};
int opengpu_native_sample_graphics_submit(struct pipe_context *,const struct opengpu_native_sample_submit_sources *,uint64_t *);
#endif
