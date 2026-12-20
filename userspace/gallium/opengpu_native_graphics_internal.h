/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_GRAPHICS_INTERNAL_H
#define OPENGPU_NATIVE_GRAPHICS_INTERNAL_H
#include "opengpu_native_draw.h"
/* Checked builders share original compiler/view logic. Versioned callers own
 * discovery and context identity; these are not public runtime admissions. */
struct opengpu_native_graphics_program *opengpu_native_graphics_program_create_checked(
    struct pipe_context *,const void *,const void *,const struct opengpu_native_runtime *,
    const struct opengpu_native_ordinary_fragment *,bool allow_vertex_textures);
int opengpu_native_fragment_buffer_sources(struct pipe_context *,
    const struct opengpu_native_fragment_buffer_usage *, struct drm_opengpu_native_fragment_resources *);
int opengpu_native_graphics_program_sources_checked(struct pipe_context *,
    const struct opengpu_native_graphics_program *,const struct opengpu_native_runtime *,
    int (*)(struct pipe_context *,const unsigned [2][13],struct drm_opengpu_native_uniform_stage [2]),
    struct opengpu_native_graphics_sources *);
int opengpu_native_draw_encode_checked(const struct opengpu_native_draw_request *,
    const struct opengpu_native_runtime *,unsigned,bool,bool,struct opengpu_native_draw_encoding *);
void opengpu_native_fragment_state_init(struct opengpu_typed_fragment_state *, unsigned context,
    unsigned pass, unsigned generation, unsigned handle, unsigned engines, unsigned sample_mode);
int opengpu_native_sample_cache_install(struct pipe_context *,const void *,size_t,
    const struct opengpu_native_shader_layout *);
int opengpu_native_sample_cache_read(struct pipe_context *,void *,size_t,unsigned *);
bool opengpu_native_sample_alpha_to_coverage_enabled(struct pipe_context *);
bool opengpu_native_sample_force_interpolation(struct pipe_context *);
unsigned opengpu_native_sample_min_samples(struct pipe_context *);
int opengpu_native_joint_cache_install(struct pipe_context *,const struct opengpu_native_joint_runtime *);
int opengpu_native_joint_cache_read(struct pipe_context *,struct opengpu_native_joint_runtime *,unsigned *);
int opengpu_native_sample_uniform_sources(struct pipe_context *,const unsigned [2][13],
    struct drm_opengpu_native_uniform_stage [2]);
/* Context-owned bindings are retained independently for a source lease. */
struct pipe_resource;
struct opengpu_native_uniform_lease {
    struct pipe_resource *resources[2][13];
    struct drm_opengpu_native_uniform_stage stages[2];
};
int opengpu_native_sample_uniform_lease_capture(struct pipe_context *,const unsigned [2][13],
    struct opengpu_native_uniform_lease *);
void opengpu_native_sample_uniform_lease_release(struct opengpu_native_uniform_lease *);
struct opengpu_native_graphics_source_v2;
int opengpu_native_graphics_source_matches_v2(const struct opengpu_native_graphics_source_v2 *,struct pipe_context *);
#endif
