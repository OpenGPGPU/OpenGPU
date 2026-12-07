/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_FIVE_INTERNAL_H
#define OPENGPU_NATIVE_FIVE_INTERNAL_H
#include "opengpu_native_five.h"
/* Owned link object owns original token packets; compile copies all of them
 * before any resource callback. Order: VSout,TCin,TCout,TEin,TEout,GSin,GSout,FSin. */
struct opengpu_native_five_input {
    const void *tokens[5];unsigned words[5];
    struct opengpu_native_fragment_reflection_v3 fragment;
    struct opengpu_native_tess_input_map maps[8];
    struct opengpu_native_five_feedback feedback;
    struct opengpu_native_tess_texture_link textures[5];
};
struct opengpu_native_five_geometry_code {
    struct pipe_opengpu_resource *resource;
    unsigned bytes;
};
#ifdef __cplusplus
extern "C" {
#endif
int opengpu_native_five_link_capture(const struct opengpu_native_five_link *,struct opengpu_native_five_input *);
/* Standalone Mesa fixture handoff before nir_to_tgsi consumes the linked stage. */
struct opengpu_native_five_link *opengpu_native_five_link_create_nir(const char *const files[5]);
struct opengpu_native_five_link *opengpu_native_five_link_create_nir_textures(const char *const files[5]);
struct pipe_stream_output_info;
struct opengpu_native_five_link *opengpu_native_five_link_create_nir_feedback(
    const char *const files[5], const char *const varyings[], unsigned count,
    bool interleaved, struct pipe_stream_output_info *);
void *opengpu_native_five_link_take_nir(struct opengpu_native_five_link *, unsigned stage);
struct opengpu_native_five_program *opengpu_native_five_compile_options(struct pipe_context *,
    const struct opengpu_native_five_input *,unsigned,const struct opengpu_native_five_compile_options *);
struct opengpu_native_five_program *opengpu_native_five_compile(struct pipe_context *,const struct opengpu_native_five_input *,unsigned);
struct opengpu_native_five_program *opengpu_native_five_compile_driver(struct pipe_context *,
    const struct opengpu_native_five_input *, unsigned, enum opengpu_native_fragment_sample_rate,
    struct opengpu_native_five_geometry_code *);
/* Retain a same-context original source for the private joint encoder. */
struct opengpu_native_five_source *opengpu_native_five_source_retain(
    struct opengpu_native_five_source *, struct pipe_context *);
struct opengpu_native_five_bindings;
/* A null constant sink captures the originating Gallium context's bindings. */
struct opengpu_native_five_bindings *opengpu_native_five_capture(struct opengpu_native_five_constants *,struct pipe_context *,const unsigned [5][13],struct drm_opengpu_native_uniform_stage [5]);
void opengpu_native_five_release(struct opengpu_native_five_bindings *);
#ifdef __cplusplus
}
#endif
#endif
