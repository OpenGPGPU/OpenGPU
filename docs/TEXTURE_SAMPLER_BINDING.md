# GPU sampler state and image completeness

Status: native per-stage binding tables and typed component fetch are implemented.
The initial component qualification
records ten sampler and ten image controls at its frozen revision. The internal
[floating sampler](TEXTURE_FLOAT_SAMPLING.md) now consumes general sampling
admission; native floating instruction transport remains open.
Existing `tex.sample` and `vtex.sample` retain
all encodings and packed RGBA8 behavior. No new native capability is advertised.

`TextureSamplerBindingUnit` loads an immutable GXS1 sampler from GPU memory.
`TextureImageSamplerBindingUnit` composes it with the existing GXI1 image owner.
Sampler and image handles are independent. Both tables must identify the same
context, pass and generation. A parent snapshots their table descriptors and
pins publication and address-space leases through the held final completion.
Invalidate both owners when rebinding, including reuse of identical addresses
and identity. Identity alone does not provide memory protection.

The composed request contains image/sampler tables and handles, a full 32-bit
selected level, expected shader numeric type and caller tag. Internal
`selectBaseLevel` resolves the captured GXI1 base before floating LOD selection;
its unused explicit level must be zero. Internal `sampling` and `shadow` select
general sampling compatibility, with both clear for existing integer fetches.
The request has no caller
`requireMipChain` bit. The captured minification filter determines whether the
image owner validates the complete required mip set. For a nonmip filter, the
selected level and base level must both be valid; a second base-level admission
is needed when they differ. The successful result retains the selected view.
No texel read or shader write is performed by this admission component.

This implements sampler-dependent completeness and filter restrictions from
[GLES 3.0.6 sections 3.8.13 and 3.8.13.1](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf).
The [64-format image catalog](TEXTURE_IMAGE_FORMATS.md) uses authoritative GXI1
numeric types, including all ten ETC2/EAC formats.
Explicit component fetch uses nearest-only sampler state for integer and raw
FP32 storage and rejects comparison enable. All paths check the shader's
numeric type against the image. General nonshadow sampling supports linear and
mip filtering for normalized, sRGB, binary16 and binary32 colors. The same
sampler filters fixed-point and FP32 depth values when comparison is disabled.
GLES 3.0 nonshadow depth texture completeness uses nearest-only sampler state
at the API boundary.
[OpenGL 2.1 texturing](https://registry.khronos.org/OpenGL/specs/gl/glspec21.pdf)

Shadow sampling requires a depth format, floating shader kind and comparison
enabled. The sampler can filter the results of those comparisons. All five
depth and depth-stencil formats support sampling on admitted 2D, array, and
cube targets. The floating sampler performs filtering and LOD math.

The protected shader sampler test checks bilinear magnification and
trilinear mip sampling of D16, D24, and D24S8 against an independent image
oracle. It checks the swizzled result, selected levels, tap counts, and data
reads from retained storage.

Focused Verilator checks covered four FP32 color formats and both FP32 depth
formats with bilinear and mip-linear filtering. The sampler admission matrix
also checked that explicit fetch rejects linear FP32 sampler state.

```sh
sbt -batch -Dopengpu.productQualification=0 \
  'Test / testOnly opengpu.graphics.TextureImageSampleUnitSpec -- -z "filter ordinary fixed-depth textures"' \
  'Test / testOnly opengpu.graphics.TextureImageLevelSampleUnitSpec -- -z "filter FP32 colors and depth"' \
  'Test / testOnly opengpu.graphics.TextureImageSamplerBindingUnitSpec -- -z "admit general sampling comparison policy"'
```

## GXS1 memory layout

One record is 16 little-endian words (64 bytes). Table bases and exclusive limits
are 64-byte aligned; handles index whole records. The exclusive limit is 33 bits
and may equal 4 GiB. Full-width handle arithmetic is checked before narrowing.
Each field occupies a full word with canonical zero padding for narrow fields.
The generated C header and JSON schema map every RTL record field exactly once.

| Word | Contents |
|---:|---|
| 0 / 1 / 2 | Magic `0x47585301`, byte size 64, version 1 |
| 3 / 4 / 5 / 6 | Context, pass, generation, sampler handle |
| 7 | Minification: nearest=0, linear=1, nearest/mip-nearest=2, linear/mip-nearest=3, nearest/mip-linear=4, linear/mip-linear=5 |
| 8 | Magnification: nearest=0, linear=1 |
| 9 / 10 / 11 | S/T/R wrap: repeat=0, clamp-to-edge=1, mirrored-repeat=2, clamp-to-border=3 |
| 12 / 13 | Minimum and maximum LOD, raw FP32 |
| 14 | Comparison enabled |
| 15 | Comparison function: never, less, equal, lequal, greater, notequal, gequal, always (0..7) |

This is a resolved internal hardware layout, not GL enumeration values.
A GXS1 record carries no border color, so clamp-to-border samples the fixed
transparent-black texel: zero in every format, or a comparison against depth
zero, and issues no memory read. LOD fields preserve infinities, signed zero
and reversed clamp ranges. NaN is rejected by this internal contract. This
owner stores the values; it does not perform LOD clamping. [Texture
swizzle](TEXTURE_IMAGE_SWIZZLE.md) belongs to the captured image view and is
applied by typed-fetch consumers after decoding.

## GXS2 color layout

Magic `0x47585302` selects the 32-word (128-byte) record. Words 0-15 repeat
the GXS1 header and state, and a second uncached 64-byte line carries both
border-color variants. Handles still select a 64-byte slot, so a GXS2 record
uses its slot and the following one: valid GXS2 handles step by two and the
exclusive table limit must cover both lines. A record whose table ends after
the first line is rejected as an invalid view. The reader publishes
`readLines=2` for GXS2 and still caches one record per table handle, including
both border colors; the composed image/sampler port forwards both variants.

| Word | Contents |
|---:|---|
| 0 / 1 / 2 | Magic `0x47585302`, byte size 128, version 1 |
| 3-15 | Same identity, handle and sampler state as GXS1 |
| 16 / 17 / 18 / 19 | Float border R/G/B/A, raw FP32 |
| 20 / 21 / 22 / 23 | Integer border R/G/B/A, raw 32-bit |
| 24-31 | Reserved, zero |

Float border components serve float, normalized, sRGB, depth and compressed
formats. UNORM8, SNORM8, binary16 and FP32 use the corresponding encode and
decode operations. sRGB formats use the same nearest-byte threshold search
as stores and decode through the sRGB table, with linear alpha. Compressed
UNORM8 bases round-trip through eight bits. Fixed-point depth clamps to
`[0,1]` and signed compressed formats clamp to `[-1,1]`. The `RGB9_E5` border clamps each
RGB component to `[0,65408]` and keeps the precision of in-range FP32 values.
Integer border components clamp to each component's signed or unsigned width.
Absent components keep the `(0,0,0,1)` defaults. Comparison samplers compare
the converted first component. `docs/abi/texture-sampler-v2.json` and the
generated C header carry the complete field map.

The shared-exponent range follows the stored format's maximum mantissa and
exponent, and border color uses the floating-point clamping rule in §8.14.
[OpenGL ES 3.2 specification §§8.5.2 and 8.14](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf#page=216)

Twenty directed Verilator queries covered typed border color, filtering and
depth comparison. The `RGB9_E5` cases checked the upper bound, an in-range
non-quantized value, a positive subnormal, positive infinity, NaN and negative zero.
The depth comparison fixtures also checked a negative-zero border value.
The checked native sampler loaded both GXS2 lines and returned the clamped
RGB and default alpha without reading the original texel.

```sh
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TextureImageLevelSampleUnitSpec -- -z "sample configured clamp-to-border colors"' \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "execute checked border sampling"'
```

## Checked graphics submission

Version 2 of the private joint texture binding list carries optional raw
floating-point and integer border colors. The kernel copies the colors with
the sampler state and publishes them in a read-only GXS2 record. A stage that
uses a color record reserves 128 bytes per sampler slot. Handles still count
64-byte lines, so every handle is even and an ordinary GXS1 record occupies
the first line of its slot. Tables without color records use 64-byte slots.

The original Mesa five-stage programs passed sanitized DRM and Sv32 preflight
for nearest normalized sampling on isolines, unsigned sampling and gather
on triangles, and linear edge sampling on quads. The checked RTL exercised
both sampler lines, rejected a truncated record, and returned the four
ordered integer gather components and the half-weight normalized edge
sample. An outside nearest sample issued no texel read. Composed GJP5 replay
and public GLES qualification remain pending.
[OpenGL ES texture border clamp](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_texture_border_clamp.txt)

Ordinary Gallium PATCHES draws on a verified GJP5 screen also passed
sanitized original Mesa preflight in the three domains. Isolines bind a
sampler-only `RGB9_E5` allocation, triangles use RGBA8UI, and quads use
RGBA8. The independent Sv32 walk checked the exact four-byte texel, the
original program and both lines of each retained GXS2 record after Gallium
unbound the views. The shared-exponent case preserves the original
65536.0, negative zero and 0.37 border inputs for the sampler to convert.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-border-textures --sanitize --build "$BORDER_OUT"
mkdir "$BORDER_OUT/session"
"$BORDER_OUT/native-five-geometry" "$BORDER_OUT/sources" --cpu-preflight "$BORDER_OUT/session" --border-textures
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_submit.py
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "checked border sampling"'
python3 -B scripts/qualify_native_joint_geometry_live.py --border-textures \
  --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
for domain in 0 1 2; do
  mkdir "$BORDER_OUT/draw-$domain"
  "$BORDER_OUT/native-five-geometry" "$BORDER_OUT/sources" \
    --cpu-preflight "$BORDER_OUT/draw-$domain" "--ordinary-border-textures-$domain"
done
python3 -B scripts/qualify_native_joint_geometry_live.py --ordinary-border-textures isoline \
  --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
```

## Gather footprint

The mip-level sampler implements the three GLSL ES 3.2 gather forms:

- `textureGather` (mode 0) requires all four offsets to be zero. Its components
  are the four corners of the base LINEAR footprint in the order
  (i0j1, i1j1, i1j0, i0j0).
- `textureGatherOffset` (mode 1) uses `offsets[0]` as the single (u,v) offset;
  the remaining offsets must be zero. Components are the four corners of the
  shifted footprint in the same order.
- `textureGatherOffsets` (mode 2) applies `offsets[k]` to its own footprint and
  returns the i0j0 texel of that footprint as component k, in offsets order.

All modes use the base-level LINEAR miniﬁcation footprint, ignore filtering,
apply the texture swizzle before selecting the component, and substitute the
format-converted border color for taps outside a clamp-to-border image without
a memory read. Offsets are bounded to -8..7, their z component must be zero and
they never shift array layers. Depth comparison samplers compare each tap's
depth with the sampler reference and function and return 0 or 1 per component;
the component selector is ignored. Cube and cube-array targets implement
`textureGather` only (the offset forms do not exist for them): the face comes
from the unoffset direction, every tap applies the seamless edge remap and the
four corners are returned in the same order. Cube and cube-array shadow
samplers gather per-tap comparisons. 3D gather is not defined by GLSL ES 3.20.
The shader/ISA encoding, driver admission and API exposure remain separate
work.

## Ownership and fault behavior

The reader issues one uncached 64-byte transaction. Its one-entry cache key
includes the entire table descriptor and sampler handle, excluding the caller
tag. Explicit invalidation during an active request suppresses cache refill.
A read offered under backpressure remains stable through cancellation, is
accepted and drains before completion. Late cancel/invalidate cannot change an
already offered result. Reset follows the enclosing fabric's reset contract;
normal cancellation retains transaction ownership until all replies drain.

The composed port uses image/level tags 0..3 and sampler tag 4. Reserved replies
5..7 are backpressured and cannot retire sampler ID 4, including fault replies.
Tags remain
separate through the existing translation client; test translation uses walker
tag 8. A sampler error stops before image admission. An image or compatibility
error publishes no sampler or image payload. The outer result always retains
request identity, both handles, full selected level and caller tag, plus status,
fault source and a valid-address flag. A memory fault at address zero remains
valid. Earlier primary memory faults survive later cancellation.

Status reuses image-resource codes: success=0, invalid view=1, memory=3,
cancelled=4, incompatible format/type=6 and malformed encoding/identity=7.
Outer fault sources are none=0, sampler=1, image=2 and compatibility=3. Child
payloads are zero on failure. This component has no private SRAM and does not
claim native throughput, whole-GPU timing or complete GLES resource support.


## Component qualification

GXS2 adds a two-line record load with cache reuse, short-table rejection, three
malformed-record rejections and twelve configured border-color samples across
UNORM8, SNORM, FP32, sRGB, depth and integer formats. The initial ten
sampler/composition controls cover 324 filter/wrap combinations,
432 format/filter pairs, 19 malformed/semantic records, seven invalid table
ranges, 180 cancellation cuts and an additional stalled nonmip base read. Reserved-ID injections also prove
that unowned replies cannot consume a sampler lease. They
also check immutable completion, exact 4 GiB ends, address-zero primary faults,
Sv32 sampler/image/level permissions and healthy reuse. Ten existing image
controls pass in the preceding combined run; all their source and production
dependencies are byte exact in the final snapshot. Four ABI generators check
cleanly, the eight graphics C headers compile together, and CI selection passes.

Both standalone synthesis screens
pass full mapping and reported setup at 1000 ps, 25% I/O, TC/SLVT, standard ABC
and no retiming. Sampler admission has core/I/O slack +413.729/+479.412 ps and
6,188 mapped cells; composed image/sampler admission has +104.437/+424.024 ps
and 69,907 cells. Both final screens are fresh after the reserved-ID fix; every
production manifest entry and emitted RTL file remains byte exact. These are
component results. Native sampling, sustained rates and whole-GPU timing are
still unqualified. Development fixture failures remain in the linked record.
