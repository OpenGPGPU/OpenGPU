# Color dithering

## Fixed-point conversion

`ColorDitherUnit` exercises fixed-point conversion for F05. Each input component
is fixed-point scaled by 256, so 0..65280 maps to 0..255 and larger values
saturate. When enabled, the unit adds `(bayer+0.5)/16` of one output LSB
from the 4x4 Bayer matrix before truncating to 8 bits:

| | | | |
|---|---|---|---|
| 0 | 8 | 2 | 10 |
| 12 | 4 | 14 | 6 |
| 3 | 11 | 1 | 9 |
| 15 | 7 | 13 | 5 |

The threshold is selected by the low two bits of the window coordinates,
so the pattern repeats every four pixels in each axis. When disabled, the
conversion is plain truncation with no offset. The result carries a
per-component saturated mask for components whose shifted value exceeded
255.

One directed case covers all sixteen Bayer positions, four-pixel
periodicity, the disabled bypass, saturation at the top of the range and
held results:

```sh
sbt 'testOnly opengpu.graphics.ColorDitherUnitSpec'
```

`COLOR_DITHER bayer=true bypass=true saturate=true held=true`

## Typed color writes

`TypedTileColorConfig(orderedDither = true)` adds a per-draw control
to the internal typed render interface. Each accepted draw snapshots the
enable. The serial store, parallel lanes and native RGBA8+D24S8 packets
use the absolute window coordinates above. All samples at the same pixel
use the same rank, even with signed tile origins. Native packets carry
one rank per sample through the read, test and blend queues. Packing
consumes the ranks in order with their blend results.

For each linear UNORM component of width `n`, clamp the post-blend FP32
value to [0,1] and multiply by `2^n - 1`. With ordered dithering, add
`(rank + 0.5) / 16` and take the floor. All thresholds are exact multiples
of 1/32, so comparing the five leading fraction bits suffices. With the
enable off the encoder rounds to nearest, ties to even. NaNs map to zero.
Component masks and late sample tests preserve the previous bits.
Integer, float and sRGB formats keep their existing conversion. Clear
and resolve operations always bypass dithering.

The independent reference covers all 16 ranks, the adjacent FP32 values
around each RGBA8 threshold, mixed enabled and disabled requests, and
stalled replies. Both resident stores checked four masked targets
(RGB565, RGBA8, RGB5_A1 and RGB10_A2) at 1×, 2× and 4× with and without
blending. In the native worker, 128 unpadded quads retired 128, 256 and
512 consecutive four-sample packets respectively. Padded, stalled runs
also matched every resident color and depth/stencil word. These figures
describe the focused worker test only.

The 4×4 two-CU render test issued 12 draws at 1×, 2× and 4× into
RGBA8, RGBA32UI, RGBA8I and RGBA16F. The test flipped the input control
after each draw handshake. Every resident word matched the independent
model, including 272 sample updates that differed from nearest-even.

```sh
sbt -Dopengpu.simJobs=4 'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.TypedColorFormatSpec opengpu.graphics.PreparedTypedColorEncoderSpec -- -z "encode all36"' \
  'testOnly opengpu.graphics.TypedSampleResolveSpec -- -z "resolve every typed format"' \
  'testOnly opengpu.graphics.ColorDitherUnitSpec opengpu.graphics.StreamingRgba8EncoderSpec opengpu.graphics.StreamingTypedColorEncoderSpec opengpu.graphics.TypedSamplePacketExpanderSpec opengpu.graphics.StreamingTypedSampleMathSpec' \
  'testOnly opengpu.graphics.TaggedTypedSampleWorkerSpec -- -z "expand actual native quads"' \
  'testOnly opengpu.graphics.TypedTileColorStoreSpec opengpu.graphics.ParallelTypedTileColorStoreSpec opengpu.graphics.TypedTileRenderPipelineSpec -- -z "ordered dither"'
```

## Protected draw state

GSS7 is an opt-in sample transport for ordinary draws. Its eight discovery
words differ from GSS6 at 0x520 (magic 0x47535307), 0x528 (version 7)
and 0x52c (features 0x7ff). The shared model keeps the GJP6 stage and
its original resource limits. The driver requires the complete older
sample services before exposing `PIPE_CAP_DITHERING`.

The protected 512-byte fragment state uses the existing late-test version
word. The kernel copies it into private memory before publication. Replay
extracts the per-draw flag and passes version 1 or 2 to the sample tests.

| Late-test version | Ordered dither | Alpha to coverage |
|---|---|---|
| 1 | Off | Off |
| 2 | Off | On |
| 3 | On | Off |
| 4 | On | On |

Versions 3 and 4 require GSS7. The two-CU 16×8 prepared replay exercised
all four versions across state misses and hits, with two active engines
and 4× samples. The independent model matched color, depth, resolves,
padding and guard bytes, including RGBA8, unpadded RGB8, RGBA16F and
sRGB. The state reader suite passed 24 checks.

The Linux ASan/UBSan Mesa producer verified 24 public desktop GL draws
with modeled retirement, covering ordinary and joint contexts, GSS6 and
GSS7, 1×, 2× and 4×, and both `GL_DITHER` settings. The Mesa overlay
also handles teardown when only the ordinary stages are present.

```sh
sbt -Dopengpu.simJobs=3 'set Test / parallelExecution := false' \
  'runMain opengpu.elaboration.EmitNativeSampleTransportAbi --check' \
  'runMain opengpu.elaboration.EmitTypedFragmentStateAbi --check' \
  'runMain opengpu.elaboration.EmitNativeTypedGraphicsAbi --check' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "select ordered dither"' \
  'testOnly opengpu.graphics.TypedFragmentStateReaderSpec' \
  'testOnly opengpu.graphics.TypedReplayTileImagePipelineSpec -- -z "ordered dither"'
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py -k gab1_verilator -k combined_discovery
python3 -B scripts/test_native_sample_transport.py
python3 -B scripts/test_native_layered_snapshot.py --sanitize
python3 -B scripts/test_native_sample_graphics.py
python3 -B scripts/test_mesa_uniform_index_patch.py --mesa "$OPENGPU_MESA_DIR" --out .artifacts/mesa-patch-test
```

Use the [pinned Linux Mesa environment](LOCAL_QUALIFICATION_ENVIRONMENT.md#repository-dependencies)
for the sanitized producer. Set `BUILD` to a new directory in `.artifacts`.

```sh
python3 -B scripts/test_native_five.py --public-gl-vertex-producer --rendered-attachment-compute \
  --sanitize --build "$BUILD"
python3 -B scripts/test_native_sample_dither.py "$BUILD/native-gl-vertex"
```

## Public GLES readback

The two-CU GSS7/GJP6 Verilator model passed both settings of `GL_DITHER`
using the same GLES shader, four 4×4 RGBA8 attachments and D24S8 at 4×.
The shader discards the first column. Inverted sample coverage and alpha
to coverage leave samples 1 and 2 in the other three columns. The checker
compares each original color and depth/stencil sample, row padding and
untouched memory. The protected state selects version 2 with dithering
off and version 4 with it on.

The red input of 63/256 produces 62 at Bayer ranks 0–3 and 63 elsewhere.
After the clipped resolve, `glReadPixels` returned red 31 instead of 32 at
(2,0) and (2,2) with dithering on. Both runs checked the surrounding green
clear, protected retirement and resource cleanup.

Set `FIRTOOL` as in the [local environment](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
and use a fresh model directory.

```sh
DUT=.artifacts/gss7
python3 -B scripts/prepare_joint_geometry_verilator.py --ordered-dither \
  --output "$DUT" --firtool "$FIRTOOL" --jobs 8 --build-memory-mib 32768
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles-ordered-dither
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/test_native_sample_owner_oracle.py
```

## Joint geometry draws

The five-stage path accepts ordinary writes with late-test version 1.
The other versions require GJP6 sample inputs and the corresponding
features of the sample host. Version 2 enables alpha to coverage, version
3 enables ordered dither and version 4 combines them. A GSS6 host without
dither accepts version 2 and rejects versions 3 and 4.

The Linux ASan/UBSan snapshot test exercised all three domains, rejection
of missing permissions and unsupported versions, mutation after capture
and retirement. The sanitized Mesa producer passed the GSS6 floating-point
control with alpha to coverage enabled and disabled. With alpha to coverage
enabled, it also passed both GSS7 dither settings.

Two original Gallium isoline patch draws on GSS7/GJP6 blended
per-sample shader outputs into linear RGBA8 using Multiply. The checker
compared the protected state, all six shaded samples at three window
coordinates, the other 58 clear samples and allocation padding. All six
shaded samples differed between the settings. The draws used the same
GJP6 sample-qualified shader and retained the original four-sample view.

A separate two-CU GSS6/GJP6 draw used version 2 with Multiply and a
4×4 RGBA32F target. The fragment shader selected samples 0 and 2.
At alpha 0.5, coverage selected samples 0 and 1. Only sample 0 changed at
(1,1), (2,1) and (1,2). The checker compared RGB within eight FP32 ULPs
and alpha exactly. It also checked the other 61 samples, allocation
guards and context cleanup. The draw retired in 100,949 service cycles.
Five-stage version 4 passed protected admission. The prepared replay and
public GLES tests above exercised version 4 on the device.

Use the GSS7 model above for both dither settings.

```sh
python3 -B scripts/test_protected_tessellation_joint.py --sanitize
python3 -B scripts/test_native_joint_geometry_live_oracle.py
for mode in off on; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" \
    --ordinary-advanced-blend isoline --advanced-blend-equation multiply \
    --joint-sample-inputs qualifiers --joint-dither "$mode" --timeout 10800
done
```

Use the [shared GSS6/GJP6 model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
for the independent alpha coverage case.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" \
  --ordinary-advanced-blend isoline --advanced-blend-equation multiply \
  --joint-sample-inputs qualifiers --joint-alpha-to-coverage --timeout 10800
```
