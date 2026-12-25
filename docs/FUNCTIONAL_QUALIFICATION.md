# Functional qualification

Run the complete functional gate before calling a change release-ready:

```sh
scripts/qualify_functional.sh
```

The command runs, in order:

1. The full Scala test suite with local parallel test execution enabled. This
   includes the seeded AXI command and fault regression. Set
   `OPENGPU_AXI_SEED` to replay a different seed.
2. All kernel-free host driver tests through `scripts/test_driver.py`.
3. The fixed-function ARTI Linux guest DRM test.
4. The vertex- and fragment-core ARTI Linux guest DRM test.

The gate passes only when every command exits successfully and both guest
runs report `OPENGPU USERSPACE DRM PASS`. `set -e` stops at the first failure;
the final `Functional qualification PASS` line is printed only after all four
stages pass. The guest runner builds the RTL model, QEMU integration, Linux
driver and initramfs as needed, so a first run can take substantially longer
than a cached run.

The guest DRM test also checks that consecutive KMS flip events advance their
sequence, records their interval and rejects events less than 10 ms apart.
Rewriting only `SCANOUT_BASE` for an unchanged mode cut fixed 64x64 guest
intervals from about 2.21 s to 251 ms, and vertex+fragment intervals from
2.69–2.76 s to 293–297 ms. ARTI's shorter post-MMIO settle for display-base
writes then measured 33.61–33.76 ms and 33.29–33.74 ms respectively. The
display check in `scripts/run_arti_display.sh` verifies a
rendered scanout pixel. The userspace example apps, including
`triangle_present` and `pipe_present`,
are opt-in. Run the fixed-function and programmable example paths separately
with `GPU_USERSPACE_EXAMPLES=1 GPU_USERSPACE_EXAMPLES_ONLY=1` and the desired
`GPU_FRAG_CORE` / `GPU_VERT_CORE` settings. The default gate checks DRM flip
events but does not inspect the displayed frame in a QEMU window.

Prerequisites are sbt, a JDK, a host C compiler, the AArch64 cross compiler,
FlashSim (or Verilator), and the sibling ARTI checkout.
`scripts/run_arti_gpu.sh` documents its path overrides and downloads
QEMU/Linux sources into `ARTI_WORK` when needed. The gate uses the FlashSim
backend when `GPU_SIM=flashsim` is set; the runner defaults to Verilator with
eight simulation threads.

The normal CI workflow uses affected-package Scala selection with parallel
test execution disabled to stay within runner memory limits, plus host driver
tests for quicker feedback. Record the revision, command, final result and
limits of the local gate. Remove temporary output after validation.

The Scala stage spends most of its time compiling Verilator models rather than
simulating them, so `src/test/scala/opengpu/testutil/GpuSim.scala` caches each
compiled model under `target/chiselsim` by the digest of its Verilog. A cold
checkout therefore qualifies at the historical speed, and a machine or CI runner
that keeps `target/chiselsim` qualifies several times faster. CI caches that
directory per shard. Run `sbt -Dopengpu.simCache=off test` to measure or debug
against uncached Verilator builds; the two paths run the same elaboration,
peeking, poking and assertion checks, so only build time differs.

## System-level GLES compatibility

ARTI is the final acceptance environment for system-level GLES compatibility
in [P38](ALIGNMENT_PR_PLAN.md#性能物理与最终验收). Run the claimed GLES cases
in the Debian ARM64 guest under ARTI/QEMU. Use the public EGL/GLES entry
points, OpenGPU Mesa/Gallium, the Linux DRM driver and the target OpenGPU RTL.

For each claim, identify the target revision and configuration, guest stack,
requested and reported GLES versions, and cases exercised. Check that the
renderer is OpenGPU and that GPU work completes on the simulated device.
Compare the actual result with the expected pixels, data, API state or error.
For presentation cases also check the guest scanout. Software fallback,
forced capability reporting and skipped cases leave the affected claims open.

The [guest runner](../scripts/run_gtk_coverage_guest.sh) already supports
offscreen readback and a shader suite. See the [guest setup and focused
checks](GTK_COVERAGE.md#reusing-the-gtk-enabled-image). A DRM pass, a Weston
desktop or a passing subset establishes only its tested scope. Keep focused
component and model tests for development. Full system acceptance stays
separate from routine PR checks and the six-scene frame-rate qualification.
