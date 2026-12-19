# Projective texture execution on shared CUs

Status: fourteen checks pass
on805 frozen inputs (`186e270`):eight scalar-backend tests,four real-CU projective
cases and two existing128-invocation payload cases. The projective cases submit
160 draws across both shader stages and local/spilled payload modes. The scalar
FPU is explicitly enabled for these programs;the legacy16-lane8-warp payload
cases retain their default scalar-FPU-disabled profile and original positional
constructor arguments. Main integration
now combines these checks with qualified size queries and the existing integer
mip-page probes;23 fresh composed sampling checks pass on812 exact inputs.
This adds two shader-stage tests and a
shared program/oracle fixture; production RTL, driver, ABI and emission inputs
match the size-query source exactly. No new instruction or sampler hardware is
required to project coordinates before captured sampling.

The programs use existing scalar `fdiv.s` or vector `vfdiv.vv` operations, then
write the resulting FP32 bits to the ordinary eight operand pairs.2D sampling
captures S/Q and T/Q;3D also captures R/Q. Shadow sampling captures the divided
comparison reference. Unused2D Z is ignored. Explicit gradients are supplied in
the projected coordinate system and are not divided a second time. These rules
follow [GLSL ES3.00 section8.7](https://registry.khronos.org/OpenGL/specs/es/3.0/GLSL_ES_Specification_3.00.pdf).

Each stage/payload case submits40 draws: scalar/vector projection;2D,3D and
2D-shadow targets; automatic, explicit-lambda and explicit-gradient modes; two
dyadic coordinate steps; signed post-projection offset; a texel fault; cancel;
and healthy reuse. Fragment inputs use Q values2/4/8/16 with one covered BR lane
and three uncovered helpers. The two coordinate steps separate minification
from magnification after projection. Vertex automatic mode retains its zero-
lambda policy. Outputs check the divided coordinate separately from the sampled
value, using an independent dyadic texel-weight oracle.

Shader code allocations are disjoint from private spill scratch. Operands use
registers and task-scoped parameter pairs; no GPU-memory parameter packet is
read. Both local and spilled payload modes exercise actual shared CUs and
ordinary fault/cancel drain. Planned coverage is not a passing test result.
The parent whole-endpoint synthesis results may carry only after production,
emission and artifact hashes are verified; no duplicate synthesis is started
for these test-only changes.

Pending work includes combining the current integer/query/AXI qualification and completing texture
banking, throughput, coherence and the remaining H0-H8 requirements. The component cases exercise native ISA. The linked and public cases below
cover Mesa lowering separately.

The scalar program profile explicitly enables the optional scalar FPU backend.
The default harness profile leaves it disabled and routes scalar FP instructions
to an external port; an unserviced port stalls such a shader. The isolated
backend probe passes three in-place divisions and dependent integer bit moves.
The optional test-harness flag is appended after existing positional parameters
so the prior oversized-payload argument keeps its meaning. Production RTL and
ISA remain unchanged. The first run also retained a previous2D texel in volume
slice0;clearing each reused allocation fixes the fixture without relaxing the
independent oracle. Both retained failures precede this explicit profile.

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
