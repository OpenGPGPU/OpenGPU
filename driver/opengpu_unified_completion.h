/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_UNIFIED_COMPLETION_H
#define OPENGPU_UNIFIED_COMPLETION_H

#include "gpu_abi.h"

/* Most unified engines report transferred bytes. Visibility queries instead
 * return a two-bit value/availability pair in the same completion field.
 * A true value cannot be observed before it is available. */
static inline int opengpu_unified_completion_data_valid(u32 opcode,
    unsigned long long data, unsigned long long expected_bytes)
{
    if (opcode >= GPU_UCMD_OP_QUERY_BEGIN && opcode <= GPU_UCMD_OP_QUERY_RESULT)
        return !(data & ~3ull) && (!(data & 1ull) || (data & 2ull));
    return data == expected_bytes;
}

/* GDF1 has one device-wide reader. Firmware handoff and every discard
 * must leave the queue empty before another command can reuse a tag. */
static inline int opengpu_fault_history_clear(void *context,
    u32 (*read_reg)(void *, u32), void (*write_reg)(void *, u32, u32))
{
    u32 status = read_reg(context, GPU_REG_UCMD_FAULT_STATUS);
    u32 count = GPU_UCMD_FAULT_COUNT(status);

    if (!status)
        return 1;
    if (!count || count > 8)
        return 0;
    while (count--)
        write_reg(context, GPU_REG_UCMD_FAULT_POP, 1);
    return !read_reg(context, GPU_REG_UCMD_FAULT_STATUS);
}

static inline int opengpu_fault_history_init(u32 caps, unsigned long long size,
    void *context, u32 (*read_reg)(void *, u32), void (*write_reg)(void *, u32, u32))
{
    return (caps & GPU_CAP_UNIFIED_COMMANDS) && size >= GPU_REG_UCMD_FAULT_POP + 4 &&
        read_reg(context, GPU_REG_UCMD_COMPLETION_POP) == GPU_REG_UCMD_FAULT_MAGIC &&
        read_reg(context, GPU_REG_UCMD_FAULT_MAGIC) == GPU_UCMD_FAULT_MAGIC &&
        opengpu_fault_history_clear(context, read_reg, write_reg);
}

/* While the completion is held, no later result can enter the log. A
 * backlog, overflow or mismatch makes attribution ambiguous: drop the
 * diagnostic and preserve the independently validated fence result. */
static inline int opengpu_fault_history_capture(void *context,
    u32 (*read_reg)(void *, u32), void (*write_reg)(void *, u32, u32),
    u32 completion, unsigned long long processed, unsigned long long *cycles)
{
    if (read_reg(context, GPU_REG_UCMD_FAULT_STATUS) != 1 ||
        read_reg(context, GPU_REG_UCMD_FAULT_COMPLETION) != completion ||
        read_reg(context, GPU_REG_UCMD_FAULT_BYTES_LO) != (u32)processed ||
        read_reg(context, GPU_REG_UCMD_FAULT_BYTES_HI) != (u32)(processed >> 32))
        return 0;
    *cycles = read_reg(context, GPU_REG_UCMD_FAULT_TIME_LO);
    *cycles |= (unsigned long long)read_reg(context, GPU_REG_UCMD_FAULT_TIME_HI) << 32;
    write_reg(context, GPU_REG_UCMD_FAULT_POP, 1);
    return !read_reg(context, GPU_REG_UCMD_FAULT_STATUS);
}

#endif
