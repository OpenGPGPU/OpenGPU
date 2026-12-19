# Fragment fused multiply-add lowering

The Gallium fragment emitter accepts bounded TGSI `FMA` and `MAD` operations
and emits `vfmacc.vv` with separate copies of all three operands. Destination
aliasing, scalar and vector sources, and negation are covered by an independent
host interpreter of the emitted words. A fused-rounding discriminator is included:
`(1 + 2^-23) * (1 - 2^-23) - 1` produces `-2^-46` when fused and zero when
rounded after multiplication. TGSI MAD permits a fused result.

For straight-line in-place cross-channel swizzles, the emitter copies affected
original channels to a private temporary before writing the destination. It
continues to reject that case inside conditional regions, where allocator joins
do not yet preserve the required values. It also refuses unavailable or spilled
sources, packed texture values and insufficient scratch registers. Direct input
operands are limited to the declared position input at index zero. These
restrictions do not cover every otherwise valid TGSI program.

Position-Y MAD uses the same fused path. The former integer Y-transform
shortcut assumed that any scalar scale was +1 or -1 and that its bias was an
integer; that pattern can also describe an ordinary shader expression. The
emitter now respects the actual scale and bias, including the identity and
flipped window-coordinate transforms. Mesa can translate NIR `ffma` to MAD.
The protected and public draws below cover specific finite expressions.
General `precise` invariance, nonfinite arithmetic across stages and physical
qualification remain open.

The direct emitter and its draw-time patcher use the same unsigned 32-bit
split for FP32 literals. LUI includes the carry from bit 11 because ADDI
sign-extends the low twelve bits. The direct path can omit a zero ADDI.
Patch slots always span three words. The sanitizer run of `fs_alu_lower`
reconstructed twelve bit patterns including negative zero, subnormals,
the bit-11 carry boundary, infinities and NaN payloads. These are encoding
checks. They do not exercise arithmetic on exceptional operands.

The host tests execute 1,024 finite operand/negation/alias combinations and
exercise actual Mesa TGSI parsing when Mesa and DRM headers are available. A
separate 32-case signed finite smoke test passed against the FP32 lane emitted
as part of the frozen product host at commit `7617dcf4882d4b2c06ce9ecdd3e2428dc03f4a5c`;
the lane and YunSuan sources match the current tree. This lane check does not
exercise the compiler or the full fragment pipeline.

A separate local four-active-lane test feeds real Mesa TGSI `MAD` and `FMA`
programs through the emitter and runtime ABI lowerer, then executes their
instructions on the 16-lane/eight-warp product CU model. Both programs pass an
ordinary `y / 8 + 1 / 8` expression, an identity Y transform and a `4 - y`
flip, including inactive-lane guards. On the same model, the previous MAD
shortcut returned red 0 instead of 32 in the first case. This is a CU test,
not a raster-to-image or API conformance test. The model was built from
`7617dcf4882d4b2c06ce9ecdd3e2428dc03f4a5c`; its emitted CU RTL matches the
later main-source emission used for this comparison.

The same CU test runs the fused-rounding discriminator through the TGSI
emitter and runtime ABI lowerer. It multiplies the resulting `-2^-46` by
`-2^45`, so fused MAD and FMA produce red 128. An explicitly separate MUL/ADD
program produces red 0. Both comparisons are also run with the expectations
swapped and must fail, demonstrating that the harness detects the difference.
This covers one finite cancellation case, not general `precise` invariance.

The local CU test also checks in-place `xy = FMA(yx, scale, bias)` and MAD
with the swizzle in each of the three operand positions, plus two consecutive
swizzles and a four-channel case requiring three snapshots. A separately encoded
pair of scalar instructions has a deliberately different result; a swapped
expectation must fail. The conditional version was
observed to miscompile on the CU and is now rejected for both branch sides and
both supported predicate forms. This is four-active-lane CU coverage, not a
full fragment-pipeline or API test.

```sh
python3 scripts/test_driver.py

# Optional: include the Mesa TGSI parser tests on Linux.
CC='cc -DHAVE_ENDIAN_H -D_POSIX_C_SOURCE=200809L' OPENGPU_MESA_DIR=/path/to/mesa \
  OPENGPU_DRM_INCLUDE=/path/to/drm/include python3 scripts/test_driver.py

# Optional: regenerate a lane, then run the small RTL smoke test.
sbt 'runMain opengpu.elaboration.EmitPpaRtl fma-lane .artifacts/fma-lane-rtl'
verilator --cc --exe --build -j 1 -Wno-fatal -CFLAGS -std=c++17 \
  --top-module Fp32FmaLane --Mdir "$PWD/.artifacts/fma-lane-build" \
  -y "$PWD/.artifacts/fma-lane-rtl" +libext+.sv \
  "$PWD/.artifacts/fma-lane-rtl/Fp32FmaLane.sv" "$PWD/userspace/tests/fs_fma_lane.cpp"
.artifacts/fma-lane-build/VFp32FmaLane

# Optional CU execution: use a completed 16-lane/eight-warp native product
# runner build with the GpuComputeUnit hierarchy library, plus Mesa and DRM.
python3 scripts/test_fragment_mad_cu.py --model-dir .artifacts/native-compiled-smoke \
  --mesa-dir depends/mesa --drm-include depends/aarch64-root/include \
  --output .artifacts/fragment-mad-cu
```

## Protected fragment lowering

The protected fragment compiler uses the existing RVV `vfmacc.vv` encoding
for explicit TGSI FMA and for MAD, which Mesa's NIR-to-TGSI translator uses
for fused `ffma`. Separate precise multiply and add instructions retain
their individual rounding steps.

Linux ASan/UBSan passed 21 original Mesa ESSL programs and 60 lane-oracle
cases. The protected ABI6 ESSL 3.20 fixture drove
`(1 + d) * (1 - d) - 1` with eight exactly representable values of `d`.
All 128 lanes produced `-d²` for the fused output and zero for the precise
separate operations at 1×, 2× and 4×. The emitted words passed the protected
shader validator. The same original shader passed protected GSS4 RTL
draws at 1×, 2× and 4× with independent checks of the returned images
and completion. [Results and reproduction](SAMPLE_RATE_SHADING.md#protected-fragment-fused-rounding).

```sh
python3 -B scripts/test_native_sample_essl.py --sanitize \
  --build "$OUT/build" --artifacts "$OUT/programs"
```

## Public GLES 3.2 signed cancellation

Mesa 22.3.6 compiled and linked an ESSL 3.20 vertex/fragment pair using
the OpenGPU ES 3.2 opt-in context. The `Operands` interface block carries
a smooth `vec2` and a flat scalar. The last vertex supplies the only nonzero
scalar before clipping. Mesa rejected four links with a changed member
type, interpolation qualifier, member name or member count before submission.

In the 4×4 draw, each axis supplies `d = (2i+1)/65536` at pixel index
`i = 0..3`. The shader computes opposite-signed products of magnitude
`1-d²` and then cancels the unit term. In FP32, `d² < 2^-25` in every
case. Each separately rounded product reaches unit magnitude and the
subsequent addition gives zero. Explicit `fma` retains the residuals
`-dx²` and `+dy²`. After signed scaling by 2^26 the RGBA8 red and green
bytes follow 4, 36, 100 and 195 along their respective axes. The two
separate results map to blue and alpha bytes of 128.

The assertion-enabled dual-CU GSS6 replay passed all 16 pixels, API
readback, original allocation guards, retirement and context cleanup.
The checker matches both operand triples across `vfmacc.vv` and the
`vfmul.vv` → `vfadd.vv` chains in the original 107-word fragment shader.
It checks the interpolation masks and derives the image with rational
arithmetic. Operand substitutions and consuming a product before it
is defined fail the CPU checks. No ISA change was needed.

This result covers the specified finite inputs and the VS-to-FS block.
Other stage combinations, general precise-consumer invariance and default
GLES 3.2 capability reporting remain separate. Use the
[shared dual-CU model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
for the public draws.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-fused-rounding-draw-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-fused-rounding-draw
python3 -B scripts/test_native_sample_owner.py -k public_fragment
```

## Linked vertex and fragment precision

The opt-in ES 3.2 draw passes a smooth four-component result and a flat
unit multiplier from VS to FS. Both stages feed an unqualified product
into a precise addition and use the same operands in an explicit FMA.
For each axis the vertex shader uses `d = (position + 1) / 32768`. The
signed fused residuals scale to 0 or 1 at the three original vertices.
The separate results are zero. Clipping preserves the plane, so sample
centers receive the odd sixteenths from 1/16 through 7/16. The FS swaps
the axes and divides by 4096 for its own cancellation test. The red
bytes are 4, 36, 100 and 195 down the rows. Green follows the same
sequence across columns. Blue and alpha each include one separate
result from each stage and both remain 128.

The dual-CU GSS6 run passed on all 16 pixels and the public API readback.
The checker follows both matched operand triples in the original 156-word
VS and 115-word FS, verifies the smooth and flat masks, and checks allocation
guards, retirement and cleanup. The [compute edge cases](GALLIUM_COMPUTE.md#fp32-boundary-operands)
check the raw results of exceptional operands separately. These draws use
finite inputs and the existing vector ISA.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-stage-precision-draw-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-stage-precision-draw
python3 -B scripts/test_native_sample_owner.py -k public_fragment
```

## Linked five-stage precision

The 4×4 Gallium PATCHES draw links ESSL 3.20 VS, TCS, TES, GS and FS
programs with the original default uniforms, UBOs and buffer textures.
For stage index `i = 0..4`, let `d = (2i + 1) / 2^23`. The first default
uniform supplies the low bits of the first operand. The shader multiplies
`1 + d` by alternating signs of `1 - d` and cancels the signed unit.
For the separate operations, only the sum consuming the product is
marked `precise`. Each exact product is within 2^-25 of unit magnitude,
so that path gives zero. The explicit `precise` FMA gives the exact residuals
`(-1, +9, -25, +49, -81) × 2^-46`.

Mesa can encode a fused NIR operation as TGSI MAD. The tessellation
emitters load the addend into a separate destination before `vfmacc.vv`,
including when the result aliases an input or a patch load needs scratch
registers. GS transfers the three scalar operands without conversion and
uses `fmadd.s` with round-to-nearest-even. The fragment validator admits
the precise integer operations that construct the FP32 operands. Floating
modifiers and saturation remain invalid on those integer operations.
The changes use the existing ISA and require no LLVM encoding changes.

The verifier checks the original RX words for fused and separately rounded
instructions. It derives the expected bit patterns using rational arithmetic.
The first four stages each modify a distinct channel of all four RGBA32UI
outputs. FS also modifies red on attachment 2. Samples 0 and 2 of the covered
pixel carry the results. The other samples, remaining pixels and allocation
guards must keep their original bytes.

The original draws passed on the dual-CU GJP6 model. The isoline, triangle
and quad domains retired in 94,526, 103,774 and 139,576 service cycles,
respectively. Each check covered all four multisampled attachments,
retirement and producer cleanup. These are finite FP32 operand checks on
small frames. General shader invariance and product performance have
separate acceptance criteria.

The recovery case translates the first 64-byte line of the FS default
uniform view and injects a read error at its physical address. The failed
writer retains its original four attachments. The retry uses the same
device, context and Sv32 root with fresh attachments and a distinct
command and sync object. On GJP6 the first isoline draw returned `EIO`
after 79,702 service cycles. Both attachment sets retained their initial
bytes. The repeat draw retired successfully in 94,478 service cycles with
the expected sample values and acknowledged cleanup.

Use the [shared dual-CU build](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model).
Run the emitter tests in the Linux Mesa environment.

```sh
python3 -B scripts/test_tessellation_uniform_emit.py --language-negative-controls
python3 -B scripts/test_native_geometry_emit.py --negative-controls
python3 -B scripts/test_native_joint_geometry_live_oracle.py
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 \
    --ordinary-stage-precision "$domain"
done
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 \
  --ordinary-stage-precision-recovery isoline
```
