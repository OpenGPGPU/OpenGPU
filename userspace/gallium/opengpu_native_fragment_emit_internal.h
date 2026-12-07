/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_FRAGMENT_EMIT_INTERNAL_H
#define OPENGPU_NATIVE_FRAGMENT_EMIT_INTERNAL_H
#include "opengpu_native_uniform_emit.h"
struct opengpu_native_tess_texture_link;
/* Internal emission primitive. Callers initialize AND independently validate
 * their own versioned metadata; this helper grants no provider or ABI. */
int opengpu_native_fragment_emit_metadata(const void *,unsigned,
    struct opengpu_native_fragment_metadata_v2 *,struct opengpu_native_uniform_program *,
    const struct opengpu_native_tess_texture_link *, unsigned advanced_blend_modes,
    bool fragment_interpolation, bool force_joint_sample_interpolation, uint32_t *interpolation_version);
#endif
