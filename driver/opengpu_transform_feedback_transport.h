/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENGPU_TRANSFORM_FEEDBACK_TRANSPORT_H
#define OPENGPU_TRANSFORM_FEEDBACK_TRANSPORT_H

#ifndef __KERNEL__
#include <stdbool.h>
#endif
#include "gpu_abi.h"
#include "opengpu_transform_feedback_abi.h"

#define OPENGPU_FEEDBACK_SOURCE_WORDS (5u + 4u * 16u)

static inline bool opengpu_read_transform_feedback_profile(u32 capabilities,
    unsigned long long aperture, void *registers, u32 (*read_reg)(void *, u32))
{
    static const u32 expected[] = {
        OPENGPU_TF_CAPABILITY_MAGIC,
        OPENGPU_TF_CAPABILITY_WORDS,
        OPENGPU_TF_OPCODE | (OPENGPU_TF_RECORD_VERSION << 8) | (3u << 16) |
            (OPENGPU_TF_OPCODE_HIGH_BIT << 24),
        OPENGPU_TF_RECORD_MAGIC,
        OPENGPU_TF_RECORD_BYTES,
        OPENGPU_TF_ACTIVE_OBJECTS | (OPENGPU_TF_BINDINGS << 8) |
            (OPENGPU_TF_INTERLEAVED_COMPONENTS << 16) | (OPENGPU_TF_SEPARATE_COMPONENTS << 24),
        OPENGPU_FEEDBACK_SOURCE_WORDS,
        OPENGPU_TF_FEATURE_SCOPED_OBJECTS | OPENGPU_TF_FEATURE_PAUSED_CHECKPOINTS |
            OPENGPU_TF_FEATURE_RAW_PRE_FLAT | OPENGPU_TF_FEATURE_ACKNOWLEDGED_COUNTS |
            OPENGPU_TF_FEATURE_RASTER_DISCARD | OPENGPU_TF_FEATURE_SCOPED_PUBLICATION_RECOVERY |
            OPENGPU_TF_FEATURE_COMMIT_LINE_LAST | OPENGPU_TF_FEATURE_REQUIRED_CAPTURE_LEASE,
    };
    const u32 required = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_UNIFIED_RESET | GPU_CAP_PROTECTED_VM_STATE;
    unsigned offset;

    if (!read_reg || (capabilities & required) != required ||
        aperture < OPENGPU_TF_CAPABILITIES + sizeof(expected))
        return false;
    for (offset = 0; offset < sizeof(expected); offset += sizeof(u32))
        if (read_reg(registers, OPENGPU_TF_CAPABILITIES + offset) != expected[offset / sizeof(u32)])
            return false;
    return true;
}

#endif
