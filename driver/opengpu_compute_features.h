/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_COMPUTE_FEATURES_H
#define OPENGPU_COMPUTE_FEATURES_H
#ifndef __KERNEL__
#include <stdbool.h>
#endif
#include "gpu_abi.h"
#include "opengpu_compute_resource_abi.h"
#include "opengpu_indirect_compute_abi.h"

/* ABI v1 does not guarantee that GCR1 is mapped: do not even probe its magic.
 * ABI v2 retains the legacy registers and guarantees this fixed-length record.
 * A malformed advertised record fails device initialization, not open access. */
static inline bool opengpu_read_compute_features(
    u32 id, unsigned long long mmio_bytes, void *context,
    u32 (*read_reg)(void *, u32), u32 *flags)
{
    *flags = 0;
    if ((id & 0xffffu) < GPU_ABI_COMPUTE_RESOURCE_VERSION)
        return true;
    if (mmio_bytes < OPENGPU_COMPUTE_RESOURCE_REG_L2_BANKS + 4u ||
        read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_MAGIC) !=
            OPENGPU_COMPUTE_RESOURCE_MAGIC ||
        read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_WORDS) !=
            OPENGPU_COMPUTE_RESOURCE_WORDS)
        return false;
    *flags = read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_FLAGS);
    return true;
}

/* Older image/texture command flags do not establish target5 record support.
 * The new versioned flags are meaningful only with the original command owner
 * and protected VM transport. Keep malformed/old combinations closed. */
static inline bool opengpu_compute_buffer_texture_supported(
    u32 flags, u32 capabilities, bool texture_transport)
{
    return texture_transport &&
        (capabilities & (GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE)) ==
            (GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE) &&
        (flags & (OPENGPU_COMPUTE_RESOURCE_TEXTURE_COMMANDS |
                  OPENGPU_COMPUTE_RESOURCE_BUFFER_TEXTURE_V1)) ==
            (OPENGPU_COMPUTE_RESOURCE_TEXTURE_COMMANDS |
             OPENGPU_COMPUTE_RESOURCE_BUFFER_TEXTURE_V1);
}

static inline bool opengpu_compute_buffer_images_supported(
    u32 flags, u32 capabilities, bool image_transport)
{
    return image_transport &&
        (capabilities & (GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE)) ==
            (GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE) &&
        (flags & (OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS |
                  OPENGPU_COMPUTE_RESOURCE_BUFFER_IMAGE_SIZE_V1)) ==
            (OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS |
             OPENGPU_COMPUTE_RESOURCE_BUFFER_IMAGE_SIZE_V1);
}

static inline bool opengpu_image_dimensions_supported(
    u32 flags, u32 capabilities, bool image_transport)
{
    return image_transport &&
        (capabilities & (GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE)) ==
            (GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE) &&
        (flags & (OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS |
                  OPENGPU_COMPUTE_RESOURCE_IMAGE_DIMENSIONS_V1)) ==
            (OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS |
             OPENGPU_COMPUTE_RESOURCE_IMAGE_DIMENSIONS_V1);
}

/* GCR1 bit 25 covers all three compute publishers. A legacy transport or
 * a partial probe cannot authorize a different CONTROL word. */
static inline bool opengpu_hw_compute_buffer_bounds_supported(
    u32 flags, u32 capabilities, bool storage, bool counter, bool uniform)
{
    const u32 required = OPENGPU_COMPUTE_RESOURCE_BUFFER_BOUNDS_V1 |
        OPENGPU_COMPUTE_RESOURCE_STORAGE_COMMANDS |
        OPENGPU_COMPUTE_RESOURCE_ATOMIC_COUNTER_COMMANDS |
        OPENGPU_COMPUTE_RESOURCE_UNIFORM_COMMANDS;
    const u32 transport = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE;

    return storage && counter && uniform && (flags & required) == required &&
        (capabilities & transport) == transport;
}

static inline bool opengpu_hw_compute_texel_fetch_bounds_supported(
    u32 flags, u32 capabilities, bool texture_transport)
{
    const u32 required = OPENGPU_COMPUTE_RESOURCE_TEXTURE_COMMANDS |
        OPENGPU_COMPUTE_RESOURCE_TEXEL_FETCH_BOUNDS_V1;
    const u32 transport = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE;

    return texture_transport && (flags & required) == required &&
        (capabilities & transport) == transport;
}

static inline bool opengpu_compute_checked_textures_supported(
    u32 flags, u32 capabilities, bool texture_transport)
{
    const u32 required = OPENGPU_COMPUTE_RESOURCE_TEXTURE_COMMANDS |
        OPENGPU_COMPUTE_RESOURCE_NATIVE_PROTECTED_SOURCES_V1 |
        OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_NAMESPACE_V1;
    const u32 transport = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE;

    return texture_transport && (flags & required) == required &&
        (capabilities & transport) == transport;
}

/* Independent image backings are a driver VA capability. Native descriptor
 * versions/units do not change; both services must share a protected VM. */
static inline bool opengpu_compute_image_backings_supported(
    u32 capabilities, bool storage_transport, bool image_transport)
{
    return storage_transport && image_transport &&
        (capabilities & (GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE)) ==
            (GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE);
}

/* The current shader validator bounds workgroup-wide address ranges with an
 * eight-bit batch capacity. This is a driver limit, not a hardware capacity. */
#define OPENGPU_COMPUTE_VALIDATOR_MAX_LOCAL_ITEMS 255u
#define OPENGPU_COMPUTE_LEGACY_MAX_LOCAL_ITEMS 32u

struct opengpu_compute_local_limits {
    u32 items;
    u32 axis;
    bool discovered;
};

/* Internal admission data, not a new userspace capability or pointer ABI. */
struct opengpu_compute_shared_limits {
    u32 base;
    u32 bytes;
    u32 lanes;
    bool discovered;
};

/* Only ABI v2 guarantees GCR1. Check the quantities as a coherent profile
 * before using them; the checked-product flag is needed for safe dispatch. */
static inline bool opengpu_read_compute_local_limits(
    u32 id, unsigned long long mmio_bytes, u32 flags, void *context,
    u32 (*read_reg)(void *, u32), struct opengpu_compute_local_limits *limits)
{
    u32 lanes, warps, items, axis;
    unsigned long long product;

    if (!limits)
        return false;
    if ((id & 0xffffu) < GPU_ABI_COMPUTE_RESOURCE_VERSION) {
        limits->items = OPENGPU_COMPUTE_LEGACY_MAX_LOCAL_ITEMS;
        limits->axis = OPENGPU_COMPUTE_LEGACY_MAX_LOCAL_ITEMS;
        limits->discovered = false;
        return true;
    }
    if (!read_reg || mmio_bytes < OPENGPU_COMPUTE_RESOURCE_REG_L2_BANKS + 4u ||
        !(flags & OPENGPU_COMPUTE_RESOURCE_CHECKED_LOCAL_PRODUCT))
        return false;
    lanes = read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_LANES);
    warps = read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_WARPS);
    items = read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_LOCAL_ITEMS);
    axis = read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_LOCAL_AXIS);
    product = (unsigned long long)lanes * warps;
    if (!lanes || !warps || !items || product != items ||
        axis != (items < 65535u ? items : 65535u))
        return false;
    limits->items = items < OPENGPU_COMPUTE_VALIDATOR_MAX_LOCAL_ITEMS ?
        items : OPENGPU_COMPUTE_VALIDATOR_MAX_LOCAL_ITEMS;
    limits->axis = axis < limits->items ? axis : limits->items;
    limits->discovered = true;
    return true;
}

/* Local SRAM survives between workgroups. Only a coherent, isolated GCR1
 * profile may enable the validator's workgroup-wide initialization proof.
 * ABI v1 must not touch this window, including when read_reg is NULL. */
static inline bool opengpu_read_compute_shared_limits(
    u32 id, unsigned long long mmio_bytes, u32 flags, void *context,
    u32 (*read_reg)(void *, u32), struct opengpu_compute_shared_limits *limits)
{
    struct opengpu_compute_local_limits local;
    u32 base, bytes, lanes;

    if (!limits)
        return false;
    if ((id & 0xffffu) < GPU_ABI_COMPUTE_RESOURCE_VERSION ||
        !(flags & OPENGPU_COMPUTE_RESOURCE_ONE_GROUP_PER_CU)) {
        *limits = (struct opengpu_compute_shared_limits){0};
        return true;
    }
    if (!opengpu_read_compute_local_limits(id, mmio_bytes, flags, context,
                                           read_reg, &local))
        return false;
    lanes = read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_LANES);
    base = read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_SHARED_BASE);
    bytes = read_reg(context, OPENGPU_COMPUTE_RESOURCE_REG_SHARED_BYTES);
    if (!bytes || ((base | bytes) & 3u) ||
        (unsigned long long)base + bytes > 0x100000000ull)
        return false;
    limits->base = base;
    limits->bytes = bytes;
    limits->lanes = lanes;
    limits->discovered = true;
    return true;
}

/* All three axes are checked before multiplication, keeping the product in
 * 48 bits even for a malformed caller or an internal hardware submission. */
static inline bool opengpu_compute_local_size_valid(
    const struct opengpu_compute_local_limits *limits, const u32 local[3],
    u32 *items)
{
    unsigned long long product;
    unsigned i;

    if (!limits || !local || !limits->items || !limits->axis ||
        limits->items > OPENGPU_COMPUTE_VALIDATOR_MAX_LOCAL_ITEMS ||
        limits->axis > limits->items || limits->axis > 65535u)
        return false;
    for (i = 0; i < 3; i++)
        if (!local[i] || local[i] > limits->axis)
            return false;
    product = (unsigned long long)local[0] * local[1] * local[2];
    if (product > limits->items)
        return false;
    if (items)
        *items = (u32)product;
    return true;
}

/* GCI1 is optional and unmapped when disabled. Only an explicit platform
 * declaration permits reads; ABI v2 alone does not advertise this window. */
static inline bool opengpu_read_compute_indirect_support(
    bool mapped, u32 id, unsigned long long mmio_bytes, u32 capabilities,
    const struct opengpu_compute_local_limits *local, void *context,
    u32 (*read_reg)(void *, u32), bool *supported)
{
    u32 words[OPENGPU_INDIRECT_COMPUTE_WORDS];
    unsigned i;
    if (!supported) return false;
    *supported = false;
    if (!mapped) return true;
    if ((id & 0xffffu) < GPU_ABI_COMPUTE_RESOURCE_VERSION || !read_reg ||
        !local || !local->discovered || !local->items ||
        !(capabilities & GPU_CAP_UNIFIED_COMMANDS) ||
        !(capabilities & GPU_CAP_PROTECTED_VM_STATE) ||
        mmio_bytes < OPENGPU_INDIRECT_COMPUTE_CAPABILITIES + sizeof(words))
        return false;
    for (i = 0; i < OPENGPU_INDIRECT_COMPUTE_WORDS; ++i)
        words[i] = read_reg(context, OPENGPU_INDIRECT_COMPUTE_CAPABILITIES + 4u*i);
    if (words[0] != OPENGPU_INDIRECT_COMPUTE_MAGIC ||
        words[1] != OPENGPU_INDIRECT_COMPUTE_WORDS || words[2] != 0x7fu ||
        words[3] != OPENGPU_INDIRECT_COMPUTE_OPCODE ||
        words[4] != OPENGPU_INDIRECT_COMPUTE_ARGUMENT_BYTES ||
        words[5] != OPENGPU_INDIRECT_COMPUTE_ALIGNMENT ||
        words[6] != OPENGPU_INDIRECT_COMPUTE_MAX_GROUP_COUNT ||
        words[7] != local->items)
        return false;
    *supported = true;
    return true;
}
#endif
