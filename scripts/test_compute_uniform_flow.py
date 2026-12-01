#!/usr/bin/env python3
"""Run the actual uniform ioctl, scheduler, VM, MMIO and retirement bodies.

Only kernel primitives/device replies are mocked; this is not GPU execution.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
compute = (root / "driver/opengpu_compute.c").read_text()
hw = (root / "driver/opengpu_hw.c").read_text()
sched = (root / "driver/opengpu_scheduler.c").read_text()
gem = (root / "driver/opengpu_drm_device.c").read_text()


def between(source, begin, end):
    start = source.index(begin)
    return source[start:source.index(end, start)]


def write_bodies(path):
    """Share exact production extraction with the composed Gallium fixture."""
    submit_begin = hw.index("struct opengpu_hw_joint_submission {")
    submit = hw.index("static int opengpu_hw_unified_submit_locked(", submit_begin)
    submit_end = hw.index("\n}\n", submit) + 3
    bodies = {
        "uniform_events.inc": between(compute,
            "static int opengpu_command_events_init(\n",
            "/* Virtual mappings used by queued DMA jobs"),
        "binding_lookup_under_test.inc": between(compute,
            "static struct opengpu_resource_binding *\nopengpu_binding_lookup(",
            "static int opengpu_resolve_bindings("),
        "uniform_ioctl.inc": between(compute, "struct opengpu_compute_texture_prepare {",
                                     "static int opengpu_self_test("),
        "uniform_job.inc": between(compute, "int opengpu_job_track_mapping(",
                                   "    if (job->type == OPENGPU_SCHED_BLIT)") +
                           "    return ERR_PTR(-EINVAL);\n}\n",
        "uniform_submit.inc": hw[submit_begin:submit_end],
        "uniform_hw.inc": between(hw, "int opengpu_hw_compute_async(",
                                  "\n/* Drop shared-L2 lines"),
        "uniform_drain.inc": between(hw, "static int opengpu_hw_unified_result_error(u32 opcode, u32 status)\n{",
                                     "/* submit_lock excludes another submitter"),
        "uniform_retire.inc": between(sched, "static void opengpu_sched_free_job(",
                                      "static const struct drm_sched_backend_ops"),
        "uniform_gem.inc": between(gem, "int opengpu_gem_backings_proven_disjoint(",
                                   "int opengpu_gem_backings_same("),
    }
    for name, body in bodies.items():
        (path / name).write_text(body)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="opengpu-uniform-flow-") as tmp:
        path = Path(tmp)
        write_bodies(path)
        # The public v1 padding spelling and v2 options remain valid standard
        # C++17; anonymous nested structs would break existing strict clients.
        cpp = path / "uapi.cpp"
        cpp.write_text('''#include <cstddef>
#include "opengpu_drm.h"
static_assert(sizeof(drm_opengpu_compute_indirect_resources) ==
    sizeof(drm_opengpu_compute_counter_source_resources) + 40, "stable wire size");
static_assert(offsetof(drm_opengpu_compute_indirect_resources, v2) ==
    offsetof(drm_opengpu_compute_indirect_resources, pad), "stable wire offset");
int main() {
    drm_opengpu_compute_indirect_resources old{}, current{};
    old.version = OPENGPU_COMPUTE_INDIRECT_VERSION;
    old.pad[0] = 0;
    current.version = OPENGPU_COMPUTE_INDIRECT_VERSION2;
    current.v2.flags = OPENGPU_COMPUTE_INDIRECT_KERNARG_COUNTS;
    return old.pad[0] || current.v2.reserved ||
        current.v2.flags != OPENGPU_COMPUTE_INDIRECT_KERNARG_COUNTS;
}
''')
        subprocess.run(shlex.split(os.environ.get("CXX", "c++")) + [
            "-std=c++17", "-pedantic-errors", "-Wall", "-Wextra", "-Werror",
            "-fsyntax-only", "-I", str(root / "driver/tests/compute_submit_stubs"),
            "-I", str(root / "driver"), str(cpp)], check=True)
        subprocess.run(shlex.split(os.environ.get("CC", "cc")) + [
            "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", str(root / "driver/tests/compute_submit_stubs"),
            "-I", str(root / "driver"), "-I", tmp,
            str(root / "driver/tests/opengpu_compute_uniform_flow_fixture.c"),
            "-o", str(path / "test")], check=True)
        subprocess.run([str(path / "test")], check=True)
