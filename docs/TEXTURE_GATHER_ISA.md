# Texture gather ISA and driver admission

The 2x2 sampler gather owner is exposed through scalar and vector texture
instructions:

| Form | Encoding |
|---|---|
| `tex.gather.c` | custom-0, funct7=28, bit14=0, funct3[1:0]=returned tap |
| `vtex.gather.c` | custom-1, funct6=28, bit14=0, funct3[1:0]=returned tap |

The returned tap index follows GLSL ES order: 0=`i0j1`, 1=`i1j1`,
2=`i1j0`, 3=`i0j0`. One instruction returns one 32-bit tap; a `vec4`
lowering issues the four tap indices.

The captured control word selects the operation:

| Bits | Meaning |
|---|---|
| 1:0 | Zero: gather is implicit-LOD |
| 2 | Shadow comparison |
| 4:3 | 0=`textureGather`, 1=`textureGatherOffset`, 2=`textureGatherOffsets` |
| 6:5 | Texture component (0..3) |
| 31:7 | Must be zero |

Parameter words carry coordinates 0..2, layer, reference, LOD/bias and the
existing captured tuples. For mode 1, word 13 nibbles 0/1 are the shared
`ivec2` offset applied by tap 0. For mode 2, the four tap offsets occupy word
13 nibbles 0..3 (taps 0/1) and word 14 nibbles 0..3 (taps 2/3), each as signed
4-bit `x,y`. Each mode requires zero in the remaining offset bits. Mode 0
requires both offset words to be zero.

Gather selects the image view's base level and applies texture swizzle to
the selected component from each texel. Shadow gather returns the per-tap
depth comparisons. [GLSL ES 3.20 §8.9.4](https://registry.khronos.org/OpenGL/specs/es/3.2/GLSL_ES_Specification_3.20.html#texture-gather-functions)

Cube and cube-array coordinates use seamless face projection. The driver
admits function 28 with texture permission or a checked stage map, defined
operands and all eight parameter pairs captured. The vector form requires an
unmasked instruction. GTO1 advertises gather 28 and multisample fetch 29
through mask `0x3000007c`.

## Original Mesa graphics shaders

The checked graphics emitters lower Mesa's TG4 into four native tap results.
They encode the selected texture component separately from the output tap.
The runtime offset uses two signed four-bit fields, with the supported range
of −8 to 7. Four independent offsets must be in-range constants. Texture
view declarations identify the target, and the stage map binds the original
API unit to the protected descriptor. Checked GS, TCS and TES validators
reject reserved gather control fields.

The original ESSL 3.20 fixture uses plain gather on isolines, a runtime
offset on triangles and four signed offsets on quads. All five graphics
stages gather from the selected API unit 95. Each selected texture has
distinct texels in a 4×4 read-only view. The original Mesa compiler and
protected DRM/Sv32 preflight run under ASan and UBSan. The replay oracle
checks the four native tap instructions in each immutable program and the
sample words in all four color attachments. Its Sv32 walker checks the exact
eight-byte buffer with an empty sampler record and all sixteen gather texels.
The walker accepted the original protected command and RX program bytes from
the 2D, buffer and gather preflights. See the shared five-stage replay
below for device results. Public GLES exposure remains pending.

The ordinary GJP5 Gallium PATCHES path passed original Mesa DRM and Sv32
preflight for plain gather, a dynamic offset, and four constant offsets.
The independent walk checked the original 4×4 RGBA8 texels, repeat sampler
state, ordered native taps and each stage's exact read-only allocation after
Gallium unbound the views. With the assertion-enabled dual-CU GJP5 model
at `ba71bf952`, the original ordinary isoline, triangle and quad draws
retired in 84,980, 95,656 and 129,384 service cycles, respectively. The
oracle verified all four multisampled color attachments, allocation guards
and acknowledged retirement.

## Shared five-stage gather and multisample replay

Both fixtures use the original Mesa source at `4a2a39505` and the
assertion-enabled dual-CU GSS6/GJP6 model at `b2413f8b5`. The gather replay
verified plain gather on isolines, a runtime offset on triangles and four
constant offsets on quads. All three records matched the native taps,
sample words in four multisampled attachments and allocation guards.
Device retirement and context cleanup passed.

The multisample replay verified 2× 2D fetch and size on isolines, 2×
2D-array fetch and size on triangles, and 4× 2D-array fetch and size on
quads. The oracle checked the original read-only sample views and sample
words, four multisampled attachments, allocation guards, retirement and
acknowledged context cleanup.

| Tessellation domain | Gather service cycles | Multisample service cycles |
| --- | ---: | ---: |
| Isoline | 117,190 | 107,772 |
| Triangle | 124,090 | 115,352 |
| Quad | 157,172 | 148,876 |

Reuse the assertion-enabled dual-CU GSS6/GJP6 executor and RTL from the
[shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw).
Each option replays isoline, triangle and quad using the original five
linked graphics stages.

```sh
for mode in gather multisample; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --"$mode"-textures --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" \
    --producer-memory-mib 6144 --timeout 10800
done
```

## Checked cube-array and stencil views

Cube-array descriptors store the number of cubes and the pitch of one face.
The wire format bounds the face index to 16 bits, allowing up to 10,922 cubes
subject to the configured device limit.
Sanitized tests checked two cubes with both mip levels, a last face truncated
by one byte, overlap with the second cube of the preceding mip and the
maximum layer count. The checked stage snapshot preserved the face pitches
and the read-only backing at API unit 95.

Checked 2D and 2D-array `STENCIL_INDEX8` views use one byte per texel and
unsigned integer sampling with nearest filtering. Sanitized validation checked
the exact byte extent, rejected shadow comparison, and confirmed read-only,
non-executable backing for a two-layer stage binding.

The native texture engine admitted checked cube-array gathers, explicit LOD
and an implicit LOD driven only by a Z derivative. It returned the same cube
count from both mips without reading texel data for the size queries.

Original ESSL used two cube faces from different array layers on isolines and
quads and unsigned stencil fetches on triangles. The linked stages emitted
cube-array gather, explicit and implicit sampling, stencil fetch and layer
count queries. All three domains passed sanitized DRM and Sv32 preflight
with the selected API unit 95. The original Mesa series at `4368d497a`
also passed on the assertion-enabled dual-CU GSS6/GJP6 model at
`56286b415`. Isoline, triangle and quad retired in 118,006, 112,836 and
157,886 service cycles in that order. The checks matched the original
read-only input views, four multisampled color attachments, allocation
guards and acknowledged retirement and cleanup.

Use the [shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw).

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --layered-textures \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --producer-memory-mib 6144 --timeout 10800
```

The checked Gallium draw path accepts sampler-only RGBA8 cube arrays and
STENCIL_INDEX8 2D or 2D-array views. It retains the selected mip and layer
ranges from the original allocation. Cube-array boundaries count groups of
six faces, and each selected mip uses its own row and face pitch.

Original ordinary Gallium draws passed sanitized preflight for the cube
array on isolines and quads and for the stencil array on triangles. The
independent Sv32 walk checked both mips, a two-cube view starting at face 6,
and two stencil layers starting at layer 1. It matched the exact read-only
texel ranges, original code and bound sampler state after Gallium released
the views. The producer rejected a partial cube and an out-of-range mip.
Twelve ordinary multisample, sampler-array, buffer and untextured
preflights also passed. On the dual-CU GJP5 model at `ba71bf952`, the
cube-array isoline, stencil-array triangle and cube-array quad replays
retired in 86,068, 84,674 and 130,540 service cycles, respectively. All
three passed the attachment, guard and retirement checks.

### Cube-array face attachments

Gallium uses the original cube-array storage for a color or depth attachment
that selects one face and mip. The framebuffer view uses the selected face's
offset and the mip's row pitch. Sampling retains the typed cube-array view
and uses its own face pitch at each mip.

The sanitized Linux preflight verified the protected attachment and the
two-mip texture view. The resource fixture also checked D24S8 attachment
layout, signed integer sampler layout, and rejection of incomplete or
oversized cube counts.

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` ran the
two original ESSL 3.20 draws in one protected context. The first draw
wrote the −Y face of the second cube at mip 1. The replay checked the
neighboring faces, the base mip and row padding. The second draw sampled
the same GEM through a read-only Sv32 view and combined the rendered face,
the corresponding face of the first cube, a base-mip texel and the cube
count. All sixteen RGBA32F pixels matched `(1, 123/255, 147/255, 0.5)`.
Both GNY2 completions, allocation guards and observed cleanup passed.
Default public GLES cube-array qualification remains pending. The
non-array cube target does replay through default GLES 3.1: `textureLod`
with direction `(x*0.5, 0.25, 1)` selects the +Z face for the first two
pixels and the +X face for the last two, with all six face uploads
verified in the original allocation, plus API readback and cleanup. Cube
arrays also replay through default GLES 3.1 after the pinned Mesa patch
exposes `GL_OES_texture_cube_map_array` for the OpenGPU ES 3.1 profile
without enabling geometry shaders: `textureLod` layer selection over
four uploaded cube layers is verified in the original allocation.

Build the sanitized Mesa producer and run the protected submission preflight
with the matching observed graphics discovery packet.

```sh
python3 -B scripts/test_gallium_resource_shapes.py
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$OUT/geometry"
"$OUT/geometry/native-five-geometry" --sample-rendered-cube-array \
  userspace/tests/native_sample_essl "$PROFILE"
```

Set `BRIDGE` to the Docker argv JSON that runs
`native-five-geometry --sample-rendered-cube-array userspace/tests/native_sample_essl {ipc}/profile.bin {ipc}`.
Use the shared assertion-enabled GSS6/GJP6 executor.
[Shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

```sh
python3 -B scripts/native_sample_owner_controller.py --gallium-rendered-cube-array \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 1800
```

## Checked multisample textures

The checked compiler lowers original `texelFetch` on 2D multisample and
multisample-array textures to `tex.fetchms` or `vtex.fetchms` with the explicit
sample in tuple word 6. The array layer is carried separately. `textureSize`
returns width, height and, for an array, the number of layers.
[GLSL ES 3.20 texture functions](https://registry.khronos.org/OpenGL/specs/es/3.2/GLSL_ES_Specification_3.20.html#texture-functions)

The private joint view describes a single level with two or four sample
planes. The protected owner validates row, sample and layer pitches against
the exact retained byte range. The native fetch checks that its opcode
matches the bound target and validates layer and sample before issuing a
texel read. The size operation reads only metadata.

Original Mesa five-stage programs passed sanitized DRM and Sv32 preflight
on all three geometry domains. The directed RTL tests fetched all four sample
planes, distinguished two layers, checked scalar and vector operands and
rejected out-of-range indices and opcode/target mismatches. The shared
five-stage replay above verifies these fetch and size operations on the
dual-CU model. Public API qualification remains pending.

On the verified GJP5 Gallium draw path, RGBA8 multisample sampler views
retain the original allocation, sample count and selected layer range.
Each layer has two or four sample planes. A view rebases its first layer
and ends at the last visible texel of the last sample plane. Sample and
storage counts must match. The path accepts 2D and 2D-array sampler-only
allocations.

The ordinary original Mesa `draw_vbo` fixtures passed sanitized protected
preflight in all three domains across the five linked graphics stages.
The independent Sv32 checks walked the exact 3×2 read-only views with 2×
and 4× samples, including an array view starting at the second layer of its
backing. They checked every retained sample word, padding, and the original
RX fetch and size operations after Gallium released the views. Invalid layer
ends and mismatched storage counts were rejected. The nine ordinary
array-sampler, buffer and untextured preflights still passed. The ordinary
isoline, triangle and quad draws retired in 75,664, 86,986 and 121,190 service
cycles, respectively, on the assertion-enabled dual-CU GJP5 model at
`ba71bf952`. The independent oracle verified the four multisampled color
attachments, allocation guards and acknowledged retirement for each draw.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-gather-textures --sanitize --build "$JOINT_OUT"
mkdir "$JOINT_OUT/session"
"$JOINT_OUT/native-five-geometry" "$JOINT_OUT/sources" --cpu-preflight "$JOINT_OUT/session" --gather-textures
python3 -B scripts/qualify_native_joint_geometry_live.py --gather-textures \
  --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
for domain in 0 1 2; do
  mkdir "$JOINT_OUT/draw-$domain"
  "$JOINT_OUT/native-five-geometry" "$JOINT_OUT/sources" \
    --cpu-preflight "$JOINT_OUT/draw-$domain" "--ordinary-gather-textures-$domain"
done
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --ordinary-gather-textures "$domain" \
    --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
done
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-layered-textures --sanitize --build "$LAYERED_OUT"
mkdir "$LAYERED_OUT/session"
"$LAYERED_OUT/native-five-geometry" "$LAYERED_OUT/sources" --cpu-preflight "$LAYERED_OUT/session" --layered-textures
python3 -B scripts/qualify_native_joint_geometry_live.py --layered-textures \
  --executor-build "$GJP5_LAYERED_EXECUTOR_BUILD" --dut-dir "$GJP5_LAYERED_DUT" --timeout 14400
for domain in 0 1 2; do
  mkdir "$LAYERED_OUT/draw-$domain"
  "$LAYERED_OUT/native-five-geometry" "$LAYERED_OUT/sources" \
    --cpu-preflight "$LAYERED_OUT/draw-$domain" "--ordinary-layered-textures-$domain"
done
for domain in isoline triangle; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --ordinary-layered-textures "$domain" \
    --executor-build "$GJP5_LAYERED_EXECUTOR_BUILD" --dut-dir "$GJP5_LAYERED_DUT" --timeout 14400
done
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-multisample-textures --sanitize --build "$MS_OUT"
mkdir "$MS_OUT/session"
"$MS_OUT/native-five-geometry" "$MS_OUT/sources" --cpu-preflight "$MS_OUT/session" --multisample-textures
python3 -B scripts/qualify_native_joint_geometry_live.py --multisample-textures \
  --executor-build "$GJP5_MS_EXECUTOR_BUILD" --dut-dir "$GJP5_MS_DUT" --timeout 14400
for domain in 0 1 2; do
  mkdir "$MS_OUT/draw-$domain"
  "$MS_OUT/native-five-geometry" "$MS_OUT/sources" \
    --cpu-preflight "$MS_OUT/draw-$domain" "--ordinary-multisample-textures-$domain"
done
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --ordinary-multisample-textures quad \
  --executor-build "$GJP5_MS_EXECUTOR_BUILD" --dut-dir "$GJP5_MS_DUT" --timeout 14400
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_private_snapshot.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "checked cube arrays"'
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "checked multisample array"' \
  'testOnly opengpu.graphics.TextureSampleExecuteUnitSpec -- -z "fetch explicit multisample texels"'
```

## Ordinary fragment special textures

Ordinary fragment draws use the existing GXR1 slots and capture buffer,
cube-array and multisample-array views through the same protected binding
validation as the five-stage draw. The compiler retains the multisample
target so that a single-sample view of the same Gallium target fails
admission. Buffer texel offsets, cube layers and multisample planes retain
their original GEM ranges.

The sanitized Linux Mesa/Gallium preflight linked an original ESSL 3.20
fragment shader that used a buffer fetch, cube-array LOD lookup,
multisample-array fetch and unsigned stencil-array gather with an offset
in one 4×4 draw. The independent Sv32 walk matched the four selected
texels, view extents, read-only aliases and original code. Dynamic sampler
arrays, mip attachments and the ordinary format cases passed regression
preflight on the same profile. The assertion-enabled dual-CU GSS6/GJP6
model at `56286b415` replayed the same linked draw. The independent oracle
matched all 4×4 RGBA32F output pixels, allocation guards, device retirement
and context cleanup. Public GLES qualification remains pending.
[EXT_texture_buffer](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_texture_buffer.txt) · [OES multisample texture arrays](https://registry.khronos.org/OpenGL/extensions/OES/OES_texture_storage_multisample_2d_array.txt) · [OES_texture_stencil8](https://registry.khronos.org/OpenGL/extensions/OES/OES_texture_stencil8.txt)

### Combined texture replay

One original Gallium 4×4 draw links ESSL 3.20 vertex and fragment shaders. Both
sample the same original 65,536-texel RGB32F buffer view, which starts four
bytes before a page boundary. The vertex shader fetches the green component
of the last texel and passes it through a flat varying. The fragment shader
combines that varying with its red samples from the first and last texels.
It also samples the last face of a 252-face cube-array allocation and all
four samples in the last layer of a 256-layer multisample allocation. The
view bases exclude the first cube and first multisample layer. A uniform
selects stencil array element `[1][0]` from a sparse nested array. Its gather
uses a signed runtime offset, so one column reads the unsigned border and
the other three read distinct texels.

The Linux ASan/UBSan Gallium preflight rejected a buffer view past its
original GEM. The protected input oracle checked the original programs,
independent stage roots and read-only mappings to the same buffer.
The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` matched all
16 RGBA32F pixels and allocation guards. GNY2 retirement and observed
context cleanup passed. The final capability-gated producer captured
byte-identical execution inputs.

Gallium also reports cube arrays to default desktop OpenGL when the
ordinary fragment path and the checked joint texture path are discovered.
In one public 4×1 draw, the default context samples the final face of a
252-face cube array, reads the last sample of an interleaved 4× array,
and gathers across a border with a constant offset. The sanitized public
preflight queried the cube, array and gather limits and rejected 258 cube
faces. On the assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937`,
the oracle matched the original read-only views and all four RGBA8 pixels
`(179, 94, 255, 128)`. Allocation guards, GNY2 retirement,
`glReadPixels` and observed context cleanup passed. Default public GLES
qualification remains pending.

Build both producers once in the pinned Mesa environment. Use a profile with
the shared model's observed GTX1 and GTO1 records, including sampler arrays
and interleaved multisample support.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$OUT/gallium"
python3 -B scripts/test_native_five.py --public-gl-vertex-producer --sanitize --build "$OUT/public"
"$OUT/gallium/native-five-geometry" --sample-special-textures-preflight \
  userspace/tests/native_sample_essl "$PROFILE"
"$OUT/public/native-gl-vertex" --gl-combined-textures "$PROFILE"
```

Reuse one qualified GSS6/GJP6 model for both device draws. Configure the
Gallium producer to run
`native-five-geometry --sample-special-textures-live SHADERS {ipc}/profile.bin {ipc}`
and the public producer to run
`native-gl-vertex --gl-combined-textures {ipc}/profile.bin {ipc}`.
Set `SHADERS` to the original `userspace/tests/native_sample_essl` directory.
Use the matching container name with each bridge.
[Shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

```sh
python3 -B scripts/native_sample_owner_controller.py "$MODE" \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 5400
```

Use `MODE=--gallium-special-textures` or `MODE=--public-gl-combined-textures`
according to the bridge.

### Public GLES 3.1 buffer, multisample, and gather textures

The default GLES 3.1 context binds a 65,536-texel RGB32F range at byte
offset 4092 through `glTexBufferRangeOES`. Both ESSL 3.10 stages read
the original allocation through separate GXR1 roots. The vertex stage
supplies the last texel's green component, and the fragment stage adds
red from alternating endpoints. The same fragment program reads sample
three from the second layer of a four-sample array and gathers across
a normalized border with a constant signed offset.

The Linux ASan/UBSan preflight used graphics and compute observations from
the shared model. Mesa reported the buffer texture ceiling of 2²⁷ texels
and four-byte range alignment. It rejected an unaligned range and a range
past the allocation. The original program and all four stage bindings
passed protected admission.

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` checked both
original programs, the independent sampler roots and all three original
read-only views. It returned RGBA8 pixels with alternating red values 64
and 128 and constant green, blue and alpha values of 94, 255 and 128.
`glReadPixels`, allocation guards, GNY2 retirement and observed context
cleanup matched.

Use the qualified GSS6/GJP6 model and pinned Mesa compiler image.
[Shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-textures --compiler-image "$MESA_IMAGE" --timeout 5400
```

Use `--public-gles31-textures-preflight` for the host submission check.
Public cube arrays, dynamically indexed sampler arrays and runtime gather
offsets remain pending. The cube-array extension requires public geometry
shader support. [Khronos OES_texture_cube_map_array](https://registry.khronos.org/OpenGL/extensions/OES/OES_texture_cube_map_array.txt)

### Plain gather snapshot reuse

Plain component-zero gather shares its control word with an implicit
normalized sample. The lane-stream regression warms the RGBA8 sample
snapshot, checks that gather returns the neighboring tap, and confirms
that a following normalized sample still reuses the snapshot.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.NativeTextureLaneStreamSpec -- -z "plain gather taps"'
```

## Rendered multisample arrays

The GTO1 interleaved multisample capability requires scalar and vector
multisample texel fetch. A multisample level with zero sample pitch stores
the samples consecutively within each pixel. A positive sample pitch
describes separate sample planes. Both layouts can be bound in one draw.
The driver admits interleaved levels when the device reports the capability.
Gallium captures the original attachment range and row and layer strides
for the subsequent read-only view.

Sanitized Linux preflight submitted ESSL 3.20 draws into a nonzero layer
of a 2× and a 4× RGBA8 attachment. Each following draw submitted an
original shader that fetched from the same GEM through a view starting at
layer one. The shader also fetched from a separate 2× texture with planar
samples in the same draw. The tests checked the selected render layer and
both read-only ranges, including the last texel in each view. Directed RTL
tests verified scalar and vector fetches from both layouts on the vertex
and fragment paths. The assertion-enabled dual-CU GSS6/GJP6 model at
`b2413f8b5` completed the 2× and 4× two-draw replays. The independent
oracle verified the rendered layer, interleaved and planar reads in the
same second draw, allocation guards, retirement and mapping cleanup.
Pinned Mesa 22.3.6 reported `GL_ARB_texture_multisample` in its default
desktop OpenGL context using discovery from the dual-CU GSS6/GJP6
executor at `84b1bf937`. The sanitized host preflight allocated 2× and
4× RGBA8 2D and array textures, attached array layer one, and verified
framebuffer completeness and the reported sample count.

The same executor completed a 4×1 draw from the default desktop context.
The original GLSL shader fetched from a 2× 2D image and two layers of
a 4× array. The fixture initialized distinct samples in the original
allocations before submit. The oracle matched the four sample lookups,
the original read-only views, all four RGBA8 pixels `(21, 10, 94, 70)`,
guards and GNY2 retirement. OpenGL readback and context cleanup passed.
Default GLES now also fetches `sampler2DMS` samples in a 4×1 draw: storage
through `glTexStorage2DMultisample`, per-pixel sample selection over texels
seeded in the original allocation, with pixels, API readback, retirement
and cleanup verified on the shared dual-CU model. The rendered-array GLES
sequence remains pending.

Build the [public Mesa producer](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes)
and use a profile combining the shared executor's sample discovery
with its observed GTX1 and GTO1 records.

```sh
"$OUT/producer/native-gl-vertex" --gl-multisample-texture-storage "$PROFILE"
"$OUT/producer/native-gl-vertex" --gl-multisample-texture-fetch "$PROFILE"
```

For device replay, configure `BRIDGE` to launch
`native-gl-vertex --gl-multisample-texture-fetch {ipc}/profile.bin {ipc}`.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-multisample-texture-fetch \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 1800
```

Build the sanitized producer as above. Add bit 9 to GTO1 word 14 in the
modeled `float-depth.bin` profile, keeping the other fields intact.
[Modeled profile reproduction](SAMPLE_RATE_SHADING.md#public-opengl-floating-point-depth-attachments)

```sh
python3 -B - "$OUT/float-depth.bin" "$OUT/interleaved-msaa.bin" <<'PY'
from pathlib import Path
from struct import pack_into, unpack_from
import sys

profile = bytearray(Path(sys.argv[1]).read_bytes())
assert profile[-104:-96] == b'OGGTO001'
features = len(profile) - 8
pack_into('<I', profile, features, unpack_from('<I', profile, features)[0] | (1 << 9))
Path(sys.argv[2]).write_bytes(profile)
PY
"$OUT/geometry/native-five-geometry" --sample-rendered-msaa-preflight \
  userspace/tests/native_sample_essl "$OUT/interleaved-msaa.bin"
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TextureImageAddressUnitSpec -- -z multisample' \
  'testOnly opengpu.graphics.TextureSampleExecuteUnitSpec -- -z "fetch explicit multisample"'
```

Use one shared GSS6/GJP6 build with the interleaved multisample capability
for the two device replays. Set `SAMPLES` to `2` or `4` and set `BRIDGE` to
launch `native-five-geometry --sample-rendered-msaa-live userspace/tests/native_sample_essl {ipc}/profile.bin {ipc} "$SAMPLES"`
with the same sample count.
[Shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

```sh
python3 -B scripts/native_sample_owner_controller.py --gallium-rendered-msaa --samples "$SAMPLES" \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

## Packed depth and stencil texture views

The packed formats keep the original four-byte D24S8 and eight-byte
D32FS8 texels. The stencil view decodes only the unsigned byte at bit 24
or bit 32. Depth and stencil views can reference the same allocation and
layer range in one protected draw. The driver admits the new formats
after GTO1 advertises packed stencil and both format IDs. The earlier
93-entry GTF1 catalog still admits its existing compressed formats.

The original ESSL program passed sanitized Gallium submission with
each depth view and its stencil alias bound together. An independent
Sv32 walk verified both pairs' original read-only GEM ranges, mip data
and program bytes. The focused typed fetch test checked the stencil
byte independently of the depth bits and padding, including texels
that cross cache lines.

The assertion-enabled dual-CU GSS6/GJP6 model at `b2413f8b5` also ran the
original Gallium draw from `4cbdb943b`. The independent oracle matched
both depth results and both stencil results in the same RGBA8 target,
the original read-only ranges, and the device retirement and mapping
cleanup. Public exposure through `OES_texture_stencil8` requires
OpenGL ES 3.1 and remains pending.
[Khronos extension specification](https://registry.khronos.org/OpenGL/extensions/OES/OES_texture_stencil8.txt)

Build the sanitized producer as above. In the modeled `float-depth.bin`
profile, set GTO1 word 13 to 95 and set bit 10 in word 14. Keep the
observed GTO1 in device replays.

```sh
python3 -B - "$OUT/float-depth.bin" "$OUT/packed-stencil.bin" <<'PY'
from pathlib import Path
from struct import pack_into, unpack_from
import sys

profile = bytearray(Path(sys.argv[1]).read_bytes())
assert profile[-104:-96] == b'OGGTO001'
count = len(profile) - 12
features = unpack_from('<I', profile, count + 4)[0]
pack_into('<2I', profile, count, 95, features | (1 << 10))
Path(sys.argv[2]).write_bytes(profile)
PY
"$OUT/geometry/native-five-geometry" --sample-packed-stencil-preflight \
  userspace/tests/native_sample_essl "$OUT/packed-stencil.bin"
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TextureImageFetchUnitSpec -- -z "standalone and packed stencil"'
```

For the shared-device replay set `BRIDGE` to launch
`native-five-geometry --sample-packed-stencil-live userspace/tests/native_sample_essl {ipc}/profile.bin {ipc}`.
[Shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

```sh
python3 -B scripts/native_sample_owner_controller.py --gallium-packed-stencil \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

## Ordinary shadow sampling and gather

The checked Gallium draw accepts sampler-only `Z16_UNORM` views for 2D,
2D-array and cube-array shadow sampling and gather. Linked NIR identifies the shadow
sampler slots, and the captured GXS1 record carries the bound comparison
function. The original 16-bit depth allocation is retained through draw
retirement. Array and cube-array views preserve the selected layer range
and its exact final texel.

The ordinary 2D draw can also compare a mip written into the same D16
allocation. [Rendered D16 texture comparison](SAMPLE_RATE_SHADING.md#rendered-d16-texture-comparison)

Original Mesa shaders passed sanitized ordinary `draw_vbo`, DRM and Sv32
preflight in all three domains. The independent walk checked the original
RX programs in all five stages, the shadow flag, the depth comparison state,
and the retained read-only depth texels after Gallium unbound the views.
The fixtures cover a runtime offset on 2D, four independent offsets on a
2D array and an unshifted footprint on a cube array. Their filtered comparisons
use the same retained views. The original `texture` and 2D `textureLod`
lowering captures the reference from the coordinate operand or the separate
cube-array operand and uses the existing texture sample instruction.

The Verilator mip-level sampler suite passed 5,864 queries covering all three modes, including
comparison gathers and seamless cube-array taps. The checked native sampler
filtered the four central comparisons to exactly 0.5 in the second depth
layer, returned four ordered gather comparisons, and queried size without
reading texels. An invalidated sampler with comparison disabled caused both
sample and gather to fault before a texel read.

The gather-only quad fixture passed on the assertion-enabled dual-CU GJP5
Verilator host at RTL revision `786461d701`. The original Mesa draw retired
in 134,926 service cycles with four independently checked multisample
attachments. The combined filtered comparison and gather draws passed in all
three domains on the same host profile at `ba71bf952` and again after rebasing
at `0f9ea2457`. Isoline, triangle and quad retired in 97,764, 104,292 and
145,500 service cycles, respectively, on both revisions.
The independent oracle checked the original bindings, all four multisample
attachments, allocation guards and acknowledged retirement. Public GLES
qualification remains pending.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-shadow-gather-textures --sanitize --build "$SHADOW_OUT"
for domain in 0 1 2; do
  mkdir "$SHADOW_OUT/draw-$domain"
  "$SHADOW_OUT/native-five-geometry" "$SHADOW_OUT/sources" \
    --cpu-preflight "$SHADOW_OUT/draw-$domain" "--ordinary-shadow-gather-textures-$domain"
done
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --ordinary-shadow-gather-textures "$domain" \
    --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
done
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TextureImageLevelSampleUnitSpec -- -z "gather in textureGather"' \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "checked depth comparison binding"'
```

## Default OpenGL texture gather

Linux reports graphics gather when GTO1 discovery verifies the operation
and the protected joint path supports checked textures. Gallium also
requires the ordinary fragment texture path before reporting four gather
components and an offset range of −8 to 7 to Mesa.

The pinned Mesa 22.3.6 producer exposed `GL_ARB_texture_gather` on the
default desktop OpenGL 2.1 context and submitted an original GLSL 1.20
draw with plain gather and a constant offset. The Linux ASan/UBSan
preflight verified the original 2×2 RGBA8 texture and the public offset
queries.

The assertion-enabled dual-CU GSS6/GJP6 executor built from `84b1bf937`
replayed the same 4×1 draw. The protected program contained four native
tap instructions for each gather and read the original texture through
a read-only Sv32 view. All four RGBA8 pixels and the API readback matched
`(128, 224, 64, 64)`. Allocation guards, GNY2 retirement and observed
context cleanup also passed.

With the same discovery data, default GLES reported ES 3.0 and ESSL 3.00.
The combined GLES 3.1 profile now exposes `GL_EXT_gpu_shader5`; the public
`--gles31-runtime-gather` preflight compiles an ESSL 3.10 shader with a
non-constant `textureGatherOffset` and four independent
`textureGatherOffsets`, binds the original two-by-two integer view and
submits one draw. The public live replay passes on the same model: the runtime
offset and four independent offsets produced `(40,46,40,26)` at all four
pixels with API readback, device retirement and context cleanup.

Build the [pinned Mesa producer](MOBILE_GPU_RESOURCE_LIMITS.md#public-gles-vertex-attributes).
Use the profile from the shared executor's GTX1 and GTO1 probes for
`PROFILE`. Set `BRIDGE` to the Docker argv JSON that runs
`native-gl-vertex --gl-texture-gather {ipc}/profile.bin {ipc}` and mounts
the active IPC directory. Use the shared GSS6/GJP6 executor built with
`prepare_joint_geometry_verilator.py --joint-sample-inputs`.

```sh
"$OUT/producer/native-gl-vertex" --gl-texture-gather "$PROFILE"
python3 -B scripts/test_compute_feature_query.py
python3 -B scripts/test_gallium_resource_shapes.py
python3 -B scripts/native_sample_owner_controller.py --public-gl-texture-gather \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 1800
```

## Checked compute gather

Compute gather uses the checked texture namespace when GCR1 advertises
that namespace and GTO1 advertises gather and all parameter pairs. The
linked Mesa lowering uses the existing gather parameter format and the
original sampler-array bounds. Gallium retains the original image and
sampler state beside buffer textures in the same compute submission. The
kernel validates the image levels against their read-only bindings.

The sanitized Linux preflight linked an original ESSL 3.20 compute shader
that selects a `usampler2D` from an array with an SSBO index, gathers with
an SSBO offset and fetches a texel from a separate `usamplerBuffer`. The
protected compute snapshot contained both image GEMs, the buffer GEM and
the three native operations. The preflight also checked rejection of a
buffer view bound to a gather slot and of gather creation on a device
without the observed gather capability.

The same dual-CU GSS6/GJP6 model at `b2413f8b5` executed the protected
launch in 8,611 service cycles through retirement. Four invocations
returned the expected SSBO words from the second original image, the
runtime gather offset and the independent buffer view. The oracle
matched the original program, the isolated Sv32 views, all allocation
guards, the actual IRQ and context cleanup.

A compute buffer texture can select a range of an original GEM larger
than the 4 MiB texture address window. Gallium binds the original GEM at
the view's byte offset and rebases the protected view to that binding.
The page-rounded mapping must fit the address window. On the same
dual-CU model, the plain gather fixture used a 32-byte view starting
4,198,396 bytes into the original GEM. The independent oracle verified
both mapped pages, four output words, guards, retirement and cleanup
in 8,613 service cycles.

Version 3 of the checked compute texture request carries optional border
colors. The driver preserves the existing GPU command version and derives
the protected two-line sampler record from the copied color. The same
dispatch can bind a sampler without a border and a buffer texture. Linux
rejects a border color attached to the buffer view. With a runtime offset
that selects the integer border, the original Mesa shader matched all four
output words, physical guards, IRQ retirement and context cleanup in
7,013 service cycles on the same model. The default GLES 3.1 public compute
path also replays an integer border gather: the producer binds the gather
texture with clamp-to-border wrapping and border color `{77, 88, 99, 111}`,
and a `(2, 2)` offset selects the border texel for all four taps. The shared
model retired the dispatch in 12,399 service cycles with API readback,
guards and cleanup verified.

Checked compute also accepts `sampler2DMS` and `sampler2DMSArray` when
GTO1 advertises the multisample fetch and all parameter pairs. The driver
validates the single level, sample and layer pitch, and the extent in the
original texture binding. Interleaved views require the corresponding
GTO1 feature. Multisample fetches read explicit sample indices and the
size queries read the selected view metadata.

The original Mesa ESSL 3.20 dispatch on the same `b2413f8b5` model ran a
2× planar array starting at layer one and a separate 4× planar 2D view
alongside the indexed integer gather with border color and buffer fetch.
All 28 SSBO words matched, including the sizes and results selected by
four distinct invocation indices. The protected image records, original
GEMs, guards, IRQ retirement and context cleanup passed in 16,175 service
cycles.

On the same model, a second original ESSL dispatch read a 2× interleaved
RGBA8 renderable array from layer one and a separate 4× planar RGBA8UI
texture. The fixture initialized each sample through its original Gallium
allocation. The same submission included the integer border gather,
buffer fetch and multisample size queries. The independent oracle matched
all 28 words, the typed pitches and original backing, allocation guards,
IRQ retirement and cleanup in 16,157 service cycles.

The same model also ran an original Gallium draw followed by an original
ESSL dispatch against the same RGBA8 array attachment, using one DUT reset
per sequence. The draw occupied 25,756 service cycles at 2× and 27,904 at
4×. Both compute dispatches occupied 11,333 service cycles. The oracle
checked all 32 output words, including the rendered samples, the untouched
layer and texture size. It also checked the original backing in both
protected VMs, allocation guards, IRQ retirement and both mapping cleanups.
Public GLES submissions for this render-to-compute sequence remain pending.
A direct public GLES 3.1 compute dispatch does fetch `sampler2DMSArray`
samples through the `GL_OES_texture_storage_multisample_2d_array` storage
extension: per-lane layer/sample selection over texels seeded in the
original allocation retired in 11,772 service cycles with guards and
cleanup verified.

A third original ESSL 3.20 dispatch exercised baseline `texture` and
`textureLod` on two faces in different layers of a cube-array view that
starts at the second cube. The explicit lookup selected mip 1. Dynamic
integer border gather and buffer fetch ran in the same dispatch. All 12
SSBO words matched. The protected sampler and both mip ranges, original
GEM, guards, IRQ retirement and cleanup passed in 15,496 service cycles
on the same dual-CU model.

The shared model also ran an original ESSL 3.20 dispatch that sampled depth
and stencil views of the same D24S8 array GEM. Both views started at layer
one. The four invocations selected two layers with distinct packed depth and
stencil values. The same dispatch ran indexed border gather and buffer fetch.
All twelve SSBO words, both read-only views of the original packed backing,
allocation guards, IRQ retirement and cleanup passed in 15,431 service cycles.

In the pinned Linux Mesa environment, run the original frontend and
protected submitter with the checked texture fixtures.

```sh
python3 -B scripts/test_gallium_texture_namespace.py --checked-texture-arrays --sanitize --build "$OUT/compute-gather"
python3 -B scripts/test_compute_feature_query.py
```

Replay on an existing shared GSS6/GJP6 build with Python 3.10 or later.
Multiple cases reuse one compiled Verilator executor and one sanitized
Mesa frontend build. Each case checks the original output and cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --case checked-gather --case checked-gather-border --case checked-gather-msaa \
  --case checked-gather-msaa-interleaved --case checked-gather-cube-array \
  --case checked-gather-stencil-array
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-compute-border
```

Run the two render-to-compute sequences against the same model.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --rendered-attachment 2 --rendered-attachment 4
```

## Directed hardware tests

The native execute-unit test covers both instruction forms, all three offset
modes, distinct texels, component swizzle and a sampler that clamps ordinary
lookups to level 1. It checks that gather reads level 0 and rejects invalid
offset padding before memory access. The complete opcode/parameter decode space
is covered separately
(`NATIVE_TEXTURE_OPERATION_DECODE`). The sampler-level cube, cube-array,
shadow and offset behavior is covered by `TextureImageLevelSampleUnitSpec`.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TextureSampleExecuteUnitSpec -- -z "return gathered taps"'
```
