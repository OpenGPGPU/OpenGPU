# Sample-rate fragment invocation scheduling

Status: standalone integrated component with directed tests on local main. It
is not yet wired into the fragment shader owner; interpolation at the emitted
positions, shader execution and per-sample output merging remain open.

`FragmentSampleShadingScheduler` turns one covered pixel into the fragment
shader invocation sequence required by GLES 3.2 sample shading.

## Contract

- A request carries the pixel coordinate, its `maxSampleCount`-bit coverage
  mask, the sample mode (1x, 2x or 4x), a sample-shading enable and the
  32-bit minimum sample shading value.
- Sample shading is active when the enable is set and the minimum value is
  nonzero. The owner then emits one invocation per covered sample in
  ascending sample order. Each invocation carries the sample id, the
  programmed sample position for that mode (one of the four quarter-pixel
  corners), a mask containing only that sample and `perSample=true`.
- Otherwise it emits one invocation at the pixel centre with sample id zero,
  the complete request mask and `perSample=false`.
- Zero coverage, coverage bits at or above the sample count and reserved
  sample modes are rejected before any invocation. A completion record always
  reports the status and emitted count; invocations and completion are held
  under backpressure and cancellation publishes status 4 after draining.
- The minimum value is consumed only as zero versus nonzero. This standalone
  block conservatively selects every covered sample for any nonzero minimum;
  fractional granularity is not scheduled. ES 3.2 requires at least
  `max(ceil(minimum * samples), 1)` unique input sets, rather than requiring
  full sample rate for every nonzero minimum.

## Results

Status is 0 success, 1 invalid coverage or mode, and 4 cancelled. Sample
positions match `Msaa.positions`: `(0,0)` for 1x, `(-1,-1)` and `(1,1)` for
2x, and the four corners in sample-id order for 4x.

## Directed evidence

`FragmentSampleShadingSchedulerSpec` passes three cases covering 58
scheduler configurations:

- every nonzero coverage mask for 1x, 2x and 4x modes, with sample shading
  disabled, enabled with a zero minimum value, and enabled with a nonzero
  minimum value (ordering, sample ids, positions, per-sample masks, emitted
  counts and completion);
- rejection of zero coverage, high coverage bits and a reserved mode without
  emitting an invocation;
- held invocation ownership and cancellation into a drained status-4
  completion.

```sh
sbt 'testOnly opengpu.graphics.FragmentSampleShadingSchedulerSpec'
```

## Remaining work

Fragment-owner integration, interpolation at sample positions, per-sample
output merging, `gl_SampleID`/`gl_SamplePosition` delivery outside the
invocation record, API/compiler exposure and product qualification remain
open.

## Per-sample colour merge

`FragmentSampleColorMergeUnit` resolves four per-sample UNORM8 colours into
one RGBA8 pixel using the covered samples under the active 1/2/4 sample count.
Each channel is summed over covered samples and divided by that count with
round-half-up; uncovered samples are ignored and an empty coverage produces
zero. Noncanonical coverage above the sample count and unsupported counts are
rejected. 300 directed cases plus invalid/empty coverage cover the merge
(`FRAGMENT_SAMPLE_MERGE`).

## Default-off native layered source implementation

`NativeBinnedGraphicsConfig.sampleShading` is a development constructor option,
false by default and restricted to the complete native layered route. Fragment
versions 6 (ordinary) and 7 (internal geometry) request full sample-plane shading;
versions 1–5 retain their input/output offsets and control-bit checks. Existing
default capability words advertise versions 1–4.

The native replay owner retains the original primitive. Before interpolation,
`FragmentSamplePlaneSequencer` owns each original raw four-pixel quad, emits its
covered sample planes in order, and makes absent lanes helpers. Posted planes
stay immutable through cancellation until their actual handshake. The original
streaming FP32 preparation uses its full-width sample-edge arithmetic to
recompute weights, reciprocal W, depth and all smooth varying components for
the selected sample. Point coordinates use the same sample location. Flat
components keep the existing rule; no post-interpolation value duplication is
used. Completion waits for the sequencer and all arithmetic/output ownership
to drain. Per-primitive plane counters include two additional bits; public
`VertexRasterCompletion`/GNY2 summary fields and serialized layouts are unchanged.

The sample ABI appends SampleID and SamplePosition.xy to the existing input
prefix after point/geometry inputs; the coverage array supplies SampleMaskIn.
At 1x the logical sample identity remains valid while FragCoord.xy is packed at pixel center, consistent with
SamplePosition=(0.5,0.5), depth and varying evaluation.
Actual shared-CU output readback accepts control bit 6 as mask-written and bits
10:7 as its low four mask bits only for versions 6/7. It intersects that mask with
the invocation's own coverage and applies discard before the existing typed
sample/depth/stencil/MRT backend. Old versions still reject bits 31:6. Different
sample colors are stored independently and resolved by the existing final image
resolve. No preliminary UNORM8 average is inserted.

At the default 128-lane CU capacity, the largest sample FS prefix is
`(77 + 16 + 2) * 512 = 48640` bytes. The existing full VS prefix remains the
maximum 69632-byte reservation; four fragment slots use 278528 bytes and five
owner slots use 348160 bytes, fitting the existing 512 KiB pool without changing
slot/handle/owner namespaces. The input coalescer admits 77 input arrays while
keeping its existing 128-row physical banks, sixteen slots and four MRTs.

Source fixtures include an independent geometric triangle oracle for 1x/2x/4x
sample interpolation with 64 varying components and helper lanes; real two-CU
fragment input/mask readback under local and spilled staging, including actual
shader loads of FragCoord.xyzw at zero, negative and positive origins for every
1x/2x/4x ordinary/GS sample; and a
mixed ordinary/GS, four-image-owner layered renderer fixture with 4-lane/1-warp
CUs and complete interface/storage capacities. The latter feeds
SampleID, SamplePosition and recomputed pointCoord into actual shader outputs,
retains only samples 0/2 with a shader mask, checks every raw sample and final
resolve, and retains the real held-allocation cancel/no-reset reuse case. The
layered fixture uses physical memory services and fixed shader instruction
programs.

Reproduce the sample-plane fixtures with the focused suites.

```sh
sbt -J-Xmx2G -J-XX:ActiveProcessorCount=2 -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.simSeparateBuild=1 \
  -Dopengpu.nativeLayeredSamplePlaneQualification=1 \
  clean 'Test / compile' \
  'testOnly opengpu.graphics.FragmentSamplePlaneSequencerSpec opengpu.graphics.Fp32FragmentInterpolatorSpec' \
  'testOnly opengpu.graphics.FragmentShaderStageSpec -- -z "real sample inputs"' \
  'Test / runMain org.scalatest.tools.Runner -oD -s opengpu.graphics.NativeLayeredSamplePlaneSpec'
python3 -B scripts/test_test_selection.py
python3 -B scripts/test_native_layered_abi.py
```

Remaining E32-04l/m/n work includes actual execution of the complete profile,
protected driver/compiler publication and builtin lowering, capability exposure,
API enable/minimum sample fraction and sample-qualifier/static-use linkage,
coverage/alpha-to-coverage API state, and original Mesa ESSL end-to-end cases.
The later GSS3 replay uses the CU interpolation query service for dynamic
`interpolateAtSample` and `interpolateAtOffset`. [GSS3 results and commands](FRAGMENT_INTERPOLATION_LOCATIONS.md#protected-native-transport)

The sample-enabled typed renderer accepts private `tests.version` 2 for
alpha-to-coverage. It takes the floating-point alpha from color output zero
and intersects the ordered mask with the raster and shader sample masks
before depth, stencil and color updates. Integer draw buffer zero bypasses
the alpha conversion. The pixel backend receives its existing version-1 state
and the effective coverage. The conversion follows the multisample coverage
rule in §15.1.1. [OpenGL ES 3.2 specification](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf#page=399).

The directed layered fixture enables this state only on the GS draw. Alpha
0.5 at four samples selects the low two sample bits, which intersect the
shader mask `0b0101` to retain sample 0. It checks every attachment, depth,
resolve and cancellation/reuse through physical CUs.

At `75bcc7d49`, the assertion-enabled hierarchical Verilator run passed on the
25×1, two-layer, 4× frame with two 4-lane CUs and four image engines. Both
healthy passes matched the raw samples, resolves, depth, typed MRT stores and
memory guards. Four resident payload allocation replies stayed stable during
peer cancellation. The owner drained the replies before the second healthy
pass reused the same model without a reset. The run recorded 82 shader
launches across the three passes. This result covers the directed RTL
component.

The opt-in `two-cu-vga60-owner-v2-sample-coverage-stage` factory carries the
eight-word GSS2 record at `0x520`. Its magic is `0x47535302`, version is 2,
and features are `0x3f`. Bit 5 enables version-2 late-test state in the
protected layered ioctl. The private ordinary Gallium encoder reads
`pipe_blend_state.alpha_to_coverage` for multisampled draws. The kernel
validates the whole discovery record before allowing version 2 in a copied
GFS. The protected tessellation paths use the original late-test state.
Public Gallium capability exposure and product timing remain pending.

CPU checks cover both sample records, rejection of mixed records, rejection of
version-2 state on GSS1 and publication of the exact version-2 word in a
protected snapshot on GSS2. Both generated headers and the eight owner-host
profile tests pass. The original Mesa Gallium CPU test passes with each
synthetic discovery record. The bound blend state leaves a single-sample draw
at version 1. At two samples GSS1 rejects the enabled state and GSS2 encodes
version 2.

The original `alpha-to-coverage.frag` writes two FP32 colors and depth. At 2×
the shader keeps both samples and half-alpha removes sample 1. At 4× the
shader removes sample 1 and half-alpha removes samples 2 and 3. The protected
case binds the ordered GSS2 discovery words, exact late-test state and original
Mesa shader. Its independent oracle checks four color images, depth, GNY2,
physical guards and context retirement. The Linux ASan/UBSan run passed 18
original ABI6/7 programs and 54 CPU oracle cases. The four directed RTL
sample-readback tests also passed for resident and external scratch with
ordinary and GS inputs.

The assertion-enabled GSS2 Verilator owner at `ac10eadd2` passed the complete
private protected replay of the original shader at 1x, 2x and 4x. At 1x the
path uses base late-test state. The independent image oracle verifies the
combined alpha and shader masks at 2x and 4x, along with four color images,
depth, GNY2, physical guards, retirement and final context cleanup. The
qualification uses two CUs. Clock and 640x480 at 60 FPS remain unqualified.

The original Mesa 22.3.6 alpha-to-coverage shader also passed at 4× on the
assertion-enabled dual-CU GSS3 Verilator owner at `fd73f3567`. A 25×1 frame
visited four tiles. The oracle verified the original program and coverage
state, all four color allocations and D32F samples, the GNY2 completion,
physical guards and acknowledged context cleanup.

```sh
gss3_owner="$PWD/.artifacts/gss3-owner"
python3 -B scripts/qualify_native_sample_owner.py --case alpha-to-coverage-tiles --samples 4 \
  --executor "$gss3_owner/executors/native-sample/executor" \
  --executor-qualification "$gss3_owner/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)"
```

The original Mesa `sample-qualifier` shader reads a sample-qualified varying
and `gl_SampleMaskIn`. The declaration supplies the sample-rate requirement.
The private Gallium program compiler selects ABI6 when the linked fragment
program requires sample-rate inputs. It retains the consumed varying components
and publishes a smooth draw with ABI6 in the protected GFS source. Linux
ASan/UBSan encoding checks pass against the GSS1 and GSS2 discovery records.
The original ABI6 program also passed the protected Linux CPU submission
bridge at 1x, 2x and 4x, verifying all 47 compiled RX words. The full-owner case
checks the mask at each stored sample. On GSS1 and GSS2, ABI6 evaluates smooth
varyings at the corresponding sample. The private linker rejects mixed smooth
and sample-qualified inputs on those profiles. An original linked Mesa shader
with both declarations verified this rejection under ASan/UBSan on GSS1 and
GSS2. The two-CU Verilator fragment-stage suite
passed 112 executions of eight original Mesa shaders across ABI6 and ABI7.
It checked all sample IDs at 1x, 2x and 4x, including held exports, sample
masks, depth and the expected MRT words. The ordinary protected draw also
checks sample and default inputs in one linked shader.
[Khronos sample interpolation specification](https://registry.khronos.org/OpenGL/extensions/OES/OES_shader_multisample_interpolation.txt)

The private ABI6 Gallium compiler shares the checked GUR1/GUB1 uniform emitter.
An original Mesa shader uses a sample-qualified varying at slot 15, a flat
varying at slot 13, a default vec4 and a UBO at API binding 2. Linux ASan/UBSan
tests on GSS1 and GSS2 verify the consumed components, logical binding,
original GEM offset and default bytes. The protected instruction validator
accepts those ABI6 words with owned uniform views and rejects the same words
without that ownership. These checks cover compilation and source capture.
Actual combined uniform and sample-plane execution remains pending.

The linked `pixel-sample-mask` shader reads `gl_SampleMaskIn` and a centroid
varying at slot 14. The private Gallium path selects ABI4 on a 4x draw and
encodes its consumed components in the GFS centroid mask. Both Linux discovery
fixtures pass the state encoding and protected code validation. Full-owner
image replay of that shader remains pending.

The ordinary ABI4 compiler also lowers Mesa's `INTERP_CENTROID` to the
centroid mask for the components the shader reads. The original
`explicit-centroid` shader reads `xy` of slot 14 at the centroid and `zw` at
the default location. The GSS1 and GSS2 CPU tests verify the exact GFS mask
and protected fragment code. They also reject an original shader that reads
the same components at both locations because ABI4 supplies one value per
component. Full-owner image replay remains pending.
[Khronos sample interpolation specification](https://registry.khronos.org/OpenGL/extensions/OES/OES_shader_multisample_interpolation.txt)

The private Gallium context captures `set_min_samples`. A minimum above one
on a multisampled draw selects ABI6 and invokes every covered sample. The
ordinary pixel variant stays selected at 1x and when the minimum returns to
one. The sample variant uploads its code on first use and reuses the same
upload on later draws. A draw rejects a program view captured at a stale
minimum when the required variant changes.

The linked `minimum-sample-rate` shader uses a smooth varying without sample
qualifiers or sample builtins. Linux ASan/UBSan tests passed five protected
DRM submissions per profile with synthetic GSS1, GSS2 and GSS3 discovery
records. A 4x draw selects ABI4 at minimum one and ABI6 at minimum two.
At minimum three, 2x reuses the same ABI6 upload and 1x selects ABI4.
Returning the minimum to one restores the original ABI4 upload at 4x.
The checks reject stale draws, verify the draw and fragment sample modes
and exact original program bytes in the private RX mappings, and check the
GEM references and fence during modeled CPU release. The recorded ABI1
comparison covered the original 308-word VS and 301-word FS.

The assertion-enabled two-CU GSS3 Verilator executor passed four original
Mesa 22.3.6 minimum-rate draws at source revision `e04bae5f0`. The 4×4 triangle
covered 1× and 2× with minimum three, plus 4× with minima one and two.
The verifier checked the original descriptors, immutable program bytes and
RX mappings, exact page permissions and command bindings. Each stored
RGBA32F sample matched the triangle's center or sample-location interpolation.
GNY2 completions, physical guards and owner/context cleanup all passed.
Public minimum-rate API exposure remains pending.

Use the protected GSS3 Verilator executor from the explicit interpolation
reproduction. [GSS3 model preparation and build](FRAGMENT_INTERPOLATION_LOCATIONS.md#protected-native-transport)

```sh
gss3_owner="$PWD/.artifacts/gss3-owner"
python3 -B scripts/qualify_native_sample_graphics_owner.py --minimum-rate all \
  --executor "$gss3_owner/executors/native-sample/executor" \
  --executor-qualification "$gss3_owner/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)"
```

Use the Linux Mesa environment in
[NATIVE_FRAGMENT_PRIMITIVE_COMPILER.md](NATIVE_FRAGMENT_PRIMITIVE_COMPILER.md#reproduction)
with a fresh `OUT` inside the topic's `.artifacts/` directory.

```sh
for record in SAMPLE_WORDS SAMPLE_COVERAGE_WORDS SAMPLE_INTERPOLATION_WORDS; do
  PYTHONPATH=scripts python3 -B -c 'import sys; from pathlib import Path; import owner_resource_contract as records; from test_gallium_sample_graphics_bridge import profile; Path(sys.argv[2]).write_bytes(profile(getattr(records, sys.argv[1])))' \
    "$record" "$OUT/$record.ognp"
  python3 -B scripts/test_gallium_sample_graphics_uniforms.py --sanitize \
    --build "$OUT/$record" --native-kernel-root "$PWD" --cpu-capture-only \
    --profile-wire "$OUT/$record.ognp"
done
```

```sh
sbt -batch 'runMain opengpu.elaboration.EmitNativeSampleTransportAbi --check' \
  'runMain opengpu.elaboration.EmitTypedFragmentStateAbi --check' \
  'testOnly opengpu.system.NativeOwnerHostProfileSpec'
python3 -B scripts/test_native_sample_graphics.py
python3 -B scripts/test_native_layered_submit.py
python3 -B scripts/test_native_layered_snapshot.py

python3 -B scripts/run_owner_bounded.py --memory-mib 26624 --timeout-seconds 43200 -- \
  sbt -batch -J-Xms256m -J-Xmx4g -J-XX:ActiveProcessorCount=3 \
  -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator -Dopengpu.simJobs=2 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit,Rgba8BlendFmaEngine,ClipFloatArithmetic,ClipFloatStreamingAddMul,Fp32FragmentPreparation,Fp32PrimitiveRasterEngine \
  "-Dopengpu.simWorkspace=$OUT/four-engine" -Dopengpu.nativeLayeredAlphaToCoverageQualification=1 \
  'Test / runMain org.scalatest.tools.Runner -oD -s opengpu.graphics.NativeLayeredAlphaToCoverageSpec'
```

The source-qualified fragment-stage test uses the `programs` output of the
original Mesa compiler check:

```sh
python3 -B scripts/test_native_sample_essl.py --sanitize \
  --build "$OWNER_TEST_DIR/compiler" --artifacts "$OWNER_TEST_DIR/programs"
mkdir -p "$OWNER_TEST_DIR/qualifier"
cp "$OWNER_TEST_DIR"/programs/sample-qualifier-abi[67].ognsf "$OWNER_TEST_DIR/qualifier/"
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_sample_submit_bridge.py \
  --compiled-directory "$OWNER_TEST_DIR/qualifier"
sbt -batch -Dopengpu.simBackend=verilator \
  "-Dopengpu.nativeSampleEsslPrograms=$OWNER_TEST_DIR/programs" \
  'testOnly opengpu.graphics.FragmentShaderStageSpec -- -z "execute original Mesa sample shaders"'
```

```sh
coverage_owner="$PWD/.artifacts/sample-coverage-owner"
python3 -B scripts/prepare_native_owner_flashsim.py --stage prepare \
  --sample-coverage --inline-assertions --java-heap 10G --output "$coverage_owner"
python3 -B scripts/generate_owner_verilator.py --owner-output "$coverage_owner"
python3 -B scripts/build_owner_verilator.py --owner-output "$coverage_owner" --jobs 3
python3 -B scripts/prepare_owner_executor.py --stage build --kind native-sample \
  --backend verilator --owner-output "$coverage_owner"
python3 -B scripts/qualify_native_sample_owner.py --case alpha-to-coverage --samples all \
  --executor "$coverage_owner/executors/native-sample/executor" \
  --executor-qualification "$coverage_owner/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)"
```

## Complete owner sample transport source

`OwnerResourceProfile.sampleStage` composes that same sample-plane pipeline with
the complete geometry/compute/feedback host, retaining two 16×8 CUs, shared
atomics, four image engines, sixteen varying slots, four MRTs and the original
512 KiB payload pool. Its identity is `two-cu-vga60-owner-v2-sample-stage`, stage
`geometry-compute-sample`. The frozen 104-word factory remains unchanged. The
new stage requires 112 exact discovery words, GCR bit20 (`0x1fffff` full flags)
and the separate eight-word GSS1 record at `0x520`. GSS1 reports raw ABI6/7
inputs, output-mask control, full-plane execution and the actual maxima. It
advertises no API state, GLSL compiler lowering or dynamic interpolation.

`NativeAlignmentHostConfig` derives presence from the actual sample pipeline;
`GpuHostSystemAxi` rejects disagreement between presence and execution. Its
real `GpuHostAxi` register decoder supplies GSS1 and GCR presence together.
The public `opengpu_native_sample_transport_features.h` composes independently
checked GSS1 and GGS1 without masking flags or widening the old discovery
entry point. Errors preserve all output caches, an absent bit20 avoids GSS1
reads, and ABI6/7 remain unauthorized on older factories. The compiler/native
assembler helper gives the actual SoA input/output array indices and bounded
control-word encoding; colors precede depth/control in shader storage.

The new ASan/UBSan CPU regression checks every GSS1 bit, prerequisite/BAR
rejection before optional reads, frozen GGS1 behavior, atomic errors, full
resource consistency and all bounded sample SoA/control combinations:

```sh
PYTHONDONTWRITEBYTECODE=1 OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_sample_transport.py
```

The checked-in GSS1 header matches its freshly compiled standalone Scala
capability object; kernel-header compilation passes. The new full-factory and
real AXI discovery tests pass a restricted 384 MiB Scala/Chisel-plugin typecheck
of fifty source files, including the sample/TF path, host, preparer and required
dependency sources. Read-only dependency classes were used only for typechecking;
the mixed class set was never executed and its private output was deleted.
Fresh complete caller compilation and RTL execution remain required. CPU test
selection also passes. No prior full RTL, source/assertion, execution
or timing qualification transfers to this combined host. Protected Linux sample
shader admission now uses this discovered identity; its actual ioctl, private RX
owner and MMU CPU validation are described in
[the protected submission contract](NATIVE_SAMPLE_PROTECTED_SUBMISSION.md).
Ordinary ESSL sample builtins, sample-enable/minimum/static-use
publication, coverage state and dynamic interpolation remain separate open
end-to-end requirements.

## Ordinary Gallium sample submission

The DRM driver publishes the probe-time sample capability snapshot when the
protected layered submitter is available. Gallium revalidates the snapshot
before creating sample-capable contexts and allocating typed render targets.
Ordinary `draw_vbo` submits the original linked shader code, index and vertex
views, per-target masks, and packed depth storage through layered GNJ2/GNF3.
The bound minimum selects the fragment variant and the bound blend state
carries alpha-to-coverage on multisample draws.
The Gallium sample-position callback reports the fixed raster sample order at
1×, 2× and 4×. The fixture checks the center, diagonal and four-position
patterns through the callback.

Linux ASan/UBSan preflight passed five original Mesa indexed draws at 1×, 2×
and 4×. It checked the pixel and sample variant transitions, exact GEM views
and base vertex, and the accepted DRM fence in the CPU retirement fixture.
The 4× draw uses alpha-to-coverage, shader sample positions and masks,
RGBA8 and RGBA32F targets, and D24S8 depth. The clear check covered the raw
RGBA8 and depth samples and guard bytes. The AArch64 kernel module linked
against the prepared kernel.

Gallium `blit` submits same-format multisample resolves through the same
protected owner. Linux ASan/UBSan preflight on GSS3, GSS4 and GSS5 checked
4× RGBA8 averaging, 2× RGBA32F averaging and sample-zero selection, and
4× packed D24S8. It verified the original read-only source and write-only
destination GEM views, exact clipped byte ranges across four tiles, and the
retirement fence. The assertion-enabled dual-CU GSS3 owner passed the
original Gallium 4× RGBA8 resolve at `a98463973`. The replay matched all
289 resolved pixels, the source and destination guards, GNY2 and acknowledged
context cleanup. The ordinary 4× indexed Gallium draw also passed on this
owner at `9de4120d9`. It matched sample coverage, both color targets, packed
depth, guards and cleanup.

The dual-CU GSS4 owner passed the original four-tile Gallium 2× RGBA32F
average and sample-zero resolves and the 4× D24S8 resolve. The oracle
matched the source backing, all 289 resolved pixels, destination guards,
GNY2 and acknowledged context cleanup for each case. For RGBA32F sample
selection it compared the exact words from stored sample zero. The
[public OpenGL replay](#public-opengl-sample-coverage-and-resolve)
covers the application draw and color resolve on GSS4. Product timing remains
pending.

The same protected path accepts sRGB RGBA8. Its standard resolve averages RGB
in linear light and alpha as normalized linear data. A sample-zero request uses
the four-byte unsigned integer view to copy the original encoded sample.
Both 4× sRGB cases passed Linux ASan/UBSan preflight on GSS3, GSS4 and GSS5
on the integrated `6622a1d3f` stack. The preflight checked the exact source
and destination views across four tiles. Both cases
also passed protected replay on the assertion-enabled two-CU GSS4 Verilator
host prepared at `39af89f09`. The oracle matched all 289 resolved pixels per
case, source and destination guards, four-tile GNY2 and acknowledged context
cleanup.

Run with the pinned Mesa and Linux compiler environment in
[Native fragment compiler reproduction](NATIVE_FRAGMENT_PRIMITIVE_COMPILER.md#reproduction).

```sh
OUT="$PWD/.artifacts/gallium-sample"
mkdir -p "$OUT"
PYTHONPATH=scripts python3 -B -c 'import sys; from pathlib import Path; from owner_resource_contract import SAMPLE_INTERPOLATION_WORDS; from test_gallium_sample_graphics_bridge import profile; Path(sys.argv[1]).write_bytes(profile(SAMPLE_INTERPOLATION_WORDS))' "$OUT/profile.bin"
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --build "$OUT/build"
"$OUT/build/native-five-geometry" --sample-draw-preflight userspace/tests/native_sample_essl "$OUT/profile.bin"
```

The four-tile resolve fixtures use `native_sample_owner_controller.py
--gallium-resolve CASE` with a qualified GSS3, GSS4 or GSS5 `native-sample` executor.
Set the bridge command to the Linux `native-five-geometry --sample-resolve-live
{ipc}/profile.bin {ipc} CASE` producer, with the IPC directory mounted writable.
Select `rgba8` for 4× normalized averaging, `rgba8-srgb` for 4× linear-light
averaging, `rgba32f` for 2× float averaging, or `d24s8` for 4× packed depth and
stencil selection. The `rgba8-srgb-sample0` and `rgba32f-sample0` cases check
bitwise sample-zero selection. Both commands default to `rgba8`.
The controller reads the original Sv32 views before launch and checks all 289
resolved pixels, source and destination guards, GNY2 and acknowledged cleanup.
For the indexed 4× draw, select `--gallium-draw` and use the bridge producer
`native-five-geometry --sample-draw-live userspace/tests/native_sample_essl
{ipc}/profile.bin {ipc}`. The controller checks both linked programs in the
original GEMs and private RX, the original biased index view, and all samples
in RGBA8, RGBA32F and D24S8. It checks retirement after the images and guards
match and requires acknowledged cleanup.

For the [shared GSS6/GJP5 model](ALIGNMENT_PR_PLAN.md#p20p25-联合验证), pass
`--executor "$DUT/verilator/model/native_product_driver"`,
`--executor-qualification "$DUT/verilator/executor.json"` and
`--joint-verilator-rtl "$DUT/rtl"` to the same controller. The mixed cases
use `--gallium-sample-qualifiers --samples COUNT` and the bridge command
`native-five-geometry --sample-qualifiers-live userspace/tests/native_sample_essl {ipc}/profile.bin {ipc} COUNT`
for each of 1, 2 and 4 samples. The other 4× draws use
`--gallium-draw-mask`, `--gallium-draw-pixel-mask` or `--gallium-draw-discard`
with the respective `--sample-draw-mask-live`, `--sample-draw-pixel-mask-live` or
`--sample-draw-discard-live` bridge option.

### Gallium typed color resolves

Gallium accepts the 36 native color attachment formats (IDs 0–35) for
same-format resolves. The Linux ASan/UBSan producer passed protected
admission on the shared GSS6 profile for the 48 named cases, each of the
36 sample-zero formats at both 2× and 4×, and resolves following indexed
draws. This checks the source and destination rights, byte ranges, empty
scissors and retirement fences.

All 36 standard 4× cases passed device replay on the two-CU GSS6/GJP6
model. The scissor leaves a 3×2 region starting at (1,2) in a 20×19
source and (3,3) in a 22×21 destination.
Independent byte checks distinguish integer sample selection, normalized
and FP16/FP32 averages of ¼ and ¾, and sRGB encoding of linear RGB
with linear alpha. The 17×17 four-tile sRGB replay returned RGB
(188,137,225) for linear averages of (½,¼,¾). The controller also checks
the original source, untouched destination bytes, row padding, sample
loads, GNY2 completion and acknowledged cleanup.

For explicit sample zero, an equal-width integer view preserves all bits
of 1-, 2-, 4-, 8- and 16-byte samples. The 17×17 R8, RG8, sRGB RGBA8 and
RGBA16F replays cover narrow partial words, shared words, negative zero,
subnormals and NaN payloads. RGB8, RGB16F and RGB32F have no matching
integer view. The driver checks both full rectangles and rejects a shared
GEM before submitting one 1× view per column with the original pitches.
The cost scales with clipped width. Each RGB replay verified two adjacent
17-pixel columns in the same GEMs on the same device. The second submission
preserved the first column, and Gallium read back both. CPU preflight
checks three columns. Format conversion and scaled blits are separate.

Use the [shared dual-CU model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
as `DUT`. Repeating `--gallium-resolve` shares the sanitized producer build.

```sh
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --gallium-resolve-preflight
set --
for id in $(seq 0 35); do set -- "$@" --gallium-resolve "color-$id"; done
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 "$@" \
  --gallium-resolve rgba8-srgb --gallium-resolve rgba8-srgb-sample0 \
  --gallium-resolve r8-sample0 --gallium-resolve rg8-sample0 \
  --gallium-resolve rgba16f-sample0 --gallium-resolve rgb8-sample0 \
  --gallium-resolve rgb16f-sample0 --gallium-resolve rgb32f-sample0
```

### Depth and stencil resolves

The two-CU GSS6/GJP6 model passed six Gallium sample-zero resolves.
Each read a 20×19 multisample source at (1,2) and wrote a 22×21
single-sample destination at (3,3). The scissor selected 17×17 pixels
for 4× D24S8 and 3×2 pixels for 4× D16, S8 and D32FS8 and 2× D24X8
and D32F. The checker compared the selected bytes, including unused
storage bits, the source, all untouched bytes, the recorded read
traffic and acknowledged cleanup. S8 used the separate stencil slot.
The fixture also checked a clipped stencil clear across all samples.

Before the full D24S8 and D32FS8 resolves, Gallium resolved each packed
aspect separately through synchronized CPU mappings. Each operation
preserved the other aspect and D32FS8 padding. Only the full packed
resolve uses a native device command. The Linux ASan/UBSan preflight
passed all 53 named resolve cases, including the six above.

Use the same shared model and environment as for the color resolves.

```sh
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --gallium-resolve-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --gallium-resolve d16 --gallium-resolve d24 --gallium-resolve d24s8 \
  --gallium-resolve d32f --gallium-resolve d32fs8 --gallium-resolve s8
```

### Mixed color draws

Ten public GLES draws and one original indexed Gallium draw passed on the
two-CU GSS6/GJP6 model. Together they wrote all 36 native color storage
formats. Each draw used four 4×4 attachments and a 3×2 scissor at (1,1).
The independent checker verified shader output types, physical views,
component masks, original clears, final sample bytes, 64-byte row pitches
and untouched memory through retirement. GLES read each attachment back
with the appropriate integer, normalized or floating-point type.

| GLES group | Color attachments in draw-buffer order |
|---|---|
| 0 | R8, RG8, RGB8, RGBA8 |
| 1 | RGB565, RGBA4, RGB5_A1, RGB10_A2 |
| 2 | SRGB8_ALPHA8, R8I, R8UI, RGB10_A2UI |
| 3–6 | Remaining signed and unsigned R, RG and RGBA integer formats |
| 7 | R16F, R32F, RG16F, RG32F |
| 8 | RGBA16F, RGBA32F, RGBA8UI, RGBA8 |
| 9 | RGB8, RGBA8, RGBA8I, RGBA16F with destination-alpha blending |

Mesa uses RGBX8 for the RGB8 renderbuffer. The driver suppresses writes
to X and uses an opaque destination alpha for RGB factors. In group 9
the transparent RGBA8 target retained zero, RGBA8I bypassed blending and
RGBA16F returned (−0.25, 0.125, 0.75, 0.75). The additional Gallium draw
used unpadded RGB8, RGB16F and RGB32F with 3, 6 and 12 bytes per pixel,
plus RGBA32F. These checks cover one stored sample and disabled dither.
They do not exhaust every blend equation and format combination.

Use the GSS6/GJP6 build from the resolve checks above.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles-typed-mrt 0 --public-gles-typed-mrt 1 --public-gles-typed-mrt 2 \
  --public-gles-typed-mrt 3 --public-gles-typed-mrt 4 --public-gles-typed-mrt 5 \
  --public-gles-typed-mrt 6 --public-gles-typed-mrt 7 --public-gles-typed-mrt 8 \
  --public-gles-typed-mrt 9
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 --gallium-typed-rgb
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/test_native_sample_owner.py
```

#### Five-stage signed and unsigned outputs

One original Gallium isoline patch draw passed on the two-CU GSS7/GJP6
model. The four 4×4 targets were RGBA32F, SRGB8_ALPHA8, RGBA32UI and
RGBA32I at 4×. The driver matches the fragment export to each format's
numeric type before submission. The checker compared the protected
blend state, all samples, allocation guards and acknowledged retirement.
Only samples 0 and 2 at (1,1) changed. The floating target used reverse
subtract with a constant factor, the sRGB target blended in linear light
and the unsigned target bypassed blend arithmetic. The signed target
wrote −1781622370 to blue and alpha while preserving red and green.

Use the [GSS7 model](COLOR_DITHERING.md#public-gles-readback) for this
case. The original GJP5 indexed blend recipe retains two unsigned outputs.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" \
  --ordinary-signed-indexed-blend isoline --timeout 10800
python3 -B scripts/test_native_joint_geometry_live_oracle.py
```

### GLES pixel buffer layouts

On the two-CU GSS6/GJP6 model, the public GLES 3.1 projected-offset draw
uploaded RGBA8 levels of 4×4, 2×2 and 1×1 from pixel unpack buffers.
Each starts at byte 13, skips one row and two pixels, and uses a row
length of seven with eight-byte alignment. The resulting 32-byte pitch
requires exactly 165, 93 and 57 bytes respectively. Mesa can request an
R8 staging buffer with both sampler and render-target binds. Gallium
preserves its byte length independently of attachment dimensions.

The projected samples, mip size and integer fetch matched the independent
pixel reference. A 3×3 read at (1,1) matched client-memory readback using
a pack buffer with offset 17, two skipped rows, one skipped pixel, row
length five and eight-byte alignment. The 24-byte stride, skipped bytes,
padding and 11-byte tail were checked. All four transfers rejected a range
one byte too short and a mapped buffer with `GL_INVALID_OPERATION`.
The normalized upload group also passed sampling and readback for all 14
formats. These checks cover two-dimensional transfers.

```sh
CC="cc -fsanitize=address,undefined -fno-omit-frame-pointer" python3 -B scripts/test_gallium_resource_shapes.py
for test in projective-offset-draw-preflight projective-offset-draw uploads-normalized; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    --public-gles31-"$test"
done
```

### Public shading language version checks

Gallium reports sample shading on the checked GSS6 transport. The Mesa
integration applies the language floors for public sample shading and
sample variables. Desktop sample shading requires OpenGL 2.0 and GLSL 1.30. The GLES
sample variables and explicit interpolation extensions require OpenGL
ES 3.0 and GLSL ES 3.00. [Desktop sample shading specification](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_sample_shading.txt) · [GLES sample variables specification](https://registry.khronos.org/OpenGL/extensions/OES/OES_sample_variables.txt) · [GLES interpolation specification](https://registry.khronos.org/OpenGL/extensions/OES/OES_shader_multisample_interpolation.txt)

With modeled GSS6 and GJP6 discovery, the default Mesa 22.3.6 desktop context
reported OpenGL 1.3 with GLSL 1.20. Fixed-point depth filtering and Gallium
`ARB_shadow` raised it to OpenGL 1.4. Adding the modeled predicate and counted
DRM capabilities enabled both occlusion extensions through Gallium and let
the default context negotiate OpenGL 2.0 before sRGB texture support.
With sRGB textures, the modeled default context negotiated OpenGL 2.1.
The samples-passed query spanned original 1× and 4× draws in one context.
The same default context exercised the four `NV_conditional_render` modes
using the completed query result.
[Occlusion query and conditional rendering preflight](VISIBILITY_QUERIES.md#public-occlusion-query-preflight)

With the combined FP32 and GDB1 profile, the same preflight exposes
floating-point depth and indexed draw-buffer blending together. The default
context reports OpenGL 2.1 and GLSL 1.20. Its extension list shows the
remaining desktop prerequisites for R/RG textures, RGTC, framebuffer sRGB
control, packed floating-point color and transform feedback. It exposes
`GL_EXT_texture_array` and `GL_ARB_shader_texture_lod`. Run
`--visibility-preflight` with the `indexed-float-depth.bin` profile to reproduce
the default context and the combined query, conditional-rendering and texture checks.
[Indexed blend profile and checks](INDEXED_DRAW_BUFFER_BLEND.md#public-opengl-indexed-blend)

The sample-rate fixture exits with status 2 at GLSL 1.20. Mesa's desktop
negotiation requires its GLSL 1.30 feature floor. A separate
diagnostic context with a modeled GLSL 1.30 limit also retains GLSL 1.20 when
the other negotiated capabilities limit the context to OpenGL 2.x.

The default Mesa 22.3.6 GLES context negotiated ES 3.0 and ESSL 3.00 with
modeled GSS6, GJP6, FP32 and indexed-blend discovery. Gallium exposes
ordinary vertex feedback only when both the sample and joint profiles
admit the feature through DRM. The OpenGL desktop extension requires the
primitives-generated query in addition to the primitives-written query.

The version-4 protected layered DRM submission for vertex feedback
accepts an active feedback object and optional direct fragment textures. The
kernel validates the original vertex program and disjoint target views and
commits the cursor after the render fence and GTF1 pause and eviction.
The Linux ASan/UBSan MMIO preflight exercised GSS6 capture, textures, raster
discard, append and stale retirement recovery alongside the existing GJP
path. Gallium reads the committed GTF1 primitive counter for
`PIPE_QUERY_PRIMITIVES_EMITTED`. The public GLES CPU preflight checked
`gl_Position`, `gl_PointSize` and a capture-only varying in both separate
and interleaved layouts. The point size uses the native vertex ABI v2
output array and GTF1 selector. The preflight checked the original buffer
ranges, pause and resume, raster discard, two written primitives and the
application mapping with intact guards. The test models retirement and
capture bytes with a CPU control peer. Device capture remains pending.

```sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py
```

[Gallium feedback CPU preflight](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#joint-gs-transform-feedback)

The default GLES preflight exposed all three OES sample extensions and
submitted an original ESSL 3.00 draw at 1×, 2× and 4×. It checked the
framebuffer sample count, sample ID and position, shader mask input and output, four
attachments and the protected resolve submission at 2× and 4×. The GLES
blit uses identical source and destination rectangles and clips the last
row with scissor.

The assertion-enabled dual-CU GSS6/GJP6 model at `bd1dfe20b` passed the
original GLES draw at 1×, 2× and 4×. Independent checks matched the sample
inputs, shader mask, all four RGBA8 attachments, packed D24S8 and allocation
guards. GLES read back the original attachment at 1× and the scissored
resolve at 2× and 4×. Each case verified device retirement and acknowledged
context cleanup.
[Producer setup](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes) · [Combined profile](INDEXED_DRAW_BUFFER_BLEND.md#public-opengl-indexed-blend)

```sh
"$OUT/producer/native-gl-vertex" --vertex-feedback-preflight "$OUT/indexed-float-depth.bin"
for samples in 1 2 4; do
  "$OUT/producer/native-gl-vertex" --multisample-rate-gles "$samples" "$OUT/indexed-float-depth.bin"
done
```

Use `--public-gles-sample-rate --samples COUNT` for device replay with the
[shared GSS6/GJP6 model](#sample-inputs-during-a-joint-geometry-draw).
Set the bridge command to
`native-gl-vertex --multisample-rate-gles COUNT {ipc}/profile.bin {ipc}`.
The controller includes the texture and filtering capabilities measured on
that model and uses the desktop fixture's independent pixel and retirement
checks.

Run the public producer without a DUT first to check availability and, once
exposed, the original OpenGL submission. The rate fixture checks the shader's
`gl_NumSamples` against the framebuffer sample count and checks protected
submission of the original draw and the 2× or 4× resolve. The device replay
also reads back the original attachment at 1× or its scissored resolve at
2× or 4×. Use `--public-gl-sample-rate --samples COUNT` with a bridge running
`native-gl-vertex --multisample-rate COUNT {ipc}/profile.bin {ipc}`.

An earlier implementation diagnostic supplied a test-only GLSL 1.30
capability and reused the assertion-enabled dual-CU GSS6 model at
`3dc1bacc4`. The original 4× OpenGL
draw and resolve used one context. Both commands retired, and the sample
inputs, output mask, color and depth images, allocation guards, all 36 API
readback pixels and context cleanup matched. The public capability check
below uses the default Mesa context.

```sh
PYTHONPATH=scripts python3 -B - "$OUT/joint-samples.bin" <<'PY'
from pathlib import Path
import sys
from native_sample_owner_protocol import bridge_profile_bytes
from owner_resource_contract import SAMPLE_JOINT_GEOMETRY_PROFILE
from test_native_sample_owner import joint_sample_profiles
sample, joint = joint_sample_profiles(joint_sample_inputs=True)
Path(sys.argv[1]).write_bytes(bridge_profile_bytes(sample,
    owner_profile=SAMPLE_JOINT_GEOMETRY_PROFILE, joint_profile=joint))
PY
"$OUT/producer/native-gl-vertex" --sample-extension-preflight "$OUT/joint-samples.bin"
"$OUT/producer/native-gl-vertex" "$OUT/joint-samples.bin"
for samples in 1 2 4; do
  "$OUT/producer/native-gl-vertex" --multisample-rate "$samples" "$OUT/joint-samples.bin"
done
```

The standalone Mesa compiler also linked the mixed interpolation pair with
the OES extensions under ESSL 3.00. Linux ASan/UBSan preflight passed its
protected Gallium submissions at 1×, 2× and 4× and the forced 4× variant.
This exercises the ESSL 3.00 shader and protected CPU admission. Public
GLES context negotiation and device execution passed in the default Mesa
tests described above.

Use the Gallium producer from the preceding section and the combined
`joint-samples.bin` profile.

```sh
cp -R userspace/tests/native_sample_essl "$OUT/essl300"
for stage in vert frag; do
  sed -E 's/^#version 310 es$/#version 300 es/; s/layout\(location=1[345]\) //' \
    "userspace/tests/native_sample_essl/sample-qualifier-locations.$stage" \
    > "$OUT/essl300/sample-qualifier-locations.$stage"
done
"$OUT/build/native-five-geometry" --sample-draw-preflight "$OUT/essl300" "$OUT/joint-samples.bin"
```

### Screen-linear interpolation

The raster request carries a per-component mask for screen-linear
interpolation. The scalar and streaming evaluators divide the sum of
edge-weighted values by the signed primitive area. Centroid and sample
locations select their own edges. An explicit interpolation request
retains the same qualifier mask with the primitive, including when the
shader requests a different location. Perspective and flat components
can share the same quad.

Focused Verilator tests passed mixed qualifiers across the full 64-component
varying interface, point and line requests, 1×, 2× and 4× sample locations,
invalid perspective at helper centers, and cancellation and reuse. The clipper
interpolates each selected value multiplied by clip-space W and normalizes
at the surviving vertices. It retains the extended exponent across clipping
planes, including at intermediate vertices where W is zero. Verilator
checks covered unequal W, negative W, reversed edges and a homogeneous
product exceeding the FP32 range.

The Gallium ordinary fragment compiler retains the mask beside the linked
program. The protected layered draw uses GND words 8–9 for the mask and
checks it against the fragment slot count and flat components. The GFI1
feature bit enables this encoding alongside the existing GSS and GJP
profiles. The clipper and viewport retain the mask through the bin record
into replay and explicit fragment interpolation. Record versions 3 and 4
carry a nonzero mask in words 11–12. A zero mask uses the existing record
formats.

Eight focused Verilator cases passed the draw-reader and record-transfer
checks, including flat overlap, out-of-span components and cancelled memory
faults. The shared dual-CU owner elaborated. Linux ASan/UBSan tests passed
discovery and protected capture for ordinary and geometry draws, and the
Mesa emitter retained mixed linear, flat and perspective inputs for both
ABI4 and ABI6. The original Mesa ESSL screen-linear and perspective shader
pair then passed protected CPU admission at 1×, 2× and 4×. The check
matched the exact mask emitted for the linked component locations.

The assertion-enabled dual-CU GSS6/GJP6 model at `2d3ab0a05` passed
device replay at 1×, 2× and 4×. The original Gallium draw matched the
independent screen-linear, perspective and flat pixel reference, both
color targets, D24S8, allocation guards, GNY2 and acknowledged cleanup.
Default public context negotiation remains pending.
[GLSL 1.30, interpolation qualifiers](https://registry.khronos.org/OpenGL/specs/gl/GLSLangSpec.1.30.pdf) · [OpenGL primitive clipping](https://registry.khronos.org/OpenGL/specs/gl/glspec45.core.pdf)

```sh
sbt -batch -Dopengpu.simBackend=verilator -Dopengpu.simJobs=2 \
  'testOnly opengpu.graphics.Fp32FragmentInterpolatorSpec opengpu.graphics.FragmentInterpolationQueryUnitSpec opengpu.graphics.FragmentInterpolationBatchSpec' \
  'testOnly opengpu.graphics.Fp32StreamingFragmentInterpolatorSpec -- -z screen-linear' \
  'testOnly opengpu.graphics.Fp32PrimitiveRasterStageSpec -- -z screen-linear' \
  'testOnly opengpu.graphics.PrimitiveClipStageSpec opengpu.graphics.VertexClipPipelineSpec opengpu.system.GeometryPrimitiveClipClientSpec'
sbt -batch -J-Xmx14g -Dopengpu.productQualification=0 \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "sample inputs for checked joint geometry on the shared owner"'
sbt -batch -Dopengpu.simBackend=verilator -Dopengpu.simJobs=2 \
  'testOnly opengpu.graphics.WindowPrimitiveRecordsSpec opengpu.graphics.WindowPrimitiveRecordFaultPrioritySpec opengpu.graphics.NativeLayeredGraphicsJobReaderSpec'
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_sample_transport.py
python3 -B scripts/test_native_layered_snapshot.py --sanitize
python3 -B scripts/test_native_sample_essl.py --sanitize --build "$OUT/fs-build" --artifacts "$OUT/fs-results"
```

For the device image check, build `native-five-geometry` with
`scripts/test_native_five.py --joint-geometry-producer --sanitize --geometry-pixel-mask`.
Use the bridge command
`native-five-geometry --sample-screen-linear-live userspace/tests/native_sample_essl {ipc}/profile.bin {ipc} COUNT`.
The observer reads GFI1 from the existing Verilated model and forwards that
record with GSS6/GJP discovery. The oracle evaluates the original triangle
with unequal clip W and checks both color targets,
packed depth, memory guards, retirement and cleanup.

Set `COUNT` and the bridge argument to the same sample count for each of 1, 2
and 4.

```sh
python3 -B scripts/native_sample_owner_controller.py --gallium-screen-linear --samples "$COUNT" \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

## Raster sample masks

GSS4 enables GFS1 word 95 for the Gallium sample mask. Zero leaves raster
coverage unchanged. Bit 4 enables the low four bits, including an empty mask.
Linux and RTL reject encodings that select samples outside the active mode.
The raster stage applies the mask to each quad before choosing interpolation
locations or creating sample planes. The fragment shader therefore sees the
surviving coverage in `gl_SampleMaskIn`. A fully masked quad skips shading and
depth updates. The earlier profiles still require word 95 to be zero.

Focused Verilator tests passed at 1×, 2× and 4× for pixel and sample
interpolation, including empty masks, masked interpolation context and
descriptor rejection. The complete two-CU configuration elaborated with the
layered preflight, replay and CU interpolation paths connected.
Linux ASan/UBSan preflight passed original Mesa draws
through DRM and Sv32 with four-sample masks `0x5` and `0x0`. That preflight
used modeled retirement. The assertion-enabled dual-CU GSS4 model at
`95d1ab8c2` also passed the original 4× masked draw. The oracle checked the
coverage value observed by the shader, both color targets, packed depth,
allocation guards and acknowledged cleanup. The
[public sample coverage replay](#public-opengl-sample-coverage-and-resolve)
checks the Mesa-generated mask. The programmable sample-mask API and product
timing remain pending.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.Fp32PrimitiveRasterStageSpec opengpu.graphics.TypedFragmentStateReaderSpec -- -z "raster sample mask"' \
  'testOnly opengpu.system.NativeOwnerHostProfileSpec'
python3 -B scripts/test_native_sample_transport.py
python3 -B scripts/test_native_layered_submit.py
```

Use the Gallium preflight above with `SAMPLE_RASTER_MASK_WORDS` for the GSS4
discovery input. For a device replay, prepare the full owner with
`prepare_native_owner_flashsim.py --stage prepare --sample-raster-mask
--inline-assertions`, and build a `native-sample` executor. Use
`native_sample_owner_controller.py --gallium-draw-mask` with the producer
`native-five-geometry --sample-draw-mask-live userspace/tests/native_sample_essl
{ipc}/profile.bin {ipc}`. The oracle requires the pixel-rate shader to store
the value 5 in the RGBA32F attachment and checks that only samples 0 and 2
change across both color targets and packed depth.

## Pixel-rate shader sample masks

GSS5 admits the ordinary primitive ABI8 when an indexed fragment shader
writes `gl_SampleMask` at pixel rate. ABI8 carries the full incoming coverage
and uses the existing fragment output control word for the shader mask. A
higher minimum sample rate selects the ABI6 variant of the same linked
program. The protected submitter checks the exact GSS5 record before admitting
ABI8.

The Linux Mesa ASan/UBSan preflight passed both variants through the original
Gallium draw, DRM snapshot and modeled retirement. The same preflight passed
with GSS3 and GSS4 profiles. Use the Gallium preflight above with
`SAMPLE_PIXEL_MASK_WORDS` to reproduce the ABI8 and ABI6 transition.
The generated header matched Linux discovery. Eight owner profile checks,
two focused state reader cases and the complete dual-CU layering connection
check passed. The 112-word GSS5 factory emitted complete assertion-enabled
RTL at `aebfdca97`, and the original Mesa replay producer built for that
profile.

```sh
python3 -B scripts/test_native_sample_transport.py
python3 -B scripts/test_native_layered_submit.py
python3 -B scripts/test_prepare_native_sample_owner.py
sbt -batch 'runMain opengpu.elaboration.EmitNativeSampleTransportAbi --check' \
  'testOnly opengpu.system.NativeOwnerHostProfileSpec' \
  'testOnly opengpu.graphics.TypedFragmentStateReaderSpec -- -z "admit pixel-rate"'
sbt -J-Xmx8G -batch -Dopengpu.fullHostQualification=1 \
  'Test / runMain opengpu.system.PrepareOwnerResourceSampleHost --fragment-pixel-mask --check-connections'
```

To reproduce the device replay, prepare an assertion-enabled GSS5 owner with
`prepare_native_owner_flashsim.py --stage prepare --sample-pixel-mask
--inline-assertions` and build its `native-sample` executor. Run
`native_sample_owner_controller.py --gallium-draw-pixel-mask` with the
`native-five-geometry --sample-draw-pixel-mask-live userspace/tests/native_sample_essl
{ipc}/profile.bin {ipc}` producer. Raster coverage is `0xb`, the shader writes
`0xa`, and alpha-to-coverage contributes `0x7`. The oracle checks both color
targets and packed depth, with sample 1 storing the incoming coverage 11.

The assertion-enabled two-CU GSS5 Verilator replay at `3361de30f`
passed the original Gallium 4× indexed draw. It matched both color
targets, packed depth, GNY2 completion, allocation guards and context
cleanup. In the four pixels on the clipped triangle's internal fan
diagonal, sample 1 stored the original primitive's incoming coverage
of 11.

## Public fragment helpers and derivatives

A 4×4, single-sample draw used the pinned Mesa ES 3.2 opt-in context on
the assertion-enabled dual-CU GSS6 model. The ESSL 3.20 shader evaluated
`dFdx(x*x)`, `dFdy(y*y)`, both derivatives of `float(gl_HelperInvocation)`,
`fwidth` and a white texture lookup before a conditional discard.
The four pixels on the diagonal alternated between horizontal and vertical
uncovered neighbors. Their blue bytes were 64 and 191, respectively.
The remaining five shaded pixels had zero blue. The discarded covered
pixel and six uncovered pixels retained the clear color.

The original protected shader contained four pairs of quad gathers followed
by FP32 subtraction. The independent checker validates both gather indices,
operand order, program and texture bytes, all output rows, guards, GNY2
completion and cleanup. API readback agreed. This checks derivatives in
uniform control flow before discard. It makes no claim about derivatives
inside nonuniform control flow. The default ES 3.1 discard draw also
passed on the same model, retaining three red columns and one clear column.

The four focused Scala suites passed 27 cases. They include mixed and
helper-only masks, local and external payloads, suppression of external
stores and atomics, SIMT stack fault isolation, and FMA stalls and flushes.
The CU harness uses four lanes and two warps. The public draw uses the
[shared dual-CU model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model).

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-helper-derivatives-draw-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-helper-derivatives-draw
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-discard-draw
python3 -B -m unittest discover -s scripts -p 'test_native_sample_owner*.py'
sbt -batch -Dopengpu.simJobs=2 'set Test / parallelExecution := false' \
  'testOnly opengpu.core.execute.fpu.Fp32FmaLaneSpec opengpu.core.memory.HelperInvocationPolicySpec opengpu.core.frontend.simt.SimtControlFlowFaultSpec opengpu.core.HelperInvocationCuSpec'
```

## Per-sample fragment discard

The ordinary Gallium fragment compiler lowers Mesa's discard predicates to
lane-local comparisons. It keeps a mask for each lane across successive
discards and clears that lane's final fragment control word. The typed late
tests suppress color, depth and stencil writes for discarded invocations.
The same ABI carries alpha-to-coverage and shader sample masks.

The original ESSL fixture passed Linux ASan/UBSan, protected instruction
validation and the independent lane oracle at 1×, 2× and 4×. The original
Gallium draw also passed DRM and Sv32 admission on GSS3, GSS4 and GSS5 with
modeled retirement. The complete sample compiler test passed 20 linked
programs and 57 oracle cases.

```sh
sample_out=$(mktemp -d "$PWD/.artifacts/discard-mesa.XXXXXX")
python3 -B scripts/test_native_sample_essl.py --sanitize \
  --build "$sample_out/compile" --artifacts "$sample_out/programs"
```

The assertion-enabled two-CU GSS5 Verilator replay at `3361de30f` also
passed the original Gallium 4× discard draw, including GNY2 completion,
allocation guards and context cleanup. To reproduce it, use the GSS5 executor
with
`native_sample_owner_controller.py --gallium-draw-discard` and the original
`native-five-geometry --sample-draw-discard-live userspace/tests/native_sample_essl
{ipc}/profile.bin {ipc}` producer. Discard removes sample 0 and the first
pixel column, the shader mask removes sample 1, and alpha-to-coverage removes
sample 3. The oracle checks both color targets and packed depth at the
surviving sample 2 and verifies clear storage everywhere else.

## Mixed sample and default interpolation

Ordinary Gallium draws on GSS3 and later evaluate unqualified perspective
inputs at the pixel center when a sample qualifier or sample builtin
requires per-sample shader execution. Sample-qualified inputs use their
sample position, centroid-qualified inputs use a covered location, and
explicit interpolation instructions select the requested location. Forced
per-sample interpolation selects a variant that evaluates the unqualified
inputs at sample positions. [Khronos interpolation specification](https://registry.khronos.org/OpenGL/extensions/OES/OES_shader_multisample_interpolation.txt)

The assertion-enabled dual-CU GSS4 Verilator executor at `cc825aaa0` passed
the original Mesa ESSL draw at 1×, 2× and 4×. An indexed triangle in a 4×4
frame distinguishes the pixel center, centroid, per-sample position and an
explicit zero offset from a centroid-qualified input. The independent
oracle matched shader sample position and input mask, RGBA8 and RGBA32F
samples, and packed D24S8. GNY2, allocation guards and observed context
cleanup passed at all three counts. ASan/UBSan preflights covered GSS3,
GSS4 and GSS5, including the forced sample variant.

The shared GSS6/GJP5 fixture additionally uses the shader's sample ID to
select a sample and its sample position to compute a subpixel offset.
The assertion-enabled dual-CU model at `3dc1bacc4` passed the original
Mesa/Gallium replay at 1×, 2× and 4×. The oracle verified all four
interpolation selectors in the original shader GEMs, both multisample
color targets, packed D24S8, GNY2, allocation guards and acknowledged
context cleanup at every sample count.

Reproduce the earlier GSS4 result at its recorded revision with the pinned
Mesa producer and an assertion-enabled GSS4 executor.
[Reproduction for GSS4](#raster-sample-masks)

For each `SAMPLES` in `1 2 4`, set `BRIDGE` to launch
`native-five-geometry --sample-qualifiers-live userspace/tests/native_sample_essl {ipc}/profile.bin {ipc} $SAMPLES`.

```sh
python3 -B scripts/native_sample_owner_controller.py --gallium-sample-qualifiers --samples "$SAMPLES" \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

For the shared model, pass its `verilator/model/native_product_driver`,
`verilator/executor.json` and `rtl` directory to `--executor`,
`--executor-qualification` and `--joint-verilator-rtl`. The Verilator
qualification validates those inputs directly.

### Public GLES mixed interpolation

The default Mesa GLES 3.0 producer passed the Linux ASan/UBSan preflight
at 1×, 2× and 4× on the modeled GSS6/GJP6 profile. The original ESSL 3.00
shader uses per-sample inputs with API sample shading disabled, so its
unqualified varying retains center interpolation. The test checks all
four location selectors in the submitted fragment program and the
scissored GLES resolve at 2× and 4×.

The 4×4 triangle starts at window X = 5/8. The center of the first column
lies outside the primitive, while the high-X samples lie inside it.
Separate channels expose the center, sample and centroid locations, an
explicitly selected sample and a position-dependent offset. The 1×, 2× and
4× replays on the assertion-enabled dual-CU GSS6/GJP6 model at `bd1dfe20b`
matched all four color attachments, packed depth and allocation guards.
GLES read back the original attachment at 1× and the scissored resolve
at 2× and 4×. The original commands retired and each case acknowledged
context cleanup.

```sh
for samples in 1 2 4; do
  "$OUT/producer/native-gl-vertex" --multisample-interpolation-gles "$samples" "$OUT/indexed-float-depth.bin"
done
```

Use `--public-gles-sample-interpolation --samples COUNT` with the same
shared executor and configure the bridge to run
`native-gl-vertex --multisample-interpolation-gles COUNT {ipc}/profile.bin {ipc}`.
[Profile and public producer setup](#public-shading-language-version-checks)

### Public GLES minimum sample shading

GSS6 exposes Gallium's per-sample interpolation rasterizer state. Mesa
keeps the linked shader inputs and requests the sample rate through that
state. A default GLES 3.0 context draws with the same ESSL shader at
minimums of 0 and 0.5 on a 4× framebuffer. The shader squares the window
coordinates and uses no sample builtins. A minimum of 0.5 requires at least
two sets of shader inputs. [OES sample shading](https://registry.khronos.org/OpenGL/extensions/OES/OES_sample_shading.txt)

Linux ASan/UBSan preflight checked the original protected draw and resolve
at both minimums. The minimum of 0 submitted pixel-frequency ABI4. The
minimum of 0.5 submitted ABI6, which evaluates all covered samples. Both
4× device replays passed on the shared dual-CU model at `bd1dfe20b`.
Independent checks distinguished pixel-center from sample-location
evaluation in the four color attachments and resolved GLES pixels. Packed
depth, allocation guards, retirement and cleanup also matched.

```sh
for fraction in zero half; do
  "$OUT/producer/native-gl-vertex" --multisample-minimum-gles "$fraction" "$OUT/indexed-float-depth.bin"
done
```

For each fraction, use `--public-gles-sample-minimum FRACTION` on the shared
GSS6/GJP6 executor and launch the producer with
`--multisample-minimum-gles FRACTION {ipc}/profile.bin {ipc}`.
[Profile and public producer setup](#public-shading-language-version-checks)

### Sample inputs during a joint geometry draw

GJP6 publishes the protected ABI7 fragment inputs alongside GSS6, GAB1 and
the checked geometry and texture capabilities. Gallium selects ABI7 for a
linked shader using sample inputs and selects ABI10 for a pixel-frequency
shader. Both draw types use the same device discovery and share the
texture pool and the retained CU interpolation interface with ordinary
GSS6 draws.

The compact dual-CU configuration elaborated with both routes. In Linux
ASan/UBSan preflight, the original Mesa 4× PATCHES draw selected ABI7 and
submitted Multiply with the original five shader GEMs. The same producer
and modeled GJP6 discovery admitted the ABI10 pixel-frequency fixture.
The GJP5 profile rejected the sample-qualified shader. The GJP6 triangle
fixture also passed host preflight with a nonconstant smooth varying and
the original code for center, dynamic sample and dynamic offset
interpolation. The protected path rejected the same shader with an absent
or unknown interpolation version. The prepared geometry component executed all four
interpolation instructions with geometry builtins.

The assertion-enabled two-CU GSS6/GJP6 executable from `bd1dfe20b` replayed
both original Gallium draws in one protected context. The ABI7 isoline
PATCHES draw retired in 103,805 service cycles and the ordinary 4× draw
retired in 43,739. Independent pixels, the retained original GEMs, allocation
guards, retirement and acknowledged cleanup all matched.

```sh
sbt -batch -J-Xmx9g -Dopengpu.productQualification=0 \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "elaborate sample inputs for checked joint geometry on the shared owner"'
sbt -batch -Dopengpu.productQualification=0 \
  'testOnly opengpu.graphics.PreparedGeometryFragmentPipelineSpec opengpu.system.TessellationHostShaderRouterSpec'
python3 -B scripts/prepare_joint_geometry_verilator.py --joint-sample-inputs \
  --output "$DUT" --firtool "$FIRTOOL" --jobs 8 --build-memory-mib 32768
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" \
  --ordinary-advanced-blend isoline --advanced-blend-equation multiply \
  --joint-sample-inputs --joint-then-sample --timeout 10800
```

### Minimum sample shading for joint draws

Gallium selects the invocation rate and input locations from the current
draw state. A request for more than one invocation selects ABI7 on a
multisample target. Smooth inputs use the pixel center until the
rasterizer requests per-sample interpolation. The same linked shader
can return to its cached pixel-frequency ABI10 program.

Linux ASan/UBSan preflight with modeled GJP6 discovery verified all
three variants and checked program reuse as the minimum changed.
The protected submission contained the selected ABI7 program and
retained the original five Mesa shader GEMs in private RX. The original
shader-qualifier recipe passed the same source checks.

The dual-CU GSS6/GJP6 executable from `9dd42fade` passed the original
Mesa isoline PATCHES minimum-sample recipe from `8e2cbba4b`. The producer
changed the rate and interpolation state on the same linked shader before
submitting. The draw retired in 86,431 service cycles. The oracle matched
the two shaded samples at each covered pixel of the 4×4 fixture, untouched
samples, Multiply blending, allocation guards and acknowledged cleanup.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" \
  --ordinary-advanced-blend isoline --advanced-blend-equation multiply \
  --joint-sample-inputs minimum --timeout 10800
```

For host preflight, build the fixture with `scripts/test_native_five.py
--joint-geometry-producer --sanitize --geometry-pixel-mask
--geometry-advanced-blend multiply --geometry-joint-sample-inputs minimum`.
Pass an OGNP0004 GSS6/GJP6 packet and an empty session directory to the
built producer. These arguments preserve the pending fence for inspection
after checked BUILD.

```sh
OPENGPU_TEST_JOINT_SAMPLE_INPUTS=minimum OPENGPU_TEST_JOINT_CPU_PREFLIGHT=1 \
  "$OUT/native-five-geometry" "$OUT/sources" "$PROFILE" "$SESSION" --ordinary-advanced-blend-0
```

## Public OpenGL sample coverage and resolve

Mesa 22.3.6 compatibility contexts reported four supported samples on the
modeled GSS4 profile. ASan/UBSan preflights checked 1×, 2× and 4× framebuffer
queries and protected draws. Mixed sample counts failed framebuffer
completeness. The 4× preflight checked the original resolve source, clipped
byte ranges and read/write permissions. [Khronos EXT_framebuffer_multisample](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_framebuffer_multisample.txt)

The assertion-enabled dual-CU Verilator replays at `c838296a0` (GSS4) and
`bd1dfe20b` (GSS6/GJP6) ran the original OpenGL draw and
`glBlitFramebufferEXT` with one reset and one Sv32 context. In the 4×4 draw,
inverted 0.25 sample coverage selected
samples 1–3. Alpha-to-coverage used the first output's alpha of 0.75 and
kept samples 1 and 2. The linked fragment shader discarded the first column.
The oracle matched every sample in four RGBA8 targets and packed D24S8,
including the different output alphas and preserved stencil bytes.

The resolve held a read-only view of the original rendered color GEM and
wrote a translated, scissored 4×3 rectangle into a 6×6 renderbuffer.
It consumed the first command's stored samples in the same simulated RAM.
The independent result and OpenGL `glReadPixels` agreed on all 36 pixels.
Both GNY2 completions, allocation guards, and acknowledged owner and
context cleanup passed.

The [public sample-rate section](#public-shading-language-version-checks)
records the shader-interface checks. Product timing is tracked by P37.

Build the public producer using the pinned Mesa environment and GSS4 profile
described in [Public GLES vertex attributes](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes).

```sh
"$OUT/producer/native-gl-vertex" --multisample 1
for samples in 1 2 4; do
  "$OUT/producer/native-gl-vertex" --multisample "$samples" "$OUT/gss4.bin"
done
```

Use the [GSS4 raster-mask owner](#raster-sample-masks). Set `BRIDGE` to
launch `native-gl-vertex --multisample 4` with the observed profile and
IPC directory as its next two arguments.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-multisample \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

For the GSS6/GJP6 replay, use the same coverage or stencil bridge arguments
and the [shared executor paths](#ordinary-gallium-sample-submission).

### Public OpenGL two-sided stencil

The pinned Mesa compatibility context exercised `GL_EXT_stencil_two_side`
through `glActiveStencilFaceEXT` and the ordinary stencil state functions.
ASan/UBSan runs checked the original 1×, 2× and 4× submissions. Gallium
encodes separate front and back comparisons, references, masks and operations
in the protected fragment state. [Khronos EXT_stencil_two_side](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_stencil_two_side.txt)

The assertion-enabled dual-CU Verilator replays at `98d44e2b9` (GSS4) and
`bd1dfe20b` (GSS6/GJP6) checked a 4×4 stencil draw with opposite windings in
the two halves.
The four columns exercise discard, stencil rejection, depth rejection and
passing both tests on each face. Coverage and alpha-to-coverage select
samples 1 and 2.
The independent oracle checked all words in four RGBA8 attachments and
packed D24S8, including the per-face stencil updates on each test outcome.
The same context resolved the original color attachment. OpenGL
`glReadPixels` agreed with the oracle on all 36 pixels. Both GNY2
completions, allocation guards and context cleanup passed.

```sh
for samples in 1 2 4; do
  "$OUT/producer/native-gl-vertex" --multisample-stencil "$samples" "$OUT/gss4.bin"
done
```

For the device replay, use the controller command above with
`--public-gl-multisample-stencil` and a bridge that launches
`native-gl-vertex --multisample-stencil 4 {ipc}/profile.bin {ipc}`.

### Public OpenGL center rasterization into multisample buffers

GSS6 accepts the center coverage selection in the protected fragment state
only for 2× and 4× attachments. When the OpenGL context disables
`GL_MULTISAMPLE`, Gallium uses single-center rasterization and fragment
inputs. The renderer applies depth and stencil tests to every stored sample
of a covered pixel. The frame retains its sample count and can resolve the same
attachment in the original context. [Khronos OpenGL multisampling](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_multisample.txt)

The assertion-enabled dual-CU Verilator replay at `6a42d1bea` verified the
original Mesa compatibility context at 2× and 4×. Two triangles place edges
between pixel centers and sample positions. The oracle checked four RGBA8
targets, the sloping D24 plane, stencil increments and the discarded row.
The draw enabled sample coverage with a zero mask and enabled
alpha-to-coverage in the API state. The resolve read the original color GEM
into a scissored 6×6 destination and all 36 OpenGL readback pixels matched.
The two GNY2 completions, row padding, allocation guards and context cleanup
passed. The 4× multisample-enabled coverage and resolve case passed on the
same GSS6 model.

Set `GSS6` to a new directory under `.artifacts/` and build the
assertion-enabled owner.

```sh
python3 -B scripts/prepare_native_owner_flashsim.py --stage prepare --sample-center-coverage \
  --inline-assertions --java-heap 14G --output "$GSS6"
python3 -B scripts/generate_owner_verilator.py --owner-output "$GSS6"
python3 -B scripts/build_owner_verilator.py --owner-output "$GSS6" --jobs 8 --memory-mib 22000
python3 -B scripts/prepare_owner_executor.py --stage build --backend verilator \
  --kind native-sample --owner-output "$GSS6"
```

Build the pinned public Mesa producer. Set `COUNT` to 2 or 4 and configure
`BRIDGE` and `BRIDGE_NAME` to launch
`native-gl-vertex --multisample-center COUNT {ipc}/profile.bin {ipc}`. [Producer build environment](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes)

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-multisample-center --samples "$COUNT" \
  --executor "$GSS6/executors/native-sample/executor" \
  --executor-qualification "$GSS6/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public GLES multisample polygon offset

The public GLES producer's multisample fixture also replays a polygon-offset
draw into 2× or 4× attachments. The 4×4 frame has four RGBA8 color attachments
and a packed D24S8 attachment cleared to depth 0.5 and stencil 0x5a. A
full-frame triangle at window depth 0.5 would fail `GL_LESS` without a bias,
so the fixture disables depth writes, enables `GL_POLYGON_OFFSET_FILL`, and
calls `glPolygonOffset(-1, -1)`. Every sample of all four color attachments
must receive the shader's constant red, green, blue and white outputs while
the packed depth/stencil bytes remain at their clear value. The independent
oracle also checks the captured raster v2 offset state (enable=1, factor=-1,
units=-1), the fragment sample mode and depth-test state, the equal-rectangle
resolve, API readback, allocation guards, both GNY2 completions and
acknowledged cleanup. The shared dual-CU GSS6/GJP6 model live replays passed
at 2× and 4×.

Use the assertion-enabled GSS6 owner and pinned Mesa producer above. Configure
`BRIDGE` and `BRIDGE_NAME` to launch
`native-gl-vertex --multisample-polygon-offset-gles COUNT {ipc}/profile.bin {ipc}`.

```sh
for samples in 2 4; do
  python3 -B scripts/native_sample_owner_controller.py --public-gl-multisample-polygon-offset \
    --samples "$samples" \
    --executor "$GSS6/executors/native-sample/executor" \
    --executor-qualification "$GSS6/executors/native-sample/qualification.json" \
    --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
    --executor-checker-python "$(command -v python3)" \
    --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
done
```

Public sample-rate shader interfaces and 640×480 at 60 FPS remain open.

### Public OpenGL 2D fragment textures

Layered submission version 3 captures bound sampler state and retains the
original GEM windows as read-only dependencies. The kernel constructs a GXR1
root for each stage with bindings and validates overlap with writable render,
scratch and completion ranges at cache-line granularity. It validates each
original program against its own stage-local slots before publishing its
private RX snapshot. The GSS6 host exposes
`OPENGPU_PARAM_NATIVE_VERTEX_TEXTURES` for direct vertex bindings. A driver
without that query retains fragment-only submission.
[Public GLES capacity](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-vertex-and-fragment-texture-capacity)

Pinned Mesa 22.3.6 submitted a 4× OpenGL draw with two uploaded 2×2
textures and four 4×4 RGBA8 attachments plus D24S8. Public GLSL
`texture2D` used nearest filtering to read RGBA8 and D16.
The assertion-enabled dual-CU GSS6 replay verified the original texture
GEMs, read-only Sv32 mappings, and every stored color and depth sample.
A scissored resolve read the original color attachment and all 36 OpenGL
readback pixels matched. Both GNY2 completions, the allocation guards and
context cleanup passed. Public shadow comparison, sample-rate shader
interfaces and 640×480 at 60 FPS remain open.

Build the [assertion-enabled GSS6 owner](#public-opengl-center-rasterization-into-multisample-buffers)
and the [pinned Mesa producer](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes).
The run used `--memory-mib 28672` for Verilator C++ generation and Python
3.12 for the controller. Configure `BRIDGE` and `BRIDGE_NAME` to launch
`native-gl-vertex --multisample-textures 4 {ipc}/profile.bin {ipc}`.

```sh
python3 -B scripts/test_native_layered_submit.py
python3 -B scripts/native_sample_owner_controller.py --public-gl-multisample-textures \
  --executor "$GSS6/executors/native-sample/executor" \
  --executor-qualification "$GSS6/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public OpenGL sRGB texture views

A native 1D or 2D `GL_SRGB8_ALPHA8` texture shares its original pitched mip
between the framebuffer and sampler views. The framebuffer clear packs
according to the surface view and targets the selected mip offset.
Changing `GL_TEXTURE_SRGB_DECODE_EXT` selects either the sRGB or linear
sampler format over the same stored bytes. Texture filtering and alpha use
the existing native sampler.
[sRGB texture decode specification](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_texture_sRGB_decode.txt)

Linux ASan/UBSan preflight cleared one pixel through framebuffer mip 1,
then submitted decode, skip-decode and decode again from that mip. Both
dimensions preserved the original GEM, offset, row pitch and uploaded
neighbors. The protected submission preflight used modeled retirement.
The default desktop context negotiated OpenGL 2.1 with modeled GTX1, GTO1
and counted visibility. The texture unit's 395-case RTL format and
filtering test verified decoding before filtering. A complete device
replay of these desktop draws remains pending. The separate
[GLES 3.2 sampler test](MOBILE_GPU_RESOURCE_LIMITS.md#gles-extension-discovery-and-execution)
verified simultaneous decode and skip-decode on the same 4×1 sRGB
texture and unchanged alpha on both views.

Use the pinned Mesa producer and checked profile above. The modeled
OpenGL 2.1 configuration uses the GTX1 and GTO1 words from
`driver/tests/opengpu_native_preflight_discovery_test.c` after the
`OGGTO001` tag in the joint profile. The CPU peer supplies the counted
and predicate visibility bits during the preflight.

```sh
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/joint-samples.bin"
python3 -B scripts/test_gallium_resource_shapes.py
sbt 'testOnly opengpu.graphics.TextureImageLevelSampleUnitSpec -- -z "sample all storage kinds"'
```

### Public OpenGL floating-point texture views

Native 1D and 2D floating-point mip layouts use the existing binary16 and
binary32 formats with one to four components. A sampled render target
shares the same GEM, mip offset and row pitch with its sampler view.
The checked fragment texture transport exposes binary16 linear filtering.
Gallium requires the FP32 GTO1 capability reported by DRM for binary32
linear filtering. Mesa exposed desktop `ARB_texture_float` and GLES
floating-point texture storage on both modeled profiles. The GLES
`OES_texture_float_linear` extension followed the FP32 capability bit.

The Linux ASan/UBSan preflight cleared one pixel of a public 2D
`GL_RGBA16F` or `GL_RGBA32F` attachment at mip 1, then sampled the
original cleared mip. The original typed values matched, including the
negative and greater-than-one components of adjacent texels. Binary32
linear requests reached submission when the modeled device reported the
FP32 bit. The older profile admitted nearest sampling and rejected linear
submission. The CPU peer modeled draw retirement. A complete public draw
replay on the device remains pending.

Use the same `--visibility-preflight` command as the sRGB check. The
modeled FP32 profile sets bit 7 of GTO1 word 14 in the capability packet.

### Public packed 10:10:10:2 textures

The checked ordinary path uses the existing native RGB10_A2 format for
2D texture uploads, sampler views and color attachments. Default GLES
exposes `GL_EXT_texture_type_2_10_10_10_REV`. The Linux ASan/UBSan preflight
checked both RGB and RGBA uploads with that type, nearest and linear filter
packets, all four packed texels and the RGB view's constant one alpha.
[Packed GLES texture type specification](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_texture_type_2_10_10_10_REV.txt)

The same OpenGL producer submitted a draw to mip 1 of a `GL_RGB10_A2`
texture, cleared one texel and sampled that original GEM. The preflight
verified both protected resource ranges and the cleared mip bytes on the
FP32 and fixed-depth profiles with GSS6 and either GJP5 or GJP6. Draw
retirement was modeled. Existing focused RTL checks passed packed sampling,
encoding and 1×, 2× and 4× resolve. Public device readback remains pending.

Use the combined `indexed-float-depth.bin` profile from the
[indexed blend preflight](INDEXED_DRAW_BUFFER_BLEND.md#public-opengl-indexed-blend).

```sh
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/indexed-float-depth.bin"
python3 -B scripts/test_gallium_resource_shapes.py
sbt 'testOnly opengpu.graphics.TextureImageLevelSampleUnitSpec -- -z "sample all storage kinds"' \
    'testOnly opengpu.graphics.PreparedTypedColorEncoderSpec -- -z "encode all36 internal formats"' \
    'testOnly opengpu.graphics.TypedSampleResolveSpec -- -z "resolve every typed format"'
```

### Ordinary cube and texture array sampling

The ordinary fragment compiler preserves each sampler's target along with
its original Gallium slot. The protected draw uses the same per-mip face
and layer views as joint geometry. Mesa queries bindings for the requested
target. The ordinary and joint attachment paths select one face or array
layer of a single-sample color or depth mip on the original backing.

Linux ASan/UBSan preflight with combined GSS6 and GJP6 discovery passed the
default GLES packed cube draw with nearest filtering and nearest mip
selection. It checked all six faces at both mip levels, the original GEM,
row and face pitches, the byte range and modeled retirement. An original
Mesa ESSL shader used explicit LOD for a packed 2D array and comparison
sampling for a D16 array in the same ordinary draw. Its six Gallium
submissions at 1×, 2× and 4× checked the original pair of two-layer mip
views, the comparison state and modeled retirement. Existing RTL cube
Jacobian, seam, and array-layer sampling checks passed.

The default GLES RGBA8 cube framebuffer passed protected draw admission
to a nonzero face at mip 1, API clear and readback, and sampling from the
original GEM afterward. All other faces and mip 0 retained their uploaded
bytes. The Gallium array fixture passed RGB10_A2 and D16 clears of layer 2
at mip 1, preserved the surrounding planes and row padding, and sampled
the two original resources. Its 1× draw submitted separate RGBA32F and D16
array attachments, with the frame views bounded to the selected layer.
The [joint CPU BUILD fixture](NATIVE_JOINT_BUILD_SOURCE.md#reproduction)
verified a cube color face and a depth array layer.

Default desktop OpenGL exposes `GL_EXT_texture_array` with 256 layers.
The Linux ASan/UBSan preflight uploaded two mips of both 1D and 2D RGBA8
arrays, attached layer 255 of mip 1 through `glFramebufferTextureLayerEXT`,
and checked the protected draw, clear and API readback. GLSL 1.20 sampled
both arrays from the original allocations. The preflight checked both
mips, every layer, row and layer pitches, and modeled draw retirement.
The resource-shape test checked the same limit for integer sampler storage
and rejected 257 layers.
[Texture array specification](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_texture_array.txt)

Device rendering to faces and layers, nonseamless linear filtering,
device readback and public GLES array shaders remain pending.

Use the same `--visibility-preflight` command as the packed 2D check for
the public cube and array draws. Use the same combined profile for the Gallium arrays.

```sh
python3 -B scripts/test_gallium_resource_shapes.py
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$OUT/geometry"
"$OUT/geometry/native-five-geometry" --sample-texture-arrays-preflight \
  userspace/tests/native_sample_essl "$OUT/indexed-float-depth.bin"
sbt 'testOnly opengpu.graphics.TextureImageSampleUnitSpec -- -z "array layers" -z "cube Jacobians"' \
    'testOnly opengpu.graphics.TextureImageLevelSampleUnitSpec -- -z "filter seamless cube edges"'
```

#### Explicit fragment texture LOD and gradients

The checked fragment texture capability exposes `GL_ARB_shader_texture_lod`
on desktop and satisfies Mesa's fragment texture LOD requirement for ES 3.0.
On the modeled GSS6 and GJP6 screen, the default desktop context submitted
projected 1D gradients, projected 2D LOD, 3D gradients and cube LOD. The cube
draw retained its original mip and face backing. The tests used
`--visibility-preflight` with the combined profile above.
[Shader texture LOD specification](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_shader_texture_lod.txt)

The joint checked-texture preflight passed with a gradient fragment shader
in isoline, triangle and quad. Each case retained the 96 original read-only
binding entries. Independent device pixel readback is pending for these
public and joint gradient draws.
[Joint preflight commands](NATIVE_TEXTURE_BINDING_CAPACITY.md#six-stage-checked-texture-namespace)

#### Public GLES depth cube textures

Mesa exposes `GL_OES_depth_texture_cube_map` through GLES when the screen
supports shadow sampling and cube sampler and attachment views in D16,
D24 and D24S8. The GLES context uses Mesa's seamless filtering policy.
The ordinary fragment path carries the original cube direction and shader
LOD bias. Comparison sampling also carries the depth reference.
[Depth cube specification](https://registry.khronos.org/OpenGL/extensions/OES/OES_depth_texture_cube_map.txt)

The default GLES preflight uploaded both mips of all six faces in each
fixed-depth format. A depth-only draw submitted the original selected
face of mip 1. The depth clear preserved all other texels and the packed
stencil byte. A biased linear sampling draw reused the same GEM, including
its original pitches and byte window. The eight 4× Gallium submissions
also exercised plain and biased cube comparisons in the same ESSL program
as packed LOD and SNORM volume sampling. Admission and modeled retirement
passed. Device comparison results and face rendering remain pending.

Run `--visibility-preflight` and `--sample-texture-formats-preflight`
with the combined profile from the next section.

### R/RG, signed-normalized and packed texture formats

R8 and RG8 use the native typed attachment and checked sampler paths. Pinned
Mesa checks the ES 3.0 packed format as a filterable texture and checks all
four 8-bit signed-normalized formats. Desktop ARB_texture_rg and
EXT_texture_snorm retain their 16-bit prerequisites, and desktop
EXT_packed_float requires an attachment.
[GLES R/RG extension](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_texture_rg.txt) · [GLES 3.0 texture formats](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf)

Linux ASan/UBSan preflight on default GLES passed protected R8 and RG8
texture and renderbuffer draws. A scissored clear and API readback verified
channel selection and the default missing channels. Linear sampling
retained the original texture GEM and neighboring texels. Default desktop
OpenGL submitted a two-mip RGBA8 volume through the ordinary path.

The original Mesa ESSL program submitted eight 4× Gallium draws with
explicit LOD on R11F_G11F_B10F or RGB9_E5 and explicit gradients on the
four SNORM volume formats. The preflight verified the original GEMs, both
mips, row and slice pitches, filtering, byte windows and modeled retirement.
Device sampling and the default public GLES 3.0 shader remain pending.

Use the combined profile from the earlier format preflight.

```sh
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/indexed-float-depth.bin"
"$OUT/geometry/native-five-geometry" --sample-texture-formats-preflight \
  userspace/tests/native_sample_essl "$OUT/indexed-float-depth.bin"
```

### Public OpenGL floating-point depth attachments

The checked fragment texture path and the GTO1 FP32 filtering bit enable
D32F and D32FS8. A 1D or 2D texture can supply the same original pitched
GEM and mip to a protected depth attachment and a sampler. Aspect clears
and same-format blits preserve the other component and unused bits of
packed D32FS8 storage.

Pinned Mesa 22.3.6 passed the Linux ASan/UBSan preflight through its default
OpenGL context. Both 2D formats passed mip 1 depth blit and readback, a
protected draw into the original mip, and subsequent linear, LEQUAL and
GEQUAL sampling of that mip. D32FS8 also passed separate stencil and depth
clears and blits, and the draw carried the original stencil test state.
The 1D D32F LEQUAL case and D16/D24 regressions passed. A modeled device
without the FP32 bit rejected the float-depth formats.

The CPU peer verified native 2× D32F and 4× D32FS8 resolve admission,
including the typed format, row pitch, clipped original GEM range and
modeled retirement. The focused Scala depth/stencil and resolve tests
passed. The [protected device replay](INDEXED_DRAW_BUFFER_BLEND.md#protected-device-replay)
exercised default OpenGL draws with 4× D32FS8. The
[depth and stencil resolves](#depth-and-stencil-resolves) cover both
formats and packed aspect selection. Standalone D32F sampling after
the public mip draw remains a CPU preflight here.

Use the same Mesa producer and an unextended `joint-samples.bin` from
[the public language preflight](#public-shading-language-version-checks).

```sh
python3 -B - "$OUT/joint-samples.bin" "$OUT/float-depth.bin" <<'PY'
from pathlib import Path
from struct import pack
import sys
gtx = (0x47545801, 8, 3, 0x7ff, 7, 16, 16383, 0x1f)
gto = (0x47544f01, 16, 1, 0x3000007c, 0x3000007c, 0xff, 15, 7,
       7, 3, 32, 16, 15, 93, 0xff, 0x0007fff8)
Path(sys.argv[2]).write_bytes(Path(sys.argv[1]).read_bytes() +
                             b"OGGTO001" + pack("<24I", *gtx, *gto))
PY
for format in d32f d32fs8; do
  for comparison in none lequal gequal; do
    "$OUT/producer/native-gl-vertex" --depth-texture-public "$comparison" "$format" "$OUT/float-depth.bin"
  done
done
"$OUT/producer/native-gl-vertex" --depth-texture-public-1d lequal d32f "$OUT/float-depth.bin"
sbt 'testOnly opengpu.graphics.TypedDepthStencilSpec' \
    'testOnly opengpu.graphics.TypedSampleResolveSpec -- -z "resolve every typed format"'
```

### GLES depth mip visibility

The default GLES 3.1 context uses the device's advertised capabilities
and two ESSL 3.00 draws. The first draw clears mip 1 of an 8×8 texture
to depth 1 and writes depth 0 in its left two columns. The original base
level must remain intact. The second draw selects mip 1 as its base and
samples the same 4×4 storage through a read-only view. The linear shadow
sampler compares each tap with 0.5 before interpolation. Each shader
writes location zero with all four channels enabled.

All four cases passed on the dual-CU GSS6/GJP6 model. Every row had
the following grayscale values with alpha 255.

| Rendered texture | Comparison | Four pixels |
|---|---|---|
| D16 and D24 | `LEQUAL` | 0, 128, 255, 255 |
| D16 and D24 | `GEQUAL` | 255, 128, 0, 0 |

The two draws use one device, address space and reset per case. Checks
cover the original programs and allocations, scissor, depth and sampler
state, both GNY2 completions, every output pixel, API readback and
cleanup. The setup also requires the scaled nearest depth blit to return
without a GL error. The subsequent clear replaces its output. The desktop
case below checks the actual blit pixels separately.

Use the [shared GSS6/GJP6 model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model).

```sh
for bits in 16 24; do
  for comparison in lequal gequal; do
    python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
      "--public-gles31-rendered-d${bits}-$comparison"
  done
done
```

### Rendered D16 texture comparison

Gallium uses the same pitched allocation for an ordinary single-sample 2D
D16 attachment and its sampled view. An attachment selects the original
mip offset and row pitch. A nearest D16 framebuffer blit uses the mapped
copy path. The Mesa preflight checked a scaled depth blit from the base
level into mip 1 and verified the copied depth through OpenGL.

Pinned Mesa 22.3.6 rendered a depth step into the 4×4 mip of an 8×8 D16
texture on the assertion-enabled dual-CU GSS6 host. The same context used
an original GLSL `shadow2D` program with a linear `LEQUAL` sampler bound
through Gallium. Both draws used one address space, one DUT, and one reset.
The second draw read the original rendered mip through a read-only Sv32
view. Every readback row contained grayscale values 0, 128, 255 and 255,
each with alpha 255. The oracle checked the original shader and vertex
bytes, mip bounds, all allocation guards, both GNY2 completions, and the
observed PTE and context cleanup. The draws retired in 25,675 and 99,856
service cycles.

Linux ASan/UBSan preflight used the original OpenGL texture parameters to
select linear `LEQUAL` and `GEQUAL` on 1D and 2D D16 textures. All four cases
verified the sampler state, original renderable mip and protected submissions.
The 1D path uses a one-row descriptor and also passed a nearest framebuffer
blit into mip 1. The fixture supplies Mesa's shadow capability for this check.
All four cases passed the device replay with the same fixture capability on
the GSS6/GJP6 executable at `2d3ab0a05`. The existing D24 and clamp cases
and the 1×, 2× and 4× screen-linear cases reused that executable. All 13
replays matched their independent pixel references and passed the allocation,
retirement and context-cleanup checks.

Device readback through default desktop capability negotiation remains pending for
these four cases. Public per-sample shader interfaces and 640×480 at 60 FPS
also remain pending.
[Depth-texture specification](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_depth_texture.txt) · [Comparison specification](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_shadow.txt)

Use the [assertion-enabled GSS6 owner](#public-opengl-center-rasterization-into-multisample-buffers)
and the [pinned Mesa producer](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes).
The run used `--memory-mib 28672` for Verilator C++ generation and Python
3.12 for the controller. Configure `BRIDGE` and `BRIDGE_NAME` to launch
`native-gl-vertex --depth-texture {ipc}/profile.bin {ipc}`.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-depth-texture \
  --executor "$GSS6/executors/native-sample/executor" \
  --executor-qualification "$GSS6/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

Use the combined `joint-samples.bin` profile from the public shading
language checks to reproduce the texture parameter preflight.

```sh
for comparison in lequal gequal; do
  "$OUT/producer/native-gl-vertex" --depth-texture-public-1d "$comparison" "$OUT/joint-samples.bin"
  "$OUT/producer/native-gl-vertex" --depth-texture-public "$comparison" "$OUT/joint-samples.bin"
done
```

For device readback, mount the active IPC directory for the same producer
and pass `{ipc}/profile.bin {ipc}` after the comparison argument. Match the
bridge target and comparison function to `TARGET` and `COMPARE` in the
controller. This uses the shared model built for the sample qualification.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-depth-texture \
  --depth-texture-target "$TARGET" --shadow-compare "$COMPARE" \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

#### Linear filtering with depth comparison disabled

Linux ASan/UBSan preflight passed the original OpenGL producer and sampler
draws for 1D and 2D D16 and D24. The texture sampler used linear filters with
comparison disabled and referenced the depth writer's original mip. The
default Mesa context exercised these draws with modeled GTX1 and GTO1
capabilities. The producer checks discovery before the draw.

To replay on a shared GSS6 and GJP6 model with fixed-depth filtering, use the
controller command above with `COMPARE=none` and `TARGET=2d`. Configure the
bridge to launch `native-gl-vertex --depth-texture-public none d24
{ipc}/profile.bin {ipc}` and add `--depth-texture-bits 24` to the controller.
The controller reads GTX1 and GTO1 from the model before starting Mesa. It
checks the device-written depth step, the filtered grayscale row, both GNY2
completions, the original read-only mip mapping and acknowledged cleanup.

#### D24 depth texture mips

Gallium also retains the original pitched Z24X8 storage for 1D and 2D
depth texture mips. The depth-only blit uses mapped mip offsets and
preserves the unused backing bits. The native draw and read-only sampler
bind the same GEM with the existing D24 attachment and texture formats.

Linux ASan/UBSan preflight passed all four D24 target and comparison
combinations. The fixture uses Mesa's shadow capability for these checks
and verified the original depth blit, OpenGL sampler parameters, protected
submissions and modeled retirement. On the same GSS6/GJP6 model at
`2d3ab0a05`, the four D24 draws using this fixture matched the original
mip, pixel readback, allocation guards, both GNY2 completions and
acknowledged context cleanup.
The default context with modeled fixed-depth filtering also passed the
1D and 2D D16 and D24 combinations for `LEQUAL` and `GEQUAL`, including
the two legacy clamp fixtures with mip selection. For device readback with
default capability negotiation, include `--default-shadow-capability` in
the shared model command and use `lequal` or `gequal` for `COMPARE`.
The controller obtains the texture capabilities from the DUT before it
starts Mesa. Device readback through this path remains pending.

```sh
for comparison in lequal gequal; do
  "$OUT/producer/native-gl-vertex" --depth-texture-public-1d "$comparison" d24 "$OUT/joint-samples.bin"
  "$OUT/producer/native-gl-vertex" --depth-texture-public "$comparison" d24 "$OUT/joint-samples.bin"
done
```

Add `--depth-texture-bits 24` to the device replay command above and place
`d24` after the bridge's comparison argument. The oracle reads each
24-bit depth value and checks the mip offset, row pitch, original allocation
and guards before checking pixel readback, retirement and cleanup.

#### Legacy clamp with mip selection

Mesa lowers compatibility-profile `GL_CLAMP` to shader saturation and a
border sampler for linear filtering. The native fragment compiler computes
FP32 differences across the original quad coordinates and passes both
gradients to the checked texture instruction. The address uses the saturated
coordinate. The fixture retains two mips. Its first quad selects mip 1 from
the original coordinates, and the first pixel uses the configured depth
border in the linear comparison. [OpenGL 2.1 texture wrap and filtering](https://registry.khronos.org/OpenGL/specs/gl/glspec21.pdf)

Linux ASan/UBSan preflight passed the D16 1D `GEQUAL` and D24 2D `LEQUAL`
cases with the fixture's Mesa shadow capability. It checked the original
GEM, both mip offsets, the border color, and protected submission and modeled
retirement. Both clamp cases passed device readback in this fixture on the
GSS6/GJP6 model at `2d3ab0a05`. The replay checked the original mip chain,
border tap, independently expected colors, allocation guards and cleanup.

```sh
"$OUT/producer/native-gl-vertex" --depth-texture-public-1d gequal clamp "$OUT/joint-samples.bin"
"$OUT/producer/native-gl-vertex" --depth-texture-public lequal d24 clamp "$OUT/joint-samples.bin"
```

For device replay, add `--depth-texture-clamp` to the controller command and
place `clamp` just before the profile path in the bridge. The oracle checks
both original mip levels and every output pixel, including the border tap
and the mip selected by the coordinate gradient.

## Protected fragment fused rounding

Original Mesa 22.3.6 ESSL passed the assertion-enabled two-CU GSS4
Verilator replay at 1×, 2× and 4× on the integrated `0784e4b8c` and
standalone `39af89f09` revisions. The independent oracle distinguishes
fused rounding from separate multiply and add.
For inputs `1 + 2^-13`, `1 - 2^-13` and `-1`, the fused result is
`-2^-26` while the separately rounded result is zero. Every case
checked the returned images, complete GNY2, allocation guards and
observed context cleanup.

Prepare the assertion-enabled GSS4 owner with `--sample-raster-mask
--inline-assertions` and build its `native-sample` executor as above. Run
the checker with the Python executable and toolchain environment used
during executor preparation.

```sh
python3 -B scripts/qualify_native_sample_owner.py --case fused-rounding --samples all \
  --timeout 14400 --executor "$OWNER_PREPARED/executors/native-sample/executor" \
  --executor-qualification "$OWNER_PREPARED/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)"
```

## Protected extended integer multiplication

Mesa 22.3.6 lowers ESSL `imulExtended` and `umulExtended` to a 64-bit
product and two 32-bit extracts. The Gallium NIR conversion splits the
product into a low multiply and a signed or unsigned high multiply. The
native vector emitters use `vmul`, `vmulh` and `vmulhu`. The scalar geometry
emitter uses `mul`, `mulh` and `mulhu`.

The Linux ASan/UBSan producer linked original ESSL 3.10 and submitted its
fragment program through protected Gallium. An assertion-enabled dual-CU
GSS6/GJP6 Verilator model at `84b1bf937` executed one indexed draw to a 4×4
RGBA32UI attachment. The independent oracle matched both halves of both
products in all 16 pixels. The four columns cover distinct unsigned
products and positive, zero and negative signed products. The replay also
verified original program and index views, GNY2, memory guards and context
cleanup. Default GLES 3.1 and 3.2 context qualification remains pending.

Build the producer in the pinned Mesa environment. For the replay, set
`BRIDGE_JSON` to the Linux producer command with arguments
`--sample-extended-multiply /source/userspace/tests/native_sample_essl
{ipc}/profile.bin {ipc}`. Use a qualified shared model with matching RTL
and controller source. Supply `--bridge-container-name` for a Docker bridge.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$OUT/build"
python3 -B scripts/native_sample_owner_controller.py --gallium-extended-multiply \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" \
  --joint-verilator-rtl "$DUT/rtl" --bridge-command "$BRIDGE_JSON"
```

## Complete sample owner preparation

`PrepareOwnerResourceSampleHost --describe` describes only the new factory.
Fresh emission is selected explicitly with
`prepare_native_owner_flashsim.py --stage prepare --sample-resources`; it never
reuses or relabels an existing owner directory. The strict preparation guard
requires all 112 ordered words, ABI6/7, sample execution and transport flags,
the new profile/stage and false execution/clock/FPS qualification fields. The
unchanged 104-word entry remains `--full-resources`. Actual source/RTL/assertion
identity checks continue through `prepared()` for either explicit factory.

```sh
python3 -B scripts/test_prepare_native_sample_owner.py
```

Fresh preparation from the complete sample factory passed with the two-CU
640×480 profile and all 112 discovery words. The two older three-domain
renderers connect the shared image bank's idle assertion to their actual image
engine drain signal. The compact protected joint host also lowered to
assertion-enabled SystemVerilog. Eleven focused cases passed across image bank
ownership, both legacy host configurations and native job admission.

```sh
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.system.TessellationImageBankOwnerSpec opengpu.system.TessellationNativeThreeDomainJobImageElaborationSpec opengpu.system.TessellationJointThreeDomainElaborationSpec opengpu.system.TessellationNativeThreeDomainJobImageAdmissionSpec'
legacy_joint_out=$(mktemp -d "$PWD/.artifacts/legacy-joint.XXXXXX")
sbt -batch -Dopengpu.productQualification=0 \
  "Test / runMain opengpu.system.PrepareProtectedJointOwnerHost $legacy_joint_out/owner.fir"
mkdir "$legacy_joint_out/rtl"
"$FIRTOOL" --format=fir --split-verilog --disable-all-randomization \
  --enable-layers=Verification,Verification.Assert \
  --lowering-options=disallowLocalVariables,disallowPackedArrays \
  -o "$legacy_joint_out/rtl" "$legacy_joint_out/owner.fir"
```

The complete assertion-enabled two-CU GSS1 factory at `77c33acb7` passed all
21 protected replays of original Mesa 22.3.6 ESSL. The sample builtin,
`mask-depth`, `mask-depth-keep`, `mrt`, `varying`, `signedness` and `truncation`
cases each passed at 1×, 2× and 4×. The independent oracle checked all returned
color and depth bytes, complete GNY2, physical guards and observed context
cleanup for every 4×4 case. The recipe uses the typed `GPU_DEPTH_FUNC_ALWAYS`
value (6), and its independent oracle rejects the never comparison (7).

```sh
sample_owner="$PWD/.artifacts/sample-owner"
python3 -B scripts/prepare_native_owner_flashsim.py --stage prepare \
  --sample-resources --inline-assertions --java-heap 8G \
  --output "$sample_owner"
python3 -B scripts/generate_owner_verilator.py --owner-output "$sample_owner"
python3 -B scripts/build_owner_verilator.py --owner-output "$sample_owner" --jobs 2
python3 -B scripts/prepare_owner_executor.py --stage build --kind native-sample \
  --backend verilator --owner-output "$sample_owner"
python3 -B scripts/qualify_native_sample_owner.py --case all --samples all \
  --executor "$sample_owner/executors/native-sample/executor" \
  --executor-qualification "$sample_owner/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)"
```

The ordering and minimum-rate contract follow
[OpenGL ES 3.2 §13.4.1 and §14.2](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf#page=374)
and the [GLSL ES 3.20 fragment builtins](https://registry.khronos.org/OpenGL/specs/es/3.2/GLSL_ES_Specification_3.20.html#fragment-shader-special-variables).
Static use of SampleID or SamplePosition forces per-sample execution independent
of the sample-shading enable/minimum. Shader sample-mask bits only clear samples
belonging to that invocation.
