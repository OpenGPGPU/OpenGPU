/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_FIVE_STAGE_H
#define OPENGPU_NATIVE_FIVE_STAGE_H

#include "opengpu_native_five_internal.h"
#include "pipe/p_state.h"
#include "util/macros.h"
#include <string.h>

struct opengpu_stage_interface {
    struct {
        uint8_t type, components, columns, array_length, offset;
    } slots[16];
    /* Only the first slot of an implicitly located declaration owns a name. */
    char *names[16];
    /* Mesa interns struct types, including member names and order. */
    const struct glsl_type *records[16];
};

/* One location per vector or matrix column. Zero array length denotes a
 * non-array, including a matrix. Check the complete span before writing. */
static inline bool opengpu_stage_interface_add(struct opengpu_stage_interface *interface,
    unsigned slot, uint8_t type, unsigned components, unsigned columns, unsigned array_length)
{
    const unsigned limit = ARRAY_SIZE(interface->slots);
    if (slot >= limit || !components || components > 4 || !columns || columns > 4 ||
        array_length > limit)
        return false;
    const unsigned count = columns * (array_length ? array_length : 1);
    if (count > limit - slot)
        return false;
    for (unsigned i = 0; i < count; ++i)
        if (interface->slots[slot + i].components)
            return false;
    for (unsigned i = 0; i < count; ++i) {
        interface->slots[slot + i].type = type;
        interface->slots[slot + i].components = components;
        interface->slots[slot + i].columns = columns;
        interface->slots[slot + i].array_length = array_length;
        interface->slots[slot + i].offset = i;
    }
    return true;
}

static inline bool opengpu_stage_interface_matches(const struct opengpu_stage_interface *outputs,
                                                  const struct opengpu_stage_interface *inputs)
{
    for (unsigned i = 0; i < ARRAY_SIZE(inputs->slots); ++i) {
        if (inputs->slots[i].components &&
            (!!inputs->names[i] != !!outputs->names[i] ||
             (inputs->names[i] && strcmp(inputs->names[i], outputs->names[i])) ||
             inputs->records[i] != outputs->records[i] ||
             inputs->slots[i].type != outputs->slots[i].type ||
             inputs->slots[i].components != outputs->slots[i].components ||
             inputs->slots[i].columns != outputs->slots[i].columns ||
             inputs->slots[i].array_length != outputs->slots[i].array_length ||
             inputs->slots[i].offset != outputs->slots[i].offset))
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
