/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_FS_EMIT_H
#define OPENGPU_NATIVE_FS_EMIT_H
#include <stdint.h>
#include "opengpu_native_fragment_v2.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Separate from the legacy packed RGBA / nine-array compiler. These flags
 * describe compiler prerequisites, never authorize a device submission. */
struct opengpu_native_fs_config {
    uint32_t abi_version, thread_capacity, varying_slots, color_slots;
    uint32_t sample_transport, geometry_transport;
};
enum opengpu_native_fs_sysval {
    OPENGPU_NATIVE_FS_SAMPLE_ID = 1u,
    OPENGPU_NATIVE_FS_SAMPLE_POSITION = 2u,
    OPENGPU_NATIVE_FS_SAMPLE_MASK_IN = 4u,
    OPENGPU_NATIVE_FS_FRAG_COORD = 8u,
    OPENGPU_NATIVE_FS_VARYING = 16u,
    OPENGPU_NATIVE_FS_GEOMETRY = 32u,
    OPENGPU_NATIVE_FS_SAMPLE_QUALIFIER = 64u
};
/* Raw output/control ABI is exactly abi_version (6 or 7): four raw words per
 * MRT, depth, then control (emit/depth/color/maskWritten/sampleMask). No GUR
 * bank is implied by prefix_bytes; resources/uniforms are currently rejected. */
struct opengpu_native_fs_metadata {
    uint32_t abi_version, input_arrays, array_stride, prefix_bytes;
    uint32_t used_sysvals, output_color_mask, writes_depth, writes_sample_mask;
    uint32_t requires_sample_owner, requires_geometry_owner;
    uint32_t thread_capacity, varying_slots, color_slots;
};
struct opengpu_native_fs_program {
    struct opengpu_native_fs_metadata metadata;
    uint64_t varying_mask, sample_varying_mask;
    uint32_t code[512], words;
};
/* Bounded original Mesa TGSI stream; unsupported instructions/resources/flow
 * fail without changing *out. Capacity is the full 128/16/4 contract. Generic
 * inputs support smooth center/sample declarations on the full sample-plane
 * owner. Native coordinates use the lower-left/half-integer convention. */
int opengpu_native_fs_emit(const void *tokens, unsigned token_words,
    const struct opengpu_native_fs_config *, struct opengpu_native_fs_program *out);
/* Linked ABI7 geometry path. Flat inputs are reported as consumed varying
 * components so the caller can populate GNG1 before clipping and raster. */
int opengpu_native_fs_emit_geometry(const void *tokens, unsigned token_words,
    const struct opengpu_native_fs_config *, struct opengpu_native_fs_program *out,
    uint64_t *flat_components);
/* Portable qualification artifact: OGNSF001, fifteen LE u32 fields, raw code,
 * exact EOF. It conveys compiler output, not hardware qualification. */
int opengpu_native_fs_emit_v2(const void *tokens, unsigned token_words,
    const struct opengpu_native_fragment_reflection_v2 *,const struct opengpu_native_fragment_config_v2 *,
    struct opengpu_native_fragment_program_v2 *);
int opengpu_native_fs_write(const char *path, const struct opengpu_native_fs_program *);
#ifdef __cplusplus
}
#endif
#endif
