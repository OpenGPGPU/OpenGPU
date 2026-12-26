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
FlashSim, `nm` and the sibling ARTI checkout.
`scripts/run_arti_gpu.sh` documents its path overrides and downloads
QEMU/Linux sources into `ARTI_WORK` when needed. ARTI always uses FlashSim.
The launchers reject conflicting `GPU_SIM` and `ARTI_RTL_BACKEND` settings.
They check the linked model even for an explicit `QEMU` path. Supply an
unstripped executable with defined ARTI and FlashSim symbols. Inspect a
candidate without starting the guest with
`python3 -B scripts/arti_flashsim.py /path/to/qemu-system-aarch64`.

The small compute builders use `FLASHSIM_DIR` (default `../FlashSim`)
and a CIRCT frontend. The embedded directory supplies the expected
callback declarations. Each build generates its own RTL model, stages
the library in a private directory and links a separate QEMU. The
[two-CU resource builder](LINUX_NATIVE_RESOURCE_EXECUTION.md) also samples
address attributes and active CUs for the Linux memory observer.

The H7/H8 resource launcher pins this checker with the other launch inputs
and checks the selected binary at review and again before claiming a boot.
An incompatible backend leaves the attempt available. Guest speed tests
in `bench_flashsim_arti.py` also require the FlashSim skip counters.
Run the backend and supervisor checks with

```sh
python3 -B scripts/test_arti_flashsim.py
python3 -B scripts/qualification/selfcheck_resource_guest_once.py \
  --out .artifacts/resource-supervisor-check
```

Use a fresh output directory. These CPU checks include a synthetic process
and give no Linux guest or RTL coverage.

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

## ARTI compute checks

These 16×16 Linux DRM tests passed on ARTI with FlashSim, one CU, four
lanes and two warps. Each guest registered the DRM device, checked the
requested operation and powered down. The table pairs each
`scripts/build_arti_compute_<name>_model.sh` builder with the case for
`scripts/run_arti_small_smoke.sh`.

| Name | Builder setting | Case | Verified operations |
|---|---|---|---|
| `counter` | Default | `counter` | Counter operations, fault and recovery |
| `storage` | Default | `storage` | Store, load and atomic operation |
| `resources` | `ARTI_STORAGE_ATOMICS=1` | `storage-atomic` | Atomic add and old value |
| `images` | `ARTI_IMAGE_ATOMICS=1` | `image-atomic` | Image atomic add and old value |
| `texture` | Default | `texture` | Size, fetch and atomic operation |

For example, with the prepared Linux tools and ARTI build, run

```sh
export FLASHSIM_DIR ARTI_DIR ARTI_WORK QEMU_FW_DIR
scripts/build_arti_compute_counter_model.sh "$QEMU_BUILD" "$ARTI_EMBEDDED_WRAPPER"
# Set MODEL to the new directory printed by the builder.
qemu="$(python3 -B scripts/arti_flashsim.py "$MODEL/qemu-system-aarch64")" || exit 1
export ARTI_GUEST_RAM_MIB=512
"$qemu" -machine "virt,dumpdtb=$MODEL/original.dtb" -accel tcg -cpu cortex-a53 \
  -m "${ARTI_GUEST_RAM_MIB}M" -L "$QEMU_FW_DIR" -display none -monitor none -serial none
python3 -B scripts/set_arti_guest_extent.py "$MODEL/original.dtb" "$MODEL/guest.dtb" \
  --width 16 --height 16 --stride 64 --dtc "$DTC"
ARTI_SMOKE_WIDTH=16 ARTI_SMOKE_HEIGHT=16 ARTI_SMOKE_DTB="$MODEL/guest.dtb" \
  QEMU="$qemu" scripts/run_arti_small_smoke.sh counter
```

Run the other builders with `bash` and the arguments
`"$QEMU_BUILD" "$QEMU_SRC" "$ARTI_EMBEDDED_WRAPPER"`.
Use their private binaries and matching 16×16 device trees. See the
[storage test](COMPUTE_STORAGE_SUBMISSION.md) for an example. The
[two-CU resource tests](LINUX_NATIVE_RESOURCE_EXECUTION.md) use a separate
model. Each result covers its Linux interface and configuration.

## System-level GLES compatibility

ARTI with FlashSim is the final environment for system-level GLES compatibility
in [P38](ALIGNMENT_PR_PLAN.md#性能物理与最终验收). Run the claimed GLES cases
in the Debian ARM64 guest under ARTI/QEMU. Use the public EGL/GLES entry
points, OpenGPU Mesa/Gallium, the Linux DRM driver and the target OpenGPU RTL.

Use Verilator only for separate speed comparisons in this workflow.
Earlier Verilator guest runs leave the corresponding FlashSim cases pending.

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

### ARTI guest cases on the joint host

All five cases passed in one Debian 12.15 ARM64 guest running Linux 7.2.0.
The two-CU GSS7/GJP6 resource host used RTL from `03cf4ee4b`, ARTI
`5db4e2419` and local FlashSim commit `2dce374`. FlashSim emitted 17,603
assertions. Both device trees matched all 121 discovery registers.
The guest registered the 640×480 DRM device and verified the driver,
clients and libraries. Each client reported `opengpu` and OpenGL ES
3.2 Mesa 22.3.6 for its requested version below. Each produced a native
completion trace, AXI reads and writes and a correct readback. QEMU
exited cleanly after guest power-down.

These offscreen cases cover the updated L2 and texture RTL. Scanout,
desktop sessions and the remaining GLES API surface still need their own
coverage. The device tree compiler warned about clock references on
other virtual peripherals and the power button's GPIO reference.

### ARTI guest GLES 3.0 scissored linear blit

The client downsamples a 4×4 RGBA source to a 2×2 rectangle with
`GL_LINEAR`. A scissor leaves two pixels in one row. The test reads
all 64 pixels of the 8×8 destination, allows three units of rounding
error for filtered RGB, and checks alpha and the 62 guard pixels exactly.
The driver reports a 2×1 compute grid only after the barrier and private
context teardown succeed. Both the completion trace and the pixel checks
are required.

### ARTI guest GLES 3.2 triangle and visibility query

The offscreen mode of `opengpu_gl_triangle.bin` requests GLES 3.2 and uses
the example's vertex and fragment shaders. Three vertices at (0,0), (4,0)
and (0,2) in a 4×4 RGBA8 framebuffer carry red, green and blue. A single
`glDrawArrays` runs inside `GL_ANY_SAMPLES_PASSED`. The client requires a
true result and checks all 16 pixels. It computes barycentric weights at
pixel centers independently, allowing one RGB unit on the four covered
pixels. Alpha and the twelve untouched pixels must match exactly. For
`glReadnPixels`, a 63-byte bound must return `GL_INVALID_OPERATION` without
writing anything. A 64-byte bound must reproduce the full image from
`glReadPixels` and preserve 16 guard bytes on each side. Gallium reports
the native draw only after its fence signals success.

### ARTI guest GLES 3.2 clipped textured triangle

The same client with `--offscreen-texture` draws the clip-space triangle
(−1,−1), (3,−1), (−1,3) with W = 1 into a 4×4 RGBA8 framebuffer.
The texture coordinates span the unit square after clipping. A scissor
restricts writes to rows 1 and 2. With nearest filtering, their pixel
centers at T = 3/8 and 5/8 select the two rows of a 4×2 texture. The client
compares all four channels of each of the eight distinct texels, including
the RGB of the transparent texel. The eight pixels outside the scissor
must retain `0x5a` in every channel. The query and bounded readback checks
also apply. The runner requires a separate result for each draw even
though they share an executable and the same native completion message.

### ARTI guest GLES 3.1 indirect dispatch

The compute client opens `/dev/dri/renderD128` and creates a surfaceless
EGL context. With an 8192-byte indirect buffer, byte offset 4093 must
raise `GL_INVALID_VALUE` and offset 8184 must raise `GL_INVALID_OPERATION`.
The client checks that both buffers are unchanged before the valid call.

`glDispatchComputeIndirect(4092)` reads a 2×1×3 grid spanning two 4 KiB
pages. Each group runs two invocations. After the buffer update barrier
and finish, the client checks all twelve records against the expected
group counts and invocation coordinates, both 16-byte guards and all
8192 input bytes. The driver must report the offset and block size after
the native version 2 indirect submission fence succeeds. Decoding the
arguments on the CPU and launching a direct grid cannot satisfy this check.
The `indirect` case uses CPU-supplied counts.

### ARTI guest GLES 3.1 GPU-written dispatch counts

The `gpu-indirect` case starts the same client's argument record at zero.
It keeps the same 8192-byte buffer bound as the indirect command source
for five rounds. Each round uses a direct dispatch with one to five
workgroups of one invocation each. Group zero computes the next three
counts from `gl_NumWorkGroups.x` and writes them at bytes 4092–4103.
After a command and shader storage barrier, the client binds the output
buffer and dispatches indirectly. It never maps or updates the argument
buffer between the two launches.

| Producer groups | Expected indirect grid | Consumer invocations |
|---:|:---:|---:|
| 1 | 2×1×3 | 12 |
| 2 | 0×1×3 | 0 |
| 3 | 2×0×3 | 0 |
| 4 | 2×1×0 | 0 |
| 5 | 1×2×2 | 8 |

Each round checks all argument bytes and all 14 output records against
the table and the expected coordinates. A zero axis must leave every
output byte at `0x5a`. The final dispatch exercises reuse with a different
grid and fewer active records. Gallium must report each successful direct
fence followed by a native indirect completion at offset 4092, including
all three zero-work submissions. The driver waits synchronously, so
this test covers visibility and reuse with ordered submissions. It does
not test racing producers or overlapping execution.

### Reproducing the ARTI GLES cases

Use the [local tools and pinned Mesa source](LOCAL_QUALIFICATION_ENVIRONMENT.md)
and a prepared [Debian image](GTK_COVERAGE.md#reusing-the-gtk-enabled-image).
Set `ARTI_DIR`, `ARTI_WORK`, `LINUX_BUILD`, `QEMU_BUILD`, `QEMU_FW_DIR`
and `FIRTOOL` to the corresponding local paths. Set `FLASHSIM_DIR` to a
FlashSim checkout with CIRCT assertion support, `comb.parity` lowering,
deep Boolean expressions, signed wide comparisons, arithmetic shift
sign fill, truncation of 64-bit slices from wider values and clearing
unused high bits in partial limbs. The QEMU build needs working Ninja
device compile and link commands. On this Mac a private copy of the Ninja
build file refers to the installed Homebrew opt paths for GLib, nettle,
p11-kit and libusb. With Apple Clang 21 from Command Line Tools 27.3,
the existing QEMU Apple graphics objects still use
`PGNewDeviceWithDescriptor`. To reproduce the link with those objects,
prefix only the `build_arti_joint_host.py` command below with
`SDKROOT=/Library/Developer/CommandLineTools/SDKs/MacOSX26.5.sdk`.
Use a private Mesa checkout, GNU patch and the AArch64 cross dependencies
for the guest build.

The commands exercise all five cases on the current RTL. To repeat the
measured configuration use the same `src/main`, `project` and `build.sbt`
as `03cf4ee4b` with these scripts and guest clients.

```sh
export ARTI_DIR ARTI_WORK LINUX_BUILD GPU_SIM=flashsim ARTI_RTL_BACKEND=flashsim
export FLASHSIM_MODULE_JOBS=2 FLASHSIM_PREFLATTEN_WIRES=1 FLASHSIM_GC_POLICY=defer
export FLASHSIM_CIRCT_SERIAL=1
HOST="$PWD/.artifacts/joint-resources"
MODEL="$PWD/.artifacts/arti-joint"
export DRIVER_OUTPUT="$PWD/.artifacts/arti-guest"
python3 -B scripts/prepare_arti_joint_flashsim.py --output "$HOST" \
  --firtool "$FIRTOOL" --flashsim "$FLASHSIM_DIR"
PYTHONPATH="$FLASHSIM_DIR" python3 -B -m flashsim.reshard create \
  --source "$HOST/flashsim-dut" --output "$HOST/resharded" \
  --max-mib 24 --commit-parts 32 --outline-invalidation-mib 24
# The deepest shard exceeded the default 8 MiB stack with Apple Clang 16.
set --
if [ "$(uname -s)" = Darwin ]; then
  ulimit -S -s "$(ulimit -H -s)"
  set -- --link-flag=-Wl,-ld_classic --link-flag=-isysroot --link-flag="$(xcrun --show-sdk-path)"
fi
python3 -B scripts/build_native_flashsim.py --dut-dir "$HOST/resharded" \
  --build-dir "$HOST/executor" --jobs 2 --shard-opt=-O1 --commit-opt=-O1 \
  --precompiled-header --conservative-alias "$@"
python3 -B scripts/build_arti_joint_host.py --host "$HOST" --arti "$ARTI_DIR" \
  --reshard-tool "$FLASHSIM_DIR" \
  --qemu-build "$QEMU_BUILD" --firmware "$QEMU_FW_DIR" \
  --dtc "$LINUX_BUILD/scripts/dtc/dtc" --output "$MODEL"
bash scripts/build_arti_guest_driver.sh "$DRIVER_OUTPUT"
bash scripts/build_mesa_opengpu.sh
python3 -B scripts/run_arti_joint_gles.py --case gpu-indirect --case indirect \
  --case triangle --case blit --case texture \
  --arti "$ARTI_DIR" \
  --linux-build "$LINUX_BUILD" --firmware "$QEMU_FW_DIR" --model "$MODEL" \
  --guest "$DRIVER_OUTPUT" --disk "$ARTI_WORK/debian-gtk-arm64.qcow2"
```

The builder checks the RTL inputs, bound assertions, transformed C++ sources
and compiled objects before linking the generated ARTI device and bridge.
To compile the original shards directly, omit the reshard command,
use `--dut-dir "$HOST/flashsim-dut"` and omit `--reshard-tool`. Both paths
require a FlashSim-linked QEMU. The builder uses the fixed two-CU resource
contract to check 121 discovery registers through paused QEMU before
and after preparing the guest DTB. The joint DTB sets 640×480 with a
2560-byte stride. Both eight-word records must match the resource profile
before declaring [GQV1](VISIBILITY_QUERIES.md#linux-render-node-queries)
and [GCI1](COMPUTE_INDIRECT_SUBMISSION.md#shared-discovery-and-snapshot-lifetime).
Linux validates both records again at probe. The standalone extent tool
continues to change only dimensions and stride.

The simulator polls interrupts at 128 ms during boot and at 8 ms from
the first MMIO access onward. Each poll still clocks the DUT. The timer
and the four-cycle idle grace during MMIO cannot establish GPU frequency
or application performance.

The runner uses one disposable 2 GiB guest per command. For either
indirect case it uses `xorriso` to add the client to the private modules ISO.
Debian verifies the selected clients, driver and libraries. Each client needs its own
completion trace, AXI reads and writes, and readback checks. The run
requires guest power-down and successful QEMU exit. Select a single
`--case` to isolate a failure. Omitting it runs the original blit case.
The previous `scripts/run_arti_joint_blit.py` command remains available.
Run `python3 -B scripts/test_arti_flashsim.py`,
`python3 -B scripts/test_flashsim_native_adapter.py`,
`python3 -B scripts/test_arti_joint_host.py` and
`python3 -B scripts/test_set_arti_guest_extent.py` for the CPU checks.
