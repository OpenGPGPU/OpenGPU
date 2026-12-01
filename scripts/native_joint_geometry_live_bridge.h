#ifndef OPENGPU_NATIVE_JOINT_GEOMETRY_LIVE_BRIDGE_H
#define OPENGPU_NATIVE_JOINT_GEOMETRY_LIVE_BRIDGE_H

#include <stdbool.h>
#include "../driver/tests/opengpu_native_submit_fixture.h"

enum {
    JOINT_GEOMETRY_LIVE_RECORDS = 3,
    JOINT_GEOMETRY_LIVE_RECOVERY_PER_DOMAIN = 5,
    JOINT_GEOMETRY_LIVE_RECOVERY_RECORDS = 3 * JOINT_GEOMETRY_LIVE_RECOVERY_PER_DOMAIN,
    JOINT_GEOMETRY_MESA_RECOVERY_PER_DOMAIN = 9,
    JOINT_GEOMETRY_MESA_RECOVERY_RECORDS = 3 * JOINT_GEOMETRY_MESA_RECOVERY_PER_DOMAIN,
};
enum joint_geometry_live_recipe {
    JOINT_GEOMETRY_LIVE_NORMAL,
    JOINT_GEOMETRY_LIVE_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_VERTEX_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_FRAGMENT_RECOVERY,
    JOINT_GEOMETRY_LIVE_MESA_PAIRED,
};
struct opengpu_native_joint_build_description;
struct opengpu_native_binned_host_caps;
int joint_geometry_live_frame_caps(const struct native_kernel_profile *, struct opengpu_native_binned_host_caps *);
int joint_geometry_live_submit_original(struct native_kernel_session *,
    const struct opengpu_native_joint_build_description *);
struct native_kernel_profile *joint_geometry_live_profile(const char *path, bool pixel_mask);
void joint_geometry_live_export(struct native_kernel_session *,const char *directory);
void joint_geometry_live_run(struct native_kernel_session *,unsigned count,bool cpu_preflight,
    enum joint_geometry_live_recipe);
#endif
