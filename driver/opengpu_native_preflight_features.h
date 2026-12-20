/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_PREFLIGHT_FEATURES_H
#define OPENGPU_NATIVE_PREFLIGHT_FEATURES_H
#ifndef __KERNEL__
#include <stdbool.h>
#include <stddef.h>
#endif
#include "gpu_abi.h"
#include "opengpu_compute_resource_abi.h"
#include "opengpu_native_preflight_abi.h"
#include "opengpu_native_binned_abi.h"
#include "opengpu_texture_image_format_abi.h"

/* GCR1 is guaranteed only by ABI >= 2. Its presence bit guarantees GNP1;
 * no unadvertised optional MMIO address is probed. Every GNP1 field is exact:
 * unknown record sizes, features and reserved values fail
 * device initialization. This is metadata preflight; physical/CPU immutability is separate. */
static inline bool opengpu_read_native_preflight_features(
    u32 id, u32 resource_flags, u32 capabilities, unsigned long long mmio_bytes,
    void *context, u32 (*read_reg)(void *, u32), bool *transport, bool *fragment_buffers,
    bool *vertex_bounds, bool *texel_fetch_bounds)
{
    const u32 expected[] = {
        OPENGPU_NATIVE_PREFLIGHT_MAGIC,
        OPENGPU_NATIVE_PREFLIGHT_WORDS,
        OPENGPU_NATIVE_PREFLIGHT_JOB_BYTES,
        OPENGPU_NATIVE_PREFLIGHT_FRAME_BYTES,
        OPENGPU_NATIVE_PREFLIGHT_DRAW_BYTES,
        OPENGPU_NATIVE_PREFLIGHT_STATE_BYTES,
        OPENGPU_NATIVE_PREFLIGHT_FEATURES,
        0u
    };
    const u32 required = GPU_CAP_UNIFIED_COMMANDS | GPU_CAP_PROTECTED_VM_STATE;
    unsigned int i;

    const u32 buffer_flags = OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS |
        OPENGPU_COMPUTE_RESOURCE_STORAGE_COMMANDS | OPENGPU_COMPUTE_RESOURCE_STORAGE_ATOMICS |
        OPENGPU_COMPUTE_RESOURCE_ATOMIC_COUNTER_COMMANDS;
    bool buffers = false, bounded = false, texels = false;

    if (texel_fetch_bounds)
        *texel_fetch_bounds = false;

    if (vertex_bounds)
        *vertex_bounds = false;

    if (fragment_buffers)
        *fragment_buffers = false;
    if (!transport)
        return false;
    *transport = false;
    if (!(resource_flags & OPENGPU_COMPUTE_RESOURCE_NATIVE_DESCRIPTOR_PREFLIGHT_V1))
        return true;
    if ((id & 0xffffu) < GPU_ABI_COMPUTE_RESOURCE_VERSION ||
        (capabilities & required) != required || !read_reg ||
        mmio_bytes < OPENGPU_NATIVE_PREFLIGHT_REG_RESERVED + 4u)
        return false;
    for (i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        u32 address = OPENGPU_NATIVE_PREFLIGHT_CAPABILITIES + 4u * i;
        u32 actual = read_reg(context, address);
        if (address == OPENGPU_NATIVE_PREFLIGHT_REG_FEATURES) {
            buffers = !!(actual & OPENGPU_NATIVE_PREFLIGHT_FRAGMENT_BUFFERS);
            bounded = !!(actual & OPENGPU_NATIVE_PREFLIGHT_VERTEX_BOUNDS);
            texels = !!(actual & OPENGPU_NATIVE_PREFLIGHT_TEXEL_FETCH_BOUNDS);
            if (buffers && (resource_flags & buffer_flags) != buffer_flags)
                return false;
            if ((bounded || texels) && !(resource_flags & OPENGPU_COMPUTE_RESOURCE_NATIVE_PROTECTED_SOURCES_V1))
                return false;
            actual &= ~(OPENGPU_NATIVE_PREFLIGHT_FRAGMENT_BUFFERS | OPENGPU_NATIVE_PREFLIGHT_VERTEX_BOUNDS |
                        OPENGPU_NATIVE_PREFLIGHT_TEXEL_FETCH_BOUNDS);
        }
        if (actual != expected[i])
            return false;
    }
    *transport = true;
    if (fragment_buffers)
        *fragment_buffers = buffers;
    if (vertex_bounds)
        *vertex_bounds = bounded;
    if (texel_fetch_bounds)
        *texel_fetch_bounds = texels;
    return true;
}

static inline bool opengpu_read_native_preflight_support(
    u32 id, u32 resource_flags, u32 capabilities, unsigned long long mmio_bytes,
    void *context, u32 (*read_reg)(void *, u32), bool *transport)
{
    return opengpu_read_native_preflight_features(id, resource_flags, capabilities,
        mmio_bytes, context, read_reg, transport, 0, 0, 0);
}

/* Verified GNP1 implies native input discovery and the GTF1 aperture.
 * Older format catalogs keep their original admission policy. */
static inline bool opengpu_native_compressed_texture_formats_supported(
    bool native_preflight, unsigned long long mmio_bytes, void *context,
    u32 (*read_reg)(void *, u32))
{
    const u32 base = OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITIES;
    const u32 expected[] = {
        OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITY_MAGIC,
        OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITY_WORDS,
        1u,
        OPENGPU_TEXTURE_FORMAT_BITS,
        OPENGPU_TEXTURE_FORMAT_COMPRESSED_SRGB8_ALPHA8_ASTC_12x12_KHR + 1u,
        0xffffffffu, 0xffffffffu,
        OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAP_IMAGE_SWIZZLE |
            OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAP_COUNT_AUTHORITATIVE
    };

    if (!native_preflight || !read_reg || mmio_bytes < base + sizeof(expected))
        return false;
    for (unsigned int i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        const u32 word = read_reg(context, base + 4u * i);
        if (i == OPENGPU_NATIVE_BINNED_TEXTURE_FORMAT_CAPABILITY_COUNT_WORD) {
            if (word < expected[i] || word > (1u << OPENGPU_TEXTURE_FORMAT_BITS))
                return false;
        } else if (word != expected[i])
            return false;
    }
    return true;
}

/* The verified sample transport uses native vertex input and the GDB1 aperture. */
static inline bool opengpu_native_indexed_blend_supported(
    bool native_sample, unsigned long long mmio_bytes, void *context,
    u32 (*read_reg)(void *, u32))
{
    const u32 base = OPENGPU_NATIVE_BINNED_BLEND_CAPABILITIES;
    const u32 expected[] = {
        OPENGPU_NATIVE_BINNED_BLEND_CAPABILITY_MAGIC,
        OPENGPU_NATIVE_BINNED_BLEND_CAPABILITY_WORDS,
        6u, 4u, 0x7fffu, 0x1fu,
        OPENGPU_NATIVE_BINNED_BLEND_CAP_INDEPENDENT_ENABLE |
            OPENGPU_NATIVE_BINNED_BLEND_CAP_INDEPENDENT_FACTORS |
            OPENGPU_NATIVE_BINNED_BLEND_CAP_INDEPENDENT_EQUATIONS |
            OPENGPU_NATIVE_BINNED_BLEND_CAP_INDEPENDENT_MASKS |
            OPENGPU_NATIVE_BINNED_BLEND_CAP_SHARED_CONSTANT |
            OPENGPU_NATIVE_BINNED_BLEND_CAP_INTEGER_BYPASS |
            OPENGPU_NATIVE_BINNED_BLEND_CAP_SRGB_LINEAR,
        0u,
    };

    if (!native_sample || !read_reg || mmio_bytes < base + sizeof(expected))
        return false;
    for (unsigned int i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i)
        if (read_reg(context, base + sizeof(u32) * i) != expected[i])
            return false;
    return true;
}

/* GTX1 advertises the optional GTO1 aperture before the driver reads it. */
static inline u32 opengpu_native_texture_operation_discovery(
    bool native_preflight, unsigned long long mmio_bytes, void *context,
    u32 (*read_reg)(void *, u32), bool *gather, bool *multisample_fetch)
{
    const u32 texture = OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITIES;
    const u32 operations = OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITIES;
    const u32 sample = 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_SAMPLE;
    const u32 fetch = 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPTURED_FETCH;
    const u32 multisample = 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_MULTISAMPLE_FETCH;
    const u32 parameters = 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_PARAMETERS;
    const u32 gather_function = 1u << OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_GATHER;
    const u32 interleaved = OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_INTERLEAVED_MULTISAMPLE;
    const u32 packed_stencil = OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_PACKED_STENCIL;

    const u32 supported_features = OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FIXED_DEPTH_FILTERING |
        OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FP32_FILTERING |
        OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FRAGMENT_SAMPLER_ARRAYS | interleaved | packed_stencil;

    if (gather)
        *gather = false;
    if (multisample_fetch)
        *multisample_fetch = false;
    if (native_preflight && read_reg &&
        mmio_bytes >= operations + 4u * OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_WORDS &&
        read_reg(context, texture) == OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITY_MAGIC &&
        read_reg(context, texture + 4u) == OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITY_WORDS &&
        (read_reg(context, texture + 4u * OPENGPU_NATIVE_BINNED_TEXTURE_CAPABILITY_FEATURES_WORD) &
            OPENGPU_NATIVE_BINNED_TEXTURE_CAP_OPERATION_DISCOVERY) &&
        read_reg(context, operations) == OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_MAGIC &&
        read_reg(context, operations + 4u) == OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_WORDS &&
        read_reg(context, operations + 4u * OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_VERSION_WORD) ==
            OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_VERSION) {
        const u32 functions = read_reg(context, operations +
            4u * OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_SCALAR_FUNCTIONS_WORD) &
            read_reg(context, operations + 4u * OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_VECTOR_FUNCTIONS_WORD);
        if (!(functions & sample))
            return 0;
        if ((gather || multisample_fetch) && (functions & parameters) &&
            (read_reg(context, operations + 4u * OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_PARAMETER_PAIRS_WORD) &
             0xffu) == 0xffu) {
            if (gather)
                *gather = !!(functions & gather_function);
            if (multisample_fetch)
                *multisample_fetch = !!(functions & multisample);
        }
        u32 features = read_reg(context, operations +
            4u * OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_FEATURES_WORD) & supported_features;
        if (!(functions & multisample))
            features &= ~interleaved;
        if (features & packed_stencil) {
            const u32 count = read_reg(context, operations +
                4u * OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAPABILITY_FORMAT_COUNT_WORD);
            if (!(functions & fetch) || count <= OPENGPU_TEXTURE_FORMAT_X32_STENCIL8_X24 ||
                count > (1u << OPENGPU_TEXTURE_FORMAT_BITS))
                features &= ~packed_stencil;
        }
        return features;
    }
    return 0;
}

static inline u32 opengpu_native_texture_operation_features(
    bool native_preflight, unsigned long long mmio_bytes, void *context,
    u32 (*read_reg)(void *, u32))
{
    return opengpu_native_texture_operation_discovery(native_preflight, mmio_bytes, context, read_reg, 0, 0);
}

static inline bool opengpu_native_fixed_depth_filtering_supported(
    bool native_preflight, unsigned long long mmio_bytes, void *context,
    u32 (*read_reg)(void *, u32))
{
    return opengpu_native_texture_operation_features(native_preflight, mmio_bytes, context, read_reg) &
        OPENGPU_NATIVE_BINNED_TEXTURE_OPERATION_CAP_FIXED_DEPTH_FILTERING;
}
#endif
