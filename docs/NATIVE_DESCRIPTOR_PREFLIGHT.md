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
| 6 | `0x0f` plus optional bits 4–6 | All draws, referenced states, typed compatibility, complete drain. Bit 4 adds [fragment buffers](#native-fragment-buffer-submission). Bit 5 adds [bounded vertex attributes](#bounded-vertex-attributes). Bit 6 adds [bounded graphics texel fetches](#bounded-graphics-texel-fetches). |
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
mapped view for each used binding. A [public robust context](CONTEXT_ROBUSTNESS.md#combined-resource-contexts)
selects this policy together with the other required controls.

The [2×2 GLES 3.2 draw](CONTEXT_ROBUSTNESS.md#robust-fragment-storage-draw)
used three four-component scaled signed integer positions at stride 16.
The combined two-CU device received a 43-byte view with private input
version `0x82`. The last X and Y were complete. The three remaining bytes
of Z were all `0x01`. The four expected pixels and atomic results passed
with Z decoded as zero. Treating the partial bytes as an integer would
have clipped the triangle. The shader supplied a constant W.
Run the linked draw and `python3 -B scripts/test_native_sample_owner_oracle.py`
to check the original bytes and reject changed view lengths.

AXI discovery covered all four combinations of bits 4 and 5. The fetcher tests
covered all 25 formats, cached partial tails, packed words, restart,
large products, signed bias, sliced instancing, the last word below
4 GiB, cancellation with a held result, memory faults and reuse.
Linux and Mesa CPU tests checked the unchanged original GND, private
short views and flags across queued draws, version 8 layered image
submission, PATCHES and joint geometry. The tests use modeled OS and
hardware submission primitives. The [Mesa reproduction commands](NATIVE_UNIFORM_DISCOVERY.md#gallium-graphics-uniform-bounds)
exercise the vertex and uniform controls together. In the layered sample
tests, the three successive vertex views were 48, 43 and 48 bytes with
the vertex, fragment buffer and texel controls enabled only for the middle draw.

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

## Bounded graphics texel fetches

GNP1 word 6 bit 6 requires protected sources. It is independent of the
[compute control](COMPUTE_RESOURCES.md#bounded-compute-texel-fetches).
Linux returns one for `OPENGPU_PARAM_GRAPHICS_TEXEL_FETCH_BOUNDS` (18)
only with validated preflight, protected source transport and an enabled
MMU. The private Gallium setter `opengpu_pipe_set_graphics_texel_fetch_bounds`
requires an exact one. Nonempty submissions recheck the capability.
Sample submissions also check the saved runtime profile. Capability loss
returns `EOPNOTSUPP` before the submit ioctl and leaves the output fence untouched.

Graphics flag `OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS` (bit 3) selects the
policy on a fresh snapshot owner. Linux marks both header words in each
private GXR1 or GXR2 texture root it builds. Joint geometry validation
reconstructs the expected headers from the same owner after relocation.
The flag changes no API-unit mapping, resource permission, sampler state
or image extent. Submissions without textures gain no additional bindings.
New contexts and existing device profiles default to strict fetches.

AXI covered all eight combinations of bits 4–6. The Linux preflight probe
checked 8,192 feature and prerequisite combinations. CPU tests exercised
direct and layered vertex and fragment tables, tessellation tables,
compressed images with border colors, late policy changes and retirement.
Mesa 22.3.6 tested ordinary, sample, interpolation and joint submissions
using modeled kernel services. In three consecutive layered submissions
only the middle owner selected the vertex, fragment buffer and texel
policies together.

The six-stage RTL tests switched between strict and bounded GXR2 roots
on the same unit. An out-of-range fetch returned zero without reading
texel data. A bad binding identity and a partial marker still failed.
In-range fetches, sampling and size queries kept their original results.

A two-CU Sv32 host ran three 17×9 frames with 2× MSAA. The vertex stage
used unit 31 and the fragment stage used unit 17. Against a 2×2 RGBA8
view the first frame used x = −1 and x = 2, respectively. Both read
level metadata and neither touched the backing data pages on physical
AXI. The next two frames fetched (1, 1) in bounded and strict mode.
Each frame matched the four color attachments, depth, resolves and
guards byte for byte.

The opt-in GSS7/GJP6 resource profile combines all three GNP1 options
(`0x7f`), GUC1 graphics uniform bounds (`0xff`) and GCR1 compute
bounds plus image dimensions (`0x0fbfe7ff`). The native transport comparison tolerates GCR1 bits
25 through 27 only with their required commands. It still checks the exact
underlying profile. Two inconsistent GCR1 reads fail sample discovery,
even when both values would be valid separately. The unchanged original
word drives compute capability queries.

The original Mesa five-stage buffer texture draw passed DRM and Sv32
preflight with a modeled combined profile. Its CPU-only fence remained
pending as expected. The layered tests separately checked private
policy selection on the submission owner.

Both full-capacity two-CU profiles emitted FIRRTL and SystemVerilog.
The combined host's generated AXI registers matched the three values
above. Its GCR1 retained 16 lanes, eight warps per CU and 128 KiB L2.
On the modeled combined profile the triangle PATCHES producer selected
all three graphics policies through Gallium. The DRM ioctl received the
exact combined flags and Sv32 preflight passed with a pending fence.
This CPU check does not establish device execution or public robust contexts.

For the bounded CPU variant of the recipe below, set
`OPENGPU_TEST_JOINT_BOUNDED_DRAW=1` alongside the CPU preflight variable
and use `--ordinary-buffer-textures-1`. For device replay, build as in
[the shared model instructions](LOCAL_QUALIFICATION_ENVIRONMENT.md)
with `--resource-bounds` selecting the combined profile. Both original triangle PATCHES draws retired in
98,844 service cycles each on the two-CU GJP6 device. The first used
strict defaults. The second checked input version 0x82, tagged GUR and
GXR roots and unchanged binding records. Both verified stage texture
bindings, four multisampled color attachments and acknowledged cleanup.
These draws check policy propagation with valid inputs. The separate
[compute replay](COMPUTE_RESOURCES.md#bounded-compute-texel-fetches)
checked both ends of a buffer view and two out-of-range coordinates.

The public robust GLES 3.1 draw used an RGB32F view of 65,536 texels
at offset 4092. Both private GXR1 roots carried the bounded policy.
Each adjacent guard texel contained 0.5 in all channels. The vertex
shader added green from index −1 to the last green value of 0.125.
The fragment shader added that result to red from indices 0, 65535,
−1 and 65536. The two-CU device and API readback matched RGBA8 red
values 64, 128, 32 and 32 across the 4×1 frame. The multisample and
gather channels, original read-only views and cleanup also passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles31-bounded-textures --timeout 10800
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/test_native_sample_owner_oracle.py
```

```sh
for mode in '' '--bounded-draw'; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --resource-bounds $mode \
    --ordinary-buffer-textures triangle --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" \
    --timeout 14400 || exit 1
done
python3 -B scripts/qualify_compute_checked_gather.py --resource-bounds --dut "$DUT" \
  --public-gles31-compute-offset --timeout 10800
```

The [Mesa commands](NATIVE_UNIFORM_DISCOVERY.md#gallium-graphics-uniform-bounds)
exercise the per-context controls. Run the following in the
[qualification environments](LOCAL_QUALIFICATION_ENVIRONMENT.md).

```sh
sbt -J-Xmx7G -J-Xss6M -Dopengpu.productQualification=0 -Dopengpu.simJobs=4 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 \
  -Dopengpu.simReleaseHeap=1 -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
  'runMain opengpu.elaboration.EmitNativeDescriptorPreflightAbi --check' \
  'testOnly opengpu.system.NativeDescriptorPreflightCapabilitiesAxiSpec' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "advertise bounded"' \
  'testOnly opengpu.system.NativeAlignmentHostProfileSpec opengpu.system.ComputeResourceCapabilitiesAxiSpec' \
  'testOnly opengpu.system.NativeUniformCapabilitiesAxiSpec' \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "execute real sample/fetch/size"' \
  'testOnly opengpu.graphics.NativeBinnedGraphicsVirtualImageHostAxiSpec -- -z "bound vertex and fragment texel fetches"'
mkdir -p .artifacts
out=$(mktemp -d .artifacts/graphics-texels.XXXXXXXX)
export OPENGPU_TEST_SANITIZERS=1
for suite in preflight sources; do
  gcc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
    -fno-pie -no-pie -I driver/tests/compute_submit_stubs -I driver "driver/tests/opengpu_native_${suite}_discovery_test.c" \
    -o "$out/$suite" && "$out/$suite" || exit 1
done
for suite in compute_feature_query private_snapshot native_submit native_layered_submit \
             native_sample_transport native_sample_graphics protected_tessellation_joint_geometry_host; do
  python3 -B "scripts/test_$suite.py" || exit 1
done
```

The full-capacity emission uses the [vertex profile commands](#bounded-vertex-attributes)
with a fresh output directory for each of `--joint-geometry-texel-fetch-bounds`
and `--joint-geometry-resource-bounds` in place of `--joint-geometry-vertex-bounds`.
Run the combined CPU preflight in the pinned Mesa environment.

```sh
mkdir -p .artifacts
out=$(mktemp -d .artifacts/joint-bounds.XXXXXXXX)
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-buffer-textures --sanitize --build "$out/build"
PYTHONPATH=scripts python3 -B - "$out/profile.ognp" <<'PY'
import struct, sys
from pathlib import Path
from owner_resource_contract import SAMPLE_JOINT_DITHER_WORDS
from native_joint_geometry_live_oracle import SAMPLE_INPUT_PROFILE
caps = {0x368: 0xfbfe7ff, 0x3ac: 255, 0x4f8: 127}
words = [(w["address"], caps.get(w["address"], w["value"])) for w in SAMPLE_JOINT_DITHER_WORDS]
words.extend((0x600 + i * 4, v) for i, v in enumerate(SAMPLE_INPUT_PROFILE))
aux = [(0, 0x47550002), (0x60, 0x22c48040), (0x68, 0x160), (0x320, 1048576), (0x158, 0x02020810)]
def block(bank):
    return struct.pack("<I", len(bank)) + b"".join(struct.pack("<II", *pair) for pair in bank)
Path(sys.argv[1]).write_bytes(b"OGNP0004" + block(words) + block(aux))
PY
mkdir "$out/session"
OPENGPU_TEST_JOINT_CPU_PREFLIGHT=1 "$out/build/native-five-geometry" "$out/build/sources" \
  "$out/profile.ognp" "$out/session" --ordinary-buffer-textures-0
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
