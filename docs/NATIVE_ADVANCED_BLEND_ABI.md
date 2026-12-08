# Optional native advanced blend transport

`TypedTileColorConfig.nativeAdvancedDraws` enables explicit native draw and
fragment-state payload admission. It defaults to false and requires
`advancedBlend`, `nativeSamples`, `parallelLanes` and `parallelDepth`. The
existing 64 sample/location owners, four color locations, 4x storage and
32 KiB tile capacity remain intact. Advanced arithmetic uses the independent
route described in [ADVANCED_BLEND_EQUATIONS.md](ADVANCED_BLEND_EQUATIONS.md).

Protected Gallium draws can use this transport when the driver verifies the
joint geometry profile. The default OpenGL ES context also exposes
`GL_KHR_blend_equation_advanced` when ordinary native samples and the checked
advanced blend transport are both available. The alignment-v2 product
profile retains its frozen discovery contract.

`NativeAlignmentHostConfig.requiredDiscovery` follows the custom native
configuration. With both advanced blending and descriptor preflight disabled,
it reports 72 words and GCR flags `0x7fff`. Preflight alone adds GNP1, producing
80 words and `0x17fff`; advanced binned transport requires preflight and reports
88 words, `0x1ffff`, GAB1 and GNP1. The frozen `two-cu-vga60-v2` target and strict
product runners retain the 72-word contract. An advanced-enabled custom
configuration requires separate product qualification.

## Safe discovery

Software first checks host ABI version 2 or later and reads the guaranteed
GCR1 record. Bit 15 of its flags word advertises GAB1. An absent bit means no
read of the optional block; ABI-v1 software must not read GCR1 either.

GAB1 occupies the read-only byte range `[0x4c0,0x4e0)`, immediately after the
atomic-counter command range. It is disjoint from image, frozen GDB1, storage,
uniform and texture command blocks. The full address is decoded before
register-address narrowing. Unsupported alignment, sizes, burst modes,
out-of-range addresses and every write, including a zero-strobe write, return
AXI SLVERR. Held responses retain their complete tuple. GDB1's eight words and
legacy register values remain unchanged.

| Word | GAB1 value |
|---|---|
| 0 | Magic `0x47414201` |
| 1 | Eight words |
| 2 | Payload-version mask `0x8`: explicitly defined draw and GFS payload version 3 |
| 3 | Equation mask `0x7fff`: equation IDs 0 through 14 |
| 4 | Low format mask `0xf00001ff` |
| 5 | High format mask `0xf` |
| 6 | Internal features `0x7`: parallel owners, per-sample destination RMW, ordered draw drain |
| 7 | Reserved, zero |

The format mask uses `TypedColorFormat` IDs: nine UNORM/sRGB formats and eight
floating-point formats. Integer formats are excluded. The generated
[header](../driver/opengpu_native_advanced_blend_abi.h) defines the exact
addresses, masks, independent version constants and control shifts.

`GpuHostSystemAxi` derives presence from its actual native profile's
`nativeAdvancedDraws` setting. The host requires native vertex-input routing,
protected unified commands, GCR1 and ABI version 2 or later. Constructing an
internal advanced arithmetic unit alone does not advertise this transport.

Linux initialization uses the guaranteed GCR presence bit before probing GAB1,
checks the MMIO extent and protected-command capabilities, then validates every
GAB1 word exactly. Unknown or missing version/equation/format/feature bits,
nonzero reserved fields and malformed lengths fail initialization with the
transport flag clear. The flag records native transport availability. Gallium
additionally checks the ordinary sample runtime before exposing the GL extension.

The existing Linux tessellation submission entry also checks each referenced
immutable GFS entry before enqueue. It binds admission to the discovered
transport flag, validates version pairing and advanced/ordinary controls, and
rejects integer output types or enabled integer attachments. The generated
header obtains the GFS and frame word offsets from the actual Scala layouts.
When either tag is 3, an unknown or incompatible other tag fails before enqueue.
Pairs without tag 3 retain their prior validation path; this extension gate is
not a complete C semantic preflight for legacy states. Full legacy-state
semantic preflight before any shader side effect remains required for H8.
This check does not establish shader or resource provenance. Discard-only jobs
retain their existing contract.

## Explicit payload version 3

The GTD1 draw record and GFS1 fragment-state record keep their existing
envelope version, length, offsets and canonical padding rules. Each payload
defines its own version-3 constant, independently of the internal blend-state
version. Admission requires the matching version-3 blend state and the explicit
profile opt-in. Legacy payload versions 1 and 2 continue rejecting advanced
state even on an enabled profile. A version-3 payload with version-1/2 blend
state, unknown versions or malformed controls is rejected.

Each indexed buffer retains component mask bits 26:23 and ordinary control
bits 22:0. Advanced enable is bit 27 and its equation ID is bits 31:28. An
advanced control requires ordinary blend enable at bit 0, zero factors and
ordinary equations, and an equation ID below 15. A non-advanced control uses
ordinary indexed semantics and zero high equation bits. Shared enable,
factors and equations are zero; the four blend constants remain shared.

Native draw preflight validates output types before offering a shader draw.
GFS1 validates output types before publishing any fragment state. The render
owner also checks the actual attachment kinds before starting shader work.
For the direct GTD/render path, an integer advanced attachment fails before
vertex or fragment shader launch. The Linux tessellation submission gate checks
its referenced GFS entries before enqueue. Advanced raw binned jobs now force
[GNP1 whole-job metadata preflight](NATIVE_DESCRIPTOR_PREFLIGHT.md): every GND
and referenced GFS is checked before the first frame begin/vertex launch.
Ordinary off-profile jobs retain the legacy replay-time gate. Raw callers still
must guarantee immutable publication; kernel-owned protected GNJ submission,
complete resource/code provenance and frontend reachability remain H8 work.
Indirect resource contents and runtime faults are outside metadata preflight.
These checks do not establish a global zero-shader-side-effect guarantee for
all execution errors. Existing GFS
canonical-padding error precedence remains intact. Fragment-state fetch faults
and cancellation never publish a partial state or cache entry.

Accepted draws and GFS entries retain immutable private snapshots through held
offers/results, cancellation and owner drain. Native fast cohorts drain before
an advanced general cohort starts, and the general owner drains before the
next native cohort. Completion includes child arithmetic, encoding and masked
word writes. Committed prefix writes survive cancellation; new writes are
suppressed after cancellation except already offered irrevocable work.

## Protected Gallium advanced blending

Joint geometry profile word 1 uses bit 8 for advanced blending. Linux requires
a verified GAB1 record to accept the bit and returns it with the geometry
version and capacity through the existing joint geometry DRM query.

The native fragment compiler checks that the TGSI advanced blend property
matches the original linked shader's `blend_support` mask. The protected Gallium
PATCHES draw requires the selected equation in that mask and a single floating
or sRGB target at color output zero. The framebuffer barrier waits for the
draw's completion fence.

Original ESSL passed protected DRM and Sv32 preflight for all 15 equations
across three tessellation domains, with 4×4, four-sample RGBA32F and sRGB
targets. The fixture rejects a mismatched equation before the DRM ioctl and
checks that the framebuffer barrier waits on the pending draw. The replay
oracle checks the original protected blend state, the linked shader bytes,
masked samples, active sample colors and allocation guards.

Two pairs of consecutive original Gallium PATCHES draws passed through the
framebuffer barrier in a single assertion-enabled dual-CU GJP5 context per
pair. The RGBA32F Multiply isoline draws retired in 60,981 and 60,967 service
cycles. The sRGB HSL Luminosity quad draws retired in 93,179 and 93,131. The
oracle matched the original linked programs, both draws' retained and blended
samples, allocation guards, retirement and acknowledged cleanup. Together with
the single draws below, these replays cover all 15 equations. Further
combinations of attachment format and framebuffer state remain open.

The shared dual-CU GSS6/GJP6 model at `bd1dfe20b` also passed the original
sRGB Multiply isoline pair in one context. The first and second draws retired
in 77,693 and 77,611 service cycles. The independent oracle verified the
retained sRGB samples across the barrier, the original linked programs,
allocation guards and acknowledged cleanup on this model.

Single-draw replays on the dual-CU GJP5 model at `56293b64b` also matched the
original multisampled attachments, allocation guards and acknowledged cleanup.
Use the replay command below with the listed domain and equation. Omit
`--advanced-blend-barrier` and select `--advanced-blend-srgb` for sRGB targets.

| Equation | Domain | Target | Service cycles |
| --- | --- | --- | ---: |
| `screen` | triangle | sRGB | 67,203 |
| `overlay` | quad | RGBA32F | 94,301 |
| `darken` | isoline | sRGB | 60,505 |
| `lighten` | triangle | RGBA32F | 67,679 |
| `colordodge` | quad | sRGB | 95,253 |
| `colorburn` | isoline | RGBA32F | 62,409 |
| `hardlight` | triangle | sRGB | 68,631 |
| `softlight` | quad | RGBA32F | 95,729 |
| `difference` | isoline | sRGB | 61,933 |
| `exclusion` | triangle | RGBA32F | 69,107 |
| `hsl_hue` | quad | sRGB | 93,281 |
| `hsl_saturation` | isoline | RGBA32F | 60,437 |
| `hsl_color` | triangle | sRGB | 66,557 |
| `hsl_luminosity` | quad | RGBA32F | 93,655 |

Use the Linux Mesa environment in
[Native fragment compiler reproduction](NATIVE_FRAGMENT_PRIMITIVE_COMPILER.md#reproduction).
Place `OUT` inside the topic worktree's `.artifacts/` directory.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer \
  --geometry-pixel-mask --geometry-advanced-blend --sanitize --build "$OUT/build"
for domain in 0 1 2; do
  mkdir "$OUT/advanced-$domain"
  "$OUT/build/native-five-geometry" "$OUT/build/sources" --cpu-preflight \
    "$OUT/advanced-$domain" "--ordinary-advanced-blend-$domain"
done
```

Build an assertion-enabled GJP5 model with GAB1 and replay an original shader.
The builder reads GAB1 from the finished DUT before publishing its executor
receipt. Omit `--advanced-blend-srgb` to use RGBA32F.

```sh
gjp5_advanced="$PWD/.artifacts/gjp5-advanced"
python3 -B scripts/prepare_joint_geometry_verilator.py --advanced-blend \
  --firtool "$FIRTOOL" --output "$gjp5_advanced" --jobs 4 \
  --generation-memory-mib 32768 --build-memory-mib 24576
python3 -B scripts/run_owner_bounded.py --memory-mib 12288 --timeout-seconds 14600 -- \
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --ordinary-advanced-blend isoline --advanced-blend-equation multiply --advanced-blend-barrier \
  --producer-memory-mib 6144 --timeout 14400 \
  --executor-build "$gjp5_advanced/verilator" --dut-dir "$gjp5_advanced/rtl"
python3 -B scripts/run_owner_bounded.py --memory-mib 12288 --timeout-seconds 14600 -- \
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --ordinary-advanced-blend quad --advanced-blend-equation hsl_luminosity \
  --advanced-blend-srgb --advanced-blend-barrier \
  --producer-memory-mib 6144 --timeout 14400 \
  --executor-build "$gjp5_advanced/verilator" --dut-dir "$gjp5_advanced/rtl"
```

To reproduce the sRGB Multiply pair, use the shared model from
[ordinary Gallium sample submission](SAMPLE_RATE_SHADING.md#ordinary-gallium-sample-submission).

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --ordinary-advanced-blend isoline --advanced-blend-equation multiply \
  --advanced-blend-srgb --advanced-blend-barrier --producer-memory-mib 6144 --timeout 10800 \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl"
```

## Public OpenGL ES advanced blending

The ordinary fragment compiler retains the original linked shader's advanced
blend modes from TGSI. Gallium checks the selected equation against the modes
and emits GFS payload 3 for the supported attachment. The protected submit
path keeps using the existing GAB1 validation and private program snapshots.
Verified GDB1 exposes floating-point blendability for RGBA32F.

Pinned Mesa 22.3.6 passed the ASan/UBSan preflight in its default GLES
context. The fixture rejects GL_SCREEN with a shader declaring
`blend_support_multiply` before submission. Two GL_MULTIPLY draws share the
original color image across `glBlendBarrierKHR`. The second draw masks
green, and the profile without GAB1 withholds the extension.

On the assertion-enabled dual-CU GSS6/GJP6 model at `bd1dfe20b`, the
1× RGBA32F and sRGB pairs passed independent checks of the clear, both
draws' 4×4 pixel results, allocation guards, GNY2 completions and acknowledged
cleanup. The sRGB oracle decodes the stored RGB before blending and verifies
the encoded results and retained green bytes. GLES `glReadPixels` matched
both final images.

Build the public Mesa producer and the modeled `indexed-float-depth.bin`
profile from the [indexed blend preflight](INDEXED_DRAW_BUFFER_BLEND.md#public-opengl-indexed-blend).

```sh
for format in rgba32f srgb; do
  "$OUT/producer/native-gl-vertex" --advanced-blend-preflight "$format" "$OUT/indexed-float-depth.bin"
done
```

Use the shared GSS6/GJP6 model for device replay. Set `BRIDGE` to the Docker
argv JSON that mounts the active IPC directory and launches
`native-gl-vertex --advanced-blend-live $FORMAT {ipc}/profile.bin {ipc}`
with the same attachment format as the controller.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gles-advanced-blend "$FORMAT" \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

## Gallium indexed blending

The protected Gallium PATCHES draw carries per-target enable, RGB and alpha
factors and equations, write masks, and the shared blend color in GFS payload
2. Joint color buffers accept RGBA32F, SRGB8_ALPHA8 and RGBA32UI. The clear
callback packs each sample using the attachment format and makes the write
visible before submission.

Original linked Mesa shaders passed Linux DRM and Sv32 preflight in all
three tessellation domains with a 4×4, 4-sample mixed framebuffer. The fixture
checks the exact indexed state and distinct fragment output types at ioctl
entry, the clear values and allocation guards, and a pending fence that blocks
CPU access to retained resources.

The original 4×4, four-sample draw also passed on the two-CU GJP5 model at
`b1c394a76` in all three domains. The oracle matched the indexed state,
float, sRGB and unsigned integer samples, allocation guards and acknowledged
retirement. Isoline, triangle and quad retired in 62,692, 69,390 and 95,978
service cycles respectively.

Use the Linux Mesa environment in
[Native fragment compiler reproduction](NATIVE_FRAGMENT_PRIMITIVE_COMPILER.md#reproduction).
Place `OUT` inside the topic worktree's `.artifacts/` directory.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer \
  --geometry-pixel-mask --geometry-indexed-blend --sanitize --build "$OUT/build"
for domain in 0 1 2; do
  mkdir "$OUT/blend-$domain"
  "$OUT/build/native-five-geometry" "$OUT/build/sources" --cpu-preflight \
    "$OUT/blend-$domain" "--ordinary-indexed-blend-$domain"
done
```

Use an assertion-enabled [GJP5 Verilator executor](NATIVE_TEXTURE_BINDING_CAPACITY.md#reproduction)
from matching RTL and native owner sources for device replay. The oracle checks
all four color allocations, including masked channels, masked samples and
padding, before it authorizes fence retirement and context cleanup.

```sh
for domain in isoline triangle quad; do
  python3 -B scripts/run_owner_bounded.py --memory-mib 12288 --timeout-seconds 14500 -- \
    python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --ordinary-indexed-blend "$domain" --producer-memory-mib 6144 --timeout 14400 \
    --executor-build "$gjp5_out/verilator" --dut-dir "$gjp5_out/rtl"
done
```

## Reproduction

```sh
sbt -J-Xmx2G -J-XX:ActiveProcessorCount=2 \
  'runMain opengpu.elaboration.EmitNativeAdvancedBlendAbi --check' \
  'runMain opengpu.elaboration.EmitComputeResourceAbi --check' \
  'runMain opengpu.elaboration.EmitNativeTypedGraphicsAbi --check' \
  'runMain opengpu.elaboration.EmitTypedFragmentStateAbi --check'
python3 scripts/test_driver.py
python3 scripts/test_changed_test_suites.py
python3 scripts/test_test_selection.py
```

The following source filter bounds local fixture compilation; CI discovery and
coverage are unchanged. The render case uses two actual CUs and an 8x8 bound.

```sh
sbt -J-Xmx2G -J-XX:ActiveProcessorCount=2 -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.productQualification=0 'set Test / parallelExecution := false' \
  'set Test / sources := (Test / sources).value.filter(f => Set("GpuSim.scala", "GraphicsTestResolution.scala", "Fp32ViewportStageSpec.scala", "WindowPrimitiveRecordsSpec.scala", "TypedFragmentStateReaderSpec.scala", "NativeTypedGraphicsJobReaderSpec.scala", "NativeAdvancedBlendAbiSpec.scala", "NativeAdvancedBlendCapabilitiesAxiSpec.scala", "ComputeResourceCapabilitiesAxiSpec.scala", "TypedTileRenderPipelineSpec.scala", "PrimitiveClipStageSpec.scala", "Fp32TriangleRasterStageSpec.scala", "Fp32FragmentInterpolatorSpec.scala", "Fp32SampleDepthSpec.scala", "PointLineRasterizerSpec.scala", "TypedColorFormatSpec.scala", "TypedColorBlendSpec.scala", "TypedDepthStencilSpec.scala", "TypedAdvancedColorBlendSpec.scala").contains(f.getName))' \
  'testOnly opengpu.graphics.NativeAdvancedBlendAbiSpec opengpu.graphics.TypedFragmentStateReaderSpec opengpu.graphics.NativeTypedGraphicsJobReaderSpec' \
  'testOnly opengpu.system.NativeAdvancedBlendCapabilitiesAxiSpec opengpu.system.ComputeResourceCapabilitiesAxiSpec' \
  'testOnly opengpu.graphics.TypedTileRenderPipelineSpec -- -z advanced'
```

The independent C discovery fixture checks old-profile zero-probe behavior,
the exact eight-word record and all 256 single-bit corruptions. It removes its
temporary executable when complete. Hardware regression suites use small tile
fixtures and the existing production modules; no frame-rate claim follows from
native packet admission.

The GFS C fixture covers all four locations, fifteen equations and 36 attachment
formats with an independent numeric format-class oracle, plus integer output
types, shared controls, reserved bits and version pairing. The production
scheduler/MMU C fixture uses a fake device and covers all three patch domains
and both image-addressing modes. Eleven malformed/unsupported cases per
combination leave enqueue, GPU kicks, object/context references and fences
unchanged. Twelve accepted advanced C submissions retain copied state and
revoke its PTEs on retirement; the complete suite passes 71 jobs with the
original 128-fence capacity. Empty context page-table pages may remain owned
by the VM; job allocations and live mappings retire.

The local regression passes 43 Scala cases: 42 ABI/configuration/reader/MMIO
cases and one real shared-CU render case. The latter uses two CUs with four lanes and two
warps, an 8x8 screen bound and a 4x4 tile at 4x sampling. It checks exact final
typed destination words across ordinary, advanced and ordinary draws, accepted
state snapshots and held results. Draw completion plus canonical readback takes
37,580, 142,956 and 37,509 clocks respectively. Five malformed version/equation/integer-attachment
cases launch no new vertex or fragment shader, close automatically, and permit
a subsequent healthy advanced draw with exact stored results. The existing
one-million-clock per-wait bound is unchanged. This fixture does not qualify
the alignment product's CU topology, VGA throughput or a GLES feature set.
