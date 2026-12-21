/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENGPU_NATIVE_PROGRAM_SNAPSHOT_H
#define OPENGPU_NATIVE_PROGRAM_SNAPSHOT_H
#include <linux/types.h>
#include "opengpu_drm.h"
struct opengpu_private_snapshot;
struct opengpu_native_program_profile {
    u64 staging_bytes;
    u32 capacity, stage, version, attributes, varyings, colors;
    bool scalar_fpu, owned_uniforms;
    /* Explicit only for a validated GS-to-FS owner. Default native VS/FS
     * publication still rejects version 5 and exposes no geometry inputs. */
    bool geometry_inputs;
    /* Kernel-discovered GSS1 transport, never supplied by raw user metadata. */
    bool sample_inputs;
    /* Independently verified ordinary PrimitiveID transport. This internal
     * owner prerequisite is not derived from GSS1 or compiler metadata. */
    bool primitive_inputs;
    /* Independent verified GS pixel-rate mask-control transport. Neither the
     * old geometry/sample permission nor compiler metadata grants this flag. */
    bool geometry_pixel_mask;
    bool fragment_interpolation;
    bool direct_texture_root;
    bool fragment_sampler_arrays;
    u32 texture_units[3];
    /* Derived from this GFS state's typed GIR1/GIR2 source, never from RX code. */
    u32 fragment_readable, fragment_writable;
    bool fragment_counter;
    u32 fragment_image_readable, fragment_image_writable;
    u32 fragment_image_atomics, fragment_float_exchange, fragment_buffer_images, fragment_image_dimensions;
};
struct opengpu_native_program_snapshot {
    u32 segment, entry_offset;
};
/* The caller retains the original local GEM, checks its full view bounds and
 * waits all producer reservations before calling. copy_source reads exactly
 * those stable original bytes. owned_uniforms requires this job's verified
 * private GUR, not merely advertised uniform hardware. The native validator
 * derives its precise SoA writable prefix from the verified stage layout;
 * staging tails and input flags/built-ins stay read-only. Fragment depth and
 * shader-owned output-control arrays remain in the writable output prefix.
 *
 * Capture the complete view and verified profile before invoking copy_source;
 * callbacks cannot change the admitted layout, permissions or entry suffix.
 * Validate the executable suffix beginning at entry_offset, retaining the
 * validator's branch bounds relative to that suffix. Copy the entire original
 * view unchanged into a private RX/no-W segment. The producer relocates PC to
 * segment+entry_offset. This helper does not wait, map, publish or retire an
 * owner. Output is unchanged on failure; retire the owner on any build failure.
 */
int opengpu_native_program_snapshot_append(struct opengpu_private_snapshot *owner,
    const struct drm_opengpu_native_program_view *view,
    const struct opengpu_native_program_profile *profile,
    int (*copy_source)(void *,const struct drm_opengpu_compute_uniform_view *,void *),
    void *copy_context,struct opengpu_native_program_snapshot *output);
#endif
