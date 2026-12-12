# Native ETC2/EAC component fetch

Status: qualified native component fetch with 130 distinct targeted tests,
nine generated ABI checks, combined C11 headers and five standalone synthesis
setup/mapping screens. Full H4/H6/H0–H8 hardware completion remains open.
The functional record retains
source identity, the independent oracle and failed controls.

The image catalog assigns IDs54–63 to the ten core ETC2/EAC formats and ID64
to one-byte stencil-only storage. Existing IDs0–53 and GXI1/GXL1/GXR1/GXB1/GXQ1
record layouts remain stable. GTF1 now enumerates 93 formats with a seven-bit ID
field; its two 32-bit mask words cover IDs below 64 and the count-authoritative
feature governs the rest. GTX1's legacy sampler mask and instruction encodings
retain their meanings. The attachment catalog stays 36. IDs65–92 enumerate the
28 ASTC LDR formats as 16-byte blocked storage with footprint-carrying level
views; typed fetch and normalized nearest/linear sampling admit ASTC views and decode
blocks through the general decoder, including sRGB taps. Canonical descriptor padding still
rejects format values outside the advertised count.

| ID | Internal image format | Codec | Bytes per 4×4 block |
| --- | --- | --- | --- |
| 54 | RGB8_ETC2 | RGB | 8 |
| 55 | SRGB8_ETC2 | RGB | 8 |
| 56 | RGB8_PUNCHTHROUGH_ALPHA1_ETC2 | Punch-through | 8 |
| 57 | SRGB8_PUNCHTHROUGH_ALPHA1_ETC2 | Punch-through | 8 |
| 58 | RGBA8_ETC2_EAC | RGB + alpha | 16 |
| 59 | SRGB8_ALPHA8_ETC2_EAC | RGB + alpha | 16 |
| 60 | R11_EAC | Unsigned R | 8 |
| 61 | SIGNED_R11_EAC | Signed R | 8 |
| 62 | RG11_EAC | Unsigned RG | 16 |
| 63 | SIGNED_RG11_EAC | Signed RG | 16 |

Compressed bytes retain the specification's external order: the first byte is at
the lowest address and raw bits 7:0. An RGBA block stores alpha first and RGB
second; an RG block stores R first and G second. GXL1 owns block4x4=true and
blockBytes 8/16. Mip row pitches count compressed block columns; NPOT edge blocks
remain fully allocated, while coordinates beyond the declared extent are rejected.
GXI1 admits 2D, array and cube images and rejects 3D ETC2/EAC before child reads.

The block decoder receives an immutable block and local 2-bit X/Y coordinates.
It handles individual/differential/T/H/planar color modes, punch-through selectors,
EAC alpha, unsigned 11-bit and signed 11-bit channels. Extraction, products, sums
and clamping are registered separately; results remain held until consumed.
The image decoder normalizes the selected integer values to FP32, converts sRGB
RGB components before returning them and supplies missing-channel defaults.
Alpha uses 8-bit UNORM, EAC uses denominators 2047/1023. Signed base -128 is treated
as -127 as required by the specification. Multiplier zero means zero for alpha
and a 1/8 multiplier for EAC11. No decoded-block cache, new filtering mode or
sampling-throughput improvement is claimed.

The [independent test oracle](../src/test/resources/opengpu/texture/detex/UPSTREAM.json)
pins unmodified detex C sources and retains their permission notice. The adapter
canonicalizes signed base -128 to -127 before calling upstream, whose decoder
otherwise rejects that value. Expected FP32 values use host arithmetic on its
quantized outputs. Production RTL does not call or include the C decoder.

Initial comparisons exposed an ETC color sum truncated before saturation; the
adder now retains its carry. A later reconstruction-value fixture initially
packed repeated 3-bit EAC selectors in host byte order; its corrected input uses
compressed byte order. Both failures and subsequent controls are retained under
`.artifacts/mobile-etc2-eac-*`.

The format rules follow GLES 3.0.6 section 3.8.6 and Appendix C:
[official specification](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf).
General filtering/LOD, depth comparison, decoded-block caching, Mobile
throughput, compiler/driver admission and complete hardware qualification remain
separate outstanding requirements.

[Image-view component swizzle](TEXTURE_IMAGE_SWIZZLE.md) is now captured at
GXI1 admission and applied after compressed reconstruction by typed-fetch
consumers.


The composed address owner registers target/block coefficient preparation before
full-width multiplication. Its address pipeline grows from 4 to 5 cycles while
retaining one address/cycle; the original 3/4-cycle profiles remain available.
Image decode is serialized: 12 cycles for uncompressed storage and 18 cycles for
compressed storage after decoder admission, plus any held-result cycles.

## ASTC LDR enumeration

IDs65–92 are `COMPRESSED_RGBA_ASTC_WxH_KHR` and
`COMPRESSED_SRGB8_ALPHA8_ASTC_WxH_KHR` for the footprints 4x4, 5x4, 5x5, 6x5,
6x6, 8x5, 8x6, 8x8, 10x5, 10x6, 10x8, 10x10, 12x10 and 12x12. Each entry
records 16 bytes per block plus its width and height in the generated C header
and JSON. GXL level records now carry those two dimensions in words 28/29, and
the address unit computes row/column counts and in-block coordinates for all
14 footprints (directed across block boundaries and invalid footprints). The
Typed fetch and normalized nearest/linear sampling decode ASTC blocks through
the general owner, including per-tap sRGB conversion; the sampling path was
directed on 4x4, 4x4 sRGB and 12x12 void-extent blocks. The bounded decoders now cover all 2048 block modes, the void-extent constant
color, the weight-grid integer sequence and bilinear infill for all footprints and both
dual-plane weight grids,
the ten LDR endpoint modes with UNORM16 weight interpolation, dual-plane
component selection, sRGB half-step expansion and UNORM8 output, and a general
block decoder that chains these owners into per-texel output for single and
multi partition, dual-plane, sRGB and void-extent blocks (320 directed blocks,
209 fully decoded against an independent pipeline oracle), the per-texel
partition pattern for two to four partitions, the color-endpoint format selection
for one to four partitions, per-partition endpoint-value assembly, and the color-integer sequence
with its quantization-level search. API exposure and product qualification remain required.

The final controls include 176,144 independent block comparisons, 10,240 complete
compressed FP32 pixel comparisons and 8,190 exhaustive EAC reconstruction-value
checks. Native tests cover 2,320 compressed components per stage, all local block
coordinates, NPOT edges, cube faces/array layers, three mip levels, held results,
post-data cancellation, vector fault atomicity and 1/4/16/32-lane widths.
Actual-CU checks cover 284 stage draws; translated native checks cover 68 frames
and 204 submitted primitive draws across both payload modes, with legacy paths
retained. The 40-offset post-data scan observes 28 cancelled and 12 held results.

The synthesis record
retains the initial endpoint miss of -15.685 ps and its correction. At unchanged
standard 1000 ps, 25% I/O, TC/SLVT and no retiming, final core/I/O setup margins are
block +551.516/+647.030 ps, typed fetch +223.136/+416.631 ps, sampler admission
+205.927/+424.063 ps, shader endpoint +112.409/+384.441 ps and native wrapper
+116.537/+167.515 ps. The block result is carried by byte-identical emitted RTL;
the four composed screens are fresh after the address cut. The wrapper maps
199,144 cells. These screens do not qualify a whole-host clock or frame rate.

## Protected Gallium compressed resource views

The Linux driver checks the full 93-format GTF1 catalog after native descriptor
preflight. It exposes compressed sampling to a checked Gallium geometry
context through the existing driver-feature query. A two-CU GJP5 Verilator
model based on `ba71bf952` supplied both discovery records over AXI.

Gallium allocates ETC2/EAC and all fourteen linear and sRGB ASTC LDR footprints
in block-aligned rows and planes. Transfers expose the original compressed
bytes at mip and layer offsets. The checked snapshot retains each original
GEM and derives the ASTC block dimensions from the image format before
writing GXL1. ETC2/EAC use the existing packed 4×4 flag.

The bound-view fixture checks all 28 ASTC format IDs at NPOT edges, including
exact allocation ends, short rows and mismatched footprint metadata. The
Gallium fixture checks compressed mip layouts, partial edge transfers and
capability rejection. The ioctl fixture checks the ASTC feature gate, retained
read-only texels, exact GXL1 words and retirement. Four focused Scala suites
passed six ASTC and ETC2/EAC sampling or decoder tests.
The checked shader sampler returns exact sRGB values from both mips of NPOT
ASTC 5×4 and ETC2 RGB8 images. It rejects a mismatched footprint before
issuing a texel read and returns opaque magenta for a malformed block in a
valid view. A failed physical data read holds completion until the reply
arrives and retires with a fault. A subsequent valid request can sample again.

An original Mesa 22.3.6 Gallium PATCHES draw passed Linux ASan/UBSan preflight
through DRM and Sv32. The five linked stages retained sRGB ASTC 5×4, ETC2 RGB8,
ASTC 12×12, signed EAC RG11 and sRGB ETC2 RGBA8 views. The protected records
matched both mips' format, footprint and original bytes after transfer. An
independent Sv32 walk checked all five original shader programs and the exact
sampler views. The CPU preflight observed a pending fence. Returned pixels
and compressed-read fault recovery are checked on the protected full host.

The assertion-enabled dual-CU GJP5 execution passed the original Gallium
isoline, triangle and quad draws at 4×4 with 4× MSAA. Each draw selected the
second mip of all five NPOT views. The oracle verified the original protected
RX, each mip's bytes and footprint, the four multisampled attachments and
their allocation guards. Isoline, triangle and quad retired in 78,010,
85,830 and 118,776 service cycles, respectively. Owner and context cleanup
were acknowledged.

Run the ASan/UBSan command on Linux with the pinned Mesa build available.

```sh
python3 -B scripts/test_gallium_resource_shapes.py
python3 -B scripts/test_compute_feature_query.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_submit.py
mkdir -p .artifacts
out=$(mktemp -d "$PWD/.artifacts/p23-bound-view.XXXXXX")
cc -std=c11 -Wall -Wextra -Werror -Idriver \
  driver/tests/opengpu_compute_texture_bound_view_test.c -o "$out/texture_bound_view"
"$out/texture_bound_view"

out=$(mktemp -d "$PWD/.artifacts/p23-mesa-compressed.XXXXXX")
mkdir "$out/session"
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --build "$out/build" --geometry-pixel-mask --geometry-compressed-textures
"$out/build/native-five-geometry" "$out/build/sources" \
  --cpu-preflight "$out/session" --ordinary-compressed-textures-0

sbt -batch -J-Xmx8g -J-XX:ActiveProcessorCount=3 -Dopengpu.productQualification=0 \
  'testOnly opengpu.graphics.AstcSamplingSpec opengpu.graphics.AstcLdrBlockDecoderSpec opengpu.graphics.AstcLdrGeneralBlockUnitSpec opengpu.graphics.TextureCompressedImageDecoderSpec'
sbt -batch -J-Xmx8g -J-XX:ActiveProcessorCount=3 -Dopengpu.productQualification=0 \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "sample checked compressed mips"'
```

The live recipe probes the GTF1 aperture and passes the observed words into
the fixture's kernel-side format gate. The driver refused an altered count
of 65 formats from the observed 93-format profile before publishing a draw.
The oracle walks both protected mip records and checks the original,
multisampled attachments against the expected shader results. Use the pinned
Mesa build and the prepared compact GJP5 Verilator executor under `$prepared`.

The compressed read-fault recipe derives the target from the protected FS
mip record. The sanitized producer preflight verified the final ETC2 block is
read-only and distinct from the original FS uniforms. The live oracle checks
one fault response at that physical line, unchanged attachments and guards,
and DRM fence error and owner cleanup. The ordinary isoline, triangle and quad
fault draws passed those checks on the dual-CU GJP5 host at RTL revision
`ba71bf952` and retired in 70,768, 78,588 and 111,636 service cycles,
respectively.

The isoline continuation used one dual-CU GJP5 instance at the same RTL
revision. The injected ETC2 read fault retired before the second draw
reused the same Sv32 context, original compressed GEM and five shader
programs. The second draw retired in 77,962 service cycles. The independent
oracle verified the new four color attachments and guards, preservation of
the first draw's attachments, and acknowledged owner and context cleanup.
The full format matrix and product timing remain pending.

```sh
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$prepared/verilator" --dut-dir "$prepared/rtl" \
    --timeout 7200 --producer-memory-mib 6144 --ordinary-compressed-textures "$domain"
done
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$prepared/verilator" --dut-dir "$prepared/rtl" \
    --timeout 7200 --producer-memory-mib 6144 --ordinary-compressed-textures "$domain" --compressed-read-fault
done
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$prepared/verilator" --dut-dir "$prepared/rtl" \
  --timeout 14400 --producer-memory-mib 6144 --ordinary-compressed-textures isoline --compressed-read-fault-recovery
```

## ASTC reconstruction and compressed format matrix

Color endpoint integers start immediately after the ASTC header. The weight
stream starts at the other end of the block. Modes 5, 9 and 13 unpack the
transferred base bit and signed offset before endpoint addition and
clamping. Typed fetch decodes the addressed texel and preserves the linear
UNORM16 interpolation result until conversion to binary16 with truncation.
sRGB applies the half-step expansion to all four components and converts
only RGB to linear light. Invalid blocks yield opaque magenta. In a mixed
partition block only texels using HDR endpoints receive that color.
[Khronos ASTC format](https://registry.khronos.org/DataFormat/specs/1.4/dataformat.1.4.html#ASTC)

Focused Verilator tests passed general blocks in all 28 linear and sRGB
ASTC formats, the three signed-offset modes, linear subnormals, invalid void
extents and mixed partitions. Linux ASan/UBSan preflight passed ten original
Gallium draws covering all 28 ASTC and ten ETC2/EAC formats. It checked the
private mip layout and every retained compressed block in both mips. All ten
preflights passed again with the indexed and advanced blend paths present
at `fdad0a809`. The CPU fixtures leave the hardware fence pending. The
integrated branch at `dd25b1820` also passed all 15 focused ASTC Verilator
tests and the six-stage checked compressed-mip RTL test. The latter covered
non-power-of-two edges, block rejection and data-fault drain.

The PR branch based on `1fae60306` passed the same sixteen RTL tests and all
69 joint-geometry live oracle tests. The typed-fetch regression verifies
opaque magenta for both HDR void blocks and corrupt void headers in three
linear and sRGB ASTC formats.

The device recipe compares a signature of all four decoded components from
the original VS, TES, GS and FS programs against the four returned
multisample attachments. The TCS uses a constant ETC2 control texture.
Isolines sample mip 1 and triangles sample mip 0. On the assertion-enabled
dual-CU GJP5 model built at `dd25b1820`, all twenty ordinary Gallium draws
verified five compressed mip views, four multisampled attachments and
acknowledged retirement.

| Format set | Isoline service cycles | Triangle service cycles |
| --- | ---: | ---: |
| 0 | 82,974 | 91,848 |
| 1 | 83,042 | 91,950 |
| 2 | 84,844 | 93,752 |
| 3 | 86,204 | 95,452 |
| 4 | 86,204 | 95,452 |
| 5 | 86,204 | 95,452 |
| 6 | 86,204 | 95,452 |
| 7 | 86,204 | 95,452 |
| 8 | 86,204 | 95,452 |
| 9 | 84,402 | 93,650 |

Product timing and public coverage of the remaining formats and modes
remain pending.

```sh
sbt -batch -J-Xmx4G -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.AstcColorIntegerUnitSpec opengpu.graphics.AstcLdrEndpointUnitSpec opengpu.graphics.AstcLdrBlockDecoderSpec opengpu.graphics.AstcLdrGeneralBlockUnitSpec opengpu.graphics.AstcSamplingSpec' \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "checked compressed mips"' \
  'testOnly opengpu.graphics.TextureImageFetchUnitSpec -- -z "decode ASTC LDR blocks"'
python3 -B scripts/test_native_joint_geometry_live_oracle.py

python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --geometry-compressed-textures --geometry-compressed-format-matrix --build "$out/build"
for set in 0 1 2 3 4 5 6 7 8 9; do
  mkdir "$out/preflight-$set"
  OPENGPU_TEST_COMPRESSED_FORMAT_SET="$set" "$out/build/native-five-geometry" "$out/build/sources" \
    --cpu-preflight "$out/preflight-$set" "--ordinary-compressed-textures-$((set % 3))"
  for domain in isoline triangle; do
    python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
      --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400 \
      --ordinary-compressed-textures "$domain" --compressed-format-set "$set"
  done
done
```

## Native ASTC through public GLES

The pinned Mesa default GLES profile exposed `GL_KHR_texture_compression_astc_ldr`
and uploaded two ASTC 4×4 LDR void-extent blocks through
`glCompressedTexImage2D`. The original upload stayed compressed through
Gallium and the protected read-only view. The controller derived the format
capability from device register observations and checked both original
blocks and the original allocation before authorizing execution.

On the assertion-enabled dual-CU GSS6/GJP6 model at `b2413f8b5`, producer
source `46c01c666` retired the draw in 39,861 service cycles. All four
RGBA8 pixels, GLES readback, GNY2 and context cleanup passed.

The final matrix source `e8ea947cc` passed all fourteen linear and all
fourteen sRGB ASTC LDR footprints on the same model. Each matrix retired
in 96,423 service cycles. Independent checks matched all original
void-extent blocks, the protected descriptor for each footprint, the
four RGBA8 pixels, GLES readback, GNY2 and context cleanup. The sRGB
matrix used an encoded red value of 128 to check conversion to linear
light. All sixteen endpoint modes through public GLES and their product
timing (128,222 service cycles, linear and sRGB) are covered below.

Use the [public GLES producer setup](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-border-textures)
and the same prepared model for `DUT`. Select a fixture and configure the
bridge to start `native-gl-vertex --gles-$CASE {ipc}/profile.bin {ipc}`.
Use `CASE=astc` for the original 4×4 case, `CASE=astc-linear` for the
fourteen linear formats, and `CASE=astc-srgb` for the fourteen sRGB formats.
Each matrix uses one 4×1 draw, original blocks and one native sample
instruction per uploaded view.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gles-"$CASE" \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

## Native ETC2 and EAC through public GLES

The pinned Mesa default GLES profile uploaded all ten core ETC2 and EAC
formats through `glCompressedTexImage2D` in one 4×1 draw. Each original
GEM contains two different compressed blocks. The shader samples linear
and sRGB ETC2, punch-through and full alpha, and signed and unsigned EAC
channels. The oracle checks the original compressed bytes, read-only
Sv32 mappings, ten native sample instructions, four RGBA8 pixels, GNY2,
GLES readback and acknowledged cleanup.

The assertion-enabled dual-CU GSS6/GJP6 model at `b2413f8b5` retired the
draw in 76,509 service cycles. The producer source is `4cfe4b87a`.

Use the public ASTC bridge setup with
`native-gl-vertex --gles-etc2 {ipc}/profile.bin {ipc}` and run the controller
with `--public-gles-etc2`.

## Public GLES ASTC block replacement

The native ASTC subimage fixture uploads two identical 4×4 blocks into
an 8×4 texture. It verifies that Mesa rejects a `glCompressedTexSubImage2D`
update at an unaligned X offset, then replaces the right block with an
aligned update. The independent oracle verifies the unchanged left block,
the new right block and the exact read-only compressed view. The final
four RGBA8 pixels, GLES readback, GNY2 and cleanup passed in 39,861 service
cycles on the dual-CU GSS6/GJP6 model at `b2413f8b5`.

Use the public ASTC bridge setup with
`native-gl-vertex --gles-astc-subimage {ipc}/profile.bin {ipc}` and run the
controller with `--public-gles-astc-subimage`.

## Public GLES ASTC general and rejected blocks

One original 152×4 ASTC 4×4 texture contains two general LDR CEM 12 blocks
with a 4×4 weight grid, two CEM 12 blocks with a 2×2 dual-plane weight grid
and high-precision quantization (mode `0x71f`), two LDR RGB direct-endpoint
blocks (CEM 8, six 8-bit endpoint integers at the QUANT_256 level), two
two-partition CEM 12 blocks (shared format, QUANT_16 endpoint integers;
seeds 0 and 3 place the sampled texel in partitions 0 and 1), two LDR
luminance+alpha blocks (CEM 4, four 8-bit endpoint integers), two LDR
luminance blocks (CEM 0, two 8-bit endpoint integers), two derived
luminance blocks (CEM 1, two endpoint integers with zero delta), two HDR
general blocks (CEM 9 RGB and CEM 13 RGBA, decoded by the LDR endpoint
unit's base/offset unpacking with the blue contract), two per-partition
format blocks (CEM 12 + CEM 8, base class 3, QUANT_16 endpoint integers;
seeds 0 and 3 place the sampled texel in partitions 0 and 1), two CEM 5
base/offset luminance+alpha blocks (zero offsets, both endpoints matching),
two CEM 6 scaled luminance blocks (fourth integer scales the first
endpoint; zero weights select it), two CEM 10 scaled RGBA blocks (fourth
integer scales the first endpoint's RGB channels), two CEM 2 HDR
luminance blocks, two CEM 3 HDR luminance+alpha blocks, two CEM 7 HDR
scaled RGB blocks, two CEM 11 HDR scaled RGBA blocks, two CEM 14 HDR RGB
blocks and two CEM 15 HDR RGBA blocks (all unsupported by the LDR decoder,
hence the error color), a zero header and an HDR void-extent block. An 8×3
draw over the 152-wide texture samples one
texel from each block plus zero padding; both endpoints of every LDR
general block match within its partition, so each decoded color is exact
regardless of weights. The independent oracle verified the original
compressed bytes and read-only view, all decoded HDR/LDR colors and
opaque magenta from the rejected and unsupported classes. GLES readback,
GNY2 retirement and acknowledged context cleanup passed in 128,222 service
cycles on the assertion-enabled dual-CU GSS6/GJP6 model at `2e92b1948`
(linear and sRGB alike). The replay used producer source `205f89711`. All
block modes
and the 8×3 frame also pass through the public sRGB variant; the linear
matrix replay still passes with the corrected row-pitch and block-bytes
expectations.

Use the public ASTC bridge setup with
`native-gl-vertex --gles-astc-blocks {ipc}/profile.bin {ipc}` and run the
controller with `--public-gles-astc-blocks`.

The sRGB variant uploads the same blocks as
`GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR`. The decoded colors convert to
linear light; the illegal zero header, HDR void-extent and unsupported-mode
blocks still return opaque magenta. The
oracle checks the original sRGB blocks, format 66 view, pixels, GLES
readback, retirement and cleanup on the shared dual-CU model.

```sh
native-gl-vertex --gles-astc-blocks-srgb {ipc}/profile.bin {ipc}
python3 -B scripts/native_sample_owner_controller.py --public-gles-astc-blocks-srgb \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```
