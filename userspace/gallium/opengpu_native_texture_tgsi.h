/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_TEXTURE_TGSI_H
#define OPENGPU_NATIVE_TEXTURE_TGSI_H
#include "opengpu_native_tess_uniform_emit.h"
#include "pipe/p_shader_tokens.h"

static inline unsigned opengpu_checked_texture_function(unsigned opcode)
{
    switch (opcode) {
    case TGSI_OPCODE_TEX:
    case TGSI_OPCODE_TXL: return 4;
    case TGSI_OPCODE_TXF:
    case TGSI_OPCODE_TXF_LZ: return 5;
    case TGSI_OPCODE_TXQ: return 6;
    default: return 0;
    }
}

static inline int opengpu_checked_texture_token(const struct tgsi_instruction_texture *texture)
{
    return texture->Texture == TGSI_TEXTURE_2D && !texture->NumOffsets && !texture->Padding &&
        (texture->ReturnType == TGSI_RETURN_TYPE_FLOAT || texture->ReturnType == TGSI_RETURN_TYPE_UINT ||
         texture->ReturnType == TGSI_RETURN_TYPE_SINT);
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
