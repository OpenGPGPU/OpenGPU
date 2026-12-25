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

### ARTI guest GLES 3.0 scissored linear blit

The two-CU GSS7/GJP6 resource host passed this offscreen case on Debian
12.15 AArch64 with Linux 7.2.0, OpenGPU DRM 1.9.0 and Mesa 22.3.6.
The client requested GLES 3.0 over EGL/GBM and reported renderer
`opengpu` and `OpenGL ES 3.0 Mesa 22.3.6` with default capabilities.
The RTL build was from `d3b3052f39c6cc987a258080afb45830709b608b`,
with ARTI generator `d54cf693ab918e41b39bb934ffb600ba2da64990`
and a local ARTI-enabled QEMU 11.1.50 build.

The client downsamples a 4×4 RGBA source to a 2×2 rectangle with
`GL_LINEAR`. A scissor leaves two pixels in one row. The test reads
all 64 pixels of the 8×8 destination, allows three units of rounding
error for filtered RGB, and checks alpha and the 62 guard pixels exactly.
The driver reports a 2×1 compute grid only after the barrier and private
context teardown succeed. Both the completion trace and the pixel checks
are required. Scanout, the full blit suite, other GLES features and
desktop sessions remain separate.

Use the [local tools and pinned Mesa source](LOCAL_QUALIFICATION_ENVIRONMENT.md)
and a prepared [Debian image](GTK_COVERAGE.md#reusing-the-gtk-enabled-image).
Set `ARTI_DIR`, `ARTI_WORK`, `LINUX_BUILD`, `QEMU_BUILD`, `QEMU_FW_DIR`
and `FIRTOOL` to the corresponding local paths. The QEMU build needs
working Ninja device compile and link commands. Use a private Mesa checkout,
GNU patch and the AArch64 cross dependencies for the guest build.

```sh
export ARTI_DIR ARTI_WORK LINUX_BUILD
HOST="$PWD/.artifacts/joint-resources"
MODEL="$PWD/.artifacts/arti-joint"
export DRIVER_OUTPUT="$PWD/.artifacts/arti-guest"
python3 -B scripts/prepare_joint_geometry_verilator.py --resource-bounds \
  --output "$HOST" --firtool "$FIRTOOL" --jobs 8 --build-memory-mib 32768
python3 -B scripts/build_arti_joint_host.py --host "$HOST" --arti "$ARTI_DIR" \
  --qemu-build "$QEMU_BUILD" --firmware "$QEMU_FW_DIR" \
  --dtc "$LINUX_BUILD/scripts/dtc/dtc" --output "$MODEL"
bash scripts/build_arti_guest_driver.sh "$DRIVER_OUTPUT"
bash scripts/build_mesa_opengpu.sh
python3 -B scripts/run_arti_joint_blit.py --arti "$ARTI_DIR" \
  --linux-build "$LINUX_BUILD" --firmware "$QEMU_FW_DIR" --model "$MODEL" \
  --guest "$DRIVER_OUTPUT" --disk "$ARTI_WORK/debian-gtk-arm64.qcow2"
```

The builder can reuse a matching resource build. It links a private device
and adapter, matches the guest DTB to 640×480 with a 2560-byte stride and
checks 121 discovery registers through paused QEMU. The 8 ms host polling
interval and four idle cycles of MMIO settling are simulator scheduling
settings. They cannot establish GPU frequency or application performance.
The runner boots a disposable copy of the offline disk with 2 GiB RAM,
checks the staged binaries in the guest, and requires observed AXI reads
and writes, guest power-down and successful QEMU exit. The CPU checks in
`python3 -B scripts/test_arti_joint_host.py` exercise the adapter and
rejection paths without booting Debian.
