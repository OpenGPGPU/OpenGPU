/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_VISIBILITY_QUERY_FEATURES_H
#define OPENGPU_VISIBILITY_QUERY_FEATURES_H
#ifndef __KERNEL__
#include <stdbool.h>
#endif
#include "gpu_abi.h"
#include "opengpu_visibility_query_abi.h"

/* GQV1 is an optional aperture. The platform declaration guarantees that it
 * is safe to read, while the record establishes the supported targets. */
static inline bool opengpu_read_visibility_query_features(
    bool mapped, u32 capabilities, unsigned long long mmio_bytes, void *context,
    u32 (*read_reg)(void *, u32), u32 *features)
{
    const u32 required_caps = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE |
        GPU_CAP_UNIFIED_RESET;
    const u32 required_features = OPENGPU_QUERY_EXACT | OPENGPU_QUERY_CONSERVATIVE |
        OPENGPU_QUERY_BOUNDED_RECORD | OPENGPU_QUERY_CONTEXT_ROOT_COOKIE |
        OPENGPU_QUERY_ORDERED_PUBLICATION;
    const u32 expected[] = {
        OPENGPU_QUERY_CAPABILITY_MAGIC,
        OPENGPU_QUERY_CAPABILITY_WORDS,
        OPENGPU_QUERY_CAPABILITY_OPCODES,
        OPENGPU_QUERY_RECORD_MAGIC,
        OPENGPU_QUERY_RECORD_BYTES,
        OPENGPU_QUERY_ACTIVE_CONTEXTS,
        OPENGPU_QUERY_CAPABILITY_COMPLETION_FORMAT,
    };
    const u32 base = OPENGPU_QUERY_CAPABILITIES;
    u32 actual;

    *features = 0;
    if (!mapped)
        return true;
    if (!read_reg || (capabilities & required_caps) != required_caps ||
        mmio_bytes < base + 4u * OPENGPU_QUERY_CAPABILITY_WORDS)
        return false;
    for (unsigned int i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i)
        if (read_reg(context, base + 4u * i) != expected[i])
            return false;
    actual = read_reg(context, base + 4u * OPENGPU_QUERY_CAPABILITY_FEATURES_WORD);
    if ((actual & ~OPENGPU_QUERY_COUNTED) != required_features)
        return false;
    *features = actual;
    return true;
}

#endif
