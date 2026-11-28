# Protected five-stage geometry BUILD

GNQ7/8/9 version 3 is a separate protected entry for isoline/triangle/quad
geometry attachments. GNQ1–6, GNT7–9 and GVM2 retain their existing formats and
validators. The [word contract](abi/protected-tessellation-joint-geometry-v1.json)
is explicit little-endian data; Scala Bundle packing is not a wire ABI.

The schema now also freezes the independent private host command, GNZ3
completion and GJP2 internal profile probe. The command uses tag `0x474a0200`;
GNZ3 has 46 words and retains the GNZ2 prefix addresses; GJP2 uses
`0x474a5002` at `0x600–0x60c`. The codec, exact wide-field validation, address
map and test results are recorded in
[the geometry host ABI section](GEOMETRY.md#private-geometry-host-abi-codec).
The schema alone enables no route; the opt-in Scala transport is described
below.

The root retains the original sequence/frame/directory structure and adds an
exact GGA1 table. Its 64-byte header binds count and context/pass/generation.
Each 1,024-byte entry binds sequence index, state handle, domain, GS command ID,
GS task/input-primitive bases, independent input/output sequences, a separately
bounded GNG1 record and 64 TES-packed-to-GS-input mappings. Entry flags and words
80..179 are zero: this BUILD route does not admit transform-feedback descriptors,
resources or permissions. Linked fragment shaders are limited to GS-aware ABI5
and ABI7. Their full 16-varying/four-color prefixes are 47,104 and 48,640 bytes;
smaller ABI5 prefixes are rejected before any source copy.

BUILD captures every nested input before invoking callbacks, checks exact source
and identity relationships, rejects physical cache-line aliases across the five
stages, VS scratch and frame resources, and appends private RO/NX program,
uniform, GNG, GGA, directory, sequence, state, frame and root segments. Prepare
then validates the placed owner graph, actual GGA/GNG links, executable ranges,
uniform roots, fragment ABI and every segment/resource envelope. Full-record
scratch is heap allocated; allocation failure closes publication. Output remains
unchanged on failure and the whole partially built owner must be retired.

The CPU fixture exercises all three domains with ABI5/7, independent catalog
permutations, semantic maps, private MMU placement, source/identity rejection,
ABI10 rejection, feedback-reserved rejection, physical alias rejection,
post-prepare corruption and heap-allocation failure. It does not execute shaders
or prove GPU behavior.

Subsequent GPU PRs #961 and #962 added the no-TF ABI5/7 geometry RTL/readers and a
direct typed-isoline `full5`/`pointcoord` two-CU retained Verilator replay. Those
results are separate from this BUILD/prepare contract and predate the private
host transport; they do not enable driver submission or public discovery.

The three thin `TessellationSystem*JointGeometryVertexImage` parents connect
the GNQ7/8/9 controller, typed range and native-geometry image internally, with
default-closed admission and real invalidation peer ports.
`TessellationJointThreeDomainGeometryJobImage` now composes them over one shared
geometry image bank/owner/mux, three-domain memory/payload fabrics, a
three-client shader router and sample mux. Its physical images enable geometry
input and empty states; each domain's native-geometry memory/payload capacity is
computed independently and required to match. Each typed range now performs an
owner-aware all-lines L1 invalidation and waits for done before begin. The thin
parent arbitrates this gate with the external geometry invalidate peer, retains
accepted invalidate/done through cancellation, and never broadcasts to another
domain. The bank owner retires after outer completion fire plus complete
physical drain.

The new composition spec passed 3/3, existing bank/memory/payload/sample/parent
and elaboration checks passed, `TypedReplayEmptyStateSpec` passed 3/3, and one DUT
completed GNQ7→GNQ8→GNQ9 4×4 clear-only without reset. The run used independent
image/padding/directory/guard oracles, a delayed physical write fault with
cancellation, held outer completion, held invalidate/done and healthy reuse.
The existing geometry controller does not propagate the image fault address, so
that negative case checks status 3/stage 6 rather than the address. See
[joint parent results](TESSELLATION_JOINT_NATIVE_PARENT.md#shared-gnq789-geometry-owner).
This enables only the default-closed Scala host transport. It does not enable a
driver queue, public submission, TF or ABI10, and does not claim original-shader
CU/frame execution or product acceptance.

## Private-host live front bridge

The exact `NativeAlignmentHostProfile.protectedJointGeometryTarget` now freezes
the two-CU/16-lane/eight-warp/four-engine geometry host, 65536 paged capacity and
524288/69632-byte five-owner/twelve-port payload. Advanced blend, sample shading,
legacy joint tessellation and geometry-command feedback remain closed. The
profile exposes 100 discovery words plus five auxiliary registers, GCR1
`0x8b67ff` and the exact four GJP2 words. `PrepareProtectedJointOwnerHost`
accepts mutually exclusive `--full-factory` and `--joint-geometry`; the latter
emits the full geometry target.

`OGCAP007` and `OGNP0004` are independent geometry capture/profile wires.
`native_owner_driver` supports geometry profile probing and active owner series.
GNZ3 receipts contain 46 words and are emitted/compared by report kind; the MMIO
fixture maps the complete prefix, legacy tail, geometry tail and zero padding.
The test-only `native_kernel_submit_joint_geometry` wrapper runs the real
snapshot/BUILD/prepare/publish/scheduler composition without a DRM ioctl or UAPI
registration. Under `OPENGPU_NATIVE_MMIO` it uses the extracted production
geometry profile/async bodies; the non-MMIO CPU fixture retains its stub.

The geometry batch supports normal held/retired completion, source cancellation
and physical write-fault capture. Geometry cancel emits an OGCAP009 cancel-read
capture (no held checks) drained through `native_kernel_cancel_joint` +
`native_kernel_drain_joint_reset` + `native_kernel_observe_joint_reset_retired`
with `-ECANCELED`, mixed GNZ2/GNZ3 pending still failing closed; physical
write-fault emits an OGCAP008 replay capture with an aligned owned writable
physical line, GNZ3 status 3/stage 6, `-EIO`, and no propagated fault address.
`native_kernel_capture_joint_uniform_read_fault` produces an OGCAP010 uniform-read-
fault replay capture (GNZ3 status 1/stage 5, `-EIO`). The existing GNZ2
cancel/read-fault formats and behavior are unchanged. No geometry ioctl/DRM UAPI
is added; this is still a prerequisite bridge only: no live DUT session,
original-shader CU/frame, product-FPS or physical-timing result is claimed.

## Validation

- The generated ABI/schema suite passes all 10 tests, including exact header
  regeneration and fail-closed schema mutations.
- JDK21 production/test compilation passes. The private host transport, MMIO,
  GCR1, protocol, geometry-only top, controller/range invalidation and shared
  owner checks pass 52 focused cases. The changed-suite selector passes 183
  tests plus both integration/large-PR catalogs; `bash -n` and
  `git diff --check` pass.
- The Clang ASan/UBSan owner/MMU runner passes the existing joint suite and all
  three geometry domains. It compiles 28 translation units, checks 128 distinct
  dependencies and 398 consumed inputs, and rejects all 16 existing plus 9 new
  geometry semantic controls. The same positive fixture passes Ubuntu GCC13 with
  `-O2 -Wall -Wextra -Werror` and ASan/UBSan.
- The sanitizer host lane passes every `scripts/test_scripts.sh` command except
  the optional LLVM ISA smoke. That smoke already passed on the unchanged pinned
  LLVM `2ba9912b981d8819ffecda059cc41872f986bcf3` in GPU PR #957; its ended build
  tree was not retained, so this delivery does not claim a fresh LLVM rebuild.
- The GJP2/GNZ3 codec and public-ioctl exclusion pass. The three-domain actual
  owner/MMU BUILD/prepare/command/enqueue fixture and all 16 existing plus nine
  geometry semantic negative controls pass under ASan/UBSan. The unified
  completion race passes 256 iterations with 46-word GNZ3 reads, IRQ/poll/abort,
  cancel, timeout, delayed completion and mixed-report fail-closed checks. The
  actual native submit/owner/MMU and MMIO production-body fixtures also pass
  under ASan/UBSan.
- The live-front exact target passes profile 4/4, exact-profile elaboration 1/1
  and geometry-only elaboration 1/1 after JDK21 `Test / compile`. The GNZ3 Python
  oracle passes 6/6; both Python selector suites, geometry-host sanitizer,
  protected-joint sanitizer/negative-controls, unified race, native submit and
  native MMIO capture with the `OGCAP007` parser pass. No live DUT was run.
- A fresh ARM64 Linux 7.2/GCC 15.2 Kbuild compiles every `gpu_drv` module object,
  including `opengpu_protected_tessellation_joint_geometry.o`, then MODPOST and
  `gpu_drv.ko`. `-Werror=frame-larger-than=2048` passes. The module was not loaded.

## Limits

This delivery connects the private codec to kernel C command sealing, scheduler
dispatch, IRQ/poll drain, abort/timeout cleanup and fault snapshots. It does not
register a driver ioctl, public queue, discovery feature, transform-feedback route
or ABI10, and it does not change DRM UAPI, userspace Gallium/public submit or
Mesa/Gallium producers. GJP2 is an internal read-only probe; GCR1 bit23 reports
private host presence only, and the legacy native-source validator receives a
mask without bits22/23. Raster discard and all feedback/TF command metadata remain
rejected on this private route.

It does not close P17, P39 or P40 and does not replace their actual CU/frame,
range/image ownership or product checks. No original-shader CU/frame,
product-FPS or physical-timing result is claimed. The later #961/#962 direct
typed-isoline evidence and the clear-only shared-owner run do not remove the
protected-host, three-domain, fault/cancel or product limits described above.

## Reproduction

```sh
export JAVA_HOME=/opt/homebrew/opt/openjdk@21
export JAVA_OPTS='-Xms1G -Xmx6G -Xss6M -XX:+UseG1GC -Dfile.encoding=UTF-8'
export JVM_OPTS="$JAVA_OPTS"
bash scripts/scala_autofix.sh origin/main
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simJobs=2 \
  'set Test / parallelExecution := false' 'Test / compile' \
  'testOnly opengpu.graphics.TessellationJointGeometryHostProtocolSpec opengpu.system.TessellationHostAxiCommandSpec opengpu.graphics.TileBinHostCommandPortSpec opengpu.system.TessellationJointGeometryRangeInvalidationGateSpec opengpu.system.TessellationJointGeometryNativeControllerSpec opengpu.graphics.GpuCommandMmioSpec opengpu.system.ComputeResourceCapabilitiesAxiSpec opengpu.system.NativeAlignmentHostProfileSpec' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "exact geometry profile"' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "geometry-only"'
sbt -batch 'testOnly opengpu.system.TessellationJointThreeDomainGeometrySpec'
sbt -batch 'testOnly opengpu.system.TessellationJointEmptyFrameSpec -- -z "GNQ7 GNQ8 GNQ9"'
python3 -B scripts/generate_protected_tessellation_joint_geometry_abi.py --check
python3 -B scripts/test_protected_tessellation_joint_abi.py
python3 -B scripts/test_protected_tessellation_joint_geometry_host.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_protected_tessellation_joint.py --sanitize --negative-controls
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_unified_completion_race.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_submit.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py --executor-root .
python3 -B scripts/test_changed_test_suites.py
python3 -B scripts/test_test_selection.py
bash -n scripts/scala_autofix.sh scripts/select_tests.sh scripts/ci_shard_tests.sh scripts/test_scripts.sh
git diff --check
python3 -B scripts/test_protected_tessellation_joint.py --sanitize --negative-controls
OPENGPU_TEST_SANITIZERS=1 PYTHONDONTWRITEBYTECODE=1 bash scripts/test_scripts.sh
```

The full host command requires an explicit source-matching LLVM build for its
ISA-smoke step. Without that optional build, record the omission explicitly; do
not weaken the smoke's source/build pin checks. For the module build, stage the
current top-level driver inputs under `.artifacts`, then run:

```sh
stage=$(mktemp -d "$PWD/.artifacts/joint-geometry-kbuild-XXXXXX")
cp driver/*.c driver/*.h driver/*.inc driver/Makefile "$stage/"
gmake -C /path/to/configured/linux-build M="$stage" ARCH=arm64 \
  CROSS_COMPILE=aarch64-linux-gnu- \
  KCFLAGS='-fstack-usage -Werror=frame-larger-than=2048' -j1 gpu_drv.ko
rm -rf "$stage"
```

The owner/MMU runner bounds each process group and removes its temporary build
inputs after completion. Keep the broad `Scala regression` workflow disabled.
