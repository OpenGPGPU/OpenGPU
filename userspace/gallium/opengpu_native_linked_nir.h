/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_LINKED_NIR_H
#define OPENGPU_NATIVE_LINKED_NIR_H

#include "compiler/nir/nir.h"
#include "tgsi/tgsi_from_mesa.h"
#include "opengpu_native_tess_uniform_emit.h"
#include <string.h>

/* Keep the linked NIR variable boundaries before TGSI emission consumes
 * them. The outer per-vertex array is separate from the attribute span. */
static inline bool opengpu_native_linked_nir_map(nir_shader *nir, bool output,
    struct opengpu_native_tess_input_map *map)
{
    const gl_shader_stage stage = nir->info.stage;
    const nir_variable_mode mode = output ? nir_var_shader_out : nir_var_shader_in;
    struct opengpu_native_tess_input_map result;
    memset(&result, 0, sizeof(result));
    result.version = 1;

    nir_foreach_variable_with_modes(var, nir, mode) {
        const unsigned location = var->data.location;
        if (location == VARYING_SLOT_PRIMITIVE_ID && !(stage == MESA_SHADER_GEOMETRY && output))
            continue;
        if (stage == MESA_SHADER_FRAGMENT &&
            (location < VARYING_SLOT_VAR0 || location >= VARYING_SLOT_PATCH0))
            continue;
        if (result.count == 64 || var->data.location_frac)
            return false;

        const bool per_vertex = nir_is_arrayed_io(var, stage);
        const struct glsl_type *type = per_vertex ? glsl_get_array_element(var->type) : var->type;
        const unsigned components = var->data.compact ? glsl_get_length(type) :
            glsl_get_vector_elements(glsl_without_array_or_matrix(type));
        if (!components || components > 4)
            return false;

        struct opengpu_native_tess_input_span *span = &result.spans[result.count++];
        span->first = var->data.driver_location;
        span->slots = glsl_count_attribute_slots(type, false);
        span->per_vertex = per_vertex;
        span->compact = var->data.compact;
        if (location >= VARYING_SLOT_VAR0 && location < VARYING_SLOT_PATCH0) {
            span->semantic = TGSI_SEMANTIC_GENERIC;
            span->index = location - VARYING_SLOT_VAR0;
        } else {
            tgsi_get_gl_varying_semantic((gl_varying_slot)location, true, &span->semantic, &span->index);
        }
        span->mask = (1u << components) - 1;
    }
    *map = result;
    return true;
}

#endif
