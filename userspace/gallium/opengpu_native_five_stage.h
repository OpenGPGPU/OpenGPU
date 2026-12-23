/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_FIVE_STAGE_H
#define OPENGPU_NATIVE_FIVE_STAGE_H

#include "opengpu_native_five_internal.h"
#include "pipe/p_state.h"
#include "util/macros.h"

struct opengpu_stage_interface {
    struct {
        uint8_t type, components;
    } slots[16];
};

static inline bool opengpu_stage_interface_matches(const struct opengpu_stage_interface *outputs,
                                                  const struct opengpu_stage_interface *inputs)
{
    for (unsigned i = 0; i < ARRAY_SIZE(inputs->slots); ++i) {
        if (inputs->slots[i].components &&
            (inputs->slots[i].type != outputs->slots[i].type ||
             inputs->slots[i].components != outputs->slots[i].components))
            return false;
    }
    return true;
}

struct opengpu_native_five_stage {
    const struct tgsi_token *tokens;
    unsigned words;
    enum pipe_shader_type next;
    bool linked, separable, fragment_buffers;
    struct opengpu_stage_interface interface;
    struct opengpu_native_tess_input_map input, output;
    struct opengpu_native_fragment_reflection_v3 fragment;
    struct opengpu_native_five_feedback feedback;
    struct opengpu_native_tess_texture_link textures;
    uint32_t shadow_samplers;
    uint8_t texture_targets[OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
    struct opengpu_native_five_geometry_code geometry_code;
};

/* Takes ownership of the NIR payload on every path. The token stream may
 * also be lowered by the legacy VS/FS path. */
struct opengpu_native_five_stage *opengpu_native_five_stage_create(struct pipe_screen *,
    const struct pipe_shader_state *, enum pipe_shader_type);
void opengpu_native_five_stage_destroy(struct opengpu_native_five_stage *);
struct opengpu_cs_shared;
struct opengpu_cs_program;
struct opengpu_cs_image_info;
struct opengpu_cs_texture_info;
/* Consume a linked compute NIR shader and preserve its sampler extents. */
int opengpu_native_compute_nir_emit(struct pipe_screen *, const void *nir,
    const struct opengpu_cs_shared *, struct opengpu_cs_program *,
    struct opengpu_cs_image_info *, struct opengpu_cs_texture_info *);
/* Compile the bound shader variants and acquire their current constant views. */
struct opengpu_native_five_source *opengpu_native_five_context_source(struct pipe_context *);

#endif
