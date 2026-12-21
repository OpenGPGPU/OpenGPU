# Protected native submission

The native submission producer rebuilds GNJ/GNF/GND/GFS metadata in an opaque
kernel owner. The source UAPI supplies typed original-GEM views, rather than
arbitrary address patch locations. Program bytes become private RX mappings;
metadata and copied uniforms become private RO/NX mappings. Vertex inputs and
frame resources retain their actual original-GEM references and appropriate
RO/RW NX mappings. CPU access to ordinary input/image data retains the usual
producer synchronization contract; copying metadata does not make those
original resources immutable.

The producer captures user metadata and input sync objects once, waits for
producers before copying code/uniforms, validates the complete source graph,
and publishes only after private mappings and physical leases are established.
It preserves sixteen attributes/bindings/varyings, four color outputs, all
twenty-four UBO slots, two default blocks and the original wire draw/state
capacity. Exclusive allocation ends retain their 33rd bit.

Physical alias validation covers the complete graph before private append or
copy. It rejects vertex scratch overlapping any input/control view, all vertex
views overlapping frontend bin storage, and vertex scratch overlapping image
or resolve storage. It preserves read sharing, ordered vertex-scratch reuse,
and the supported transition from vertex input/scratch to later fragment
storage. Different GEM handles do not hide identical physical cache lines.

Two scheduler dependency chains distinguish execution from ownership:

- Native successors wait for all older execution/DRM-finished fences. An older
  completed native owner may remain mapped while a successor executes.
- Ordinary successors wait for full retirement, after all older owners and
  original references have been released. Native preparation first waits for
  every earlier ordinary job to retire, before creating GPU-visible leases.

Each chain includes its predecessor and its own fence. Early cancellation
cannot remove an older dependency. Retirement and fault progress do not acquire
the enqueue-only admission mutex or wait while holding the hardware submit
lock. Revocation failures retain the owner and original backing and wedge the
device; they do not signal successful retirement.

The host C suites exercise the actual producer, helpers, scheduler, opaque
owner and MMU with modeled OS primitives. They cover full graph links and
permissions, simultaneous old/new private copies, GEM close while jobs retain
references, cross-entity ordinary/native ordering, cancellation, bounded
timeouts, fault recovery and allocation/copy/lookup failures. The complete
ARM64 kernel module also builds against the configured ARTI Linux 7.2 tree
with GCC 15.2.0: all production objects, modpost and the final
`gpu_drv.ko` link pass. The combined native/shared-atomic validator retains all
four software branch scopes, eight physical SIMT entries and 255-entry native
capacity. A 32-bit floating-point register definition mask per branch snapshot
and a separate kernel range-transfer helper keep
the complete module build free of frame-size warnings with
`KCFLAGS=-Werror=frame-larger-than=2048`. The largest analyzer's GCC static stack
usage, including saved registers, is 2032 bytes. The validator tests check all
32 floating-point registers at branch joins and reject a register defined
on just one path. The kernel source and configured
build directories are read-only dependencies; module outputs belong in a
temporary GPU-local directory. These checks do not demonstrate GPU execution.

Reproduce the component checks with:

```sh
OPENGPU_TEST_SANITIZERS=1 python3 scripts/test_private_snapshot.py
OPENGPU_TEST_SANITIZERS=1 python3 scripts/test_native_submit.py
python3 scripts/test_native_job_snapshot.py --sanitize
OPENGPU_TEST_SANITIZERS=1 python3 scripts/test_native_mmio_capture.py
python3 scripts/test_driver.py
```

Set `TMPDIR` to a temporary directory inside the GPU repository. For a complete
kernel build, archive the committed driver sources into a temporary module
directory inside the repository. Use GNU make and the same GCC 15.2.0 cross
compiler as the configured kernel:

```sh
mkdir -p .artifacts
TASK_DIR=$(mktemp -d "$PWD/.artifacts/module.XXXXXXXX")
mkdir "$TASK_DIR/tmp" "$TASK_DIR/out"
git archive HEAD driver | tar -xf - -C "$TASK_DIR"
cc -std=c11 -O2 -Wall -Wextra -Werror driver/tests/opengpu_shader_validator_test.c -o "$TASK_DIR/validator"
"$TASK_DIR/validator"
TMPDIR="$TASK_DIR/tmp" /opt/homebrew/bin/gmake \
  -C /Users/duckdonald/workspace/arti-work/arti-linux-build \
  M="$TASK_DIR/driver" MO="$TASK_DIR/out" KCONFIG_NOSILENTUPDATE=1 ARCH=arm64 \
  CROSS_COMPILE=/opt/homebrew/bin/aarch64-linux-gnu- \
  KCFLAGS='-fstack-usage -Werror=frame-larger-than=2048' -j2 gpu_drv.ko
```

Remove the temporary module directory after the command finishes.

The MMIO component also extracts the actual submit, activation, invalidation,
IRQ and GNX drain functions. Its control peer verifies two held results, actual
POP/ack traces and stable record identities while both owners remain mapped.
Its exported memory and traces can be checked with the compiled executor
parsers using `--executor-root <checkout>`; this parser check executes no GPU.

After all image/source oracles authorize cleanup, `native_kernel_begin_cleanup`
starts a distinct phase. The actual MMU's DMA barriers capture exact coherent
PTE clears, including their original physical addresses and old words. Every
real TLB flush blocks for a matching, ordered live-DUT acknowledgment before its
call can return and release backing. Transport errors enter the existing MMU
rollback/owner quarantine path. `native_kernel_end_cleanup` also destroys the
context and its ASID inside this acknowledgment window, then disables both
SATP registers and performs a final full flush before releasing the global
page tables. VM/ASID shootdown failures preserve the context, bindings and
page tables; a final-flush failure preserves the global tables. Only successful
context teardown publishes the final batch count; the producer must still await the executor's final cleanup result
before destroying the session. CPU ASan/UBSan checks pass for two owners, exact
exported-PTE replay, stale/busy acknowledgments, final context/global flush
failures retaining the relevant tables, and session destruction issuing no
further MMIO. This
CPU peer is excluded from the actual Mesa producer.

The driver feature bit and production native layout/capability queries remain
disabled while end-to-end qualification is unfinished. The separate test-only
profile cache consumes an actual DUT probe, including all 96 discovery words
and five auxiliary registers; it does not substitute a fixed CPU profile for
runtime discovery. Active execution receipts must preserve both owners through
the real held-completion, driver IRQ/drain/POP and subsequent DUT checks.
Owner cleanup remains unqualified until every shootdown is applied and checked
on the same live DUT. This work does not close GLES/KHR,
ordinary native geometry-shader admission, or the VGA/60-FPS product gate.

## Native rollback and handle reuse

Ordinary, tessellation and joint submissions retain the original GEM array
and its count together if rollback cannot revoke a published mapping. The
ordinary ioctl test failed enqueue, timed out waiting for idle, closed every
original handle, then failed an ASID invalidation. The context and one
reference per unique GEM survived both failures. The scheduler never
published a fence. Only the test fixture retried revocation after simulating
external recovery. Production keeps the device wedged on revocation failure.

In a separate case, two contexts reused a closed uniform handle while the
first job held the old GEM. A missing handle and a mismatched context were
rejected. The private page tables returned different uniform words for the
two jobs. Cancelling the newer job released only the replacement GEM.
Direct texture snapshot tests rejected an empty namespace, a remapped slot
and an extra stage before resolving any GEM, then published the valid slot
and checked release of its mappings.

These host checks exercise the driver with modeled OS and MMIO services.
They do not measure device reset or recovery time. In the pinned Linux
environment, run the following with a writable `.artifacts` directory.

```sh
export OPENGPU_TEST_SANITIZERS=1
for suite in context_lifetime private_snapshot native_submit native_mmio_capture \
    native_layered_snapshot native_sample_submit_bridge protected_tessellation_submit \
    protected_tessellation_joint_geometry_host protected_tessellation_joint; do
  python3 -B "scripts/test_$suite.py" || exit 1
done
```

The layered submit and ABI checks passed with macOS Clang targeting i386,
x86-64 and ARM64 Linux.

```sh
CC=clang python3 -B scripts/test_native_layered_submit.py
```

## Reusing a live resolve source handle

On the two-CU GSS6/GJP6 model, a clipped 4× Gallium RGBA8 resolve
retained its original source after Gallium dropped its last reference.
The wait callback unmapped the source and closed its handle after the
Linux submit ioctl and before hardware dispatch. The job held the only
remaining reference. A same-size allocation at the same numeric handle
received a different physical address and no inherited reservation fence.

The checker walked the original Sv32 view and verified the 3×2 result,
source and destination guards, GNY2 traffic, the replacement's unchanged
bytes and its absence from all private and resource maps. Early cleanup
and duplicate retirement failed. Only the acknowledged cleanup released
the old GEM. The replacement remained valid until its independent close.

Use the [shared model build](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
from the same sources as the replay.

```sh
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --gallium-resolve color-3-reuse
```

The Linux MMIO fixture also tested abort and reset in progress at
cleanup entry, owner retirement and context teardown. None advanced
the invalidation sequence. A wrong sequence, busy VM, asserted IRQ,
missing external drain or an executor failure alongside a valid ACK
kept the job, its backing and the original GEMs in quarantine. These
negative receipt tests use the CPU peer in `test_native_mmio_capture.py`.

## Cancellation during fragment reads

On the shared two-CU GSS6/GJP6 model, three original Gallium isoline
patch draws stopped with a selected fragment read outstanding. The
inputs were a precision test operand, an offset 3D mip lookup and a
compressed texture. The controller selected the physical line through
the protected five-stage graph. In each case the response was held for
124 cycles, including 100 during reset. The Linux abort recorded the
command, opcode and submitting VM cookie. The context ioctl delivered
one unknown reset cause for the administrative abort. The interrupt,
external drain and failed fence retired before cleanup could proceed.

Each cancelled draw preserved its attachments. The retry used a new
command tag with the original programs, Sv32 root and ASID on the same
DUT and RAM. It used fresh attachments because the failed reservation
remained associated with the first outputs. Both texture cases reused
the selected physical source line. The independent image and guard
checks, owner revocation and context teardown passed. A separate
precision run injected a physical read failure instead of a reset and
also passed the healthy retry.

Use the [shared model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
and run each case separately.

```sh
run_joint_recovery() {
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 "$@"
}
run_joint_recovery --ordinary-stage-precision-recovery isoline --cancel-held-read
run_joint_recovery --ordinary-volume-offset-recovery isoline --cancel-held-read
run_joint_recovery --ordinary-compressed-textures isoline --compressed-read-fault-recovery --cancel-held-read
run_joint_recovery --ordinary-stage-precision-recovery isoline
```

## Resource isolation and recovery coverage

The protected submission checks combine the cases above with earlier
owner-specific qualifications. The individual reports identify the
tested configurations and their limits.

| Resource or lifetime | Checked behavior |
| --- | --- |
| Vertex, index and attachment views | [Last binding and shortened views](NATIVE_RASTER_CAPABILITIES.md#full-vertex-input-and-raster-boundaries), [blit faults, delayed read and write responses](NATIVE_FRAMEBUFFER_BLIT_SAMPLE_OWNER.md#actual-complete-host-execution-p06), original resolve handle reuse and write guards |
| Uniforms, patch and geometry storage | [Stage faults and cancellation](TESSELLATION_CHECKED_UNIFORMS.md#full-owner-fault-and-cancellation-recovery), [same virtual address under separate roots](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#tes-patch-replay-across-two-sv32-contexts) and [paired compute and geometry fences](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#same-vm-driver-fences) |
| Storage, image, shared memory, counters and textures | [Endpoint, alias and permission tests](P10_ATOMIC_QUALIFICATION.md), [combined bindings, delayed responses and same-ID reuse](P12_RESOURCE_COEXISTENCE.md#complete-host-execution) and the fragment reads above |
| API and driver objects | [Context-owned query objects](VISIBILITY_QUERIES.md#query-object-ownership), [recycled handles and rollback](#native-rollback-and-handle-reuse), [quarantine on invalid cleanup](#reusing-a-live-resolve-source-handle) and [Linux reset notification](CONTEXT_ROBUSTNESS.md#linux-reset-transport-and-context-ownership) |

These results establish protected ownership, fault attribution and
recovery within the tested resource contracts. They do not establish
shader-level zero reads or discarded writes for every invalid access,
nor do they enable a public robust-access context.

## Combined mainline source validation

The native VS/FS program snapshot now captures its complete source view and
verified layout/permission profile before the copy callback. This matches the
tessellation helper's immutable-input boundary: callback changes to the
original entry offset or owned-uniform permission cannot change admission.
Actual validator/private-owner/MMU fixtures pass with a nonzero entry, one
copy and exact RX/no-W bytes for each mutation separately and together. Two
independent source-copy negative controls, removing view or profile capture,
fail at the intended admission assertions. Clang 16 and pinned Linux GCC 13.3
ASan/UBSan runs passed in 8.00 and 9.62 seconds; all 730 driver/script inputs
matched before/after. Each run had a 180-second/512-MiB process-group limit;
the GCC container additionally used one CPU, equal memory+swap limits, no
network and read-only inputs. These are CPU checks, with no Mesa invocation
or GPU-execution claim. Reproduce with:

```sh
CC=clang ASAN_OPTIONS=detect_leaks=0 python3 -B scripts/test_native_program_snapshot.py \
  --sanitize --negative-controls
```

The combined source retains the shared-atomic/SIMT proof bounds and kernel
range-transfer helper together with the explicit geometry/layered/sample
discovery cache and ABI6/7 owner gates. The driver entry keeps managed temporary
directories and its geometry, layered, sample and compute suites, and also runs
the mainline framebuffer input suite. The shared-proof bound test runs before
native admission, preserving the mainline allocation-test initialization order.

Eight core C suites pass ASan/UBSan, covering shared atomics, shader admission,
SIMT, native/geometry/sample discovery, native layout and MMU. The native
program/job, geometry graph, layered graph/submission, sample bridge and MMIO
component suites also pass with sanitizers; the sample bridge has seven cases.
Its depth-policy negative now matches the mandatory canonical recipe's exact
GFS word29 rejection. Framebuffer host guards (eleven tests), executor guards
(thirteen) and original-ESSL entry guards (eight) pass. This merge validation
runs no Mesa compiler, model, JVM or DUT and does not repeat the kernel build.
The full driver suite remains a separate integration check.

Reproduce the affected component checks in a managed GPU-local `TMPDIR`:

```sh
python3 -B scripts/test_native_program_snapshot.py --sanitize
python3 -B scripts/test_native_job_snapshot.py --sanitize
python3 -B scripts/test_geometry_snapshot.py --sanitize
python3 -B scripts/test_native_layered_snapshot.py --sanitize
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_layered_submit.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_sample_submit_bridge.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py
python3 -B scripts/test_framebuffer_blit_host.py
python3 -B scripts/test_prepare_owner_executor.py
python3 -B scripts/test_qualify_native_sample_owner.py
```

For each core name `shared_atomic_validator`, `shader_validator`,
`compute_simt_validator`, `native_sources_discovery`,
`native_geometry_transport_discovery`, `native_sample_transport`,
`native_layout` and `mmu`, compile `driver/tests/opengpu_<name>_test.c` with
`-std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined
-fno-omit-frame-pointer`, then run it with `ASAN_OPTIONS=detect_leaks=0`.
Use `-Idriver/tests/mmu_stubs` for MMU,
`-Idriver/tests/compute_submit_stubs` for native layout and `-Idriver` for the
other suites. Put executables in a temporary `.artifacts/` directory and remove
them once the checks end.
