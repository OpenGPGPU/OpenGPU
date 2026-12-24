/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_TEXTURE_TGSI_H
#define OPENGPU_NATIVE_TEXTURE_TGSI_H
#include <stdbool.h>
#include <string.h>
#include "opengpu_native_tess_uniform_emit.h"
#include "tgsi/tgsi_parse.h"

enum { OPENGPU_CHECKED_GATHER = 28, OPENGPU_CHECKED_FETCH_MS = 29, OPENGPU_TEXTURE_UNUSED_CHANNEL = 4 };
enum { OPENGPU_CHECKED_SAMPLER_ADDRESS = 2 };

/* A sample leaves all eight parameter pairs intact. A straight-line
 * sequence may therefore share an identical immediate 2D coordinate and
 * LOD. Unit selection, control and the actual sample are never elided.
 * Start a fresh sequence at control-flow boundaries. */
struct opengpu_checked_sample_state {
    unsigned opcode;
    struct tgsi_src_register coordinate;
};

static inline bool opengpu_checked_reuse_sample(struct opengpu_checked_sample_state *state,
    const struct tgsi_full_instruction *in)
{
    const struct tgsi_src_register *coord = &in->Src[0].Register;
    const unsigned op = in->Instruction.Opcode;
    if (in->Texture.Texture != TGSI_TEXTURE_2D || in->Texture.NumOffsets ||
        (op != TGSI_OPCODE_TEX && op != TGSI_OPCODE_TXL) || coord->File != TGSI_FILE_IMMEDIATE ||
        coord->Indirect || coord->Dimension) {
        state->opcode = 0;
        return false;
    }
    const bool reuse = state->opcode == op && !memcmp(&state->coordinate, coord, sizeof(*coord));
    state->opcode = op;
    state->coordinate = *coord;
    return reuse;
}

static inline bool opengpu_checked_sampler_indirect(const struct tgsi_ind_register *address)
{
    return address->File == TGSI_FILE_ADDRESS && address->Index == OPENGPU_CHECKED_SAMPLER_ADDRESS &&
           !address->Swizzle && !address->ArrayID;
}

static inline unsigned opengpu_checked_texture_function(unsigned opcode)
{
    switch (opcode) {
    case TGSI_OPCODE_TEX:
    case TGSI_OPCODE_TEX2:
    case TGSI_OPCODE_TXL:
    case TGSI_OPCODE_TXL2: return 4;
    case TGSI_OPCODE_TXF:
    case TGSI_OPCODE_TXF_LZ: return 5;
    case TGSI_OPCODE_TXQ: return 6;
    case TGSI_OPCODE_TG4: return OPENGPU_CHECKED_GATHER;
    default: return 0;
    }
}

struct opengpu_checked_gather_shape {
    bool cube, array, shadow;
};

static inline bool opengpu_checked_gather_decode_shape(unsigned target, struct opengpu_checked_gather_shape *shape)
{
    *shape = (struct opengpu_checked_gather_shape){0};
    switch (target) {
    case TGSI_TEXTURE_2D: break;
    case TGSI_TEXTURE_2D_ARRAY: shape->array = true; break;
    case TGSI_TEXTURE_CUBE: shape->cube = true; break;
    case TGSI_TEXTURE_CUBE_ARRAY: shape->cube = shape->array = true; break;
    case TGSI_TEXTURE_SHADOW2D: shape->shadow = true; break;
    case TGSI_TEXTURE_SHADOW2D_ARRAY: shape->shadow = shape->array = true; break;
    case TGSI_TEXTURE_SHADOWCUBE: shape->shadow = shape->cube = true; break;
    case TGSI_TEXTURE_SHADOWCUBE_ARRAY: shape->shadow = shape->cube = shape->array = true; break;
    default: return false;
    }
    return true;
}

static inline unsigned opengpu_checked_texture_sources(unsigned opcode)
{
    return opcode == TGSI_OPCODE_TG4 || opcode == TGSI_OPCODE_TEX2 || opcode == TGSI_OPCODE_TXL2 ? 3u : 2u;
}

static inline unsigned opengpu_checked_texture_reference_channel(unsigned target)
{
    switch (target) {
    case TGSI_TEXTURE_SHADOW1D:
    case TGSI_TEXTURE_SHADOW1D_ARRAY:
    case TGSI_TEXTURE_SHADOW2D: return 2;
    case TGSI_TEXTURE_SHADOW2D_ARRAY: return 3;
    case TGSI_TEXTURE_SHADOWCUBE: return 3;
    case TGSI_TEXTURE_SHADOWCUBE_ARRAY: return 0;
    default: return OPENGPU_TEXTURE_UNUSED_CHANNEL;
    }
}

static inline bool opengpu_checked_texture_cube(unsigned target)
{
    return target == TGSI_TEXTURE_CUBE || target == TGSI_TEXTURE_CUBE_ARRAY ||
        target == TGSI_TEXTURE_SHADOWCUBE || target == TGSI_TEXTURE_SHADOWCUBE_ARRAY;
}

static inline bool opengpu_checked_texture_1d_array(unsigned target)
{
    return target == TGSI_TEXTURE_1D_ARRAY || target == TGSI_TEXTURE_SHADOW1D_ARRAY;
}

/* One-dimensional textures use a one-row native 2D image or array. */
static inline bool opengpu_checked_texture_single_row(unsigned target)
{
    return target == TGSI_TEXTURE_1D || target == TGSI_TEXTURE_SHADOW1D ||
        opengpu_checked_texture_1d_array(target);
}

static inline bool opengpu_checked_texture_array(unsigned target)
{
    return opengpu_checked_texture_1d_array(target) || target == TGSI_TEXTURE_2D_ARRAY ||
        target == TGSI_TEXTURE_SHADOW2D_ARRAY || target == TGSI_TEXTURE_2D_ARRAY_MSAA ||
        target == TGSI_TEXTURE_CUBE_ARRAY || target == TGSI_TEXTURE_SHADOWCUBE_ARRAY;
}

static inline unsigned opengpu_checked_texture_layer_channel(unsigned target)
{
    if (opengpu_checked_texture_1d_array(target))
        return 1;
    return opengpu_checked_texture_cube(target) ? 3 : 2;
}

static inline bool opengpu_checked_texture_multisample(unsigned target)
{
    return target == TGSI_TEXTURE_2D_MSAA || target == TGSI_TEXTURE_2D_ARRAY_MSAA;
}

static inline unsigned opengpu_checked_texture_emit_function(unsigned opcode, unsigned target)
{
    return opcode == TGSI_OPCODE_TXF && opengpu_checked_texture_multisample(target)
        ? OPENGPU_CHECKED_FETCH_MS : opengpu_checked_texture_function(opcode);
}

static inline unsigned opengpu_checked_texture_size_mask(unsigned target)
{
    switch (target) {
    case TGSI_TEXTURE_1D:
    case TGSI_TEXTURE_SHADOW1D:
    case TGSI_TEXTURE_BUFFER: return 1u;
    case TGSI_TEXTURE_1D_ARRAY:
    case TGSI_TEXTURE_SHADOW1D_ARRAY:
    case TGSI_TEXTURE_2D:
    case TGSI_TEXTURE_CUBE:
    case TGSI_TEXTURE_SHADOWCUBE:
    case TGSI_TEXTURE_SHADOW2D:
    case TGSI_TEXTURE_2D_MSAA: return 3u;
    case TGSI_TEXTURE_2D_ARRAY:
    case TGSI_TEXTURE_3D:
    case TGSI_TEXTURE_SHADOW2D_ARRAY:
    case TGSI_TEXTURE_2D_ARRAY_MSAA:
    case TGSI_TEXTURE_SHADOWCUBE_ARRAY:
    case TGSI_TEXTURE_CUBE_ARRAY: return 7u;
    default: return 0;
    }
}

static inline unsigned opengpu_checked_texture_result_component(unsigned target,
    unsigned function, bool shadow, unsigned component)
{
    if (shadow)
        return 0;
    /* The native size result is width, height, layers. */
    if (function == 6 && component == 1 && opengpu_checked_texture_1d_array(target))
        return 2;
    return component;
}

static inline bool opengpu_checked_texture_token(unsigned opcode, const struct tgsi_instruction_texture *texture)
{
    const unsigned function = opengpu_checked_texture_function(opcode);
    if (texture->Padding ||
        (texture->ReturnType != TGSI_RETURN_TYPE_FLOAT && texture->ReturnType != TGSI_RETURN_TYPE_UINT &&
         texture->ReturnType != TGSI_RETURN_TYPE_SINT))
        return false;
    if (function == OPENGPU_CHECKED_GATHER) {
        struct opengpu_checked_gather_shape shape;
        return opengpu_checked_gather_decode_shape(texture->Texture, &shape) &&
            (!shape.shadow || texture->ReturnType == TGSI_RETURN_TYPE_FLOAT) &&
            (!texture->NumOffsets || (!shape.cube && (texture->NumOffsets == 1 || texture->NumOffsets == 4)));
    }
    if (texture->NumOffsets && (texture->NumOffsets != 1 || (function != 4 && function != 5) ||
        texture->Texture == TGSI_TEXTURE_BUFFER || opengpu_checked_texture_cube(texture->Texture) ||
        opengpu_checked_texture_multisample(texture->Texture)))
        return false;
    if (function == 6)
        return opengpu_checked_texture_size_mask(texture->Texture) != 0;
    if (opengpu_checked_texture_multisample(texture->Texture))
        return opcode == TGSI_OPCODE_TXF;
    if (texture->Texture == TGSI_TEXTURE_SHADOWCUBE_ARRAY)
        return opcode == TGSI_OPCODE_TEX2 && texture->ReturnType == TGSI_RETURN_TYPE_FLOAT;
    if (texture->Texture == TGSI_TEXTURE_SHADOWCUBE)
        return opcode == TGSI_OPCODE_TEX && texture->ReturnType == TGSI_RETURN_TYPE_FLOAT;
    if (texture->Texture == TGSI_TEXTURE_SHADOW2D_ARRAY)
        return opcode == TGSI_OPCODE_TEX && texture->ReturnType == TGSI_RETURN_TYPE_FLOAT;
    if (texture->Texture == TGSI_TEXTURE_SHADOW2D || texture->Texture == TGSI_TEXTURE_SHADOW1D ||
        texture->Texture == TGSI_TEXTURE_SHADOW1D_ARRAY)
        return (opcode == TGSI_OPCODE_TEX || opcode == TGSI_OPCODE_TXL) &&
            texture->ReturnType == TGSI_RETURN_TYPE_FLOAT;
    if (opcode == TGSI_OPCODE_TEX2)
        return false;
    if (opcode == TGSI_OPCODE_TXL2)
        return texture->Texture == TGSI_TEXTURE_CUBE_ARRAY;
    if (texture->Texture == TGSI_TEXTURE_CUBE_ARRAY)
        return opcode == TGSI_OPCODE_TEX;
    if (texture->Texture == TGSI_TEXTURE_CUBE)
        return function == 4;
    if (texture->Texture == TGSI_TEXTURE_BUFFER)
        return function == 5;
    if (texture->Texture == TGSI_TEXTURE_3D)
        return function == 4 || function == 5;
    return function && (texture->Texture == TGSI_TEXTURE_1D || texture->Texture == TGSI_TEXTURE_1D_ARRAY ||
        texture->Texture == TGSI_TEXTURE_2D || texture->Texture == TGSI_TEXTURE_2D_ARRAY);
}

/* Offset tokens precede the declared source and destination registers. Check
 * them before handing the complete instruction to Mesa's parser. */
static inline bool opengpu_checked_texture_offsets(const struct tgsi_token *tokens, unsigned available, unsigned count)
{
    if (count > available)
        return false;
    for (unsigned i = 0; i < count; ++i) {
        struct tgsi_texture_offset offset;
        memcpy(&offset, tokens + i, sizeof(offset));
        if (offset.Padding || offset.Index < 0 ||
            (offset.File != TGSI_FILE_IMMEDIATE && (count != 1 ||
              (offset.File != TGSI_FILE_TEMPORARY && offset.File != TGSI_FILE_INPUT &&
               offset.File != TGSI_FILE_CONSTANT && offset.File != TGSI_FILE_SYSTEM_VALUE))))
            return false;
    }
    return true;
}

/* Ordinary samples and integer fetches use one signed nibble per spatial
 * axis in captured word 13. A layer or shadow reference is never an axis.
 * Gather has separate runtime and four-offset forms below. */
static inline bool opengpu_checked_texel_offset(const struct tgsi_full_instruction *in,
    const uint32_t (*immediates)[4], unsigned immediate_count, uint32_t *packed)
{
    *packed = 0;
    if (!in->Texture.NumOffsets)
        return true;
    const struct tgsi_texture_offset *offset = in->TexOffsets;
    if (in->Texture.NumOffsets != 1 || offset->File != TGSI_FILE_IMMEDIATE ||
        (unsigned)offset->Index >= immediate_count || offset->Padding)
        return false;
    const unsigned target = in->Texture.Texture;
    const unsigned axes = opengpu_checked_texture_single_row(target) ? 1 : target == TGSI_TEXTURE_3D ? 3 : 2;
    const unsigned channels[] = {offset->SwizzleX, offset->SwizzleY, offset->SwizzleZ};
    uint32_t word = 0;
    for (unsigned axis = 0; axis < axes; ++axis) {
        const uint32_t value = immediates[offset->Index][channels[axis]];
        if (value + 8u > 15u)
            return false;
        word |= (value & 15u) << (4 * axis);
    }
    *packed = word;
    return true;
}

struct opengpu_checked_gather {
    unsigned control, channels[6], reference_source;
    uint32_t offset_words[2];
    struct tgsi_full_src_register runtime_offset;
};

static inline bool opengpu_checked_gather_plan(const struct tgsi_full_instruction *in,
    const uint32_t (*immediates)[4], unsigned immediate_count, struct opengpu_checked_gather *plan)
{
    struct opengpu_checked_gather_shape shape;
    if (!opengpu_checked_gather_decode_shape(in->Texture.Texture, &shape))
        return false;
    const bool separate_reference = shape.cube && shape.array && shape.shadow;
    const struct tgsi_src_register *selection = &in->Src[1].Register;
    unsigned component = 0;
    if (!separate_reference) {
        if (selection->File != TGSI_FILE_IMMEDIATE || selection->Indirect || selection->Dimension ||
            (unsigned)selection->Index >= immediate_count)
            return false;
        component = immediates[selection->Index][selection->SwizzleX];
        if (component > 3 || (shape.shadow && component))
            return false;
    }
    const unsigned offsets = in->Texture.NumOffsets;
    const unsigned mode = offsets == 4 ? 2 : offsets;
    *plan = (struct opengpu_checked_gather){
        .control = component << 5 | mode << 3 | (unsigned)shape.shadow << 2,
        .channels = {0, 1, shape.cube ? 2 : OPENGPU_TEXTURE_UNUSED_CHANNEL,
            shape.array ? (shape.cube ? 3 : 2) : OPENGPU_TEXTURE_UNUSED_CHANNEL,
            shape.shadow ? (separate_reference ? 0 : (shape.cube || shape.array ? 3 : 2))
                         : OPENGPU_TEXTURE_UNUSED_CHANNEL, OPENGPU_TEXTURE_UNUSED_CHANNEL},
        .reference_source = separate_reference ? 1 : 0,
    };
    for (unsigned i = 0; i < offsets; ++i) {
        const struct tgsi_texture_offset *offset = &in->TexOffsets[i];
        if (offset->File != TGSI_FILE_IMMEDIATE) {
            plan->runtime_offset.Register = (struct tgsi_src_register){
                .File = offset->File, .Index = offset->Index,
                .SwizzleX = offset->SwizzleX, .SwizzleY = offset->SwizzleY,
            };
            continue;
        }
        if ((unsigned)offset->Index >= immediate_count)
            return false;
        const uint32_t x = immediates[offset->Index][offset->SwizzleX];
        const uint32_t y = immediates[offset->Index][offset->SwizzleY];
        if (x + 8u > 15u || y + 8u > 15u)
            return false;
        const uint32_t packed = (x & 15u) | ((y & 15u) << 4);
        plan->offset_words[i / 2] |= packed << (8 * (i % 2));
    }
    return true;
}

struct opengpu_checked_texture_views {
    uint32_t declared;
    uint8_t targets[OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE];
};

static inline int opengpu_checked_texture_view(struct opengpu_checked_texture_views *views,
    unsigned first, unsigned last, unsigned target)
{
    struct opengpu_checked_gather_shape shape;
    if (first > last || last >= OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE ||
        (target != TGSI_TEXTURE_BUFFER && target != TGSI_TEXTURE_3D && !opengpu_checked_texture_single_row(target) &&
         !opengpu_checked_texture_multisample(target) &&
         !opengpu_checked_gather_decode_shape(target, &shape)))
        return -1;
    const uint32_t mask = (UINT32_MAX << first) & (UINT32_MAX >> (31u - last));
    if (views->declared & mask)
        return -1;
    views->declared |= mask;
    for (unsigned slot = first; slot <= last; ++slot)
        views->targets[slot] = target;
    return 0;
}

static inline bool opengpu_checked_texture_view_matches(const struct opengpu_checked_texture_views *views,
    unsigned slot, unsigned target)
{
    /* Preserve the legacy implicit 2D view. Other targets need a declaration. */
    return (views->declared & (UINT32_C(1) << slot)) ? views->targets[slot] == target
                                                   : target == TGSI_TEXTURE_2D;
}

static inline bool opengpu_checked_texture_operand(const struct tgsi_full_src_register *source,
    const struct opengpu_native_tess_texture_link *link, const struct opengpu_checked_texture_views *views,
    uint32_t declared, unsigned target, unsigned *operand)
{
    const struct tgsi_src_register *sampler = &source->Register;
    const unsigned slot = (unsigned)sampler->Index;
    if (!link || sampler->File != TGSI_FILE_SAMPLER || sampler->Dimension ||
        slot >= OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE)
        return false;
    const unsigned length = sampler->Indirect ? link->array_remaining[slot] : 1u;
    const unsigned unit = link->units[slot];
    if (!length || length > 16u || length > OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE - slot ||
        unit >= OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS ||
        (sampler->Indirect && (!opengpu_checked_sampler_indirect(&source->Indirect) ||
                              length > OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS - unit)))
        return false;
    for (unsigned i = 0; i < length; ++i) {
        const unsigned element = slot + i;
        if (!(declared & link->samplers & (UINT32_C(1) << element)) || link->units[element] != unit + i ||
            !opengpu_checked_texture_view_matches(views, element, target))
            return false;
    }
    *operand = sampler->Indirect ? unit | (length << 7) : unit;
    return true;
}

static inline int opengpu_checked_texture_link(const struct opengpu_native_tess_texture_link *texture)
{
    if (!texture)
        return 0;
    for (unsigned slot = 0; slot < OPENGPU_SIX_STAGE_TEXTURE_MAX_BINDINGS_PER_STAGE; ++slot) {
        unsigned limit = texture->samplers & (UINT32_C(1) << slot) ?
            OPENGPU_SIX_STAGE_TEXTURE_MAX_COMBINED_BINDINGS : 1u;
        if (texture->units[slot] >= limit)
            return 0;
    }
    return 1;
}
#endif
