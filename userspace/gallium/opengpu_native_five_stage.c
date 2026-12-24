/* SPDX-License-Identifier: MIT */
#include "opengpu_native_five_stage.h"
#include "opengpu_cs_emit.h"
#include "opengpu_native_linked_nir.h"
#include "opengpu_native_nir_to_tgsi.h"
#include "opengpu_texture_image_level_abi.h"
#include "opengpu_transform_feedback_abi.h"
#include "tgsi/tgsi_parse.h"
#include "tgsi/tgsi_ureg.h"
#include "util/ralloc.h"
#include <errno.h>
#include <stdlib.h>

static bool capture_feedback(const nir_shader *nir, const struct pipe_stream_output_info *info,
    struct opengpu_native_five_feedback *feedback)
{
    if (!info->num_outputs)
        return true;
    if ((nir->info.stage != MESA_SHADER_GEOMETRY && nir->info.stage != MESA_SHADER_VERTEX) ||
        info->num_outputs > ARRAY_SIZE(info->output))
        return false;

    uint8_t locations[64];
    unsigned registers = 0;
    /* Mesa's stream-output register indexes enumerate the linked output slots. */
    for (unsigned slot = 0; slot < ARRAY_SIZE(locations); slot++)
        if (nir->info.outputs_written & (UINT64_C(1) << slot))
            locations[registers++] = slot;

    unsigned buffers = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(info->stride); i++)
        if (info->stride[i])
            buffers = i + 1;
    if (!buffers)
        return false;

    const unsigned limit = buffers == 1 ? OPENGPU_TF_INTERLEAVED_COMPONENTS :
        OPENGPU_TF_SEPARATE_COMPONENTS;
    uint64_t written[OPENGPU_JOINT_FEEDBACK_BINDINGS] = {0};
    for (unsigned i = 0; i < buffers; i++)
        if (!info->stride[i] || info->stride[i] > limit)
            return false;

    for (unsigned i = 0; i < info->num_outputs; i++) {
        const struct pipe_stream_output *output = &info->output[i];
        const unsigned buffer = output->output_buffer;
        const unsigned first = output->start_component;
        const unsigned count = output->num_components;
        const unsigned offset = output->dst_offset;
        if (output->stream || output->register_index >= registers || buffer >= buffers ||
            !count || first + count > 4 || offset + count > info->stride[buffer])
            return false;

        const unsigned location = locations[output->register_index];
        unsigned source;
        if (location == VARYING_SLOT_POS)
            source = 0;
        else if (location == VARYING_SLOT_PSIZ && nir->info.stage == MESA_SHADER_VERTEX && !first && count == 1)
            source = 4 + 16 * 4;
        else if (location >= VARYING_SLOT_VAR0 && location - VARYING_SLOT_VAR0 < 16)
            source = 4 + 4 * (location - VARYING_SLOT_VAR0);
        else
            return false;

        const uint64_t mask = ((UINT64_C(1) << count) - 1) << offset;
        if (written[buffer] & mask)
            return false;
        written[buffer] |= mask;
        for (unsigned c = 0; c < count; c++)
            feedback->selectors[buffer * limit + offset + c] = source + first + c;
    }
    for (unsigned i = 0; i < buffers; i++) {
        const unsigned count = info->stride[i];
        if (written[i] != (UINT64_MAX >> (64 - count)))
            return false;
        feedback->components[i] = count;
    }
    feedback->buffers = buffers;
    return true;
}

static bool fragment_reflection(nir_shader *nir, struct opengpu_native_fragment_reflection_v3 *out)
{
    /* The Mesa linker has already checked the source language. Express its
     * normalized fragment interface in the v3 compiler's ESSL 3.20 contract. */
    struct opengpu_native_fragment_reflection_v3 result = {
        .version = 3, .essl_version = 320, .linked_geometry = 1,
        .advanced_blend_modes = nir->info.fs.advanced_blend_modes,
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

static bool capture_samplers(const nir_shader *nir, struct opengpu_native_tess_texture_link *textures,
    uint8_t *targets, uint32_t *shadow_samplers)
{
    nir_foreach_uniform_variable(var, nir) {
        const struct glsl_type *type = glsl_without_array(var->type);
        if (!glsl_type_is_sampler(type) && !glsl_type_is_texture(type))
            continue;
        const unsigned first = var->data.binding;
        const unsigned count = glsl_type_get_sampler_count(var->type) + glsl_type_get_texture_count(var->type);
        const unsigned capacity = OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE;
        const enum glsl_sampler_dim dimension = glsl_get_sampler_dim(type);
        const bool array = glsl_sampler_type_is_array(type);
        const bool shadow = glsl_sampler_type_is_shadow(type);
        if (first >= capacity || !count || count > capacity - first)
            return false;
        unsigned target;
        switch (dimension) {
        case GLSL_SAMPLER_DIM_1D:
        case GLSL_SAMPLER_DIM_2D:
            target = array ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_ARRAY : OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D;
            break;
        case GLSL_SAMPLER_DIM_3D:
            if (array || shadow) return false;
            target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_3D;
            break;
        case GLSL_SAMPLER_DIM_CUBE:
            target = array ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE_ARRAY : OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_CUBE;
            break;
        case GLSL_SAMPLER_DIM_BUF:
            target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_BUFFER;
            break;
        case GLSL_SAMPLER_DIM_MS:
            target = array ? OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS_ARRAY :
                OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS;
            break;
        default:
            return false;
        }

        /* The state tracker resolves GL texture units into Gallium stage
         * slots before bind_sampler_states and set_sampler_views. */
        for (unsigned i = 0; i < count; ++i) {
            const unsigned slot = first + i;
            const uint32_t bit = UINT32_C(1) << slot;
            if (textures->samplers & bit)
                return false;
            textures->samplers |= bit;
            if (shadow && shadow_samplers)
                *shadow_samplers |= bit;
            textures->units[slot] = slot;
            textures->array_remaining[slot] = count - i;
            if (targets)
                targets[slot] = target;
        }
    }
    return true;
}

static void free_interface_names(struct opengpu_native_five_stage *stage)
{
    for (unsigned i = 0; i < ARRAY_SIZE(stage->interface.names); ++i)
        free(stage->interface.names[i]);
}

/* Mesa sorts implicit interfaces by name before assigning slots. Keep
 * the original name beyond NIR consumption to verify that pairing. */
static bool capture_separate_interface(nir_shader *nir, struct opengpu_native_five_stage *stage)
{
    if (nir->info.stage != MESA_SHADER_GEOMETRY && nir->info.stage != MESA_SHADER_FRAGMENT)
        return true;
    const nir_variable_mode mode = nir->info.stage == MESA_SHADER_GEOMETRY ?
        nir_var_shader_out : nir_var_shader_in;
    nir_foreach_variable_with_modes(var, nir, mode) {
        const unsigned location = var->data.location;
        if (location < VARYING_SLOT_VAR0 || location >= VARYING_SLOT_PATCH0)
            continue;
        const unsigned slot = location - VARYING_SLOT_VAR0;
        if (var->data.location_frac)
            return false;
        const struct glsl_type *element = var->type;
        unsigned length = 0;
        if (glsl_type_is_array(element)) {
            length = glsl_get_length(element);
            if (!length)
                return false;
            element = glsl_get_array_element(element);
        }
        const bool record = glsl_type_is_struct(element);
        if (record && length)
            return false;
        const unsigned fields = record ? glsl_get_length(element) : 1;
        unsigned next = slot;
        for (unsigned i = 0; i < fields; ++i) {
            const struct glsl_type *field = record ? glsl_get_struct_field(element, i) : element;
            if (!glsl_type_is_vector_or_scalar(field) && !glsl_type_is_matrix(field))
                return false;
            const enum glsl_base_type type = glsl_get_base_type(field);
            if (type != GLSL_TYPE_FLOAT && type != GLSL_TYPE_INT && type != GLSL_TYPE_UINT)
                return false;
            const unsigned columns = glsl_get_matrix_columns(field);
            if (!opengpu_stage_interface_add(&stage->interface, next, type,
                    glsl_get_vector_elements(field), columns, length))
                return false;
            if (record) {
                for (unsigned col = 0; col < columns; ++col)
                    stage->interface.records[next + col] = element;
                next += columns;
            }
        }
        if (!var->data.explicit_location) {
            if (!var->name || !var->name[0])
                return false;
            stage->interface.names[slot] = strdup(var->name);
            if (!stage->interface.names[slot])
                return false;
        }
    }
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
    if (!opengpu_native_linked_tcs_box(nir)) {
        ralloc_free(nir);
        errno = ENOTSUP;
        return NULL;
    }
    /* The TCS reader can select a control vertex dynamically, but only
     * TES can additionally select a varying slot. Keep Mesa's input
     * lowering for TCS interfaces with nested arrays or matrices. */
    if (stage == PIPE_SHADER_TESS_CTRL) {
        nir_foreach_shader_in_variable(var, nir) {
            const struct glsl_type *type = nir_is_arrayed_io(var, nir->info.stage) ?
                glsl_get_array_element(var->type) : var->type;
            if (!glsl_type_is_vector_or_scalar(type)) {
                NIR_PASS_V(nir, nir_lower_indirect_derefs, nir_var_shader_in, UINT32_MAX);
                break;
            }
        }
    }
    struct opengpu_native_five_stage *result = calloc(1, sizeof(*result));
    if (!result) {
        ralloc_free(nir);
        return NULL;
    }
    result->next = nir->info.next_stage;
    /* Choose the checked path from the shader, independently of any
     * unused buffers left bound on the context. */
    result->fragment_buffers = stage == PIPE_SHADER_FRAGMENT && (nir->info.num_ssbos || nir->info.num_abos || nir->info.num_images);
    const bool reflected =
        capture_feedback(nir, &state->stream_output, &result->feedback) &&
        capture_samplers(nir, &result->textures, result->texture_targets, &result->shadow_samplers) &&
        (stage == PIPE_SHADER_VERTEX || opengpu_native_linked_nir_map(nir, false, &result->input)) &&
        (stage == PIPE_SHADER_FRAGMENT ? fragment_reflection(nir, &result->fragment) :
            opengpu_native_linked_nir_map(nir, true, &result->output));
    result->linked = reflected && !nir->info.separate_shader;
    result->separable = reflected && nir->info.separate_shader && capture_separate_interface(nir, result);
    if (reflected)
        opengpu_native_linked_lower_projection(nir);
    opengpu_native_linked_geometry_exports(nir);
    result->tokens = opengpu_native_nir_to_tgsi(nir, screen);
    if (!result->tokens) {
        free_interface_names(result);
        free(result);
        errno = ENOTSUP;
        return NULL;
    }
    result->words = tgsi_num_tokens(result->tokens);
    return result;
}

int opengpu_native_compute_nir_emit(struct pipe_screen *screen, const void *shader,
    const struct opengpu_cs_shared *shared, struct opengpu_cs_program *program,
    struct opengpu_cs_image_info *images, struct opengpu_cs_texture_info *texture_info)
{
    nir_shader *nir = (nir_shader *)shader;
    struct opengpu_native_tess_texture_link textures = {0};
    struct opengpu_cs_texture_info info = {0};
    if (!texture_info || !nir || nir->info.stage != MESA_SHADER_COMPUTE ||
        !capture_samplers(nir, &textures, info.targets, &info.shadows)) {
        ralloc_free(nir);
        return -1;
    }
    const struct tgsi_token *tokens = opengpu_native_nir_to_tgsi(nir, screen);
    if (!tokens)
        return -1;
    const int ret = opengpu_cs_emit_linked_textures(tokens, shared, &textures, program, images, &info);
    tgsi_free_tokens(tokens);
    if (!ret)
        *texture_info = info;
    return ret;
}

void opengpu_native_five_stage_destroy(struct opengpu_native_five_stage *stage)
{
    if (!stage)
        return;
    tgsi_free_tokens(stage->tokens);
    free_interface_names(stage);
    free(stage);
}
