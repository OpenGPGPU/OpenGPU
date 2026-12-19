# Typed image storage formats

The image catalog has 95 IDs. The first 54 describe the uncompressed
sized texture formats required by GLES 3.0. IDs 54–63 cover
[ETC2/EAC](TEXTURE_COMPRESSED_FETCH.md), 64 is standalone stencil,
65–92 cover the linear and sRGB ASTC LDR footprints, and 93–94 select
stencil in packed depth/stencil storage. Attachment renderability has a
separate catalog.

The authoritative inventory is generated in
[`abi/texture-image-format-v1.json`](abi/texture-image-format-v1.json) and
[`../driver/opengpu_texture_image_format_abi.h`](../driver/opengpu_texture_image_format_abi.h).
IDs are internal storage encodings, not GL enums or pixel-upload types. GXI1/GXL1
record sizes and fields, all existing instruction encodings and image IDs 0–35
retain their previous meanings. Attachment encoders/decoders retain 36 formats.

| Image IDs | Added storage | Bytes |
| --- | --- | --- |
| 36–39 | R/RG/RGB/RGBA8_SNORM | 1/2/3/4 |
| 40–45 | RGB8I/UI, RGB16I/UI, RGB32I/UI | 3/6/12 |
| 46 | SRGB8 | 3 |
| 47 | R11F_G11F_B10F | 4 |
| 48 | RGB9_E5 | 4 |
| 49–51 | DEPTH_COMPONENT16/24/32F | 2/4/4 |
| 52–53 | DEPTH24_STENCIL8, DEPTH32F_STENCIL8 | 4/8 |

Ordinary byte/half/word components place R at the lowest address. Mini-float
fields occupy bits 10:0,21:11,31:22. Shared-exponent mantissas occupy bits 8:0,
17:9,26:18; exponent is 31:27. Fixed depth uses low 16 or24 bits. FP32 depth uses
low 32 bits. D24S8 stencil occupies 31:24; D32FS8 stencil occupies 39:32 and the
remaining high 24 bits are padding. Stencil/padding do not enter a depth fetch.
These internal depth layouts match resident depth storage; API upload conversion
must prepare them explicitly rather than assuming external GL packing.

Missing RGB components return zero; missing alpha returns FP32 one for floating
formats and integer one for integer formats. Depth returns `(D,0,0,1)`. SNORM8
uses `max(signedByte/127,-1)`, including both -128 and -127 mapping to -1.
Normalized conversion rounds once to nearest/even FP32; the image decoder uses 80
fractional bits for SNORM and 16/24-bit depth. Packed floats expand exactly, with
mini-float NaNs canonicalized to `0x7fc00000`. FP32 color/depth storage preserves
raw bits. The interface consumes prepared storage and does not implement API
upload clamping or format conversion.

For uncompressed images, extraction, numeric preparation and rounding occupy
three cycles per component, twelve cycles for four components after admission, plus
any held output cycles. This adds four decoder cycles to the previous image
path. Attachment decoder latency is unchanged. The native instruction remains
serialized and no new rate claim is made. Compressed storage adds six internal
block-decode/handshake cycles, for eighteen decoder cycles before held output.

GXI1 admission rejects depth/depth-stencil with 3D targets before level or texel
reads. The explicit integer-coordinate component fetch reads one texel.
Filtered samples and comparisons use the separately advertised
[texture operations](NATIVE_TEXTURE_OPERATION_CAPABILITIES.md).

## Public uncompressed uploads

Five default GLES 3.1 draws on dual-CU GSS6/GJP6 used ESSL 3.00 and a
4×1 framebuffer. All 54 sized internal formats passed `glTexImage2D`,
nearest sampling, device and API readback, retirement and cleanup.
Each sampler slot has a distinct four-texel pattern. The fragment program
accumulates the selected bits in four independent output channels.

| Group | Formats | Input checks |
|---|---:|---|
| Normalized and sRGB | 14 | Unsigned and signed normalization, 565, 4444, 5551, 10:10:10:2, sRGB with and without alpha |
| Floating point | 10 | Half and single precision, packed unsigned 11/11/10 float and shared-exponent RGB |
| Signed integer | 12 | One to four channels at 8, 16 and 32 bits with negative values |
| Unsigned integer | 13 | The same channel widths plus packed 10:10:10:2 |
| Depth and depth/stencil | 5 | D16, D24, D32F, D24S8 and D32FS8 with stencil byte 0x5a where present |

Mesa selected 50 distinct storage IDs for the 54 GL requests. RGB8 uses
RGBX8 with zero padding and alpha forced to one by the view. RGB8_SNORM
and SRGB8 use four-component storage with a stored alpha of one. RGBA4
uses RGBA8 storage. The reference checks the converted bytes, original
read-only allocations, descriptor sizes, sampler classes and selected
component instructions. For the three expanded RGB formats the shader
multiplies red by the sampled alpha. This draw checks endpoint values
and binding identity. It does not establish arbitrary conversion error
bounds or a service rate.

The Linux Gallium fixture separately allocated all 54 native storage IDs
as 2D textures, three-layer arrays and cubes. It allocated 49 color IDs
as 3D textures and rejected all five 3D depth combinations. The 211
accepted layouts each have four levels, starting at 9×9 or 9×9×5.
The checks cover every level offset, pitch, plane count and allocation
end. A one-byte R8 sRGB format and reversed packed bit orders cannot
substitute for the corresponding RGB layouts.

Use the pinned Linux environment for the first two commands and the
[shared model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
as `DUT` for the draws.

```sh
CC="cc -fsanitize=address,undefined -fno-omit-frame-pointer" python3 -B scripts/test_gallium_resource_shapes.py
CC="cc -fsanitize=address,undefined -fno-omit-frame-pointer" python3 -B scripts/test_gallium_transfers.py
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-uploads-preflight
for group in normalized float signed unsigned depth; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles31-uploads-$group"
done
```

## Immutable mip updates

The public GLES 3.1 test allocates three RGBA8 levels with
`glTexStorage2D`. It checks the immutable flag and level count. An
attempt to redefine level 1 with `glTexImage2D` must return
`GL_INVALID_OPERATION`. The program uploads only the 4×4 base, generates
the two smaller levels, updates its central 2×2 rectangle and invokes
`glGenerateMipmap` again.

The Gallium blit maps the source and destination at their respective
levels, takes a snapshot before writing, and publishes the result through
the ordinary transfer path. The flat framebuffer blit descriptor has no
level offset. It cannot express these pitched images. The Linux transfer
test checks the entire 448-byte allocation, including row padding, with
the flat blit capability advertised. Out-of-range levels must fail before
any write.

The reference averages the patched base texels in each footprint. All
four components of each lower-level texel increase by exactly two. The
red values at level 1 are 20, 28, 52 and 60 in row order. Level 2 has
red 40. The [sampler object](TEXTURE_OFFSETS.md#sampler-overrides-and-mip-updates)
uses both levels in a swizzled trilinear draw. Mip generation uses mapped
transfers on the host. Sampling and rendering run on the device.

On dual-CU GSS6/GJP6 all original mip rows, 16 filtered pixels and
`glReadPixels` matched. Retirement and context cleanup passed. Negative
controls rejected each of the five stale lower-level texels.

```sh
CC="cc -fsanitize=address,undefined -fno-omit-frame-pointer" python3 -B scripts/test_gallium_transfers.py
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-generated-mips-draw
```

## Runtime discovery

Native profiles expose the read-only eight-word GTF1 block at `0x220..0x23c`.
GTX1 at `0x200..0x21c` retains its original values, including legacy packed-sampler
format mask `0x1f` and typed component-fetch feature bit 512. GTF1 writes return
SLVERR. Profiles without native vertex/fragment execution leave GTF1 unmapped.

| Word | Value | Meaning |
| --- | --- | --- |
| 0 | `0x47544601` | GTF1 magic |
| 1 | 8 | Word count |
| 2 | 1 | Image catalog version |
| 3 | 7 | Format ID bits |
| 4 | 95 | Supported format count |
| 5 | `0xffffffff` | Supported IDs 0–31 |
| 6 | `0xffffffff` | Supported IDs 32–63 |
| 7 | 3 | Bit 0 enables image swizzle. Bit 1 identifies a contiguous catalog by count. |

Software first checks GTX1 typed-fetch support, then reads GTF1. Older typed-fetch
hardware without GTF1 supports only IDs 0–35. Software checks the mask for
IDs below 64 and requires word 7 bit 1 and a sufficient count for higher
IDs. Software checks word 7 bit 0 before using the optional
[GXI1 component mapping](TEXTURE_IMAGE_SWIZZLE.md). This bit does not advertise
filtering or depth comparison.

The format inventory, noncomparison depth rules, depth expansion and packed float
semantics follow GLES 3.0.6 sections 3.8.3.1,3.8.13,3.8.15,3.8.17 and3.9.2.1:
[official specification](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf).

The qualification record
retains 119 distinct targeted tests, source identity, nine generated ABI checks,
combined C11 headers and both failing/corrected AXI fixtures. Four standalone
synthesis screens
pass full mapping/setup at standard 1000 ps, 25% I/O, TC/SLVT without retiming.
The native wrapper maps 192,891 cells; decoder latency grows 8 to 12 cycles.

The initial compressed extension qualification covered 130 distinct
targeted tests across the first 64 formats.
