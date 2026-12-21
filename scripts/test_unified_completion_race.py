#!/usr/bin/env python3
"""Run the actual completion drain with concurrent mock IRQ/poll callers.

The mock supplies pthread locking and a held MMIO snapshot, not a Linux IRQ or
an emulated GPU. Extracting the static function keeps this regression pointed at
the driver's actual critical section without adding a runtime injection hook.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "driver/opengpu_hw.c").read_text()
device = (ROOT / "driver/opengpu_device.h").read_text()
snapshot = device[device.index("struct opengpu_fault_snapshot {"):]
reset_wait = next(line for line in device.splitlines() if line.startswith("#define OPENGPU_RESET_WAIT_MS "))
fault = source[source.index("static void opengpu_hw_record_fault_locked("):source.index("void opengpu_hw_get_fault(")]
reset = source[source.index("static void opengpu_hw_unified_reset_request_locked("):source.index("void opengpu_hw_progress_tick(")]
complete_start = source.index("static void opengpu_hw_complete(struct opengpu_device *gpu, int error)\n{")
complete_end = source.index("static u32 opengpu_next_job_id(", complete_start)
abort_start = source.index("void opengpu_hw_abort(struct opengpu_device *gpu, int error)\n{")
notify_start = source.index("static void opengpu_hw_notify_context_reset_locked(")
abort_end = source.index("static void opengpu_timeout_work(", abort_start)
timeout_end = source.index("static void opengpu_completion_work(", abort_end)
start = source.index("static bool opengpu_hw_unified_drain(struct opengpu_device *gpu)\n{")
kick = source.index("static void opengpu_hw_unified_kick(", start)
end = source.index("struct opengpu_hw_joint_submission {", kick)
temporary_root = ROOT / ".artifacts"
temporary_root.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(prefix="completion-race-", dir=temporary_root) as tmp:
    path = Path(tmp)
    (path / "snapshot.inc").write_text(snapshot[:snapshot.index("};") + 2] + "\n" + reset_wait + "\n")
    (path / "drain_under_test.inc").write_text(fault + reset + source[complete_start:complete_end] +
        source[notify_start:timeout_end] + source[start:end])
    cc = shlex.split(os.environ.get("CC", "cc"))
    flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread"]
    if os.environ.get("OPENGPU_TEST_SANITIZERS") == "1":
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    environment = dict(os.environ, TMPDIR=tmp)
    subprocess.run(cc + flags + [
        "-I", str(ROOT / "driver"), "-I", str(ROOT / "driver/tests/compute_submit_stubs"), "-I", tmp,
        str(ROOT / "driver/tests/opengpu_completion_race_fixture.c"), "-o", str(path / "test")], check=True, env=environment)
    subprocess.run([str(path / "test")], check=True, env=environment)
