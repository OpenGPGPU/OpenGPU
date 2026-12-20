/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_BUFFER_TGSI_H
#define OPENGPU_BUFFER_TGSI_H
#include "pipe/p_shader_tokens.h"

/* Existing checked storage word RMW operation IDs, not global pointer AMOs. */
static inline int opengpu_storage_atomic_operation(unsigned op)
{
    switch(op) {
    case TGSI_OPCODE_ATOMXCHG: return 0;
    case TGSI_OPCODE_ATOMUADD: return 1;
    case TGSI_OPCODE_ATOMXOR: return 2;
    case TGSI_OPCODE_ATOMOR: return 3;
    case TGSI_OPCODE_ATOMAND: return 4;
    case TGSI_OPCODE_ATOMIMIN: return 5;
    case TGSI_OPCODE_ATOMIMAX: return 6;
    case TGSI_OPCODE_ATOMUMIN: return 7;
    case TGSI_OPCODE_ATOMUMAX: return 8;
    case TGSI_OPCODE_ATOMCAS: return 9;
    default: return -1;
    }
}

#endif
