/* SPDX-License-Identifier: MIT */
#ifndef OPENGPU_NATIVE_JOINT_BUILD_INTERNAL_H
#define OPENGPU_NATIVE_JOINT_BUILD_INTERNAL_H
#include "opengpu_native_joint_build_source.h"
#include "opengpu_native_runtime.h"

struct opengpu_native_joint_source_lease {
    void *source;
    void (*release)(void *);
};

/* Encodes an already retained original source. Ownership of the lease transfers
 * only on success. The compiler paths select their own metadata and UAPI gates. */
struct opengpu_native_joint_build_source *opengpu_native_joint_encode_source(
    const struct opengpu_native_joint_build_request *,
    const struct opengpu_native_joint_description *,
    const struct opengpu_native_joint_runtime *,
    const struct opengpu_native_joint_geometry_shader *,
    struct opengpu_native_joint_source_lease, bool driver_profile);
#endif
