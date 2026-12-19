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

The public GLES enable, protected fragment-state transport and final
framebuffer visibility checks remain pending. Existing native descriptors
have no dither field and keep the previous rounding behavior.

```sh
sbt -Dopengpu.simJobs=4 'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.TypedColorFormatSpec opengpu.graphics.PreparedTypedColorEncoderSpec -- -z "encode all36"' \
  'testOnly opengpu.graphics.TypedSampleResolveSpec -- -z "resolve every typed format"' \
  'testOnly opengpu.graphics.ColorDitherUnitSpec opengpu.graphics.StreamingRgba8EncoderSpec opengpu.graphics.StreamingTypedColorEncoderSpec opengpu.graphics.TypedSamplePacketExpanderSpec opengpu.graphics.StreamingTypedSampleMathSpec' \
  'testOnly opengpu.graphics.TaggedTypedSampleWorkerSpec -- -z "expand actual native quads"' \
  'testOnly opengpu.graphics.TypedTileColorStoreSpec opengpu.graphics.ParallelTypedTileColorStoreSpec opengpu.graphics.TypedTileRenderPipelineSpec -- -z "ordered dither"'
```
