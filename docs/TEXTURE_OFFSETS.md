# Signed texture offsets and sampler state

The original 799-input component qualification passed 124 tests across
21 suites and nine ABI checks. Axis, resolver and full-sampler synthesis
passed at 1000ps. Core/I/O slack was
+169.396/+632.673ps, +49.064/+477.467ps and +34.426/+411.929ps respectively.
The full sampler maps 438,950 cells with library area 60,891.212160. Five
standalone arithmetic profiles retain byte-identical positive synthesis.
The linked lowering below uses the existing captured operands and ISA.

The internal descriptor-to-texel sampler accepts three signed offsets with an
implemented range of -8 through +7, inclusive. It adds each offset to the integer
texel location at each selected mip, before repeat, mirrored repeat or edge
clamping. The offset does not change LOD, array layer, helper differences or the
cube Jacobian. Two-dimensional and array requests require a zero third offset;
cube requests require all offsets zero. Invalid requests fail before descriptor
reads. The selected-level owner also validates its independent trusted input.

This follows [GLES 3.0.6 section 3.8.10 and table 3.22](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf)
and [GLSL ES 3.00 section 8.8](https://registry.khronos.org/OpenGL/specs/es/3.0/GLSL_ES_Specification_3.00.pdf).
Offset expressions are compiler constants; this internal hardware endpoint
validates their range. Offsets are not supported for cube maps and do not apply
to the layer of an array texture.

## Exact coordinate arithmetic

The axis pipeline retains the original binary-rational coordinate and 149
fractional bits. Offsets never pass through FP32 addition to normalized
coordinates. Consequently even maximum finite coordinates retain the offset
when repeating or mirroring.

Periodic offsets are reduced modulo twice the extent. Extents below eight use
exact elaboration-time offset tables; larger extents require one conditional adjustment.
A separate elastic register stage reduces the shifted integer location before
final wrapping. Wide alignment and chunked signed arithmetic also have separate
registered cuts. The pipeline accepts one axis per cycle, with ten cycles of
unstalled latency and twenty buffered requests. Existing zero-offset results
remain unchanged apart from latency.

For edge clamping with a nonzero offset, the normalized coordinate is retained
until integer selection. Saturating it prematurely to [0,1] would lose legal
offsets that move outside coordinates back into the image. Coordinates outside
[-16,16] may safely saturate there because every permitted offset still clamps
to the same edge, even for an extent of one. Fractions remain exact within the
reachable interval; when both taps coincide their weighting cannot change the
sample. Zero-offset clamping retains its earlier fraction convention.

## Ownership

The captured offset vector survives preparation, gradient resolution, shader
bias, both selected mip levels, held completion and cancellation. Array layers
are selected independently. Each mip uses its own dimensions and the same
integer offset. All accepted axis and memory operations retain their normal
drain ownership.

## Linked texture offsets

Mesa emits one constant offset token for an ordinary sample or integer
fetch. The checked emitters validate its immediate index, swizzle and
signed range before packing X, Y and Z into the low three nibbles of
captured word 13. The layer and shadow reference remain separate. Explicit
gradients retain their final component in word 12. Adjacent operations at
the same coordinates must replace old offsets. Gather keeps its separate
runtime and four-offset forms.

On dual-CU GSS6/GJP6, a default GLES 3.1 context used ESSL 3.00 to sample
the [three uploaded RGBA8 mips](TEXTURE_PROJECTIVE_EXECUTION.md#public-gles-31-projection-and-mip-uploads).
All 16 pixels, API readback, original bindings and cleanup passed.

| Channel | Operation | Offset | Selection |
|---|---|---|---|
| Red | `textureProjOffset` | (−8, 7) | Implicit level 0 with repeat |
| Green | `textureProjLodOffset` | (−1, 1) | Explicit level 1 |
| Blue | `textureProjGradOffset` | (1, 0) | Level 1 from projected gradients |
| Alpha | `texelFetchOffset` | (−1, 2) | `textureSize(tex,1) − (0,1)` gives (2,1) before the offset, then (1,3) at level 0 |

An isoline PATCHES draw applied `textureProjLodOffset` in VS, TCS, TES,
GS and FS. Division by 2 selects (2,0,1) in the 4×4×2 mip. Adding
(−1,1,2) gives (1,1,3), which mirrors to slice 0. The verifier checked
the packed value `0x21f` in each original program and all samples of
four 4× attachments. The draw retired in 95,954 service cycles.

The gradient case used `textureProjGradOffset` in VS and FS and kept
explicit level 1 in TCS, TES and GS. Only dR/dy was nonzero. Its value
of 0.5 with a base depth of 5 selected mip 1. Both original gradient
programs retained dR/dy and the three signed offsets in the same operand
pair. All four attachments matched and the draw retired in 100,272
service cycles.

In the recovery case the executor failed a physical read on the FS
texture line containing (1,1,0) of mip 1. The original attachments stayed
unchanged and the producer received `EIO`. A second draw used the same
device, address space and physical texture line. It matched the healthy
image and completed retirement and cleanup. The failed and successful
draws took 89,188 and 95,906 service cycles respectively.

In a public GLES 3.1 compute dispatch, two `textureLodOffset` calls used
the same (0.25,0.25) coordinate in a 2×2 unsigned RGBA8 texture. Repeat
wrapping took (−1,1) to (1,1) and (1,−2) to (1,0). The original program
captured `0x1f` and `0xe1` before the respective reads. All four lanes
returned 43 and 19 alongside the cross-page buffer fetch and size. The
64-byte SSBO, surrounding bytes and API map matched. The dispatch retired
in 16,311 service cycles and context cleanup passed.

## Sampler overrides and mip updates

A second 4×4 GLES draw updated a 2×2 subimage of the base level with
`glTexSubImage2D`. A bound sampler object overrode the texture's nearest
filter with trilinear minification, linear magnification, mirrored S and
clamped T. An invalid mipmapped magnification filter returned
`GL_INVALID_ENUM` and preserved the previous setting. The texture supplied
the B,R,A,G swizzle.

The sampler clamped LOD −1 and 4 to 0.5 and 1.5 respectively. An
independent rational reference calculated each bilinear tap at both
selected levels, then interpolated between levels. All 16 pixels matched
on the device and through `glReadPixels`. The checks also covered every
uploaded row, the protected sampler and view, retirement and cleanup.
These small-frame checks do not measure texture service rates.

## Reproduction

Set `DUT` to the [shared GSS6/GJP6 model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model).
Run the two emitter tests in the pinned Linux Mesa environment.

```sh
python3 -B scripts/test_tessellation_uniform_emit.py --language-negative-controls
python3 -B scripts/test_native_geometry_emit.py --negative-controls
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/test_compute_owner_oracle.py
for mode in projective-offset-draw mip-sampler-draw compute-offset; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles31-$mode"
done
for mode in volume-offsets volume-gradients volume-offset-recovery; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 \
    "--ordinary-$mode" isoline
done
```
