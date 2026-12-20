# Native descriptor preflight

GNP1 describes optional hardware metadata admission for GNJ1 binned jobs. It
checks every GND and each referenced GFS before offering the frame's first
`begin`, so a malformed later record cannot follow an earlier vertex launch.
Advanced binned transport enables this scan automatically. Ordinary transport
can select `NativeBinnedGraphicsConfig.preflightDescriptors=true` independently.
The default remains off; the frozen alignment v2 target remains 72 words and
GCR flags `0x7fff`.

This is a component contract, not completed protected Linux submission, GLES
conformance, or product performance qualification. Driver feature bit 40 is not
advertised. Raw callers must publish immutable descriptors/resources and retain
code, mappings, allocations and address-space ownership through completion and
all drain. Scanning then re-reading does not protect memory from CPU writes.

## Admission and ownership

The scanner retains the full GNJ/GNF snapshots, fetches GND records with the
existing four line tags, and uses the production `TypedFragmentStateReader`
for GFS header, canonical padding, identity, versions, blend controls, shader
metadata and scratch checks. Shared pure validators preserve the existing
vertex input, shader, viewport/raster, topology and bin-role admission rules.
GFS is also checked against the frame's enabled typed attachments, sample mode,
engine count and each draw's varying/scratch assignment. Integer advanced
attachments fail before any frame begin. Every draw/reference is checked;
there is no reduced draw/state cache capacity or shader/interface limit.

GFS reads use previously unused descriptor IDs 4..7. GND reads retain IDs 0..3;
renderer IDs start at 16 as before. Only the enabled scanner instantiates the
additional reader and request queue. Ordinary off-profile reader states, tag
width and renderer capacities remain unchanged. The scan adds descriptor
traffic and latency; it is not a throughput qualification.

Offered reads and controls survive backpressure and a single-cycle cancel.
Cancellation stops further admission, drains accepted descriptor/GFS reads and
held child ownership, and retains the completion tuple until consumption.
Faulted/cancelled GFS does not publish a partial cache entry. After successful
preflight, execution re-reads records under the caller's immutable publication
contract. Existing indirect argument contents, attribute/index values, page
permissions and resource execution faults remain checked by their execution
owners; GNP does not claim to pre-execute those resources or arbitrary shaders.

## Safe discovery

ABI >= 2 and GCR1 bit 16 are required before probing GNP1. The independent
read-only block occupies `[0x4e0,0x500)`, immediately after GAB1; no existing
window moves. All older native/command/resource blocks end at or below GAB1's
`0x4e0` end. Storage `[0x420,0x440)`, uniform `[0x440,0x464)`, texture
`[0x480,0x498)` and counters `[0x4a0,0x4c0)` retain their addresses. Frozen GDB1
and the GAB1 advanced transport record are unchanged.

GNP1 occupies eight words.

| Word | Value | Meaning |
| --- | --- | --- |
| 0 | `0x474e5001` | GNP1 |
| 1 | `8` | words |
| 2 | `512` | GNJ bytes |
| 3 | `2048` | GNF bytes |
| 4 | `2048` | GND bytes |
| 5 | `512` | GFS bytes |
| 6 | `15`, `31`, `47` or `63` | All draws, referenced states, typed compatibility, complete drain. Bit 4 adds [fragment buffers](#native-fragment-buffer-submission). Bit 5 adds [bounded vertex attributes](#bounded-vertex-attributes). |
| 7 | `0` | reserved |

The driver rejects any unknown feature, changed fixed field or nonzero reserved bit. Missing presence
and older ABI paths make no optional MMIO reads. All writes, including zero
strobes, fail; held reads, burst boundaries, aliases, reset and protected VM
state do not mutate discovery. GNP presence is independent of advanced blending.
A custom integrated configuration with preflight alone has 80 discovery words
and flags `0x17fff`; with advanced blending it has 88 words and flags `0x1ffff`.
Neither custom configuration is the frozen v2 product qualification.

## Bounded vertex attributes

GNP1 word 6 bit 5 requires protected sources (GCR1 bit 17). Linux reports
`OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS` (16) as one only with validated
preflight, protected sources and an enabled MMU. The private Gallium
control `opengpu_pipe_set_vertex_attribute_bounds(pipe, 1)` checks for
an exact 64-bit reply of one. Native binned, layered and joint geometry
submissions recheck support. Capability loss returns `EOPNOTSUPP` before
submission. New contexts start strict.

`OPENGPU_VERTEX_ATTRIBUTE_BOUNDS` (submit bit 2) selects the policy for
one private owner, independently of uniform and fragment buffer controls.
Userspace still supplies GND word 327 as 1 or 2. After validating the
original record and views, Linux sets bit 7 in the private copy only.
The original format limits apply to both `0x81` and `0x82`. Older fetchers
reject both encodings. Plain versions keep strict faults on all hosts.

For an enabled array the fetcher checks each declared component against
the exclusive logical limit before using a cached line or issuing a read.
A partial or absent component decodes from zero. Packed 2:10:10:10 values
require all four bytes. Undeclared lanes keep their typed defaults and
disabled arrays keep their constants. Restart is recognized before index
bias. A biased index outside the unsigned 32-bit range cannot select a
wrapped element. Instanced bindings use their own divisor and base, and
an overflowing instance element affects only its binding.

The policy does not relax alignment, layout, GEM extent, aliasing, scratch,
array count, indirect argument or index stream checks. A fault on a valid
read still aborts the draw. A protected nonempty draw needs a nonempty,
mapped view for each used binding. This is a private control. Public
robust contexts remain unavailable.

AXI discovery covered all four feature combinations. The fetcher tests
covered all 25 formats, cached partial tails, packed words, restart,
large products, signed bias, sliced instancing, the last word below
4 GiB, cancellation with a held result, memory faults and reuse.
Linux and Mesa CPU tests checked the unchanged original GND, private
short views and flags across queued draws, version 8 layered image
submission, PATCHES and joint geometry. The tests use modeled OS and
hardware submission primitives. The [Mesa reproduction commands](NATIVE_UNIFORM_DISCOVERY.md#gallium-graphics-uniform-bounds)
exercise the vertex and uniform controls together. In the layered sample
tests, the three successive vertex views were 48, 43 and 48 bytes with
the vertex and fragment controls enabled only for the middle draw.

The two-CU virtual image host (four lanes, two warps per CU) passed
17×9 rendering with 2× MSAA through Sv32. The first draw retained
22 bytes of a 48-byte FP32 color array. The second vertex retained one
complete component and the third retained none. The independent raster
reference changed with that truncation. Both the mixed-policy frame and
a subsequent strict frame matched all four color attachments, depth,
resolves and guards byte for byte. These GPU-resident draws exercise
the RTL separately from the Linux and Mesa tests.

The opt-in two-CU GSS7/GJP6 configuration passed full-capacity FIRRTL
and SystemVerilog emission. The four fetchers include the policy and
the emitted GNP1 features are 63. Execution of the original Mesa draws
on that full configuration remains pending.

```sh
out=$(mktemp -d .artifacts/vertex-bounds.XXXXXXXX)
sbt -J-Xmx6G -Dopengpu.productQualification=0 \
  "Test / runMain opengpu.system.PrepareProtectedJointOwnerHost $out/host.fir --joint-geometry-vertex-bounds"
"$CHISEL_FIRTOOL_PATH/firtool" "$out/host.fir" -format=fir --mlir-disable-threading \
  --split-verilog -o="$out/rtl" --lowering-options=disallowLocalVariables,disallowPackedArrays \
  --enable-layers=Verification,Verification.Assert
test -s "$out/rtl/GpuHostSystemAxi.sv"
sbt 'runMain opengpu.elaboration.EmitNativeDescriptorPreflightAbi --check' \
  'testOnly opengpu.graphics.VertexInputFetcherSpec opengpu.system.NativeDescriptorPreflightCapabilitiesAxiSpec' \
  'testOnly opengpu.graphics.TessellationVertexDrawReaderSpec opengpu.graphics.NativeLayeredGraphicsJobReaderSpec' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "advertise bounded vertex"'
sbt -J-Xmx7G -J-Xss6M -Dopengpu.simJobs=4 -Dopengpu.simLowMem=1 \
  -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
  'testOnly opengpu.graphics.NativeBinnedGraphicsVirtualImageHostAxiSpec -- -z "zero short vertex attributes"'
export OPENGPU_TEST_SANITIZERS=1
python3 -B scripts/test_compute_feature_query.py
python3 -B scripts/test_native_input_snapshot.py --sanitize
python3 -B scripts/test_native_submit.py
python3 -B scripts/test_native_layered_submit.py
python3 -B scripts/test_native_sample_transport.py
python3 -B scripts/test_native_sample_graphics.py
python3 -B scripts/test_tessellation_vertex_source.py --sanitize
python3 -B scripts/test_tessellation_vertex_plan.py --sanitize
```

## Native fragment buffer submission

GNP1 word 6 bit 4 advertises GIR2 with image, storage, storage atomic and
counter execution. The host requires the corresponding GCR1 bits 4, 5, 10
and 8. Unknown features, missing services and a nonzero reserved word
invalidate discovery. A device without GNP1 still performs no optional read.
Linux reports `OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS` (14) as one only with
protected sources, descriptor preflight, GIR2 support and an enabled MMU.

The 128-byte `SUBMIT_NATIVE_BINNED` request retains the existing plan sizes.
Versions 5 and 6 use `reserved[1]` for a pointer to an array of 88-byte
`drm_opengpu_native_fragment_buffers` records in GFS order. The length is
`states_bytes / 512`. Each record contains four storage views, a counter
view and two 4-bit masks for readable and writable slots. The views name
original GEM handles, offsets and lengths. Unused fields must be zero.

| Version | Draw plan | `reserved[0]` |
| --- | --- | --- |
| 5 | Ordinary, 792 bytes | Zero |
| 6 | Layered, 2056 bytes | Writable GNY2 completion view |
| 7 | Ordinary with images, 792 bytes | Zero |
| 8 | Layered with images, 2056 bytes | Writable GNY2 completion view |

Versions 7 and 8 require `OPENGPU_PARAM_NATIVE_FRAGMENT_IMAGES` (15).
This query lets a driver distinguish image submission support from a
kernel that implements only versions 5 and 6 on the same hardware.
`reserved[1]` points to one 408-byte `drm_opengpu_native_fragment_resources`
record per GFS state. The original 88-byte prefix is followed by four
image views. Each bound `slot` is a GEM handle. Unused records are all
zero and the job needs at least one image. Linux validates the pitched
level extent, checks physical cache-line aliases and retains the backing
objects. Image-only states use GIR1. Mixed image and buffer states use GIR2.
Both reference a private GIU1 table with fragment-only stage masks.
Buffer images, integer atomics and floating-point exchange also require
their respective GCR1 grants. Atomic instructions require a read/write
view of a compatible format.

All four versions use strict storage and counter bounds by default and
accept `OPENGPU_FRAGMENT_BUFFER_BOUNDS` (bit 1). The independent uniform
block flag remains subject to its own capability. These versions do not
combine the texture or feedback pointer formats with buffer views.

For versions 5 and 6, Linux retains the original objects, waits on
producers and on prior readers of writable views, then builds private
GIR2 and GSB1 records.
The job holds its references and reservation fences through retirement.
Tests checked both buffer-only versions, unsupported hardware, invalid
pointers and ranges, permissions, aliases with code and completion,
timed-out dependencies, unchanged output fences on rejection, closed
handles, the copied RX instructions and the original mappings.
The 32-bit i386, 64-bit x86 and AArch64 layout probes passed.

Six AXI cases verified discovery. The independent Linux probe covered
4,096 feature and prerequisite combinations. The ordinary 17×9 two-CU
host test reads the extended feature word and exercises the load, atomic
add and counter increment sequence used by the version 5 fixture.
Linux tests with modeled kernel primitives also covered a version 7
cross-page read and layered image write, a same-line alias rejection
and version 8 storage, counter and buffer image views in one GEM.
They checked original mappings, reference lifetimes, per-state operation
permissions and rejection before fence publication. The
[public buffer](SHADER_IMAGE_EXECUTION.md#public-gles-fragment-buffers)
and [image draws](SHADER_IMAGE_EXECUTION.md#public-gles-fragment-images)
exercise the protected device separately.

```sh
sbt -J-Xmx7G -J-Xss6M -Dopengpu.simJobs=4 -Dopengpu.simLowMem=1 \
  -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
  'set Test / parallelExecution := false' \
  'runMain opengpu.elaboration.EmitNativeDescriptorPreflightAbi --check' \
  'testOnly opengpu.system.NativeDescriptorPreflightCapabilitiesAxiSpec' \
  'testOnly opengpu.graphics.NativeBinnedGraphicsHostAxiSpec -- -z "preflight GIR2" -z "execute a fragment image store"'
# Linux
set -e
export OPENGPU_TEST_SANITIZERS=1 UBSAN_OPTIONS=halt_on_error=1
out=$(mktemp -d)
for name in native_preflight_discovery native_sources_discovery native_geometry_transport_discovery native_sample_transport; do
  cc -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Idriver "driver/tests/opengpu_${name}_test.c" -o "$out/check"
  "$out/check"
  echo "$name passed"
done
rm -f "$out/check"
rmdir "$out"
python3 -B scripts/test_compute_feature_query.py
python3 -B scripts/test_native_submit.py
python3 -B scripts/test_native_sample_graphics.py
python3 -B scripts/test_protected_tessellation_submit.py
```

Run `python3 -B scripts/test_native_layered_submit.py` with a compiler
supporting native and `-m32` layouts on Linux or with Clang on macOS.

## Validation and reproduction

The two enabled reader RTL cases cover a three-draw job with malformed final
GND/GFS, strict advanced/integer admission, reordered tagged replies, descriptor
and GFS memory backpressure, single-cycle cancellation, late memory faults,
held begin/completion and healthy reuse. Negative cases observe zero child
begin/draw offers accepted. Six AXI cases cover disabled and enabled ABI 1 and ABI 2 profiles,
protected sources and the optional buffer record. Two pure ABI/configuration cases and actual generator checks pass.
The C discovery test checks the literal record and all 256 single-bit changes.
Eight existing regression cases also pass: three off-profile native reader
cases (snapshots/4 GiB, malformed admission, held cancellation), three vertex
input cases (16 attributes, invalid layouts, 4 GiB), and the unchanged vertex
shader/bin admission cases. The latter use existing actual 2CU, 4-lane/2-warp
component fixtures; they are not full 2CU, 16-lane/8-warp product qualification.
The preflight and regression cases cover the hardware and its discovery.
The protected ioctl tests are described above.

Use a short GPU-local temporary path for sbt's Unix socket. Cold compilation of
the complete test sources needs 3 GiB; the selected simulations use 2 GiB.

```sh
task_tmp=$(mktemp -d /Users/duckdonald/workspace/gpu/.artifacts/nXXXXXXXX)
trap 'rm -rf "$task_tmp"' EXIT
export TMPDIR="$task_tmp"
sbt -J-Xmx3G -J-XX:ActiveProcessorCount=2 -J-Djava.io.tmpdir="$task_tmp" 'Test/compile'
sbt -J-Xmx2G -J-XX:ActiveProcessorCount=2 -J-Djava.io.tmpdir="$task_tmp" \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  'testOnly opengpu.graphics.NativeBinnedGraphicsJobReaderSpec -- -z "preflight every"' \
  'testOnly opengpu.system.NativeDescriptorPreflightCapabilitiesAxiSpec opengpu.graphics.NativeAdvancedBlendAbiSpec'
sbt -J-Xmx2G -J-XX:ActiveProcessorCount=2 -J-Djava.io.tmpdir="$task_tmp" \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  'testOnly opengpu.graphics.NativeBinnedGraphicsJobReaderSpec -- -z "snapshot three canonical"' \
  'testOnly opengpu.graphics.NativeBinnedGraphicsJobReaderSpec -- -z "reject malformed envelopes"' \
  'testOnly opengpu.graphics.NativeBinnedGraphicsJobReaderSpec -- -z "retain offered memory begin"' \
  'testOnly opengpu.graphics.VertexInputFetcherSpec -- -z "fetch all sixteen attribute slots"' \
  'testOnly opengpu.graphics.VertexInputFetcherSpec -- -z "reject invalid layouts"' \
  'testOnly opengpu.graphics.VertexInputFetcherSpec -- -z "retain a 4 GiB"' \
  'testOnly opengpu.graphics.VertexShaderStageSpec -- -z "reject invalid layouts before input access"' \
  'testOnly opengpu.graphics.VertexBinPipelineSpec -- -z "reject draw identity raster viewport topology"'
python3 scripts/test_driver.py
python3 scripts/test_changed_test_suites.py
python3 scripts/test_test_selection.py
```

The remaining production contract includes kernel-owned GNJ/GNF/GND/GFS and
RX code/uniform publication, complete original-GEM dependency/VA/PA ownership,
submit/retire integration, frontend submission and fresh enabled-product
qualification. Ordinary native geometry shader admission and the remaining H8
shader/resource/API contracts remain separate open work.
