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
banking, throughput, coherence and the remaining H0-H8 requirements. This does
not claim compiler/API projective lowering or complete GLES conformance.

The scalar program profile explicitly enables the optional scalar FPU backend.
The default harness profile leaves it disabled and routes scalar FP instructions
to an external port; an unserviced port stalls such a shader. The isolated
backend probe passes three in-place divisions and dependent integer bit moves.
The optional test-harness flag is appended after existing positional parameters
so the prior oversized-payload argument keeps its meaning. Production RTL and
ISA remain unchanged. The first run also retained a previous2D texel in volume
slice0;clearing each reused allocation fixes the fixture without relaxing the
independent oracle. Both retained failures precede this explicit profile.

## Linked Gallium 2D projective sampling

The checked five-stage graphics path lowers 2D texture projectors in Mesa
NIR before TGSI emission. VS, TCS, TES and FS emit a vector reciprocal
using `vfdiv.vv`. GS emits the scalar `fdiv.s`. The checked sampler receives
the projected coordinates through its ordinary binding and LOD path.

All three original Gallium PATCHES domains passed Linux ASan/UBSan DRM and
Sv32 preflight. Each of the five linked stage programs retained one
uniform-derived division and an ordinary checked 2D sample. The 70 host
oracle tests passed. GJP5 image verification and public GLES exposure
remain pending.

```sh
python3.13 -B scripts/test_native_joint_geometry_live_oracle.py
python3.13 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --geometry-projective-textures --build "$out/build"
for domain in 0 1 2; do
  mkdir "$out/preflight-$domain"
  "$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight \
    "$out/preflight-$domain" "--ordinary-gather-textures-$domain"
done
```

The 2D device recipe shares the 4×4 backing and sampler state of the gather
fixture. Its independent image oracle selects the texel centers after
division and checks the returned multisample attachments.

```sh
for domain in isoline triangle quad; do
  python3.13 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$prepared/verilator" --dut-dir "$prepared/rtl" \
    --timeout 10800 --ordinary-projective-textures "$domain"
done
```

## Linked Gallium 3D mip sampling

The checked sampler path accepts RGBA8 volumes up to 256 texels per axis within
the 128 MiB backing limit. Each mip retains its depth and slice pitch, and the
sampler snapshot carries R wrapping. All five emitters capture R for projective
3D lookup. The geometry shader can query mip depth.

The original `textureProjLod` draws passed Linux ASan/UBSan DRM and Sv32 preflight
in all three tessellation domains. The independent graph check matched both
levels of a 9×9×5 volume, the 4×4×2 mip, slice pitch, uploaded texels, mirrored R
wrapping, and the actual instruction bytes from all five stages. The device
oracle expects mip 1 and slice 0 after projection and mirrored wrapping.
All 71 host oracle tests passed. Returned-image qualification remains pending.
Use a fresh output directory for the volume preflight.

```sh
python3.13 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --geometry-volume-textures --build "$out/build"
for domain in 0 1 2; do
  mkdir "$out/preflight-$domain"
  "$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight \
    "$out/preflight-$domain" "--ordinary-volume-textures-$domain"
done
for domain in isoline triangle quad; do
  python3.13 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$prepared/verilator" --dut-dir "$prepared/rtl" \
    --timeout 10800 --ordinary-volume-textures "$domain"
done
```

## Linked Gallium projected depth comparison

The five linked stages use `textureProj` with `sampler2DShadow`. A
uniform-derived divisor of 2 selects a different texel center in each
tessellation domain. It also changes the comparison reference from 1.0 to
0.5. The Z16 view contains depths on both sides of 0.5.

All three domains passed Linux ASan/UBSan DRM and Sv32 preflight. The
independent graph check matched the depth views, uploaded texels, LESS
sampler state, and the original programs' reciprocal and depth-comparison
instructions. All 72 host oracle tests passed. GJP5 returned-image qualification
remains pending. Use a fresh output directory for this preflight.

```sh
python3.13 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --geometry-projective-shadow-textures --build "$out/build"
for domain in 0 1 2; do
  mkdir "$out/preflight-$domain"
  "$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight \
    "$out/preflight-$domain" "--ordinary-projective-shadow-textures-$domain"
done
for domain in isoline triangle quad; do
  python3.13 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$prepared/verilator" --dut-dir "$prepared/rtl" \
    --timeout 10800 --ordinary-projective-shadow-textures "$domain"
done
```
