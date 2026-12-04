# Explicit fragment interpolation locations

`FragmentInterpolationLocationUnit` selects the window-space location used by
`interpolateAtCenter` (the default), `interpolateAtSample`,
`interpolateAtCentroid` and `interpolateAtOffset`.

| Mode | Location | Validity |
|---|---|---|
| Center | The supplied fragment center | Always |
| Sample | The programmed position of the selected sample | Sample index below the 1/2/4 sample count |
| Centroid | The lowest covered sample position (matching `Fp32FragmentInterpolator`) | At least one covered sample under the active count |
| Offset | `center + offset` per axis through the shared clip-float adder | Finite arithmetic result |

The unit masks coverage above the active sample count before choosing the
centroid sample, and reports an arithmetic status when the offset add produces
a malformed or out-of-range result.

One directed case covers center, sample, centroid, offset, invalid sample
indices, empty coverage and held results:

```sh
sbt 'testOnly opengpu.graphics.FragmentInterpolationLocationUnitSpec'
```

`INTERP_LOCATION center=true sample=true centroid=true offsetAdd=true
invalidMasked=true`

## Evaluating a retained quad

`FragmentInterpolationQueryUnit` binds a window primitive and its original
raster quad. Each query selects a lane and a varying component and carries the
runtime sample index or offset. Coverage controls centroid selection. A valid
sample index can select any programmed location at 2× or 4×. At 1× an explicit
sample query selects the pixel center. An uncovered centroid query also uses
the center.

Offsets from −0.5 to +0.5 pixels use the raster subpixel grid. The query keeps
the edge adjustment in signed wide arithmetic through rounding, then uses the
existing perspective weights and component evaluator. Point values and flat
components retain their original bits. The owner drains accepted arithmetic on
cancellation and holds an offered reply through backpressure. [GLSL ES 3.20,
§8.14](https://registry.khronos.org/OpenGL/specs/es/3.2/GLSL_ES_Specification_3.20.pdf#page=173)

Three Verilator cases cover the four location modes, sample selection at 1×,
2× and 4×, both triangle orientations, projected lines, points, component 63,
invalid operands, extrapolation past signed64 edges, cancellation and rebinding.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.FragmentInterpolationQueryUnitSpec opengpu.graphics.FragmentInterpolationLocationUnitSpec opengpu.graphics.Fp32FragmentInterpolatorSpec'
```

## Preserving the original raster inputs

An opted-in `Fp32PrimitiveRasterEngine` publishes the original quad alongside
each shaded result. The same FIFO that tracks interpolation retirement retains
the center edges and full coverage masks. Each sample plane carries this context
with its own one-sample shading mask. A 4×4 Verilator raster test compared the
retained context against an independent coverage and edge oracle in 1×, 2× and
4× modes. It also checked pixel-rate output and a held plane during cancellation.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.RasterInterpolationContextSpec opengpu.graphics.FragmentSamplePlaneSequencerSpec opengpu.graphics.Fp32PrimitiveRasterStageSpec'
```

## Queries within prepared fragment launches

The prepared fragment stage records each admitted quad in launch order and
captures the common primitive once. A CU request uses its launch-local lane base
to find those records. CU ownership comes from the fragment task router. The
batch returns a warp result to the originating CU, keeps it stable until the
handshake and holds completion while an accepted request drains. Invalid or
cancelled requests retire an empty lane mask.

Verilator exercised two CU ports with 128 invocations, including queries across
quad boundaries, component 63, an out-of-range launch index, cancellation and
storage reuse.

## Private fragment program instruction

Prepared fragment program version 1 admits `vinterp` on `custom-1` (`0x2b`)
with `funct6=34`. `vs1` supplies a component index from 0 through 63 per lane.
The rounding operations produce binary32 results in `vd`. `vm` uses the usual
RVV predicate rules.

| `funct3` | Location | Operand in `vs2` |
| --- | --- | --- |
| 0 | Pixel center | Unused |
| 1 | Centroid | Unused |
| 2 | Sample | Signed 32-bit sample index |
| 3 | Offset | Even vector register for X, followed by the register for Y |

The graphics task carries the program version into CU admission. The CU uses
the dispatcher's local invocation base for each physical warp slot and merges
the returned active lanes into the previous destination. The prepared 4×4,
4× MSAA renderer ran all four instructions on a physical CU across two warps.
An independent raster reference checked each returned color component and
coverage mask. A subsequent draw with no interpolation binding trapped before
producing pixels. Separate cases checked masked register writeback, physical
warp-slot reuse, bounds, cancellation and request/reply stalls.

## Protected native transport

The GSS3 factory adds program-version word 117 to the 512-byte GFS1 state.
Zero selects the original shader profile. Version 1 authorizes explicit
interpolation on a checked prepared fragment draw. The driver verifies the
version and shader instruction operands while snapshotting the immutable
program. The layered descriptor reader and replay reader both check the
version before the tagged fragment task reaches the shared CUs.

The CPU checks for the version-2 Linux ioctl verified the GSS3 gate on
ABI6 and ABI7 and checked rejection of absent binding, an unknown version
and an odd offset register pair. An elaboration of the complete two-CU
640×480 GSS3 host verified the layered preflight, replay and CU modules.
The 16×8 typed image replay exercised both CUs with center and centroid
queries, two GFS1 states and 4× MSAA. Its independent oracle matched the
backing color and depth images, resolves, and cache reuse across the two
tile engines.

Mesa 22.3.6 linked ESSL shaders exercised the Gallium lowering on Linux
under ASan and UBSan with modeled GSS1, GSS2 and GSS3 discovery. With GSS3,
the same varying supplied both default values and the results of
`interpolateAtCentroid`, `interpolateAtSample` and `interpolateAtOffset`.
The pixel-rate ABI4 and minimum-sample ABI6 variants both passed the
protected instruction validator with runtime sample and offset operands.
The offset instruction used an even register pair. The draw selected GFS1
program version 1 when the code used the new instructions. GSS1 and GSS2
accepted their original centroid encoding and rejected the new queries.

At 1×, 2× and 4× the Linux preflight captured an original Mesa ABI6 shader
and a triangle with nonconstant varyings. The independent checker matched
the retained vertex bytes, private RX mapping, compiled words and full
draw, state and frame descriptors.

The assertion-enabled, two-CU GSS3 Verilator owner at `63c441f3c` passed
all three original Mesa replays. The owner was configured for 640×480 and
the triangle rendered into 4×4 attachments. Independent checks matched
center, centroid, sample and offset output, uncovered samples on the
triangle edge, the complete GNY2 result, physical guards and context
cleanup after retirement. Clock and VGA60 throughput qualification remain
pending.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.FragmentInterpolationBatchSpec opengpu.graphics.FragmentInterpolationVectorAccessSpec opengpu.graphics.PreparedGeometryFragmentPipelineSpec opengpu.graphics.SharedShaderTaskRouterSpec'
python3 -B scripts/test_native_sample_transport.py
python3 -B scripts/test_native_layered_submit.py
python3 -B scripts/test_gallium_sample_graphics_uniforms.py \
  --build "$OUT/build" --native-kernel-root "$PWD" \
  --profile-wire "$GSS3_PROFILE" --sanitize --cpu-capture-only
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TypedReplayTileImagePipelineSpec -- -z "bind explicit interpolation from typed state"'
sbt -batch -J-Xmx14G -Dopengpu.fullHostQualification=1 \
  'Test / runMain opengpu.system.PrepareOwnerResourceSampleHost --fragment-interpolation --check-connections'
gss3_owner="$PWD/.artifacts/gss3-owner"
python3 -B scripts/prepare_native_owner_flashsim.py --stage prepare \
  --sample-interpolation --inline-assertions --java-heap 14G \
  --output "$gss3_owner"
python3 -B scripts/generate_owner_verilator.py --owner-output "$gss3_owner"
python3 -B scripts/build_owner_verilator.py --owner-output "$gss3_owner" \
  --jobs 8 --memory-mib 24576
python3 -B scripts/prepare_owner_executor.py --stage build --kind native-sample \
  --backend verilator --owner-output "$gss3_owner"
python3 -B scripts/qualify_native_sample_owner.py \
  --executor "$gss3_owner/executors/native-sample/executor" \
  --executor-qualification "$gss3_owner/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$CHECKER_PYTHON" \
  --case explicit-interpolation --samples all
```
