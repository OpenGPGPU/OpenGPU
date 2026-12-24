# Native raster discovery (GRI1)

GRI1 is an optional, read-only block at `0x1d0..0x1ec`, alongside native GVI1
and GFI1. Legacy hosts without native input support leave the range unmapped.
Local main implements this contract. The combined qualification
passes 206 native controls, including AXI discovery and generated-header checks;
the 672-file main integration
carries those checks by exact native source and RTL identity. This describes
implemented raster state and numeric policy, not complete GLES conformance or
production throughput.

The later 674-file raster qualification
changes point/line arithmetic and passes 23 fresh targeted checks, including
both native AXI payload modes. The historical 206-check result above belongs to
its frozen source; it is not a full regression of this later raster source.

| Word | Meaning | Value |
|---|---|---|
| 0 | Magic/version | `0x47524901` |
| 1 | Length in 32-bit words | 8 |
| 2 | Raster version mask | `0x6`: versions 1 and 2 |
| 3 | Features, depth formats and sample modes | See below |
| 4 | FP32 D16 resolution candidate | `0x37804001` |
| 5 | FP32 D24/D24S8 resolution candidate | `0x33c00000` |
| 6 | Floating depth-resolution policy | 3 |
| 7 | Line-width range | `0x01014001` |

Word 3 bits 0–7 describe polygon offset, shader fragCoord depth, covered-sample
depth, shader-depth override bypass, line/point bypass, immutable depth-format
binding, bias before depth clamping, and inactive-depth bypass, respectively.
Bits 8–14 are a `TypedDepthFormat` mask: bits 1–5 are set for D16, D24, D32F,
D24S8 and D32FS8. Bits 16–18 encode supported 1x/2x/4x modes according to the
configured sample capacity. Reserved bits are zero.

Word 7 reports the implemented point/line size clamp that
`Fp32RasterState.size` applies before coverage. Bytes are little-endian packed
integers: minimum width `1`, maximum width `64`, granularity `1`, and flags
`1` (bit 0 means multisample lines use the same range). Software converts the
integer bounds to float for `ALIASED_LINE_WIDTH_RANGE` and matching multisample
queries. The GRI1 window stays eight words; `0x1f0` remains unmapped.

Raster version 1 requires all offset fields to be zero. Version 2 accepts
finite signed factor/units and computes triangle bias as `m * factor + r *
units`, using the shared scalar service and the maximum absolute window-depth
slope. Bias is added to default center/sample depth before clamping. A shader
depth override replaces the biased default. Points, lines, no-depth and
stencil-only attachments bypass the bias. Reserved formats reject.

Floating policy 1 recorded the original RNE interpolation candidate. Policy 2
introduced directed final quantization but a binade-boundary RTL witness still
failed. Policy 3 bounds unbiased results at interior interpolation locations
to the active vertex-depth range before applying offset, retaining outside
helper extrapolation. It retains the same resolution and selects toward-zero final default-depth sums
and FP32 packing only for bound D32F/D32FS8 attachments. Fixed depth retains
RNE and now also bounds unbiased interior triangle depths before bias. Floating
resolution chooses one binary32 ULP at the maximum post-viewport vertex
depth, with a minimum subnormal step of `2^-149`. Fixed policy uses words 4/5.
The [resolution record](POLYGON_DEPTH_RESOLUTION.md) covers post-interpolation
addition, encoding and exactly translated window-depth triangles for all
five formats. Shifts changed by clipping or viewport rounding, outside
helpers and general conformance are beyond these guarantees.

The generated native typed/binned C headers include all word indices, feature
masks, raster versions and policy IDs. Existing descriptor fields, record sizes,
GVI1/GFI1 words and shader instruction encodings retain their values. GRI1
writes fail even with zero strobes; AXI FIXED/INCR reads retain normal held-beat
semantics. Misaligned/aliased/unmapped reads and writes fail. The first address
after this block, `0x1f0`, remains unmapped.

## Full vertex input and raster boundaries

The shared dual-CU GSS6/GJP6 Verilator model passed 12 distinct GLES
preflights and 16 live draws, including the depth comparisons in the
[next section](#public-gles-vertex-and-raster-draws). The live checks
include device output, API readback, retirement and cleanup.

The six public GLES 3.1 draws use a 4×4 single-sample framebuffer. The
[vertex reference](../scripts/native_vertex_fetch_oracle.py) decodes the
submitted buffers, applies restart before base vertex, assembles each run
and evaluates coverage and colors independently of the producer.

| Index type | Primitive | Base vertex | First index byte |
|---|---|---:|---:|
| Unsigned byte | Triangles | −128 | 63 |
| Unsigned short | Triangle strip | −32,768 | 62 |
| Unsigned int | Triangle fan | −2,147,483,648 | 60 |

Each stream spans a cache line and has two runs of four vertices. The
triangle list must discard an incomplete primitive at restart and at the
end. Each of four instances uses sixteen distinct buffers with divisors
0, 1, 2 and 3. The three layouts cover all 25 input-v2 formats. Binding 15
uses relative offset 2,047 and stride 2,048, ending on the last byte of
its allocation. The default
Mesa path accepts `GL_FIXED` for floating attributes and rejects it for
integer attributes, as specified by [GLES 3.1 table 10.1](https://registry.khronos.org/OpenGL/specs/es/3.1/es_spec_3.1.pdf#page=259).
Offsets of 2,048 and a stride of 2,049 fail without changing the binding.
The fragment shader consumes 64 components, including 20 flat and 8
centroid inputs, and writes four RGBA8 targets. The oracle checks the
read-only sources and padding, qualifier masks, all 64 pixels, guard
regions and completion. The fetcher tests separately exercise the 4 GiB
exclusive end, short views, injected read errors and reuse without reset.

Both shared-edge draws clip a pair of triangles against all six planes.
They reverse the winding and scale the homogeneous inputs by `2^40` or
`2^-40`. The reference evaluates each original triangle at the sample
center with rational weights. It checks perspective interpolation, the
provoking vertex, depth and facing. Additive blending detects gaps and
double coverage on the four diagonal samples. Fourteen pixels are covered.
The fragment shader encodes `gl_FrontFacing` as alpha 64 for counterclockwise
triangles and 32 for clockwise triangles. The ordinary emitter extracts bit
zero of the fragment flags. Mesa 22.3.6 tests the floating TGSI FACE input
against zero with a nonnegative comparison, so the emitter supplies +1 for
front and −1 for back. The integer system value is all ones for front and
zero for back. Parser tests exercise both forms with all 128 flag combinations
and the constant Y, Z and W channels.

The [D24 translation witness](POLYGON_DEPTH_RESOLUTION.md#translated-planes)
uses a 256×256 viewport at (−128, −128) and a one-pixel scissor on the
same 4×4 target. After an exact translation by `0x33c00000` in window
depth, the two codes at (0, 0) must straddle the clear value `0x800000`.
Only blue passes LESS. All sixteen depth words must retain the clear
code with writes disabled.

Use the [shared dual-CU GSS6/GJP6 model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
as `DUT` from a clean checkout.

```sh
set -e
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simJobs=3 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.VertexInputFetcherSpec opengpu.graphics.PrimitiveClipStageSpec opengpu.graphics.PolygonDepthUnitRasterSpec'
qualify_gles_input() {
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    "--public-gles31-$1" --timeout 10800
}
# Set OPENGPU_MESA_DIR to the pinned Mesa 22.3.6 checkout.
python3 -B scripts/test_tessellation_uniform_emit.py --language-negative-controls
qualify_gles_input resource-limits-preflight
for name in full-input-ubyte full-input-ushort full-input-uint \
            shared-edge-clip shared-edge-clip-cw frontfacing d24-translated-planes
do
  qualify_gles_input "${name}-draw-preflight"
  qualify_gles_input "${name}-draw"
done
for name in d24-depth-quantization polygon-offset-slope d32f-polygon-offset \
            dual-stage-indexed four-attachments additive-blend combined-input
do
  qualify_gles_input "${name}-draw"
done
```

## Public GLES vertex and raster draws

These 60 short names select the initial GLES 3.1 input and raster cases.
The original replays passed on the shared model at their respective
deliveries. The four-column NOTEQUAL check below supersedes the original
two-stripe input. Use one or more names from the table to repeat the
preflight and device checks with the same `DUT` as above.

| Test | Draw names | Expected behavior |
|---|---|---|
| Attribute shape and address | `vec2-attribute` `vec3-attribute` `offset-attribute` `normalized-attribute` | Component defaults, interleaved fetch and normalized color |
| Raw conversion | `s8-raw` `u8-raw` `s16-raw` `u16-raw` `s32-raw` `u32-raw` | Integer storage converted for a floating shader input |
| Normalized and packed formats | `s8-normalized` `snorm16` `snorm32` `unorm16` `unorm32` `unorm2101010` `uint2101010` | Normalized position fetch and two 2-10-10-10 conversions |
| Half and fixed point | `f16` `fixed16` | Half-float and 16.16 fixed-point position fetch |
| Integer shader inputs | `s8-pure` `u8-pure` `s16-pure` `u16-pure` `s32-pure` `u32-pure` | Integer values preserved until explicit shader conversion |
| Vertex and element addressing | `first-vertex` `base-vertex` `index-offset` `ubyte-index` `uint-index` `restart` | Nonzero start, signed bias, byte offsets, three index widths and fixed restart |
| Instances | `instanced` `divisor` `divisor2` | Instance ID, per-instance address and reuse across pairs of instances |
| Assembly | `triangle-strip` `triangle-fan` `line-loop` `line-strip` | Strip and fan coverage, consecutive segments and the closing loop edge |
| Coverage | `scissor` `viewport` `edge-tie` `facing-cull` `frontfacing` | 2×2 subrectangle, diagonal samples on the inclusive edge, winding, culling and fragment facing |
| Lines and points | `line` `wide-line` `point` `pointcoord` | Widths 1 and 3, a size-three point and point coordinates with red values 21, 64 and 106 |
| Fragment results | `lowp` `mediump` `fragcoord` `discard` | Half-intensity red (128), column values 32, 96, 159 and 223 and the discarded rightmost column |
| Depth mapping | `depth-range` `polygon-offset` | A [0, 0.5] depth range and negative polygon offset with depth testing |
| Depth comparison | `depth-greater` `depth-always` `depth-never` `depth-gequal` `depth-lequal` `depth-equal` `depth-notequal` | Compare against the clear or an earlier primitive, including equal depth and disabled writes for EQUAL |

```sh
set -e
qualify_public_raster() {
  for name in "$@"
  do
    for suffix in -preflight ""
    do
      python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
        "--public-gles31-${name}-draw${suffix}" --timeout 10800
    done
  done
}
qualify_public_raster depth-notequal depth-equal
for name in depth-greater depth-always
do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    "--public-gles31-${name}-draw-preflight" --timeout 10800
done
```

NOTEQUAL compares the encoded D24 values. The clear depth is 0.5
(`0x800000`). Four one-pixel-wide strips have window depths of 0.5 plus
4, 2, 0 and −1 multiples of `2^-25`, respectively. The expected D24 row
is `0x800001 0x800000 0x800000 0x7fffff`. The middle two depths differ
in binary32 and map to the same stored value. Both leave the clear color
untouched. The outer columns must both turn red. This pattern distinguishes
NOTEQUAL from every other depth function. The oracle checks all sixteen
depth and color words, the initial clear, the depth state, the bounded
writable views and the original read-only texture. All four comparison
preflights above passed. Both EQUAL and the four-column NOTEQUAL draw
passed the dual-CU GSS6 replay, including API readback and cleanup.

## Host line-width query helper

`driver/opengpu_raster_capabilities.h` decodes GRI1 word 7 into integer minimum,
maximum, granularity and the multisample-same flag, rejects a zero minimum or
granularity and inverted bounds, and converts the integer bounds to float for
`ALIASED_LINE_WIDTH_RANGE` and matching multisample queries. The kernel-free
C test is part of `scripts/test_driver.py` (`raster_capabilities: PASS`).

The Linux driver reads GRI1 after verifying native descriptor preflight and
exports its validated line-width word through DRM GET_PARAM. Gallium passes the
bounds and granularity to the Mesa state tracker through the screen callbacks.
It uses the same bounds for the multisample query when GRI1 advertises that
match. The protected two-CU GJP5 Verilator host returned the GRI1 word
`0x01014001` over AXI after the GNP1 discovery check. The discovery, DRM and Gallium
tests cover the 1–64 range and granularity 1, a distinct advertised range,
malformed records and a missing native query.

The default GLES 3.1 context returns `[1, 64]` for both
`GL_ALIASED_LINE_WIDTH_RANGE` and `GL_ALIASED_POINT_SIZE_RANGE`. It
rejects both GLES 3.2 multisample queries with `GL_INVALID_ENUM` and
leaves the destination untouched. The GLES 3.2 geometry draw,
including the [two-CU bounding-box replay](PRIMITIVE_BOUNDING_BOX.md#public-gles-bounding-box),
checks `GL_MULTISAMPLE_LINE_WIDTH_RANGE` and
`GL_MULTISAMPLE_LINE_WIDTH_GRANULARITY` as integers and floats before
drawing. The default ES 3.1 geometry draw also exercises the original
profile without the optional raster record. The two ES 3.1 guard draws
and the ES 3.2 geometry draw require a fresh GRI1 observation in the live
bridge packet, including after successful preflight. The qualification probe
reads all eight words after validating descriptor preflight. The kernel
fixture decodes word 7 with the driver helper and the ioctl callback
forwards it to Gallium. The previous fallback also gave 1–64 but reported
zero granularity. The observed profile must report a step of one.

```sh
set -e
for check in gles31-raster-query-preflight \
             gles31-geometry-draw-preflight gles31-geometry-draw \
             gles32-geometry-draw-preflight gles32-geometry-draw
do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" "--public-$check" --timeout 10800
done
```

Run the two callback checks in a Linux Git checkout with the
[pinned Mesa tree and DRM headers](LOCAL_QUALIFICATION_ENVIRONMENT.md).
Use the default temporary build directory under the GPU repository's
`.artifacts` or set `OPENGPU_COMPUTE_TEST_BUILD` to a directory there.

```sh
python3 -B scripts/test_gallium_compute.py
python3 -B scripts/test_gallium_compute.py --fixture framebuffer-blit
```

The public GLES 3.1 near/far plane clipping draw
(`--public-gles31-clip-draw`) submits a full rectangle whose clip-space z
increases linearly from −2 at the bottom to +2 at the top, plus full-frame
triangles wholly behind the near plane (z=−2) and beyond the far plane
(z=+2). Clipping must retain only the central band y=−0.5..0.5 (window rows
1 and 2) and reject both out-of-range triangles. The shared model live
replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the
original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-clip-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-clip-draw --timeout 10800
```

The public GLES 3.1 line-clip draw (`--public-gles31-line-clip-draw`)
extends the same check to `GL_LINES`: one segment crosses the near plane
from z=−2 to 0, another crosses the far plane from z=0 to +2, and two
segments lie wholly behind the near plane or beyond the far plane. After
clipping the crossing segments follow the diamond-exit rule: the near
segment covers columns 1 and 2 of row 1 and the far segment covers column 0
of row 3, while the out-of-range segments disappear. The shared model live
replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the
original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-line-clip-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-line-clip-draw --timeout 10800
```

The public GLES 3.1 side-plane clip draw (`--public-gles31-side-clip-draw`)
submits a quad spanning clip-space x,y = −3..+3 at w=1. Clipping against the
four x/y side planes retains the full viewport, and a smooth varying encoding
clip-space x/y must interpolate to 0.2/0.4/0.6/0.8 across columns and rows
(51/102/153/204 channels). The shared model live replay matched all 4×4 RGBA8
pixels, API `glReadPixels` readback, the original allocation guard and
acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-side-clip-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-side-clip-draw --timeout 10800
```

The public GLES 3.1 point-clip draw (`--public-gles31-point-clip-draw`)
draws one point inside the clip volume together with one point wholly behind
the near plane (z=−2) and one beyond the far plane (z=+2), all at point size
3.0. Only the inside 3×3 footprint may remain. The shared model live replay
matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original
allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-point-clip-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-point-clip-draw --timeout 10800
```

The public GLES 3.1 perspective-clip draw
(`--public-gles31-perspective-clip-draw`) submits a quad spanning NDC
x,y = −2..+2 with w=1 on the left and w=3 on the right. The four side planes
clip homogeneous non-unit-w vertices back to the full viewport, and the
fragment `gl_FragCoord` red column gradient (32/96/159/223) must cover every
row. The shared model live replay matched all 4×4 RGBA8 pixels, API
`glReadPixels` readback, the original allocation guard and acknowledged
context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-perspective-clip-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-perspective-clip-draw --timeout 10800
```

The public GLES 3.1 cull-front draw (`--public-gles31-cull-front-draw`)
enables `GL_CULL_FACE` with default CCW front faces and
`glCullFace(GL_FRONT)`. The CCW left half is rejected while the CW right half
is drawn, and the captured raster state reports cull mode `FRONT`. The shared
model live replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback,
the original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-cull-front-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-cull-front-draw --timeout 10800
```

The public GLES 3.1 offset-normalized draw
(`--public-gles31-offset-normalized-draw`) combines two input features in one
draw: the position attribute is the second vec4 of a 32-byte interleaved
record at offset 16, and attribute 1 is a normalized `GL_UNSIGNED_BYTE` vec4
at offset 16 of a second buffer with divisor 0. The fragment output must carry
the normalized color `(128, 0, 0, 255)` across the frame. The shared model live
replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original
allocation guards and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-offset-normalized-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-offset-normalized-draw --timeout 10800
```

The public GLES 3.1 ubyte-restart draw (`--public-gles31-ubyte-restart-draw`)
uses `GL_UNSIGNED_BYTE` indices `{0, 1, 2, 0xff, 3, 4, 5}` with
`GL_PRIMITIVE_RESTART_FIXED_INDEX` enabled to split two triangles in one
indexed draw. It matches the original ushort primitive-restart frame pattern.
The shared model live replay matched all 4×4 RGBA8 pixels, API
`glReadPixels` readback, the original allocation guard and acknowledged
context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-ubyte-restart-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-ubyte-restart-draw --timeout 10800
```

The public GLES 3.1 equal-depth polygon-offset draw
(`--public-gles31-polygon-offset-equal-draw`) clears depth to 0.5 and draws a
full-frame triangle whose window depth is also 0.5 with `GL_LESS` enabled.
Equal depth must fail unless the negative polygon offset lowers it first;
with `glPolygonOffset(-1, -1)` the whole frame must be red. The sample draw
encoder publishes raster version 2 with polygon offset enable, factor and
units, and the oracle asserts those captured descriptor words. The shared
model live replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback,
the original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-polygon-offset-equal-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-polygon-offset-equal-draw --timeout 10800
```

The public GLES 3.1 clip-varying draw (`--public-gles31-clip-varying-draw`)
clips a rectangle crossing the near and far planes to window rows 1 and 2,
while a smooth varying encoding clip-space x/y interpolates across the
retained band: columns yield 51/102/153/204 red and rows 1/2 yield 102/153
green with zero blue. The shared model live replay matched all 4×4 RGBA8
pixels, API `glReadPixels` readback, the original allocation guard and
acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-clip-varying-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-clip-varying-draw --timeout 10800
```

The public GLES 3.1 uint-restart draw (`--public-gles31-uint-restart-draw`)
uses `GL_UNSIGNED_INT` indices `{0, 1, 2, 0xffffffff, 3, 4, 5}` with
`GL_PRIMITIVE_RESTART_FIXED_INDEX` enabled to split two triangles in one
indexed draw. It matches the original ushort primitive-restart frame pattern.
The shared model live replay matched all 4×4 RGBA8 pixels, API
`glReadPixels` readback, the original allocation guard and acknowledged
context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-uint-restart-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-uint-restart-draw --timeout 10800
```

The public GLES 3.1 flat-varying draw (`--public-gles31-flat-varying-draw`)
draws a full-frame triangle whose three vertices carry distinct `flat out`
values 0.0, 0.5 and 1.0. The provoking (last) vertex must supply 1.0 to every
fragment, so the whole frame must be red rather than an interpolated ramp, and
the captured draw descriptor must mark the varying component flat. The shared
model live replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback,
the original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-flat-varying-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-flat-varying-draw --timeout 10800
```

The public GLES 3.1 positive polygon-offset draw
(`--public-gles31-polygon-offset-positive-draw`) clears depth to 0.5 and
draws a full-frame triangle whose window depth is also 0.5 with `GL_LESS`
enabled, but with `glPolygonOffset(1, 1)`. The positive offset raises the
fragment depth above the clear value, so all pixels must remain the cleared
black. The oracle also asserts the captured raster v2 positive factor and
units words. The shared model live replay matched all 4×4 RGBA8 pixels, API
`glReadPixels` readback, the original allocation guard and acknowledged
context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-polygon-offset-positive-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-polygon-offset-positive-draw --timeout 10800
```

The public GLES 3.1 default back-face cull draw (`--public-gles31-cull-back-draw`)
enables `GL_CULL_FACE` without calling `glCullFace`, leaving the default
`GL_BACK` cull mode with default CCW front faces. The CCW left half must be
retained and the CW right half culled, and the captured draw descriptor must
report cull mode BACK with CCW front faces. The shared model live replay
matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original
allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-cull-back-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-cull-back-draw --timeout 10800
```

The public GLES 3.1 scissor-clear draw (`--public-gles31-scissor-clear-draw`)
first clears the frame black, then enables `glScissor(1, 1, 2, 2)` and clears
red into only that 2×2 region, and finally submits a triangle entirely beyond
the far plane (z=2) that must not modify the result. The oracle verifies the
original color image contains the scissored clear pattern before the draw and
stays unchanged after the clipped draw. The shared model live replay matched
all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original allocation
guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-clear-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-clear-draw --timeout 10800
```

The public GLES 3.1 depth-write-mask draw
(`--public-gles31-depth-write-mask-draw`) clears depth to 0.9, enables
`GL_DEPTH_TEST` with `GL_LESS`, and calls `glDepthMask(GL_FALSE)`. A single
draw first covers the frame in red at window depth 0.25, then covers the left
half in green at window depth 0.75. Because depth writes are masked off, the
left half must still pass `LESS` against the untouched 0.9 clear depth and
replace the red with green while the right half stays red. The oracle also
asserts the captured depth-enable, `LESS` function and write-off words. The
shared model live replay matched all 4×4 RGBA8 pixels, API `glReadPixels`
readback, the original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-write-mask-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-write-mask-draw --timeout 10800
```

The public GLES 3.1 multi-primitive flat-varying draw
(`--public-gles31-flat-multi-draw`) draws four triangles forming left and
right frame halves, each triangle carrying distinct per-vertex `flat out`
values. The provoking last vertex of each left triangle supplies 0.25 (red
64) and each right triangle supplies 1.0 (red 255), so per-primitive flat
selection must produce a left/right split rather than interpolated ramps, and
the captured descriptor must mark the varying flat. The shared model live
replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original
allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-flat-multi-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-flat-multi-draw --timeout 10800
```

The public GLES 3.1 color-mask draw (`--public-gles31-color-mask-draw`)
clears the frame black, disables green and alpha writes with
`glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE)`, and draws a white
full-frame triangle. Only red and blue may be updated to 255 while green and
alpha remain 0, and the captured color descriptor must carry channel mask 5.
The shared model live replay matched all 4×4 RGBA8 pixels, API
`glReadPixels` readback, the original allocation guard and acknowledged
context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-color-mask-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-color-mask-draw --timeout 10800
```

The public GLES 3.1 uint-index-offset draw
(`--public-gles31-uint-index-offset-draw`) combines a
`GL_UNSIGNED_INT` index buffer offset of 4 bytes (skipping sentinel index 9)
with `glDrawElementsBaseVertex(..., 1)`, selecting the triangle vertices after
the off-screen sentinel. The oracle checks the 12-byte index view at offset 4,
the base-vertex and uint-index descriptor fields, and the full red frame. The
shared model live replay matched all 4×4 RGBA8 pixels, API `glReadPixels`
readback, the original allocation guards and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-uint-index-offset-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-uint-index-offset-draw --timeout 10800
```

The public GLES 3.1 near/far clipped flat-varying draw
(`--public-gles31-flat-clip-draw`) submits a rectangle whose clip-space z
varies linearly from −2 to +2 across y so clipping retains window rows 1 and
2, while the triangle vertices carry distinct `flat out` values with 1.0 at
the provoking last vertex. Every retained fragment must stay red 255, with
the captured descriptor marking the varying flat. The shared model live
replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original
allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-flat-clip-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-flat-clip-draw --timeout 10800
```

The public GLES 3.1 front-and-back cull draw
(`--public-gles31-cull-front-back-draw`) clears the 4×4 target transparent
black, enables `GL_CULL_FACE`, selects `glCullFace(GL_FRONT_AND_BACK)`, and
draws the two-region CCW-front and CW-back geometry. Both windings are culled,
so all 16 pixels remain transparent black. The oracle asserts captured raster
cull mode `3` (`FRONT_AND_BACK`) with CCW front faces, all pixels, initial
transparent rows, API `glReadPixels` readback, texture guards and acknowledged
cleanup. The driver and Gallium encode mode 3 in the two-bit cull field, and
the raster pipeline rejects every primitive when mode 3 is selected. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-cull-front-back-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-cull-front-back-draw --timeout 10800
```

The public GLES 3.1 CW front-face cull draw (`--public-gles31-cull-front-cw-draw`)
sets `glFrontFace(GL_CW)` with `glCullFace(GL_FRONT)` and enables
`GL_CULL_FACE`. The CW right half is front-facing and culled, while the CCW
left half is retained, and the captured draw descriptor must report cull mode
FRONT with CW front faces (`FRONTFACECCW == 0`). The shared model live replay
matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original
allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-cull-front-cw-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-cull-front-cw-draw --timeout 10800
```

The public GLES 3.1 negative-origin viewport draw
(`--public-gles31-viewport-negative-draw`) sets `glViewport(-1, -1, 2, 2)`
after a full clear and draws the sampled full-screen triangle. The rasterizer
must clip the viewport to the framebuffer, leaving only the bottom-left pixel
(0, 0) red with all other pixels cleared. The shared model live replay matched
all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original allocation
guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-negative-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-negative-draw --timeout 10800
```

The public GLES 3.1 viewport-scissor-clip draw
(`--public-gles31-viewport-scissor-clip-draw`) submits a quad spanning
clip-space x,y = −3..+3 so all four side clip planes retain the full viewport,
then applies `glViewport(1, 1, 2, 2)` and `glScissor(0, 0, 3, 3)`. Only their
2×2 intersection (window columns 1–2 and rows 1–2) may turn green. The oracle
also asserts the captured viewport and scissor descriptor words. The shared
model live replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback,
the original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-scissor-clip-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-scissor-clip-draw --timeout 10800
```

The public GLES 3.1 reversed depth-range draw
(`--public-gles31-depth-range-reversed-draw`) clears depth to 0.9, sets
`glDepthRangef(1.0, 0.0)` and draws a full-frame triangle at z=0.9 with
`GL_LESS`. The reversed range maps window depth near 0.05 rather than the
default 0.95, so the whole frame must pass and read back red. The shared model
live replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the
original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-range-reversed-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-range-reversed-draw --timeout 10800
```

The public GLES 3.1 indexed-instanced draw
(`--public-gles31-indexed-instanced-draw`) combines a ushort index buffer
`{0, 1, 2}` with `glDrawElementsInstanced(..., 2)`: the vertex shader uses
`gl_InstanceID` to move instance 0 off-screen and draw the full triangle only
for instance 1. The oracle checks the six-byte index view, the index format,
instance count and the full red frame. The shared model live replay matched
all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original allocation
guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-indexed-instanced-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-indexed-instanced-draw --timeout 10800
```

The public GLES 3.1 combined-input draw (`--public-gles31-combined-input-draw`)
places a four-byte poison prefix `{9, 9, 9, 9}` before the
`GL_UNSIGNED_BYTE` restart pattern `{0, 1, 2, 0xff, 3, 4, 5}`, enables
`GL_PRIMITIVE_RESTART_FIXED_INDEX`, and calls
`glDrawElementsInstancedBaseVertex` with offset 4, seven indices, two instances
and `baseVertex=1`. The vertex shader moves instance 0 off-screen with
`gl_InstanceID` while instance 1 draws the restart frame, and a normalized
`GL_UNSIGNED_BYTE` vec4 attribute with divisor 1 supplies the visible color.
The oracle checks the protected index bytes at offset 4 (including the poison
prefix), captures the index view/format, restart, `baseVertex=1`, instance
count 2 and normalized attribute/divisor binding fields, and verifies all 4×4
pixels, API `glReadPixels` readback, allocation guards, retirement and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-combined-input-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-combined-input-draw --timeout 10800
```

The public GLES 3.1 uint-restart-offset draw
(`--public-gles31-uint-restart-offset-draw`) combines a four-byte offset in a
`GL_UNSIGNED_INT` index buffer (skipping sentinel 9), `baseVertex=1`, and
`GL_PRIMITIVE_RESTART_FIXED_INDEX` enabled. Indices
`{0, 1, 2, 0xffffffff, 3, 4, 5}` split two triangles in one
`glDrawElementsBaseVertex` call and reproduce the uint primitive-restart frame
pattern. The oracle checks the 28-byte index view at offset 4, base-vertex and
restart descriptor fields, and all pixels. The shared model live replay
matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original
allocation guards and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-uint-restart-offset-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-uint-restart-offset-draw --timeout 10800
```

The public GLES 3.1 maximum-width line draw (`--public-gles31-wide-line-max-draw`)
draws a horizontal line at the GRI1 maximum width 64. The wide line must cover
all rows in the first three columns while the remaining column stays black.
The shared model live replay matched all 4×4 RGBA8 pixels, API `glReadPixels`
readback, the original allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-wide-line-max-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-wide-line-max-draw --timeout 10800
```

The public GLES 3.1 maximum-point-size draw (`--public-gles31-point-max-draw`)
draws one point with `gl_PointSize = 64.0`, the GRI1 maximum point size
clamped before coverage. The point footprint must cover the full 4×4 viewport
in red. The shared model live replay matched all 4×4 RGBA8 pixels, API
`glReadPixels` readback, the original allocation guard and acknowledged
context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-point-max-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-point-max-draw --timeout 10800
```

The public GLES 3.1 per-vertex point-size draw (`--public-gles31-point-sizes-draw`)
draws two points whose vertex shader writes `gl_PointSize` 1.0 and 3.0.
The size-1 point at window (0.5, 0.5) covers only pixel (0, 0), while the
size-3 point at (2.5, 1.5) covers columns 1–3 on rows 0–2; the union must match
the pixel oracle. The shared model live replay matched all 4×4 RGBA8 pixels,
API `glReadPixels` readback, the original allocation guard and acknowledged
context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-point-sizes-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-point-sizes-draw --timeout 10800
```

The public GLES 3.1 instanced primitive-restart draw
(`--public-gles31-instanced-restart-draw`) combines ubyte indices
`{0, 1, 2, 0xff, 3, 4, 5}` with `GL_PRIMITIVE_RESTART_FIXED_INDEX` under
`glDrawElementsInstanced` for two instances. The vertex shader sends instance 0
offscreen and draws instance 1, which must match the restart pattern: all
columns on rows 0–1 and columns 0 and 3 on rows 2–3 red. The shared model live
replay matched all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original
allocation guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-instanced-restart-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-instanced-restart-draw --timeout 10800
```

The public GLES 3.1 normalized-divisor draw
(`--public-gles31-normalized-divisor-draw`) combines a normalized
`GL_UNSIGNED_BYTE` vec4 attribute with `glVertexAttribDivisor(1, 1)`. Two
instances draw the left and right frame halves using green and red normalized
colors from consecutive stride-4 records. The shared model live replay matched
all 4×4 RGBA8 pixels, API `glReadPixels` readback, the original allocation
guard and acknowledged context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-normalized-divisor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-normalized-divisor-draw --timeout 10800
```

The public GLES 3.1 ubyte restart-offset-basevertex draw
(`--public-gles31-ubyte-restart-offset-draw`) combines
`GL_UNSIGNED_BYTE` fixed-index primitive restart with a 4-byte index-buffer
offset and `baseVertex=1` via `glDrawElementsBaseVertex`. Indices
`{0, 1, 2, 0xff, 3, 4, 5}` after the 4-byte pad resolve to vertices 1–6 and
must yield the restart pattern: all columns on rows 0–1 and columns 0 and 3 on
rows 2–3 red. The shared model live replay matched all 4×4 RGBA8 pixels, API
`glReadPixels` readback, the original allocation guard and acknowledged
context cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-ubyte-restart-offset-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-ubyte-restart-offset-draw --timeout 10800
```

The public GLES 3.1 offset-normalized-divisor draw
(`--public-gles31-offset-normalized-divisor-draw`) combines both attribute
offsets with instancing: positions sit at offset 16 of a 32-byte interleaved
record, while the normalized `GL_UNSIGNED_BYTE` vec4 attribute uses offset 4
and stride 8 with `glVertexAttribDivisor(1, 1)` across two stride-8 records.
Two instances draw the left and right frame halves in green and red. The oracle
verifies the original instance-buffer offset and inter-record padding bytes as
well as the 4×4 RGBA8 pixels, API readback, allocation guard and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-offset-normalized-divisor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-offset-normalized-divisor-draw --timeout 10800
```

The public GLES 3.1 indexed triangle-strip offset draw
(`--public-gles31-indexed-strip-offset-draw`) combines `GL_TRIANGLE_STRIP`
topology with `GL_UNSIGNED_BYTE` indices, a 4-byte index-buffer offset and
`baseVertex=1` through `glDrawElementsBaseVertex`. The protected indices
`{0, 1, 2, 3}` map to vertices 1–4 after a sentinel vertex and draw the
full-frame strip. The oracle asserts the captured triangle-strip topology,
original index bytes and view offset, 4×4 RGBA8 pixels, API `glReadPixels`
readback, allocation guard and acknowledged context cleanup. The shared model
live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-indexed-strip-offset-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-indexed-strip-offset-draw --timeout 10800
```

The public GLES 3.1 first-vertex instanced draw
(`--public-gles31-first-vertex-instanced-draw`) combines
`glDrawArraysInstanced` with `firstVertex=1` and two instances. An
out-of-frame sentinel vertex precedes the full-frame triangle, and the vertex
shader moves instance 0 off-screen while instance 1 draws vertices 1–3. The
oracle asserts `INPUT_FIRSTVERTEX=1` and `INPUT_INSTANCES=2` in addition to the
4×4 RGBA8 pixels, API `glReadPixels` readback, allocation guard and
acknowledged context cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-first-vertex-instanced-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-first-vertex-instanced-draw --timeout 10800
```

The public GLES 3.1 line-clip-varying draw
(`--public-gles31-line-clip-varying-draw`) clips `GL_LINES` segments across the
near and far planes while carrying a smooth varying encoding clip-space x/y.
The surviving clipped pixels expect interpolated colors matching their clip
coordinates (row 1 columns 1–2: red 102/153, green 102; row 3 column 0: red 51,
green 204). The oracle checks all 4×4 RGBA8 pixels, API `glReadPixels` readback,
allocation guard and acknowledged context cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-line-clip-varying-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-line-clip-varying-draw --timeout 10800
```

The public GLES 3.1 clip-boundary draw (`--public-gles31-clip-boundary-draw`)
places the left and right frame halves exactly on the `z=-w` and `z=+w` clip
planes with green attribute color, then draws full-frame triangles just outside
at `z=±1.0009765625w` in red. The oracle expects an all-green 4×4 RGBA8 frame,
proving the exact near/far boundaries are accepted while the outside geometry
is rejected; it also checks the protected texture, API `glReadPixels` readback,
allocation guard and acknowledged context cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-clip-boundary-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-clip-boundary-draw --timeout 10800
```

The public GLES 3.1 units-only polygon-offset draw
(`--public-gles31-polygon-offset-units-draw`) enables `GL_POLYGON_OFFSET_FILL`
with `glPolygonOffset(0, -1)` on a triangle at window depth 0.5 matching the
depth clear value under `GL_LESS`. Only the units term lowers the fragment depth
by the minimum resolvable difference, so all 4×4 pixels must pass; the oracle
also asserts the captured raster v2 offset fields (enable=1, factor=0, units=-1),
API `glReadPixels` readback, allocation guard and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-polygon-offset-units-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-polygon-offset-units-draw --timeout 10800
```

The public GLES 3.1 D32F polygon-offset draw
(`--public-gles31-d32f-polygon-offset-draw`) binds a
`GL_DEPTH_COMPONENT32F` renderbuffer and clears it to 0.5. A full-frame triangle
at NDC `z=0` matches the depth clear value under `GL_LESS`, so it must remain
black without a downward bias. With `glPolygonOffset(0, -1)`, the units term
subtracts the floating resolution of one binary32 ULP at 0.5 (`2^-24`), making
the fragment pass and store exact depth bits `0x3efffffe`. The oracle asserts
the captured raster v2 offset fields (enable=1, factor=0, units=-1), `LESS`
depth testing with depth writes enabled, the D32F frame format and 4×4/64-pitch
depth view, all 16 red pixels and all 16 stored depth texels, API
`glReadPixels` readback, texture allocation guards and acknowledged cleanup.
The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-d32f-polygon-offset-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-d32f-polygon-offset-draw --timeout 10800
```

The public GLES 3.1 factor-only polygon-offset draw
(`--public-gles31-polygon-offset-factor-draw`) enables `GL_POLYGON_OFFSET_FILL`
with `glPolygonOffset(-1, 0)` on a flat triangle at window depth 0.5 matching
the depth clear value under `GL_LESS`. Its depth slope is zero, so the factor
term contributes no offset and every pixel stays black; the oracle asserts the
captured raster v2 offset fields (enable=1, factor=-1, units=0), 4×4 RGBA8
pixels, API `glReadPixels` readback, allocation guard and acknowledged cleanup.
The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-polygon-offset-factor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-polygon-offset-factor-draw --timeout 10800
```

The public GLES 3.1 slope polygon-offset draw
(`--public-gles31-polygon-offset-slope-draw`) enables `GL_POLYGON_OFFSET_FILL`
with `glPolygonOffset(-4, 0)` on two full-frame triangles whose window depth
slopes linearly from 0.5 at the bottom edge to 0.75 at the top edge. The
pixel-centre depth slope is 1/16 per pixel, so the factor term contributes
−0.25 while the zero units term contributes nothing. Without the bias all four
rows fail `GL_LESS` against depth clear 0.5; with the slope-dependent bias all
rows pass below clear and all 16 pixels become red. The oracle asserts captured
raster v2 offset enable=1/factor=−4/units=0, LESS depth state, initial
transparent rows, all pixels, API `glReadPixels` readback, allocation guard,
depth attachment guards and acknowledged cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-polygon-offset-slope-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-polygon-offset-slope-draw --timeout 10800
```

The public GLES 3.1 polygon-offset bypass draws
(`--public-gles31-polygon-offset-point-bypass-draw`,
`--public-gles31-polygon-offset-line-bypass-draw`,
`--public-gles31-polygon-offset-no-depth-bypass-draw` and
`--public-gles31-polygon-offset-frag-depth-bypass-draw`) enable
`GL_POLYGON_OFFSET_FILL` with `glPolygonOffset(0, 16777216)` so an applied
positive bias would reject the primitive against its clear value under
`GL_LESS`. Point and line rasterization must ignore the fill polygon-offset
state; a triangle with no depth attachment has no bound depth resolution and
must ignore the offset; and a shader `gl_FragDepth` override must replace the
biased default depth. The point, line and shader-depth fixtures clear a D24
depth attachment to 0.75: the point and line write window depth 0.5 and the
shader override writes 0.5 on the left half and 0.9 on the right half, so only
the expected 3×3 point region, line row or left half respectively become red.
The no-depth fixture disables depth testing and must leave the whole 4×4 frame
red. Each oracle asserts the captured raster v2 offset words (enable=1, factor=0,
units=0x4b800000), the captured depth test and shader-depth override state, the
frame depth format, all pixels, API `glReadPixels` readback, texture and depth
allocation guards and acknowledged context cleanup. All four shared model live
replays passed.

```sh
for mode in point-bypass line-bypass no-depth-bypass frag-depth-bypass; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    --public-gles31-polygon-offset-$mode-draw-preflight --timeout 10800
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    --public-gles31-polygon-offset-$mode-draw --timeout 10800
done
```

The public GLES 3.1 stencil-only polygon-offset bypass draw
(`--public-gles31-polygon-offset-stencil-only-bypass-draw`) binds an RGBA8
color renderbuffer and an S8 stencil-only renderbuffer, clears color and
stencil to zero, enables `GL_STENCIL_TEST` with `GL_EQUAL` reference and mask
0, and enables `GL_POLYGON_OFFSET_FILL` with `glPolygonOffset(0, 16777216)`.
The stencil-only attachment provides no depth resolution, so the positive fill
offset must be bypassed and the full-frame triangle must pass the stencil test
and leave all 16 pixels red. The oracle asserts the captured raster v2 offset
words (enable=1, factor=0, units=0x4b800000), depth test disabled, stencil test
enabled with matching front/back state, frame depth format 0 and stencil
format 6, the 4×4/16-pitch slot 5 S8 stencil view covering 52 guarded bytes
initially zero, transparent initial color rows, all red result rows, API
`glReadPixels` readback, allocation guards and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-polygon-offset-stencil-only-bypass-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-polygon-offset-stencil-only-bypass-draw --timeout 10800
```

The public GLES multisample polygon-offset draws
(`--public-gl-multisample-polygon-offset --samples 2` and `4`) exercise the
same fill offset on 2×/4× four-RGBA8-plus-D24S8 attachments. They clear depth
to 0.5 and stencil to 0x5a, disable depth writes, enable
`GL_POLYGON_OFFSET_FILL` with `glPolygonOffset(-1, -1)`, and draw a full-frame
triangle at window depth 0.5 that would fail `GL_LESS` without the bias. Every
sample in the four color attachments receives the shader constants while the
packed D24S8 bytes remain unchanged; the equal-rectangle resolve and API
readback return the red attachment. The oracle asserts raster v2 offset
enable=1/factor=-1/units=-1, sample mode, depth test state, resolve views,
allocation guards, both GNY2 completions and acknowledged cleanup. The shared
model live replays passed at 2× and 4×; see [sample-rate
shading](SAMPLE_RATE_SHADING.md#public-gles-multisample-polygon-offset) for
the producer bridge command.

The public GLES 3.1 invalid-line-width draw
(`--public-gles31-invalid-line-width-draw`) sets a valid line width of 3.0,
then calls `glLineWidth(0)` and `glLineWidth(-2)`, observing
`GL_INVALID_VALUE` for each while `GL_LINE_WIDTH` remains 3.0. The subsequent
width-3 line draw must preserve the wide-line pixel pattern and the oracle
asserts the captured raster line-width field equals 3.0 (`0x40400000`) along
with the frame pixels, API `glReadPixels` readback, allocation guard and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-line-width-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-line-width-draw --timeout 10800
```

The public GLES 3.1 invalid-index rejection draw
(`--public-gles31-invalid-index-draw`) calls
`glDrawElements(GL_TRIANGLES, 3, GL_FLOAT, NULL)` (`GL_INVALID_ENUM`), a
negative `glDrawElements` count and a negative `glDrawArrays` count
(`GL_INVALID_VALUE`), asserting each call raises the expected error without
submitting the protected session. It then issues a valid `GL_UNSIGNED_BYTE`
indexed triangle with indices `{0, 1, 2}`. The oracle asserts the original index
buffer bytes, zero view offset, 3-byte protected index mapping, full-red 4×4
RGBA8 pixels, API `glReadPixels` readback, allocation guard and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-index-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-index-draw --timeout 10800
```

The public GLES 3.1 clip-state combination draw
(`--public-gles31-clip-state-combo-draw`) combines a quad crossing all four
side clip planes with `glViewport(1, 1, 2, 2)`, `glScissor(0, 0, 3, 3)`, a
`GL_LESS` depth test against clear depth 0.5, `glPolygonOffset(0, -1)` and
default CCW front-face `GL_BACK` culling. The flat z=0 quad only passes the
equal-clear depth test after the units-only offset lowers its fragment depth,
and the viewport/scissor intersection must produce a 2×2 green block on window
rows and columns 1–2. The oracle asserts the captured viewport, scissor, cull
mode, front-face orientation, raster v2 offset fields and LESS depth state,
plus all 4×4 RGBA8 pixels, API `glReadPixels` readback, allocation guard and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-clip-state-combo-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-clip-state-combo-draw --timeout 10800
```

The public GLES 3.1 D24 depth-quantization draw
(`--public-gles31-d24-depth-quantization-draw`) clears a
`GL_DEPTH_COMPONENT24` attachment to `0.375 + 2^-25` (D24 code `0x600000`),
with depth writes masked off. A blue triangle at NDC z=`-0.25 - 2^-24` maps to
window depth `0.375 - 2^-25`, encodes to `0x5fffff` and passes `GL_LESS`; the
red triangle at NDC z=`-0.25` maps to `0.375`, which encodes to the same
`0x600000` as clear and must be rejected, leaving blue over the black clear.
The oracle asserts `depthEnable=1`, `depthFunction=0`, `depthWrite=0` and the
D24 format, and checks all 4×4 RGBA8 pixels, API `glReadPixels` readback,
allocation guard and acknowledged cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-d24-depth-quantization-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-d24-depth-quantization-draw --timeout 10800
```

The public GLES 3.1 invalid clip-state draw
(`--public-gles31-invalid-clip-state-draw`) calls `glEnable(0x3008)` for
out-of-range `GL_CLIP_DISTANCE8`, `glDisable(0x3008)` and
`glIsEnabled(0x3008)`; each must raise `GL_INVALID_ENUM` and `glIsEnabled`
must return `GL_FALSE`. The fixture then replays the clipped line-clip varying
scene, asserting the clipped green/colored line pixels, API `glReadPixels`
readback, allocation guard and acknowledged cleanup to show valid clip state
is not polluted. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-clip-state-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-clip-state-draw --timeout 10800
```

The public GLES 3.1 non-positive point-size clamp draw
(`--public-gles31-point-size-clamp-draw`) writes `gl_PointSize=-4.0` in the
vertex shader; the rasterizer clamps non-positive point sizes to 1.0, so the
point at NDC `(0.25, -0.25)` covers only pixel `(2, 1)` of the 4×4 target. The
oracle checks that single-pixel footprint, API `glReadPixels` readback,
allocation guard and acknowledged cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-point-size-clamp-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-point-size-clamp-draw --timeout 10800
```

The public GLES 3.1 mixed-format attributes divisor draw
(`--public-gles31-mixed-attributes-divisor-draw`) combines three attributes of
different formats in one instanced draw: float vec4 positions, a normalized
`GL_UNSIGNED_BYTE` vec4 color with `glVertexAttribDivisor(1, 1)`, and a float
vec4 per-vertex scale attribute on binding 2. Two instances produce the left
green and right red halves, multiplying color by the third attribute. The
oracle asserts binding-2 protected bytes/mapping, attribute-2 format, stride and
divisor plus pixels, API `glReadPixels` readback, guard and cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-mixed-attributes-divisor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-mixed-attributes-divisor-draw --timeout 10800
```

The public GLES 3.1 subunit polygon-offset precision draw
(`--public-gles31-polygon-offset-subunit-draw`) enables
`GL_POLYGON_OFFSET_FILL` with `glPolygonOffset(0, -0.25)` on an equal-clear-depth
`GL_LESS` triangle at window depth 0.5. Because D24 clear depth 0.5 encodes the
rounding midpoint `0x800000`, a fractional units offset of -0.25 of the D24
resolution lowers the extended depth enough to encode `0x7fffff` and pass
`GL_LESS`, so all pixels must be red. The oracle asserts the captured raster v2
offset fields (enable=1, factor=0, units=-0.25/`0xbe800000`), 4×4 RGBA8 pixels,
API `glReadPixels` readback, allocation guard and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-polygon-offset-subunit-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-polygon-offset-subunit-draw --timeout 10800
```

The public GLES 3.1 point subpixel-boundary draw
(`--public-gles31-point-subpixel-boundary-draw`) places a size-1 point at NDC
`(0.0, -0.5)`, whose window-space center is `(2.0, 1.0)`. The half-open point
footprint `[center-size/2, center+size/2)` includes the lower-boundary pixel
center `(1.5, 0.5)` and excludes the upper-boundary pixel center `(2.5, 1.5)`,
so only pixel `(1, 0)` is covered. The oracle checks that single-pixel
footprint, API `glReadPixels` readback, allocation guard and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-point-subpixel-boundary-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-point-subpixel-boundary-draw --timeout 10800
```

The public GLES 3.1 zero point-size clamp draw
(`--public-gles31-zero-point-size-draw`) writes `gl_PointSize=0.0` in the
vertex shader; the rasterizer clamps zero point sizes to 1.0, so the point at
NDC `(0.25, -0.25)` covers only pixel `(2, 1)` of the 4×4 target. The oracle
checks that single-pixel footprint, API `glReadPixels` readback, allocation
guard and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-zero-point-size-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-zero-point-size-draw --timeout 10800
```

The public GLES 3.1 NaN point-size clamp draw
(`--public-gles31-nan-point-size-draw`) binds a float vec4 vertex attribute
containing NaN in its first component and writes `gl_PointSize=a1.x`; the
rasterizer clamps NaN point sizes to 1.0, so the point at NDC `(0.25, -0.25)`
covers only pixel `(2, 1)` of the 4×4 target. The oracle verifies the protected
attribute bytes and single-pixel footprint together with API `glReadPixels`
readback, allocation guard and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-nan-point-size-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-nan-point-size-draw --timeout 10800
```

The public GLES 3.1 perspective-extreme-clip draw
(`--public-gles31-perspective-extreme-clip-draw`) scales the non-unit-w
perspective quad by 65536 in homogeneous clip space, exercising extreme clip
coordinates (up to ±393216) and large w values (up to 196608). The four side
planes still clip the quad to the full viewport, and the fragment
`gl_FragCoord` red column gradient (32/96/159/223) must cover every row. The
oracle verifies the protected attribute bytes, all 4×4 RGBA8 pixels, API
`glReadPixels` readback, allocation guard and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-perspective-extreme-clip-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-perspective-extreme-clip-draw --timeout 10800
```

The public GLES 3.1 perspective-extreme-varying draw
(`--public-gles31-perspective-extreme-varying-draw`) scales the non-unit-w
perspective quad by 65536 in homogeneous clip space (x,y up to ±393216, w up
to 196608) and supplies a float vec4 per-vertex varying attribute. After side
clipping, perspective-correct interpolation yields red columns 24/38/55/78 and
per-pixel green rows 43/48/54/62, 60/67/76/71, 77/86/83/79 and 94/92/90/87
across the 4×4 target. The oracle checks the protected attribute bytes, all
pixels, API `glReadPixels` readback, allocation guard and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-perspective-extreme-varying-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-perspective-extreme-varying-draw --timeout 10800
```

The public GLES 3.1 invalid-viewport-scissor draw
(`--public-gles31-invalid-viewport-scissor-draw`) programs the valid full
viewport `(0, 0, 4, 4)` and centered `glScissor(1, 1, 2, 2)`, then issues
negative-extent `glViewport` and `glScissor` calls. Each call must raise
`GL_INVALID_VALUE` and leave the queried viewport and scissor boxes unchanged;
the subsequent full-frame triangle turns only the central 2×2 region red. The
oracle checks the captured viewport and scissor descriptor fields, all
pixels, API `glReadPixels` readback, allocation guard and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-viewport-scissor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-viewport-scissor-draw --timeout 10800
```

The public GLES 3.1 invalid-blend-state draw
(`--public-gles31-invalid-blend-state-draw`) programs valid additive
`GL_ONE`/`GL_ONE` blending, then issues invalid `glBlendFunc`,
`glBlendFuncSeparate`, `glBlendEquation` and `glBlendEquationSeparate` calls
that must each raise `GL_INVALID_ENUM`. The subsequent additive draw must
preserve the original indexed blend controls and produce `(192, 96, 48, 255)`
on every pixel. The oracle checks the blend descriptor words, all pixels,
API `glReadPixels` readback, allocation guard and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-blend-state-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-blend-state-draw --timeout 10800
```

The public GLES 3.1 invalid-cull-state draw
(`--public-gles31-invalid-cull-state-draw`) selects CW front faces and
`glCullFace(GL_FRONT)`, then issues invalid `glFrontFace` and `glCullFace`
enum calls that must each raise `GL_INVALID_ENUM`. The subsequent draw must
preserve cull mode `FRONT` with `frontFaceCCW=0`, keep the CCW left half red
and reject the CW right half. The oracle checks the raster cull and front-face
descriptor words, all pixels, API `glReadPixels` readback, allocation guard
and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-cull-state-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-cull-state-draw --timeout 10800
```

The public GLES 3.1 invalid-attribute-state draw
(`--public-gles31-invalid-attribute-state-draw`) issues an out-of-range
`glVertexAttribPointer` size 5 (expect `GL_INVALID_VALUE`), an invalid
pointer type `0x1234` (expect `GL_INVALID_ENUM`) and
`glEnableVertexAttribArray(16)` (expect `GL_INVALID_VALUE`). The subsequent
full-frame white triangle must still use the original valid position
attribute and produce white pixels. The oracle checks the protected vertex
input descriptor, all pixels, API `glReadPixels` readback, allocation guard
and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-attribute-state-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-attribute-state-draw --timeout 10800
```

The public GLES 3.1 invalid-depth-state draw
(`--public-gles31-invalid-depth-state-draw`) selects `GL_GREATER` depth
testing, then issues an invalid `glDepthFunc(0x1234)` call that must raise
`GL_INVALID_ENUM` without changing the active depth function. The subsequent
full-frame red triangle must still pass GREATER against the 0.0 depth clear
with depth range 0..0.5 (window depth 0.475 > 0.0), and the oracle also
asserts the captured `depthEnable=1`, `depthFunction=GREATER` and
`depthWrite=1` state. All pixels, API `glReadPixels` readback, allocation
guard and acknowledged cleanup are checked. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-depth-state-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-depth-state-draw --timeout 10800
```

The public GLES 3.1 invalid-instanced draw
(`--public-gles31-invalid-instanced-draw`) rejects a negative instanced array
count, negative instance count and negative indexed instance count with
`GL_INVALID_VALUE` without submitting, alongside invalid index type and
negative count rejections. The final valid ubyte-index triangle must still
draw red across the 4×4 target. The oracle checks the protected index buffer
and vertex input, all pixels, API `glReadPixels` readback, allocation guard
and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-instanced-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-instanced-draw --timeout 10800
```

The public GLES 3.1 invalid-vertex-binding draw
(`--public-gles31-invalid-vertex-binding-draw`) binds a vertex array and
issues `glBindVertexBuffer` with stride 2052 above `GL_MAX_VERTEX_ATTRIB_STRIDE`
2048, negative stride -16 and negative offset -4; each must raise
`GL_INVALID_VALUE` without changing the original attribute binding. The
subsequent full-frame white triangle must still draw white pixels. The oracle
checks the protected vertex input descriptor, all pixels, API `glReadPixels`
readback, allocation guard and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-vertex-binding-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-invalid-vertex-binding-draw --timeout 10800
```

The public GLES 3.1 invalid-attribute-binding draw
(`--public-gles31-invalid-attribute-binding-draw`) binds a vertex array and
issues `glBindVertexBuffer(16, ...)` and `glVertexAttribBinding(0, 16)` with
binding index 16 above `GL_MAX_VERTEX_ATTRIB_BINDINGS`, `glVertexAttribFormat(0,
5, ...)` with size 5, and `glVertexAttribFormat(16, ...)` with attribute index
16; each must raise `GL_INVALID_VALUE` without changing the original attribute
0 binding. The subsequent full-frame white triangle must still draw white
pixels. The oracle checks the protected vertex input descriptor, all pixels,
API `glReadPixels` readback, allocation guard and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-invalid-attribute-binding-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-invalid-attribute-binding-draw --timeout 10800
```

The public GLES 3.1 line-endpoint-precision draw
(`--public-gles31-line-endpoint-precision-draw`) submits two horizontal line
segments with fractional endpoint coordinates. The row-1 segment spans NDC
x=-0.75..0.5 and must cover pixels x0..x1; the row-2 segment spans NDC
x=-0.25..0.25 and must cover only pixel x1, matching the exact diamond-exit
half-open endpoint rule. The oracle checks all 16 pixels, API `glReadPixels`
readback, allocation guard and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-line-endpoint-precision-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-line-endpoint-precision-draw --timeout 10800
```

The public GLES 3.1 scissor-clamp draw
(`--public-gles31-scissor-clamp-draw`) enables `glScissor(-3, -2, 10, 9)`
before a full-frame red triangle. The captured scissor descriptor must clamp
to `(0, 0, 4, 4)` and all 16 pixels must be red. The oracle checks the
captured scissor descriptor words, all pixels, API `glReadPixels` readback,
allocation guard and acknowledged cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-scissor-clamp-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \\
  --public-gles31-scissor-clamp-draw --timeout 10800
```

The public GLES 3.1 viewport-clamp draw
(`--public-gles31-viewport-clamp-draw`) sets `glViewport(-3, -2, 10, 9)`, which
extends beyond the 4×4 framebuffer. The captured viewport descriptor must keep
the signed origins `-3`/`-2` and the `10×9` extent, while rasterization clips
the full-frame red triangle to the framebuffer so all 16 pixels are red. The
oracle checks the captured viewport descriptor words, all pixels, API
`glReadPixels` readback, allocation guard and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-clamp-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-clamp-draw --timeout 10800
```

The public GLES 3.1 invalid-stencil-state draw
(`--public-gles31-invalid-stencil-state-draw`) enables `GL_STENCIL_TEST` with
valid `GL_EQUAL` reference 1, mask `0xff` and `GL_KEEP` operations over a D24S8
target whose left stencil half is 1 and right half is 2. Invalid
`glStencilFunc(0x1234, ...)` and `glStencilOp(0x1234, ...)` calls must raise
`GL_INVALID_ENUM` while preserving the valid EQUAL/KEEP state, so the
full-frame red triangle keeps the left half red and right half black. The
oracle checks the captured stencil state, all pixels, API `glReadPixels`
readback, depth attachment guards, completion and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-invalid-stencil-state-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-invalid-stencil-state-draw --timeout 10800
```

The public GLES 3.1 scissor-empty draw (`--public-gles31-scissor-empty-draw`)
enables `glScissor(1, 1, 0, 0)`. Mesa normalizes the null scissor rectangle to
its zero cache and does not call `set_scissor_states`; the native sample
raster path now encodes that state as an enabled zero-area scissor descriptor
`(0, 0, 0, 0)` instead of rejecting the draw. The rasterizer treats the empty
scissor as no coverage, so the full-frame red triangle is discarded and all 16
pixels remain transparent black. The oracle checks the captured scissor
descriptor words, all pixels, API `glReadPixels` readback, allocation guard
and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-empty-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-empty-draw --timeout 10800
```

The public GLES 3.1 viewport-boundary draw
(`--public-gles31-viewport-boundary-draw`) sets `glViewport(32767, 32767, 1, 1)`,
the maximum signed 16-bit viewport origin. The captured viewport descriptor
must retain X/Y = 32767 with a 1×1 extent, while the offscreen full-frame red
triangle is clipped away so all 16 pixels remain transparent black. The oracle
checks the captured viewport descriptor words, all pixels, API `glReadPixels`
readback, allocation guard and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-boundary-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-boundary-draw --timeout 10800
```

The public GLES 3.1 viewport-min-origin draw
(`--public-gles31-viewport-min-origin-draw`) sets `glViewport(-32768, -32768, 1, 1)`,
the minimum signed 16-bit viewport origin. The captured viewport descriptor
must retain sign-extended X/Y = -32768 with a 1×1 extent, while the offscreen
full-frame red triangle is clipped away so all 16 pixels remain transparent
black. The oracle checks the captured viewport descriptor words, all pixels,
API `glReadPixels` readback, allocation guard and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-min-origin-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-viewport-min-origin-draw --timeout 10800
```

The public GLES 3.1 scissor-clear-empty draw
(`--public-gles31-scissor-clear-empty-draw`) first clears the center 2×2
region red with `glScissor(1, 1, 2, 2)`, then issues a blue color clear with
the empty rectangle `glScissor(1, 1, 0, 0)` that must not overwrite any pixel,
and draws a clipped triangle to force the single protected submission. The
oracle checks the original stored-memory rows (red center, transparent black
elsewhere), API `glReadPixels` readback, allocation guard and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-clear-empty-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-clear-empty-draw --timeout 10800
```

The public GLES 3.1 scissor-outside draw (`--public-gles31-scissor-outside-draw`)
enables `glScissor(4, 4, 1, 1)`, which lies completely outside the 4×4
framebuffer. Mesa normalizes the empty intersection to its null zero cache;
the native sample raster path encodes the zero-area scissor descriptor
`(0, 0, 0, 0)` and the full-frame red triangle is discarded so all 16 pixels
remain transparent black. The oracle checks the captured scissor descriptor
words, all pixels, API `glReadPixels` readback, allocation guard and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-outside-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-outside-draw --timeout 10800
```

The public GLES 3.1 scissor-outside-clear draw
(`--public-gles31-scissor-outside-clear-draw`) first clears the 4×4 target
transparent black, enables scissor with the rectangle `(4, 4, 1, 1)` completely
outside the framebuffer, requests a blue `glClear(GL_COLOR_BUFFER_BIT)` that
must be a no-op, then disables scissor and draws a clipped triangle to force a
single protected submission. All 16 pixels remain transparent black in stored
rows and API `glReadPixels` readback. The oracle checks initial and returned
rows, API readback, allocation/upload guards and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-outside-clear-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-outside-clear-draw --timeout 10800
```

The public GLES 3.1 scissor-negative-origin draw
(`--public-gles31-scissor-negative-origin-draw`) enables
`glScissor(-1, -1, 2, 2)` on a cleared 4×4 target, intersecting the framebuffer
only at pixel `(0, 0)`. The captured scissor descriptor must be clipped to
`(0, 0, 1, 1)`, and the full-frame red triangle must leave red
`(255, 0, 0, 255)` only at `(0, 0)` while the other 15 pixels remain transparent
black. The oracle checks the captured scissor enable and rectangle words, all
pixels, API `glReadPixels` readback, allocation/upload guards and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-negative-origin-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-scissor-negative-origin-draw --timeout 10800
```

The public GLES 3.1 depth-range-clamp draw
(`--public-gles31-depth-range-clamp-draw`) calls
`glDepthRangef(-0.25, 1.5)` to exercise the API clamp to `[0, 1]`, clears the
D24 depth target to 0.99 and draws a full-frame clip-space `z=0.9` red triangle
under `GL_LESS`. The captured viewport depth-range words must be exactly
near `0.0` and far `1.0` (`0` and `0x3f800000`); z=0.9 maps to 0.95 and passes
LESS so all 16 pixels become red. The oracle checks the captured depth-range
descriptor words, all pixels, API `glReadPixels` readback, depth attachment
guards and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-range-clamp-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-range-clamp-draw --timeout 10800
```

Run the kernel-free decoder and ioctl tests with `python3 scripts/test_driver.py`
and `python3 scripts/test_compute_feature_query.py`. The complete driver suite
passed on the integrated branch at `88103a567`, including raster discovery,
the compute texture ioctl and the 28 ASTC sampler formats. With the pinned Mesa headers,
run `python3 scripts/test_gallium_compute.py` on Linux to check the actual Gallium
screen callbacks through the ioctl fixture.

## Point and line guard bands

The shared dual-CU GSS6/GJP6 Verilator model passed seven distinct public
preflights, fifteen GLES draws and three original Gallium draws. These
include the [line-width queries](#host-line-width-query-helper), both
geometry contexts, the point and line cases below, and the Gallium wide
point, wide line and polygon offset submissions. All live draws passed
the independent output, retirement and cleanup checks.

[GLES 3.2 §12.5](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf#page=364)
clips lines and points against the near and far planes. Cutting their XY
at the viewport edge would lose wide footprints. The raster paths instead
use [conservative bounds](../src/main/scala/opengpu/graphics/raster/RasterGuardBand.scala)
well outside every possible sample. The standalone clipper keeps its
unbounded XY contract. Transform feedback still sees the input vertices.

For each nonempty viewport axis of clamped size `d`, use `G = 2^(3 + clz16(d))`
and bound projected coordinates to ±G. The distance from the viewport
center to each plane is at least 131,072 and less than 262,144 pixels.
The center is between −32,768 and 65,535 for the signed 16-bit origins
and unsigned 16-bit extents in the Gallium path. Even at width 64 no
discarded point or line can cover a 16-bit framebuffer. At up to ten
subpixel bits the endpoints fit in signed 32 bits and the sum of squared
axis differences fits in signed 64 bits. Empty views, wider origins and
higher subpixel precisions keep the prior behavior. The viewport retains
the zero-W diagnostic for surviving inputs with Z = W = 0.

For a long line intersecting `X = s G W`, let `i` denote the inside endpoint,
`o` the outside one, and `s` the sign of the plane. The numerator for a
second component Y is

```text
s (Xo Yi − Xi Yo) + G (Wi Yo − Wo Yi)
```

The same equation applies to near/far clipping with Z replacing X and
G = 1. A shared multiplier forms four exact products. The clipper sums
signed 16-bit digits from low to high and rounds the numerator once before
division. Rounding the weights first can turn an intersection at projected
X close to −2 into X = 0 and drop a visible column. Smooth and screen-linear
inputs of opposite sign use the same calculation, with the latter kept as
value times W until export. Flat values bypass it. Products and sums in
this unit are exact. Division, storage of the clipped endpoints and fragment
interpolation still have finite precision.

Two 4×4 GLES 3.1 draws check the original submission, device pixels and API
readback. The six lines include two crossings with a depth difference of
`2^-98` from the symmetric case, a diagonal at ±`2^100`, a reversed row, an
unequal-W column and an offscreen segment. Red checks the normalized X
gradient recovered from smooth clip X and reciprocal W. Blue distinguishes
near, far and middle depth where segments overlap. Thirteen pixels are
covered. A second draw checks eleven pixels from two size-three points,
including two from the point centered at (−0.5, 3.5). A distant third point
must produce no fragments.

```sh
set -e
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simJobs=3 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.RasterGuardBandSpec opengpu.graphics.PrimitiveClipStageSpec' \
  'testOnly opengpu.graphics.VertexRasterPipelineSpec -- -z "rasterize real shared-CU points" -z "upstream viewport fault"' \
  'testOnly opengpu.graphics.VertexBinPipelineSpec -- -z "shade indexed instanced geometry"' \
  'testOnly opengpu.graphics.VertexViewportPipelineSpec -- -z "propagate guard-band"' \
  'testOnly opengpu.system.TessellationSystemTriangleViewportSpec opengpu.system.TessellationSystemQuadViewportSpec opengpu.system.TessellationSystemIsolineViewportSpec' \
  'testOnly opengpu.system.TessellationGeometryViewportFeedbackSpec opengpu.system.NativeGeometryVertexViewportPipelineSpec opengpu.system.GeometryPrimitiveViewportClientSpec opengpu.system.ControlledIsolineSharedCuViewportQualificationSpec'
for draw in line-guard-band-draw point-guard-band-draw line-clip-draw point-clip-draw
do
  for suffix in -preflight ""
  do
    python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
      "--public-gles31-$draw$suffix" --timeout 10800
  done
done
for name in wide-line-max point-max line-endpoint-precision point-subpixel-boundary \
            viewport-min-origin viewport-boundary shared-edge-clip-cw \
            d24-translated-planes full-input-uint
do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    "--public-gles31-$name-draw" --timeout 10800
done
```

To repeat the three original Gallium replays below with the same dual-CU
GSS6/GJP6 model, set `prepared="$DUT"` and run both Verilator commands.

## Original Gallium raster-state snapshot

The linked 4×4 Mesa PATCHES draw publishes the original three-pixel point
size, seven-pixel line width, front cull, clockwise front face and scissor
through DRM into the protected GNT sequence. The independent Sv32 walk verified
these words in the live GJP5 fixture. The linked line-strip variant emits
two horizontal endpoints and passed Linux ASan/UBSan DRM and Sv32 preflight
with its original line topology and three-pixel width. The Mesa compiler
materializes the current outputs at each `EmitVertex` so the native geometry
stage receives a complete vertex at both endpoints. Both shapes passed the
Linux ASan/UBSan DRM and Sv32 preflight again on the integrated branch at
`9fe9e2e62`. The CPU fixture leaves the device fence pending.

The original Gallium isoline draws passed on the assertion-enabled dual-CU
GJP5 host at RTL revision `ba71bf952`. The three-pixel line retired in 106,298
service cycles and the three-pixel point in 105,278. In both cases the
independent oracle matched samples 0 and 2 in each of the four pixels inside
the scissor, all four multisampled color attachments, allocation guards,
retirement and acknowledged cleanup. Both the wide-point and wide-line cases
also passed on the fresh integrated GJP5 model at `dd25b1820`, with the
same cycle counts and independent image and retirement checks.

Use the pinned Mesa build with the prepared compact GJP5 Verilator executor.

```sh
for shape in point line; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$prepared/verilator" --dut-dir "$prepared/rtl" \
    --timeout 10800 --producer-memory-mib 6144 --ordinary-gather-textures isoline "--wide-raster-$shape"
done
```

The linked triangle variant captures the original polygon-offset factor and
units, depth test and 4× D24S8 attachment from the Gallium draw. Linux ASan/UBSan
DRM and Sv32 preflight passed again on the integrated stack at `748aedc4b`.
The CPU fixture leaves the device fence pending. The independent walk matched the raster and
depth-test words, the original depth GEM and five original shader programs.
The separate depth and stencil clears produced the expected packed samples
and preserved the allocation guard. The assertion-enabled dual-CU GJP5 replay
at RTL revision `ba71bf952` retired in 110,115 service cycles with polygon offset
factor 0.5 and units −262,144. The independent oracle matched the three passing
samples at `(1, 1, 0)`, `(1, 1, 2)` and `(1, 2, 0)` in packed D24S8 and all four
multisampled color targets. It also checked stencil preservation, allocation
guards, retirement and acknowledged cleanup. The fresh integrated GJP5 model
at `dd25b1820` passed the same triangle with the same 110,115 service cycles.

On the delivery stack at `a4e6e215c`, the point, line and polygon cases
passed the Linux ASan/UBSan Gallium DRM preflight. The independent Sv32
walk matched all five original shader programs and the relevant raster
state for each capture. The fences remained pending during these CPU checks.

In the pinned Mesa build environment, use a separate output directory for
each case. Set `OPENGPU_TEST_WIDE_RASTER_SHAPE` to `point` or `line` with
domain 0. For polygon offset, set `OPENGPU_TEST_POLYGON_OFFSET=1` with domain 1.
Keep the selected variable set for the build and preflight.

```sh
mkdir -p "$out/session"
python3.13 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --geometry-gather-textures --build "$out/build"
"$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight \
  "$out/session" "--ordinary-gather-textures-$domain"
```

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$prepared/verilator" --dut-dir "$prepared/rtl" \
  --timeout 10800 --producer-memory-mib 6144 --ordinary-gather-textures triangle --polygon-offset
```

