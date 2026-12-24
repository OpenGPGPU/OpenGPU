/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_LINKED_NIR_H
#define OPENGPU_NATIVE_LINKED_NIR_H

#include "compiler/nir/nir.h"
#include "tgsi/tgsi_from_mesa.h"
#include "opengpu_native_tess_uniform_emit.h"
#include <string.h>

/* Native EmitVertex consumes a fresh output staging record. Materialize
 * every output before each emit, including values Mesa assigned once for
 * multiple vertices. Mesa's output temporaries are local to the GS invocation. */
static inline void opengpu_native_linked_geometry_exports(nir_shader *nir)
{
    if (nir->info.stage != MESA_SHADER_GEOMETRY || nir->info.gs.vertices_out <= 1 || nir->info.io_lowered)
        return;

    NIR_PASS_V(nir, nir_lower_io_to_temporaries, nir_shader_get_entrypoint(nir), true, false);
    NIR_PASS_V(nir, nir_lower_global_vars_to_local);
    NIR_PASS_V(nir, nir_split_var_copies);
    NIR_PASS_V(nir, nir_lower_var_copies);
}

static inline void opengpu_native_linked_lower_projection(nir_shader *nir)
{
    nir_foreach_block(block, nir_shader_get_entrypoint(nir)) {
        nir_foreach_instr(instruction, block) {
            if (instruction->type != nir_instr_type_tex)
                continue;
            nir_tex_instr *texture = nir_instr_as_tex(instruction);
            if ((texture->sampler_dim == GLSL_SAMPLER_DIM_2D || texture->sampler_dim == GLSL_SAMPLER_DIM_3D) &&
                nir_tex_instr_src_index(texture, nir_tex_src_projector) >= 0) {
                /* Project the coordinates and shadow reference before the
                 * checked sampler captures them and computes implicit LOD. */
                nir_lower_tex_options options;
                memset(&options, 0, sizeof(options));
                options.lower_txp = (1u << GLSL_SAMPLER_DIM_2D) | (1u << GLSL_SAMPLER_DIM_3D);
                nir_lower_tex(nir, &options);
                return;
            }
        }
    }
}

/* A TCS may also read its own box writes. Use the existing per-patch store
 * so the shader retains that behavior and the linker counts all eight
 * components. The rasterizer treats the hint as optional. */
static inline bool opengpu_native_linked_tcs_box(nir_shader *nir)
{
    if (nir->info.stage != MESA_SHADER_TESS_CTRL)
        return true;

    nir_variable *box = NULL;
    uint64_t occupied = 0;
    nir_foreach_shader_out_variable(var, nir) {
        const int location = var->data.location;
        if (location == VARYING_SLOT_BOUNDING_BOX0) {
            if (box || !var->data.patch || !glsl_type_is_array(var->type) ||
                glsl_get_length(var->type) != 2 ||
                glsl_get_vector_elements(glsl_get_array_element(var->type)) != 4)
                return false;
            box = var;
        } else if (location == VARYING_SLOT_BOUNDING_BOX1) {
            return false;
        } else if (location >= VARYING_SLOT_PATCH0) {
            const unsigned first = location - VARYING_SLOT_PATCH0;
            const unsigned count = glsl_count_attribute_slots(var->type, false);
            if (!count || first >= OPENGPU_NATIVE_TESS_PATCH_SLOTS ||
                count > OPENGPU_NATIVE_TESS_PATCH_SLOTS - first)
                return false;
            occupied |= ((UINT64_C(1) << count) - 1) << first;
        }
    }
    if (!box)
        return true;
    if (nir->info.io_lowered)
        return false;

    for (unsigned slot = 0; slot + 2 <= OPENGPU_NATIVE_TESS_PATCH_SLOTS; slot++) {
        if (!(occupied & (UINT64_C(3) << slot))) {
            box->data.location = VARYING_SLOT_PATCH0 + slot;
            nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
            return true;
        }
    }
    return false;
}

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
        if (glsl_type_is_struct(type) && nir->info.separate_shader &&
            ((stage == MESA_SHADER_GEOMETRY && output) || (stage == MESA_SHADER_FRAGMENT && !output))) {
            if (location < VARYING_SLOT_VAR0 || location >= VARYING_SLOT_PATCH0)
                return false;
            unsigned index = location - VARYING_SLOT_VAR0;
            unsigned first = var->data.driver_location;
            for (unsigned i = 0; i < glsl_get_length(type); ++i) {
                const struct glsl_type *field = glsl_get_struct_field(type, i);
                if ((!glsl_type_is_vector_or_scalar(field) && !glsl_type_is_matrix(field)) ||
                    result.count == ARRAY_SIZE(result.spans))
                    return false;
                const unsigned columns = glsl_get_matrix_columns(field);
                if (index >= 16 || columns > 16 - index)
                    return false;
                struct opengpu_native_tess_input_span *span = &result.spans[result.count++];
                span->first = first;
                span->slots = columns;
                span->semantic = TGSI_SEMANTIC_GENERIC;
                span->index = index;
                span->mask = (1u << glsl_get_vector_elements(field)) - 1;
                first += columns;
                index += columns;
            }
            continue;
        }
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
        if (span->semantic == TGSI_SEMANTIC_TESSOUTER || span->semantic == TGSI_SEMANTIC_TESSINNER) {
            /* nir_to_tgsi packs the level vectors into one compact span
             * of four (outer) or two (inner) scalar slots. */
            span->compact = 1;
            span->slots = span->semantic == TGSI_SEMANTIC_TESSOUTER ? 4 : 2;
        }
        span->mask = (1u << components) - 1;
    }
    *map = result;
    return true;
}

#endif
