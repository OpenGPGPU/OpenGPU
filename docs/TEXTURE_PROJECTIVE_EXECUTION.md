# Projective texture execution on shared CUs

The shader divides the texture coordinates by Q before the sampler
captures its eight operand pairs. A 2D sample uses S/Q and T/Q, and a 3D
sample also uses R/Q. A shadow sample divides the comparison reference by
Q. Explicit gradients are already in projected space. See
[GLSL ES 3.00 section 8.7](https://registry.khronos.org/OpenGL/specs/es/3.0/GLSL_ES_Specification_3.00.pdf).

## Native stage coverage

The original CU qualification passed 14 checks across the scalar backend,
projective programs and 128-invocation payload fixtures. The two stage
tests exercised 160 draws in local and spilled payload modes. A separate
combined run with size queries and integer mip-page probes passed 23
checks. These component results retain their original scope.

Each vertex or fragment case issues 40 draws covering scalar and vector
division, 2D, 3D and shadow targets, implicit LOD, explicit LOD and
gradients, signed offsets after projection, a texel fault, cancellation
and healthy reuse. The fragment quad uses Q values 2, 4, 8 and 16 with
one covered lane and three helpers. Two coordinate steps distinguish
minification from magnification. The vertex stage uses zero implicit LOD.
The reference checks the quotient separately from the dyadic texel weights.

The scalar cases explicitly enable the optional scalar FPU. The default
test harness routes scalar FP instructions to an external port. The
16-lane, eight-warp payload fixtures keep that default. Code allocations
and spill scratch are disjoint, and the captured parameters require no
GPU-memory packet.

```sh
sbt 'testOnly opengpu.graphics.VertexShaderStageSpec opengpu.graphics.FragmentShaderStageSpec -- -z "execute projective samples"'
```

## Linked Gallium projective sampling

Mesa lowers projectors in linked NIR before TGSI emission. Each stage uses a
uniform-derived divisor of 2. VS, TCS, TES and FS emit `vfdiv.vv` and GS
emits `fdiv.s`. The verifier checks one reciprocal and the original checked
sample instructions in each RX program. It checks the input allocations,
protected views, uploaded texels and sampler state separately from the
resulting image.

| ESSL operation | Input and expected result |
|---|---|
| `textureProj` on a 2D texture | Division selects the centers of texels (1,2), (0,1) and (1,0) in the isoline, triangle and quad domains of the 4×4 fixture. |
| `textureProjLod` on a 3D texture | A 9×9×5 RGBA8 volume has a 4×4×2 mip. At level 1, mirrored R maps 3.5 / 2 to slice 0. GS also queries the mip depth. |
| `textureProj` on a shadow texture | The projected reference is 0.5. A LESS comparison uses Z16 texels on both sides of 0.5 at three domain-specific positions. |

The three recipes use the same 4×4 masked Gallium PATCHES draw with four
4× multisampled attachments. The image check applies the independent
stage contributions only to covered samples 0 and 2, then compares every
sample, allocation guards, retirement and producer cleanup.

All nine draws passed on dual-CU GJP6. The table gives service cycles
through retirement for each 4×4 draw.

| Sample | Isoline | Triangle | Quad |
|---|---:|---:|---:|
| Projected 2D | 97,756 | 108,364 | 142,704 |
| Projected 3D mip | 95,784 | 104,692 | 140,358 |
| Projected Z16 comparison | 88,916 | 100,000 | 132,674 |

## Public GLES 3.1 projection and mip uploads

A default GLES 3.1 context runs ESSL 3.00 over a 4×4 target. Three mutable
RGBA8 `glTexImage2D` uploads use a six-pixel source stride and skip one row
and one pixel. A single-level texture retains its packed layout. When Mesa
grows the mip chain, the mapped region copy uses the stride and offset of
each destination level. For this case the 4×4, 2×2 and 1×1 levels start at
bytes 0, 256 and 384 with a 64-byte pitch and a 388-byte total view.

The left and right quads divide by 2 and 4, respectively. Red samples
level 0 using implicit derivatives. Green uses explicit level 2. Blue
uses gradients spanning two base texels and selects level 1. Alpha uses
negative S and repeat wrapping with a four-component projector. The
independent verifier derives the coordinates as rational numbers. On
dual-CU GSS6/GJP6 all 16 pixels, API readback, guards, retirement and
cleanup passed. The verifier also checks each original row, mip extent,
read-only source mapping and the component and LOD modes in the FS.

The transfer tests include packed-to-mip and mip-to-packed copies,
non-power-of-two 5×3 layouts, final-byte bounds and rejection of invalid
depth, layers, mip count and multisampling. These small-frame results do
not establish general precision bounds, throughput or product conformance.

## Reproduction

Use the [shared dual-CU build](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
as `$DUT`. Run the transfer tests in the Linux Mesa environment.

```sh
CC="cc -fsanitize=address,undefined -fno-omit-frame-pointer" python3 -B scripts/test_gallium_transfers.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-projective-draw-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-projective-draw
for mode in projective volume projective-shadow; do
  for domain in isoline triangle quad; do
    python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
      --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 \
      "--ordinary-$mode-textures" "$domain"
  done
done
```
