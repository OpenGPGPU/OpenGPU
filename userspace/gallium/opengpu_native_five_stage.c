/* SPDX-License-Identifier: MIT */
#include "opengpu_native_five_stage.h"
#include "opengpu_native_linked_nir.h"
#include "nir/nir_to_tgsi.h"
#include "tgsi/tgsi_parse.h"
#include "tgsi/tgsi_ureg.h"
#include "util/ralloc.h"
#include <errno.h>
#include <stdlib.h>

static bool fragment_reflection(nir_shader *nir, struct opengpu_native_fragment_reflection_v3 *out)
{
    /* The Mesa linker has already checked the source language. Express its
     * normalized fragment interface in the v3 compiler's ESSL 3.20 contract. */
    struct opengpu_native_fragment_reflection_v3 result = {
        .version = 3, .essl_version = 320, .linked_geometry = 1,
    };
    static const struct {
        gl_system_value system_value;
        unsigned flag;
    } system_values[] = {
        {SYSTEM_VALUE_SAMPLE_ID, OPENGPU_FRAGMENT_SAMPLE_ID},
        {SYSTEM_VALUE_SAMPLE_POS, OPENGPU_FRAGMENT_SAMPLE_POSITION},
        {SYSTEM_VALUE_SAMPLE_MASK_IN, OPENGPU_FRAGMENT_SAMPLE_MASK_IN},
        {SYSTEM_VALUE_FRAG_COORD, OPENGPU_FRAGMENT_FRAG_COORD},
        {SYSTEM_VALUE_PRIMITIVE_ID, OPENGPU_FRAGMENT_PRIMITIVE_ID},
        {SYSTEM_VALUE_HELPER_INVOCATION, OPENGPU_FRAGMENT_HELPER},
        {SYSTEM_VALUE_POINT_COORD, OPENGPU_FRAGMENT_POINT_COORD},
    };
    for (unsigned i = 0; i < ARRAY_SIZE(system_values); i++)
        if (BITSET_TEST(nir->info.system_values_read, system_values[i].system_value))
            result.static_inputs |= system_values[i].flag;
    /* Use the linked input qualifiers. Mesa's aggregate sample-shading flag
     * also includes fragment output reads. */
    if (nir->info.fs.uses_sample_qualifier)
        result.static_inputs |= OPENGPU_FRAGMENT_SAMPLE_QUALIFIER;
    nir_foreach_shader_in_variable(var, nir)
        if (var->data.sample)
            result.static_inputs |= OPENGPU_FRAGMENT_SAMPLE_QUALIFIER;
    if (nir->info.inputs_read & VARYING_BIT_POS)
        result.static_inputs |= OPENGPU_FRAGMENT_FRAG_COORD;
    if (nir->info.inputs_read & VARYING_BIT_PRIMITIVE_ID)
        result.static_inputs |= OPENGPU_FRAGMENT_PRIMITIVE_ID;
    if (nir->info.inputs_read & VARYING_BIT_LAYER)
        result.static_inputs |= OPENGPU_FRAGMENT_GEOMETRY_LAYER;
    if (nir->info.inputs_read & VARYING_BIT_PNTC)
        result.static_inputs |= OPENGPU_FRAGMENT_POINT_COORD;

    nir_foreach_shader_out_variable(var, nir) {
        if (var->data.location < FRAG_RESULT_DATA0)
            continue;
        const unsigned target = var->data.location - FRAG_RESULT_DATA0;
        if (target >= 4 || glsl_get_components(var->type) > 4)
            return false;
        switch (glsl_get_base_type(var->type)) {
        case GLSL_TYPE_FLOAT: break;
        case GLSL_TYPE_UINT: result.color_types[target] = 1; break;
        case GLSL_TYPE_INT: result.color_types[target] = 2; break;
        default: return false;
        }
    }
    *out = result;
    return true;
}

struct opengpu_native_five_stage *opengpu_native_five_stage_create(struct pipe_screen *screen,
    const struct pipe_shader_state *state, enum pipe_shader_type stage)
{
    if (!state || state->type != PIPE_SHADER_IR_NIR) { errno = EINVAL; return NULL; }
    nir_shader *nir = state->ir.nir;
    if (!nir || nir->info.stage != stage) {
        ralloc_free(nir);
        errno = EINVAL;
        return NULL;
    }
    struct opengpu_native_five_stage *result = calloc(1, sizeof(*result));
    if (!result) {
        ralloc_free(nir);
        return NULL;
    }
    result->next = nir->info.next_stage;
    result->linked = !nir->info.separate_shader && !state->stream_output.num_outputs &&
        (stage == PIPE_SHADER_VERTEX || opengpu_native_linked_nir_map(nir, false, &result->input)) &&
        (stage == PIPE_SHADER_FRAGMENT ? fragment_reflection(nir, &result->fragment) :
            opengpu_native_linked_nir_map(nir, true, &result->output));
    result->tokens = nir_to_tgsi(nir, screen);
    if (!result->tokens) {
        free(result);
        errno = ENOTSUP;
        return NULL;
    }
    result->words = tgsi_num_tokens(result->tokens);
    return result;
}

void opengpu_native_five_stage_destroy(struct opengpu_native_five_stage *stage)
{
    if (!stage)
        return;
    tgsi_free_tokens(stage->tokens);
    free(stage);
}
