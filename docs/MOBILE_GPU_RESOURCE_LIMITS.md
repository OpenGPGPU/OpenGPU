# Mobile shader and framebuffer capacity contract

This expands the resource-limit gap in the [capability inventory](MOBILE_GPU_CAPABILITY_MATRIX.md).
It is an H0/H6 requirement map, not an API capability declaration. Read the
native profile's discovery records before constructing descriptors; reduced
elaborations may expose fewer slots than the Mobile target.

The normative bounds below use [GLES 3.0.6, tables 6.28 and 6.31–6.35](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf#page=285).
Values are lower bounds except the alignment ceiling. U/V/T/F identify the
implementation evidence and missing gates described below.

| Required limit | Bound | Contract |
|---|---:|---|
| MAX_VERTEX_UNIFORM_COMPONENTS | 1024 | U |
| MAX_VERTEX_UNIFORM_VECTORS | 256 | U |
| MAX_FRAGMENT_UNIFORM_COMPONENTS | 896 | U |
| MAX_FRAGMENT_UNIFORM_VECTORS | 224 | U |
| MAX_VERTEX_UNIFORM_BLOCKS | 12 | U |
| MAX_FRAGMENT_UNIFORM_BLOCKS | 12 | U |
| MAX_COMBINED_UNIFORM_BLOCKS | 24 | U |
| MAX_UNIFORM_BUFFER_BINDINGS | 24 | U |
| MAX_UNIFORM_BLOCK_SIZE | 16384 bytes | U |
| UNIFORM_BUFFER_OFFSET_ALIGNMENT | at most 256 bytes | U |
| MAX_COMBINED_VERTEX_UNIFORM_COMPONENTS | 50176 floor; formula below | U |
| MAX_COMBINED_FRAGMENT_UNIFORM_COMPONENTS | 50048 floor; formula below | U |
| MAX_VERTEX_OUTPUT_COMPONENTS | 64 | V |
| MAX_FRAGMENT_INPUT_COMPONENTS | 60 | V |
| MAX_VARYING_COMPONENTS | 60 | V |
| MAX_VARYING_VECTORS | 15 | V |
| MAX_VERTEX_TEXTURE_IMAGE_UNITS | 16 | T |
| MAX_TEXTURE_IMAGE_UNITS | 16 | T |
| MAX_COMBINED_TEXTURE_IMAGE_UNITS | 32 | T |
| MAX_RENDERBUFFER_SIZE | 2048 pixels per axis | F |
| MAX_SAMPLES | 4 | F |

The combined uniform bound is calculated per stage from that implementation's
block count × block bytes / 4 + default-block component count; larger advertised
values raise the bound. Viewport dimensions must accommodate the renderbuffer
and display dimensions as specified in §2.13.1. These are separate contracts
from texture dimensions, tile edge length and SRAM capacity.

## U: uniform storage and blocks — native boundaries checked

[Vertex](../src/main/scala/opengpu/graphics/vertex/VertexShaderStage.scala) and
[fragment](../src/main/scala/opengpu/graphics/raster/FragmentShaderStage.scala) tasks
receive the scratch base through the existing kernarg ABI. Uniform data follows
the invocation input/output prefix in GPU memory. Local payload allocation maps
only the private prefix; its spill threshold is not a uniform-storage limit.
Existing [vertex](../src/test/scala/opengpu/graphics/VertexShaderStageSpec.scala)
and [fragment](../src/test/scala/opengpu/graphics/FragmentShaderStageSpec.scala)
legacy kernarg checks preserve a scalar uniform tail. Those ordinary loads
alone do not establish checked block mappings, permissions or simultaneous
stage capacity; the native evidence below covers separate resource contracts.

GTC1/GNC2/GTO1 retain their existing contracts. The separate
[GUC1 discovery](NATIVE_UNIFORM_DISCOVERY.md) reports native uniform word-load
bounds and semantics without an API conformance claim. Ordinary CU loads alone
do not establish the binding, range,
publication and lifetime contract. The [checked uniform load service](UNIFORM_BUFFER_RESOURCES.md)
defines GUR1/GUB1 roots and read-only views, twelve stage mappings, twenty-four
bindings and default storage outside the private prefix. Its standalone checks
cover complete 16 KiB/default ranges, boundary failures, snapshots, faults and
cancellation drain for both stages. The [native binding/execution path](NATIVE_UNIFORM_BINDINGS.md)
adds task-owned uniform instructions, versioned draw/state roots and separate
128-thread vertex/fragment local/spill checks of all twelve mappings and the
final block/default words. [Concurrent native stage checks](NATIVE_UNIFORM_CONCURRENT_CAPACITY.md)
exercise both 128-thread stages against the same twenty-four-binding table at
a fixed payload budget, including Sv32 and GPU-produced mapping/view/data
publication before active draw admission. [Compact translated host checks](NATIVE_UNIFORM_HOST_OWNERSHIP.md)
cover held-completion VM lifetime, ASID remapping/restoration and accepted
root/view/data reset drain. [Typed renderer capacity checks](NATIVE_UNIFORM_RENDERER_CAPACITY.md)
cover both payload profiles at 128 threads with all sixty-four varying components
on two and four CUs, including mobile/default caches. Complete product and
full-capacity binned runtime, concurrent
reset/remapping, general coherence and rate budgets remain open.
Driver/compiler API integration remains separate. Preserve the kernarg ABI.

The current checked default view permits 1,024 components in either stage,
exceeding the GLES 3.0 fragment floor above and matching the
[GLES 3.2 per-stage default-component minimum](GLES32_STAGE_RESOURCE_LIMITS.md).
The [expanded-capacity checks](UNIFORM_BUFFER_RESOURCES.md#expanded-fragment-default-capacity)
cover loader bounds, captured execution and discovery. The earlier native
128-thread/frame checks retain their 896-component fragment scope; they are
not expanded-capacity runtime or physical evidence.

## V: stage interfaces — partial

GTC1 and GNC2 report the configured varying-slot count. Each slot contains four
raw components; the stage configurations permit up to sixteen slots. Position
and optional point size have their own output arrays. Fragment position,
front-face and optional point coordinates also have distinct ABI fields.
These hardware counts still require the specification's built-in/component
counting and linker packing rules before exposing API limits.

The default 128-thread [vertex-stage check](../src/test/scala/opengpu/graphics/VertexShaderStageSpec.scala)
exports all sixty-four user components with sixteen attributes and controlled
spill. [Typed renderer capacity checks](NATIVE_UNIFORM_RENDERER_CAPACITY.md)
verify all sixty-four staged components and actual fragment-shader consumption
in 128 lanes through both payload profiles. Those point draws use constant
per-binding attributes. [Full-width native checks](NATIVE_FULL_VARYING_INTERPOLATION.md)
add nonconstant affine and W=1/2/4 perspective triangle interpolation with
actual shader consumption of all sixty-four components in 128 fragment lanes
at 1×/4× MSAA through both payload profiles. Independent exact rational values,
fragment reciprocal W and shader checksums cover the perspective composition.
The [combined input draws](NATIVE_RASTER_CAPABILITIES.md#full-vertex-input-and-raster-boundaries)
exercise 20 flat, 8 centroid and 36 ordinary smooth components together on
single-sample targets. These draws do not distinguish centroid locations
under partial multisample coverage. Full product runtime remains pending.

The [standalone interpolator check](../src/test/scala/opengpu/graphics/Fp32FragmentInterpolatorSpec.scala)
also validates all sixty-four smooth components in a four-lane quad, including
an affine dataset with sixteen distinct attribute groups and unit reciprocal W.
Every affine value matches both the rounded rational model and a closed-form
binary reference. This fixture takes 29,836 cycles from request to output;
thirty-two serialized quads alone account for about 955,000 cycles before native
staging, shader execution and drain. This component result does not establish
native renderer throughput or a physically qualified clock.

```sh
sbt -Dopengpu.simJobs=1 'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.Fp32FragmentInterpolatorSpec -- -z "full sixty-four-component"'
```

## T: texture bindings — native endpoint and CU boundaries checked

[GTO1 word 10](NATIVE_TEXTURE_OPERATION_CAPABILITIES.md) reports thirty-two
bindings. [ShaderTextureResources.maxBindings](../src/main/scala/opengpu/graphics/texture/NativeTextureResources.scala)
defines that namespace for discovery and all three root-admission paths:
packet/captured fetch, floating sampling and size queries. Each stage binds an
independent GXR1 root; resource identity and stage tags remain checked. This
does not advertise sixty-four combined API units: API unit sharing and active
sampler accounting still require a program/binding contract.

Four focused native endpoint checks install all thirty-two distinct bindings
at once for each stage. They exercise legacy packet fetch, captured integer
fetch, floating sample and metadata-only size retirement with a binding table
ending exactly at the exclusive 4 GiB boundary. Invalid counts, full-width
indices, truncated/short limits and misalignment fail before selected binding
reads; valid binding 31 succeeds again after rejection. Both memory offers and
held results encounter backpressure. These endpoint tests remain separate from
the actual-CU qualification below.

[Concurrent native CU checks](NATIVE_TEXTURE_BINDING_CAPACITY.md) execute 128
invocations per stage with all thirty-two distinct bindings selected by shader
code. Both local-payload and controlled-spill cases pass with two real CUs,
independent stage roots, exact RGBA exports and a binding table ending at
exclusive 4 GiB. Invalid index 32 faults, peer progress, held completion and
healthy reuse also pass. This checks the native namespace through both stages;
API active-unit accounting, full target-profile host capacity, general coherence
and two-CU 640×480/60 FPS product rates remain open. Expanded four-CU capacity
checks retain their separate scope.

```sh
sbt 'testOnly opengpu.graphics.NativeShaderTextureUnitSpec -- -z "fetch all 32 resident"'
sbt 'testOnly opengpu.graphics.TextureSampleExecuteUnitSpec -- -z "admit all 32 resident"'
```

The Gallium metadata preflight accepts a 2048×2048 ASTC 2D image and cube,
a 256-layer stencil array and a 256³ RGBA8 storage image. It checks the
computed pitches, planes and allocation sizes, and rejects an oversized
axis, a nonsquare cube, a 257th layer and an array exceeding the backing
budget. The 12-level ASTC cube also checks the last face of the 1×1 mip and
rejects an extra level or face. A 256-layer RGBA8 array with four samples
accepts the exact 128 MiB backing limit, rejecting a larger backing or
mismatched storage samples. Linux ASan/UBSan passed. The test exercises
metadata and address arithmetic without allocating or rendering these images.
The Gallium callback fixture with a mock GEM allocator also passed with pinned
Mesa and DRM headers on x86 Linux GCC.

KMS and dma-buf handle queries now share the Gallium export check. The
callback fixture checks rejected exports from private typed and compressed
images, successful ordinary buffer exports, and valid mip offsets and pitches.
These cases passed GCC and ASan/UBSan on arm64 Linux.

Run in the pinned Linux Mesa build environment:

```sh
python3 -B scripts/test_gallium_resource_shapes.py
CC='cc -fsanitize=address,undefined -fno-omit-frame-pointer' \
  ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  python3 -B scripts/test_gallium_resource_shapes.py
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --geometry-compressed-textures --build "$OUT"
"$OUT/native-five-geometry" --image-extent-preflight
```

### Combined graphics resources

One original Mesa 22.3.6 Gallium `PATCHES` draw per tessellation domain passed
the ASan/UBSan submission preflight and the assertion-enabled two-CU GJP5
Verilator replay at `aada615ea` using the protected `aa9d77219` source tree.
Each 4×4, 4× MSAA draw binds all 16 vertex attributes, 16 samplers at API
units 80–95 per stage, 12 uniform blocks and 1,024 default components per
stage, and four color attachments. The independent oracle verifies the five
original programs, descriptor ranges, Sv32 permissions, attachment samples,
allocation guards, GNY2 retirement and acknowledged context cleanup.
The checked vertex emitter uses the allocated temporary registers directly,
keeping these vertex programs within the existing 512-word limit.

The same three draws passed on the assertion-enabled shared GSS6/GJP6
two-CU model with 128 KiB L2. The columns give service cycles to retirement
on each profile. These small draws establish resource capacity only.

| Domain | GJP5 | GJP6 |
| --- | ---: | ---: |
| Isoline | 81,958 | 107,386 |
| Triangle | 95,116 | 120,578 |
| Quad | 127,280 | 152,674 |

Use the [shared model and pinned Mesa setup](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model).
Set `DUT` to its output directory for the GJP6 replays below. The
[GJP5 setup](NATIVE_TEXTURE_BINDING_CAPACITY.md#six-stage-checked-texture-namespace)
applies to the earlier revisions. Run the preflight in the pinned Linux
environment and the guarded replay with the matching executor.

```sh
OUT="$(mktemp -d "$PWD/.artifacts/p25-combined.XXXXXX")/build"
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --geometry-attribute-capacity --geometry-sampler-arrays --build "$OUT"
for domain in 0 1 2; do
  mkdir -p "$OUT/domain-$domain"
  "$OUT/native-five-geometry" "$OUT/sources" --cpu-preflight "$OUT/domain-$domain" \
    "--ordinary-sampler-array-attributes-$domain"
done
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 \
    --ordinary-sampler-array-attributes "$domain"
done
```

### Linked varyings and Gallium resource queries

The original Mesa 22.3.6 triangle draw at `f0253bd4a` passed on the dual-CU
GJP5 Verilator executor at `aada615ea`. The GS exports position and 60 flat
components to the FS, with location 14 unused and location 15 active. The
4×4 draw uses 16 vertex attributes and four 4× MSAA color attachments. It
retired in 79,871 service cycles. The independent oracle verified all four
images, their allocation guards and acknowledged context cleanup.

The GJP5 replay at `5e60b0b17` combined the same interface and attachments
with 16 bound sampler units, dynamic indexing, 12 UBOs and 1,024 default
uniform components in each graphics stage. It retired in 97,938 service
cycles. The independent oracle verified all five sampler arrays, their
Sv32 access permissions, the rendered images, guards and acknowledged
cleanup.

The Gallium vertex-buffer inquiry now derives its slot count from the same
verified profile as vertex binding. The joint route reports 16 buffer
bindings and 16 packed input and output vectors per tessellation or geometry
stage. The checked texture profile reports 16 sampler units per stage through
those stage queries. This is the Mesa linker's per-stage unit count.

The same triangle draw passed with 16 vertex bindings at `74a29c3af` and
retired in 99,084 service cycles. Bindings 0–14 reference separate offsets
into one interleaved attribute GEM and binding 15 supplies position. Linux
ASan/UBSan preflight and independent GND1/Sv32 checks verified the 15 read-only
aliases and each view's remaining length. The replay matched all four images
and their allocation guards, with acknowledged retirement and context cleanup.
The shared GJP6 model passed the 16-binding draw in 126,654 service cycles,
including the 15 read-only aliases, all five stages and 60 linked components.
The [maximum input and output patch replays](TESSELLATION_EXECUTION_GAPS.md#joint-qualification-results)
and [uniform rebinding draws](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-mesa-uniform-sharing-and-rebinding)
cover the 32-vertex layouts and 60 original UBO references across all stages.

The five-stage compiler regression passed ABIs 5, 7 and 10 and verified the
GS Layer load at its resolved warp-relative address. The scalar GS controls
accept exactly 64 components per vertex and 1,024 per invocation, and reject
either bound exceeded. The public GLES 3.1 complete resource-limit and
linked stage-interface preflights are recorded in
[Public GLES 3.1 resource limits and stage interfaces](#public-gles-31-resource-limits-and-stage-interfaces).

Run the preflight in the pinned Linux Mesa environment. Use the shared
GJP6 executor for the device replay. The draws at `f0253bd4a` and
`5e60b0b17` use the same replay option at their respective revisions.

```sh
mkdir -p .artifacts
OUT="$(mktemp -d "$PWD/.artifacts/p25-linked.XXXXXX")"
python3 -B scripts/test_gallium_resource_shapes.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_geometry_emit.py --negative-controls
python3 -B scripts/test_native_five.py --sanitize --negative-controls --build "$OUT/five"
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --geometry-pixel-mask --geometry-attribute-capacity --geometry-varying-capacity --build "$OUT/build"
mkdir "$OUT/session"
"$OUT/build/native-five-geometry" "$OUT/build/sources" --cpu-preflight "$OUT/session" \
  --ordinary-varying-capacity
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 \
  --ordinary-varying-capacity
```

### Focused RTL resource boundaries

All 21 focused tests passed. Both shader stages exercised 32 resident
texture bindings and rejected overflow before dependent reads. Uniform
loads covered complete TCS, TES and GS tables, malformed roots, read-only
views, full-width selectors and the exclusive 4 GiB end. Image tests
covered 2,886 address cases including 450 exact 4 GiB ends, invalid
descriptor ranges and healthy reuse. Those large extents are address
calculations. The original device draws use 4×4 targets.

The patch store accepted 32 × 61 + 96 = 2048 components. A write past
either region failed without changing the first or last word of either
region. Both 32 × 64 + 1 and 32 × 61 + 97 failed admission. The geometry
assembler accepted 256 × 4 and 16 × 64. It rejected 41 × 25, including
the case with 24 ordinary components and one built-in.

Use the [local toolchain](LOCAL_QUALIFICATION_ENVIRONMENT.md#host-toolchain-macos-arm64).

```sh
sbt -batch -Dopengpu.simJobs=2 'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.NativeShaderTextureUnitSpec opengpu.graphics.TextureSampleExecuteUnitSpec -- -z "32 resident" -z "ordinary sampler arrays"' \
  'testOnly opengpu.graphics.ShaderUniformLoadUnitSpec -- -z "exclusive 4 GiB" -z "full-width selection" -z "malformed roots" -z "full TCS/TES roots" -z "full geometry uniform capacity"' \
  'testOnly opengpu.graphics.TextureImageAddressUnitSpec opengpu.graphics.TextureImageBindingUnitSpec -- -z "address pitched image" -z "enforce configured dimensions" -z "own exact 4 GiB"' \
  'testOnly opengpu.graphics.GeometryOutputAssemblerSpec opengpu.graphics.tessellation.TessellationPatchStoreSpec'
python3 -B scripts/test_native_joint_geometry_live_oracle.py
```

### Public GLES vertex attributes

Mesa 22.3.6 returns 16 from `glGetIntegerv(GL_MAX_VERTEX_ATTRIBS)` on the
protected sample route and 8 on the legacy route. The combined ES 3.1
profile also reports `GL_MAX_DRAW_BUFFERS` and `GL_MAX_COLOR_ATTACHMENTS`
as 4, `GL_MAX_TEXTURE_SIZE` 2048, `GL_MAX_3D_TEXTURE_SIZE` and
`GL_MAX_ARRAY_TEXTURE_LAYERS` 256, `GL_MAX_VERTEX_ATTRIB_BINDINGS` 16,
`GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET` 2047, `GL_MAX_VERTEX_ATTRIB_STRIDE` 2048,
`GL_MAX_UNIFORM_BLOCK_SIZE` 16384, `GL_MAX_TEXTURE_IMAGE_UNITS` 16 and
gather offsets −8..7 through the public API
(`--public-gles31-resource-limits-preflight`); combined texture units
report 112 and uniform buffer bindings 72. The complete per-stage,
combined, varying, compute, atomic and storage bounds and the linked
program-interface queries are recorded in
[Public GLES 3.1 resource limits and stage interfaces](#public-gles-31-resource-limits-and-stage-interfaces). The GSS1 through GSS5
CPU preflights compile and link the original GLES shaders through Mesa,
bind all 16 attributes and reject attribute index 16 with
`GL_INVALID_VALUE`. Each draw reaches the original protected submitter
with 16 separate GEMs and exact read-only ranges.

The assertion-enabled dual-CU GSS4 Verilator replay at `ff40d09e0` matched
every RGBA8 pixel in the 4×4 draw. Fifteen scalar attributes contribute
to the fragment color and the sixteenth supplies clip position. The
independent oracle checked the original shader bytes, Sv32 permissions,
the rendered image, guards, GNY2 completion and acknowledged context
cleanup. The GLES `glReadPixels` call matched the same device output
after the fixture transferred the verified bytes back to the original
renderbuffer GEM.

In the pinned Linux Mesa environment, add the configured shared libraries
to `LD_LIBRARY_PATH` and build the public GLES producer. An invocation
without a profile checks the legacy query. A modeled GSS4 profile also
exercises the original GLES draw and protected submitter on CPU.

```sh
mkdir -p .artifacts
OUT="$(mktemp -d "$PWD/.artifacts/p25-gl-vertex.XXXXXX")"
export LD_LIBRARY_PATH="$OPENGPU_MESA_BUILD/src/mapi/shared-glapi:$OPENGPU_MESA_BUILD/src/mapi/es2api${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
python3 -B scripts/test_native_five.py --public-gl-vertex-producer --sanitize --build "$OUT/producer"
"$OUT/producer/native-gl-vertex"
PYTHONPATH=scripts python3 -B -c 'import sys; from pathlib import Path; from owner_resource_contract import SAMPLE_RASTER_MASK_WORDS; from test_gallium_sample_graphics_bridge import profile; Path(sys.argv[1]).write_bytes(profile(SAMPLE_RASTER_MASK_WORDS))' "$OUT/gss4.bin"
"$OUT/producer/native-gl-vertex" "$OUT/gss4.bin"
```

Prepare the matching GSS4 `native-sample` executor following the
[sample owner preparation](SAMPLE_RATE_SHADING.md#complete-sample-owner-preparation)
with `--sample-raster-mask --inline-assertions`. Set `BRIDGE` to a JSON
argument vector that launches the producer with the observed `profile.bin`
and the session directory as its arguments. For a Linux container, mount
`{ipc}` as its writable session directory and mount the producer and its Mesa
libraries read-only. Pass the same container name to the controller and
forward `OPENGPU_NATIVE_HOST_TIMEOUT` to the producer.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-vertex-capacity \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public GLES draw buffers and color attachments

The protected ordinary GSS profile supplies the Gallium render-target
and fragment-output capacities. Mesa 22.3.6 reported
`GL_MAX_DRAW_BUFFERS_EXT = 4` and `GL_MAX_COLOR_ATTACHMENTS_EXT = 4`
on the modeled GSS1–GSS5 profiles. The legacy GLES context reported one
for each query. The producer uses `glDrawBuffersEXT` and rejects a fifth
draw buffer and a fifth color attachment through Mesa validation.

The four-target fixture binds separate RGBA8 renderbuffers. Its fragment
shader writes a different permutation of the sixteen-attribute draw's
color to each `gl_FragData` output. A CPU preflight also selects only
slots 1 and 3 through `GL_NONE`, verifies scissored clears in both
renderbuffers, and checks that `gl_FragColor` reaches the protected
submitter with the exact active slot mask.

The assertion-enabled dual-CU GSS4 Verilator replay at `1b926d704`
verified the original shader bytes, all sixteen vertex bindings and
four separate writable RGBA8 renderbuffers. The independent oracle
matched all 64 pixels and checked Sv32 permissions, allocation guards,
GNY2 retirement and acknowledged context cleanup. GLES `glReadPixels`
then matched the device bytes in each original renderbuffer. The replay
used 4×4 renderbuffers at one sample per pixel. The single-renderbuffer
vertex-capacity replay also passed at the same revision.

Use the [public GLES producer build and GSS4 setup](#public-gles-vertex-attributes).
Run the four-target and sparse-target CPU preflights with the modeled GSS4
profile:

```sh
"$OUT/producer/native-gl-vertex" --draw-buffers "$OUT/gss4.bin"
"$OUT/producer/native-gl-vertex" --sparse-draw-buffers "$OUT/gss4.bin"
python3 -B scripts/test_gallium_resource_shapes.py
```

Set `BRIDGE` to launch `native-gl-vertex --draw-buffers` followed by the
observed profile and IPC directory. Then run the four-target replay:

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-draw-buffers \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public GLES varying capacity

The checked ordinary GSS frame record supplies the varying slot limit to
Gallium and the native compiler. Mesa 22.3.6 reported
`GL_MAX_VARYING_VECTORS = 16` on the modeled GSS1–GSS5 profiles and rejected
a seventeenth active vector at link time. The legacy context reported eight.

The original GLES program passes sixteen `vec4` values from sixteen vertex
bindings into four distinct RGBA8 outputs. It evaluates perspective
interpolation at pixel centers with clip W values of 1, 2 and 4 in an 8×8
viewport. The render area is 4×4 at one sample per pixel. The protected
submission uses all 64 smooth components. Reusing nearby warp-relative
payload addresses fits the submitted vertex and fragment programs in 411
and 369 words respectively.

The assertion-enabled dual-CU GSS4 Verilator replay at `af2b4b87c`
matched all 64 RGBA8 pixels against a rational perspective-interpolation
reference. The independent checks verified the original shader and vertex
bytes, Sv32 permissions, allocation guards, GNY2 retirement and
acknowledged context cleanup. The public GLES readback matched each of the
four original renderbuffers.

Use the [public GLES producer build and GSS4 setup](#public-gles-vertex-attributes).
Run the modeled profile preflight:

```sh
"$OUT/producer/native-gl-vertex" --varying-capacity "$OUT/gss4.bin"
```

Set `BRIDGE` to launch `native-gl-vertex --varying-capacity` with the observed
profile and IPC directory as its next two arguments. Run the RTL replay:

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-varying-capacity \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public GLES default uniform capacity

Mesa 22.3.6 reported 256 for both `GL_MAX_VERTEX_UNIFORM_VECTORS` and
`GL_MAX_FRAGMENT_UNIFORM_VECTORS` on the modeled GSS1–GSS5 profiles.
Programmable GLES uses the Gallium limit without the fixed-function
clip-plane and alpha-test reservations. `scripts/stage_mesa_opengpu.sh`
applies the pinned Mesa state-tracker patch. Mesa linked both 256-element
`vec4` arrays and rejected 257 active vectors independently in each stage.
The fixture checked uniform reflection and uploaded all 4 KiB per stage
with `glUniform4fv`.

The assertion-enabled dual-CU GSS4 Verilator replay at `4609c5e0c`
verified the original uploads and their private, read-only snapshots
through the GUR1 roots, GUB1 ranges and actual Sv32 leaves. The two stages
used distinct storage with no overlap with writable ranges. The draw used
sixteen vertex bindings and read the first and last vector in each shader.
An independent pixel reference and GLES `glReadPixels` matched all 64 RGBA8
pixels in the four 4×4 single-sample renderbuffers. Allocation guards,
GNY2 retirement and acknowledged context cleanup passed.

Use the [public GLES producer build and GSS4 setup](#public-gles-vertex-attributes).
Run the modeled profile preflight and the production Mesa staging test.

```sh
"$OUT/producer/native-gl-vertex" --default-uniform-capacity "$OUT/gss4.bin"
python3 -B scripts/test_mesa_uniform_index_patch.py --mesa "$OPENGPU_MESA_DIR" --out "$OUT/mesa-stage"
```

Set `BRIDGE` to launch `native-gl-vertex --default-uniform-capacity` with
the observed profile and IPC directory as its next two arguments. Run the
RTL replay.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-default-uniform-capacity \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public GLES 3.1 uniform blocks

Mesa 22.3.6's default OpenGL ES 3.1 context on the shared GSS6/GJP6
profile exposes the fragment and vertex std140 block bindings. The fragment
fixture uploads `Tint { vec4 value; }` at binding 0 and multiplies the sampled
1×1 white texture by it; the vertex fixture uploads `Shift { vec4 offset; }`
and shifts the drawn rectangle. Both draws produce the exact green/black 4×4
RGBA8 output and match `glReadPixels`.

The producer submit checks assert the captured uniform plan before submission:
exactly one active program block on the matching stage at offset 0 with a
16-byte range, the other stage inactive, a valid original GEM handle that
differs from the sampled texture handle, and the original uploaded block
words. Both preflight submissions and the assertion-enabled dual-CU shared
GSS6/GJP6 live replays pass, verifying the captured descriptor ranges,
surviving pixels, API readback, allocation guards, retirement and
acknowledged context cleanup. These two draws exercise one block per stage
through the live sample path; the complete public ES 3.1 limit queries and
linked stage interfaces are recorded in
[Public GLES 3.1 resource limits and stage interfaces](#public-gles-31-resource-limits-and-stage-interfaces).

Use the [public GL producer build and GSS6/GJP6 setup](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw).

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-uniform-block-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-uniform-block-draw --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-vertex-uniform-block-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-vertex-uniform-block-draw --timeout 10800
```

### Public GLES 3.1 uniform-buffer alias and last-binding draw

The public GLES 3.1 ubo-alias-limit draw (`--public-gles31-ubo-alias-limit-draw`)
uploads one 32,768-byte original GEM holding two 16 KiB std140 blocks whose last
`vec4` component `.w` is 1.0 at offset 0 and 0.5 at offset 16,384. The fragment
shader declares blocks at API bindings 0 and 71, and `glBindBufferRange` maps
the same GEM to binding 0 at offset 0 and to the last binding 71 at offset
16,384 with 16 KiB ranges aligned to the reported 64-byte alignment. Reading
`value[1023].w` from each block produces `(255, 128, 0, 255)` at every pixel.
The API assertions check 72 maximum uniform-buffer bindings, 16,384-byte block
size and 64-byte alignment, reject binding 72, misaligned offsets 32/96 and
zero size with `GL_INVALID_VALUE` while preserving bindings 0/71, and accept an
aligned 128-byte offset on an unused binding. The oracle asserts that captured
per-stage active block descriptors share one original GEM with offsets 0 and
16,384 and 16 KiB sizes, that the protected GUR1 root maps two fragment blocks
and the vertex stage has none, and that two distinct private GUB1 copies hold
the exact uploaded block bytes. It also checks all pixels, API `glReadPixels`
readback, allocation guards, retirement and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-ubo-alias-limit-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-ubo-alias-limit-draw --timeout 10800
```

### Public GLES 3.1 full ordinary-resource combination draw

The public GLES 3.1 full-resource-combo draw
(`--public-gles31-full-resource-combo-draw`) uses dynamic fragment sampling
in one protected 4×4 draw. Sixteen float `vec4` vertex attributes from
sixteen original buffers feed sixteen smooth `vec4` varyings (all 64
components active, flat mask 0). Twelve fragment std140 uniform blocks
occupy 64-byte-aligned 16-byte ranges in one 768-byte original GEM with
twelve distinct private GUB1 snapshots. The 256 fragment default `vec4`
uniforms provide all 1024 components in a 4096-byte snapshot. A dynamically
indexed `sampler2D textures[16]` array captures sixteen distinct RGBA8
views and texels and selects unit 15 for one TEX. The four RGBA8 targets
selected by `glDrawBuffers(4)` receive the colors `(208, 8, 9, 10)`,
`(23, 24, 25, 26)`, `(39, 40, 41, 42)` and `(40, 41, 42, 42)`. The oracle
asserts the captured attribute/binding descriptors, 64-component varying mask,
twelve UBO descriptors and GUR1/GUB1 roots, full default uniform upload and
snapshot, all sixteen texture view records/texels and sampler-array selector
instruction, four attachment descriptors and pixels, API `glReadPixels`
readback, allocation guards, retirement and acknowledged cleanup. This
fragment-only resource configuration passed live replay on the shared
model. The [dual-stage draws](#public-gles-31-dual-stage-resource-draws)
below cover all sixteen sampling instructions per stage.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-full-resource-combo-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-full-resource-combo-draw --timeout 10800
```

### Public GLES 3.1 dual-stage resource draws

Three 4×4 single-sample draws passed protected submission and live replay on
the assertion-enabled dual-CU GSS6/GJP6 model. They link 16 vertex buffers
and 16 `vec4` attributes to 64 smooth varying components and four RGBA8
outputs. Each stage reads the first and last components of its own 4 KiB
default array and the final word at byte offset 16380 in each of twelve
16 KiB std140 blocks. The 24 disjoint windows share one buffer and use
bindings 48–71 in permuted order. Mesa rejects a misaligned offset and
binding 72 while preserving the valid bindings. The independent check reserves
the complete original allocation, including each 64-byte gap, against writable
views, other inputs and private snapshots. CPU tests reject even a four-byte
desktop GL index snapshot aliased into the padding.

The `resources` and `indexed` draws sample the same sixteen 2×1 textures
on units 96–111 in opposite orders. The `split` draw binds 32 distinct
texture allocations. The vertex shader reads units 0–15 and the fragment
shader reads units 111–96. Each stage samples slots 0–7 at
`s = 0.25` and 8–15 at `s = 0.75`. The emitter reuses texture parameters
only for matching immediate 2D coordinates, swizzles and TEX or TXL
operations, including explicit LOD. Separate input and output cursors,
direct temporary operands and five-bit vector immediates keep these
programs at 502 vertex words and 510 fragment words within the existing
512-word limit per stage. The emitter also rejects undeclared samplers
and oversized shaders without publishing a partial program.

| RGBA8 target | Shared textures | Split textures | Indexed operation | Mask | Indexed draw at (0,1) and (0,2) |
|---|---|---|---|---|---|
| 0 | (210,8,45,238) | (210,8,45,238) | ADD | 15 | (242,72,117,238) |
| 1 | (218,24,125,190) | (218,24,157,222) | SUBTRACT | 13 | (186,64,53,9) |
| 2 | (39,40,41,42) | (39,40,41,42) | REVERSE_SUBTRACT | 15 | (0,24,31,51) |
| 3 | (40,41,42,42) | (40,41,42,42) | Disabled | 7 | (40,41,42,9) |

The operations in the table apply to RGB. Target 0 takes source alpha,
target 1 retains destination alpha, target 2 adds alpha and target 3
masks alpha writes. The scissor admits rows 1 and 2. Only column 0 passes
both depth LESS and stencil EQUAL. All other pixels retain the clear
color `(32,64,72,9)`. Stencil inverts on pass, zeros on depth failure and
increments on stencil failure. The oracle checks the resulting D24S8 rows
`fe800000 00400000 03ffffff 03400000` and both untouched outer rows.

All three draws check original and private uniform bytes, read-only mappings,
shader offsets, all 32 sample instructions, 64 color pixels, API readback,
allocation guards, retirement and acknowledged cleanup. The split inputs
add four to each fragment texture's red byte. Two sums of eight samples
therefore increase blue and alpha on target 1 by 32. The independent
texture check rejects missing, reordered, offset, aliased and writable
allocations, including writable bytes beyond the sampled texels.

The fourth draw (`msaa`) passed on the same dual-CU model with 32
distinct textures, indexed blending, D24S8 and four samples per pixel.
Inverted half coverage keeps samples 2 and 3. Only those samples in rows
1 and 2 undergo depth and stencil testing. Passing samples on target 1
store `(186,64,85,9)`. The oracle matched all 256 RGBA8 samples and 64
D24S8 samples, including untouched samples. The draw retired in 102,323
service cycles.

A second protected command in the same context resolved the original
color attachment 1 into a green 6×6 renderbuffer. The scissor limited
the write to 4×3 at the origin. Two covered and two clear samples gave
`(109,64,79,9)` at (0,1) and (0,2). The other ten resolved pixels kept
the clear color and all 24 pixels outside the rectangle stayed green.
The original read-only source, 48 resolved bytes, allocation guards,
`glReadPixels`, retirement and acknowledged cleanup all matched. These
draws exercise constant sampler indices and RGBA8 color targets. Other
formats and transfer paths have separate acceptance criteria.

Use the [shared model and pinned Mesa setup](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model).
Set `DUT` to the model output directory. Run the emitter test on Linux
with `OPENGPU_MESA_DIR` pointing to Mesa 22.3.6.

```sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_tessellation_uniform_emit.py --language-negative-controls
python3 -B scripts/test_native_sample_owner.py
for variant in resources indexed split msaa; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    "--public-gles31-dual-stage-$variant-draw-preflight" --timeout 10800 || exit
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    "--public-gles31-dual-stage-$variant-draw" --timeout 10800 || exit
done
```

### Default GLES version and storage reporting

The combined two-CU GSS6/GJP6 screen negotiated GLES 3.1 and ESSL 3.10
without a version override. A request for 3.2 failed with
`ST_CONTEXT_ERROR_BAD_VERSION` and left the original context current.
The indexed extension list included OES geometry and tessellation,
excluded the Android extension pack and robust buffer access behavior,
and rejected the first index past the list with `GL_INVALID_VALUE`.

The preflight compared 24 public queries with Gallium. The pinned Mesa
overlay lets ES 3.1 query storage limits for its OES geometry and
tessellation stages. Each of those queries previously used a desktop
feature check that could reject a supported query with `GL_INVALID_ENUM`.

| Stage | Shader storage blocks | Image uniforms | Atomic counters | Counter buffers |
| --- | ---: | ---: | ---: | ---: |
| Vertex, tessellation control, tessellation evaluation, geometry and fragment, each | 0 | 0 | 0 | 0 |
| Compute | 4 | 4 | 8 | 1 |

Three fragment programs separately read a storage block, image or
atomic counter. Each failed to link with the corresponding limit
diagnostic. A compute shader using all three linked successfully.

On the separate [GSS7/GJP6 fragment buffer profile](SHADER_IMAGE_EXECUTION.md#public-gles-fragment-buffers),
the fragment stage reports four storage blocks, eight counters and one
counter buffer. With the [fragment image interface](SHADER_IMAGE_EXECUTION.md#public-gles-fragment-images),
it also reports four image uniforms. The other stages keep the limits
above. Two default GLES 3.1 draws checked SSBO and counter results,
image updates and pixel readback. GLES 3.2 has additional requirements.

The default context also reported attachmentless framebuffer limits of
2048 per axis, 256 layers and four samples. Negative and one-past-limit
parameters returned `GL_INVALID_VALUE` without changing the last valid
value. The axis limits were metadata checks. A 4×4 framebuffer was
complete for each combination of 1, 2 or 256 layers with 0, 2 or 4
requested samples. The zero setting selects ordinary single sampling.
[Two-layer query draws](VISIBILITY_QUERIES.md#public-query-and-fence-ordering)
exercise the device separately.

On the same model the default GLES 3.1 context ran an ESSL 3.10 runtime
gather and four independent offsets. All four output pixels were
`(40,46,40,26)`. A separate `sampler2DMS` draw selected samples 0–3
of one seeded texel and returned red values 21, 32, 43 and 54. Both
checked the protected allocations, device results, public readback,
retirement and context cleanup. The sample values were seeded in the
original texture allocation.

Use the [shared model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
and pinned Mesa environment with `OPENGPU_ES32_VERSION` unset.

```sh
for mode in resource-limits-preflight runtime-gather multisample-texture-fetch; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles31-$mode" || exit
done
```

### GLES framebuffer admission

The pinned Mesa overlay requires a renderbuffer edge of at least 2048,
both viewport dimensions at least as large as that edge and at least four
samples for GLES 3. The state tracker derives all three dimensions from
the same 2D texture limit. Reducing that limit to 2047 or independently
removing format support for sample counts of four and above rejected
explicit ES 3.0, 3.1 and 3.2 requests. Each minimum ES 2.0 request
returned ES 2.0.

The restored ES 3.2 context reported a 2048 renderbuffer limit, 2048 on
both viewport axes and four samples. For 2049×1 and 1×2049 at (-1, -2),
the viewport clamped the long axis to 2048 while the scissor box retained
2049. Both retained their origin. This checks API state only. Native
rasterization, backing storage and resolve at the maximum remain open.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
  --timeout 10800 --public-gles32-resource-bounds-preflight
```

### GLES varying admission

OpenGPU bounds shared varying slots by both vertex outputs and fragment
inputs. The pinned Mesa overlay also checks each effective limit for all
GLES contexts. Reducing just the shared capacity to 14 vectors, vertex
outputs to 60 components or fragment inputs to 56 components rejected
explicit ES 3.0, 3.1 and 3.2 requests. A minimum ES 2.0 request returned
ES 2.0 in each case.

With 64 vertex output components and 60 fragment input components, ES 3.1
and 3.2 reported 15 shared vectors. ESSL 3.10 and 3.20 linked 15 active
vec4 varyings and rejected 16 at the fragment input limit. The original
ES 3.2 context retained 16 vectors. These checks inject Gallium limits
and cover context creation, queries and linking without rendering on RTL.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
  --timeout 10800 --public-gles32-resource-bounds-preflight
```

### GLES default uniform admission

The pinned Mesa overlay checks the effective vertex and fragment default
uniform component counts in the common GLES version calculation. This
applies to all GLES contexts built with that overlay. A vertex limit of
1,023 or a fragment limit of 895 rejected each explicit ES 3.0, 3.1 and
3.2 request. A minimum ES 2.0 request returned ES 2.0. Each test reduced
only one Gallium stage and restored the original 3.2 context.

At the exact minima of 1,024 vertex and 896 fragment components, ES 3.1
and 3.2 reported 256 and 224 vectors. ESSL 3.10 and 3.20 each linked both
arrays together. Their last vectors retained independent values after
updates and the one-past locations returned -1. Adding one active scalar
to either stage failed linking with the corresponding stage diagnostic.
The normal OpenGPU profile still provides 1,024 components per stage.
These are context, linker and API checks with injected limits. They do
not execute the reduced-limit shaders on RTL.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
  --timeout 10800 --public-gles32-resource-bounds-preflight
```

### GLES uniform block alignment

The pinned Mesa state tracker checks OpenGPU GLES uniform buffer alignment
before enabling uniform blocks. Mesa tests range offsets with a bit mask,
so alignment must be a power of two. The original source offset must also
be word aligned. The ES limit permits at most 256 bytes. The normal device
reports 64 bytes. The copied private block has its own 256-byte alignment.

The public resource preflight replaced one Gallium limit per context.
Alignments of 0, 2, 96 and 512 bytes and a 16,383-byte maximum block each
rejected explicit ES 3.0, 3.1 and 3.2 requests. Automatic negotiation
returned ES 2.0 in all five cases. At 256-byte alignment, ES 3.1 and 3.2
both accepted a 16 KiB range starting at byte 256 on binding 71. Rebinding
at byte 64 raised `GL_INVALID_VALUE` and preserved the original start and
size. Restoring the first context restored its 64-byte alignment.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
  --timeout 10800 --public-gles32-resource-bounds-preflight
```

### GLES 3.2 capability checks

The OpenGPU GLES 3.1 and 3.2 profiles require compute shared
and storage atomics, integer image atomics, R32F image exchange,
indirect dispatch, texture gather and multisample texture access. The
joint GLES fixture declares GCI1 and validates its register values even
for direct dispatch. The resource bounds preflight masks each driver feature
on a fresh screen and checks that both context requests fail with a
version error. All seven reduced screens retain Gallium compute and
create a GLES 3.0 context without the image atomic extension.

Image atomics are optional in GLES 3.1. The pinned Mesa 22.3.6 extension
table always exposes `GL_OES_shader_image_atomic` at that version, so
OpenGPU checks both image features before offering this profile. The
preflight compiles and links a compute shader with R32UI atomic add and
R32F exchange using the ESSL 3.10 extension and ESSL 3.20 core builtins.
The same 3.10 shader fails compilation without the extension. A separate
[dual-CU replay](COMPUTE_RESOURCES.md#public-compute-image-atomics)
dispatches both variants with eight texels and SSBO readback.

Reproduce the full-profile indirect dispatch with

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --resource-bounds --timeout 10800 --public-gles31-compute-bounded-indirect
```

With no version or extension override, a minimum ES 2.0 request on the
combined GSS7/GJP6 resource model negotiated GLES 3.2 and ESSL 3.20.
Ordinary, robust and subsequent ordinary contexts all passed. The
[extension checks](#gles-extension-discovery-and-execution) cover both
enumeration APIs, version fallback and ESSL directives. None of these
contexts exposed `GL_KHR_robust_buffer_access_behavior`.

Mesa 22.3.6 uses Gallium's independent blend enable, independent blend
function and compressed/plain image copy capabilities. The public replay reads the indexed blend and texture format
tables from the model. Reset queries require unified reset and an affirmative
Linux context reset support query. The native host fixture derives the
query result from the same capability bit as the Linux ioctl.

The ES path checks effective limits after Mesa reserves any
SSBO slots for emulated counters. Fragment and compute each need four
storage blocks, four image uniforms, eight counters and one counter
buffer. The combined limits must allow at least eight counters and four storage
blocks. Each storage block must support 128 MiB and the required binding
alignment must be positive and at most 256 bytes.
The image flags require the ES typed image limits and a positive
`PIPE_COMPUTE_CAP_IMAGES_SUPPORTED` result. The driver requires both image
backing support and protected dimension queries (GET_PARAM 19). This check does
not establish desktop formatted stores or full image operation coverage.

On the combined two-CU GSS7/GJP6 model, withholding any of the four
capabilities above, dimension queries or SSBO alignment, reducing any of the eight limits
by one, or removing all fragment storage caused an explicit 3.2 request
to fail with `ST_CONTEXT_ERROR_BAD_VERSION`. The original context stayed
current. Both default 3.1 and explicit 3.2 rejected the same twelve
reduced configurations (24 requests). Six reduced compute resources to
1023 default uniform components, 11 uniform blocks, three storage blocks,
three image uniforms, seven atomic counters or zero counter buffers.
Six kept the stage limits intact and set combined counters to seven,
combined storage blocks or output resources to three, storage block size
to one byte below 128 MiB, or binding alignment to zero or 512 bytes.
A zero Gallium combined storage-block cap retains its stage-derived default.

The OpenGPU ES 3.1 runtime checks the compute limits returned by both
advertised Gallium IR paths (TGSI and NIR). Reporting two dimensions
instead of three or reducing one axis or scalar limit by one rejected
36 context requests across default ES 3.1 and explicit ES 3.2. Returning
one byte less than required for any of the five queries, with all native
values intact, rejected 20 more requests. The original context stayed
current throughout. Both versions accepted the
exact minima together and reported them through the public GL queries.
Grid counts were 65,535 per axis, local sizes were (128, 128, 64),
the total invocation limit was 128 and shared memory was 16,384 bytes.
These are discovery checks. The per-axis maxima do not override the
total invocation limit. Reproduce with the combined resource model.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
  --timeout 10800 --public-gles32-resource-bounds-preflight
```

With all four fragment storage limits set to zero, default 3.1 still
reported zero for those four queries and retained four compute storage
blocks, four images, eight counters and one counter buffer.
Withholding image dimensions gave automatic requests GLES 3.1 and ESSL
3.10 with four compute image uniforms. The ES 3.1 controls for exact
compute and sampler minima omit the dimension query.

`OPENGPU_ES32_VERSION=0` disables the 3.2 checks. Leaving it unset or
setting it to `1` selects the same capability checks. Neither selection
allows a 3.2 request without image dimensions. Restoring full discovery
with the variable unset allowed 3.2 again.

Only the native test producer builds Mesa with `OPENGPU_TEST_GSS6`.
Its `test-gss6` selector preserves old draw fixtures with zero fragment
storage. The preflight accepted that simulated profile and rejected the
selector on the combined screen. Legacy tests do not qualify GLES 3.2.

The [two-CU image draw](CONTEXT_ROBUSTNESS.md#robust-fragment-image-boundaries)
verified units 0, 64, 128 and 191 through the original images and rejected
unit 192. This exercises four active fragment images. On the same combined
GSS7/GJP6 model the default GLES 3.1 draw used units 0–3. Its four
pixels, image stores, unchanged borders and Mesa readback matched the
[original GLES 3.1 draw](SHADER_IMAGE_EXECUTION.md#public-gles-fragment-images).

The same model passed both fragment storage draws. The default GLES 3.1
context used version 1 storage and counter tables and produced a sum of
2407. The explicitly robust GLES 3.2 context used version 2 tables and
produced 2435. Its fourth indexed store left the guard intact. All four
draws passed independent memory, API readback and teardown checks.
The model supports both policies. The application context selects one.

```sh
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/test_native_sample_owner_oracle.py
for mode in 31-fragment-images 31-fragment-buffers 32-robust-fragment-images 32-robust-fragment-buffers; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
    --timeout 10800 "--public-gles$mode" || exit
done
```

Default 3.2 negotiation does not qualify robust buffer access behavior.
The [combined context checks](CONTEXT_ROBUSTNESS.md#combined-resource-contexts)
reproduce negotiation. Device replay also passed the
[scheduler timeout](CONTEXT_ROBUSTNESS.md#scheduler-timeout-and-recoverable-vertex-fault)
and [robust fragment storage draw](CONTEXT_ROBUSTNESS.md#robust-fragment-storage-draw).

### GLES extension discovery and execution

On the combined GSS7/GJP6 model, `glGetString(GL_EXTENSIONS)` and
`glGetStringi` enumerated the same 109 distinct names. The test compares
whole tokens in any order and checks for `GL_INVALID_VALUE` at the first
invalid index. The full context supplies the reference set for each
reduced screen. The test checks each omission and rejects extra names
or missing unrelated names.

The OpenGPU ES state tracker checks all four fragment storage minima
for the [Android extension pack](https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/extensions/ANDROID/ANDROID_extension_pack_es31a.txt).
The public test checks its 20 prerequisites, the corresponding aliases
and the pack itself. An ESSL 3.10 compute shader using `usamplerBuffer`
linked with just the pack directive. With the pack hidden, compilation
failed with the required extension in the diagnostic. The test also
requests the EXT and OES buffer texture directives separately.

| Independent reductions | Result on automatic fallback to GLES 3.1 and ESSL 3.10 |
|---|---|
| Independent enable/mask or function/equation support | Both [indexed blend](https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/extensions/EXT/EXT_draw_buffers_indexed.txt) aliases and the pack disappeared. Indexed mask and factor queries returned `GL_INVALID_ENUM`. |
| Image copy, advanced blending, sample shading or cube arrays | The affected extension names and the pack disappeared. |
| No buffer texture support, 65,535 texels, or alignment of 0 or 512 bytes | Both buffer texture aliases and the pack disappeared. Size and alignment queries returned `GL_INVALID_ENUM` with untouched destinations. |
| Fragment image uniforms below 4, storage blocks below 4, atomic counters below 8 or counter buffers below 1 | The pack disappeared while the individual extensions remained available. |
| Reset queries or image dimensions | The pack stayed available. Losing reset queries removed both robustness aliases. |

Each reduction also rejected an explicit 3.2 request and preserved the
original context. The [joint stage checks](#joint-stage-discovery) cover
the geometry and tessellation dependencies.

At the [buffer texture limits](https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/extensions/OES/OES_texture_buffer.txt)
of 65,536 texels and 256-byte alignment, `glTexBufferRangeOES` bound
65,536 R32UI texels at byte 256. An EXT bind at byte 252 returned
`GL_INVALID_VALUE` and preserved the range. A valid EXT bind replaced
it with four bytes at offset 512. The restored context still reported
134,217,728 texels and four-byte alignment.

The two-CU replays use the same capability tables as the automatic
contexts. Each draw checks the original application data, device
memory, retirement and cleanup. The first four also check GLES pixel
readback. The patch pair compares every sample directly in device RAM.

| Public entry | Result |
|---|---|
| ESSL 3.10 with only the Android pack enabled | A uniform offset and four independent offsets on a 2×2 integer texture returned RGBA8 `(40,46,40,26)` at all four pixels. |
| Indexed blending on four 4×4 attachments | EXT enables and factors, OES disable and equations, and core masks produced `(192,96,48,255)`, `(128,32,48,255)`, `(48,32,8,255)` and `(192,128,0,255)` on the left half. The right half kept the clear color. Index 4 failed without changing the four valid slots. |
| OES cube-array sampler | Four pixels selected the +X face of four distinct 2×2 cubes and returned red bytes 20, 80, 140 and 200. |
| EXT sRGB decode | Two sampler objects read one 4×1 sRGB allocation. Red bytes 10, 64, 128 and 192 decoded to 1, 13, 55 and 134. Skip-decode preserved the original bytes. Both views preserved alpha. An invalid mode returned `GL_INVALID_ENUM` and left the selection intact. |
| [Primitive bounding box](PRIMITIVE_BOUNDING_BOX.md#public-gles-bounding-box) | The same five-stage program retained the central 2×2 pixels at 4× MSAA on all four attachments with both the default and reduced hint. |

Other pack prerequisites have separate public checks. Their linked
results give the tested profile and command for each path.

| Features | Coverage |
|---|---|
| Debug, advanced blending and image copies | [Filters and callbacks](CONTEXT_ROBUSTNESS.md#p31-api-acceptance), [two draws across a barrier](NATIVE_ADVANCED_BLEND_ABI.md#public-opengl-es-advanced-blending) and [copy followed by sampling](TEXTURE_IMAGE_REGION_COPY.md#gallium-and-gles-region-transfers) |
| Sample shading, variables and multisample interpolation | [Minimum sample shading](SAMPLE_RATE_SHADING.md#public-gles-minimum-sample-shading) and [mixed interpolation](SAMPLE_RATE_SHADING.md#public-gles-mixed-interpolation) |
| Geometry, tessellation, interface blocks and image atomics | [Runtime patch uniforms](CONTEXT_ROBUSTNESS.md#indexed-uniform-blocks-across-patch-stages), [linked blocks](FRAGMENT_FUSED_MULTIPLY_ADD.md#public-gles-32-signed-cancellation) and [compute atomics](COMPUTE_RESOURCES.md#public-compute-image-atomics) |
| ASTC LDR, stencil, multisample arrays, buffer textures and border clamp | [Compressed views](TEXTURE_COMPRESSED_FETCH.md#native-astc-through-public-gles), [stencil](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-standalone-stencil-texture), [multisample and buffer fetches](TEXTURE_GATHER_ISA.md#public-gles-31-buffer-multisample-and-gather-textures) and [border colors](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-border-textures) |

These checks cover the listed interactions. The enumeration count alone
does not qualify the runtime behavior of all 109 names. Reproduce with
the combined resource model. The ES 3.1 controls omit the full set of
ES 3.2 discovery tables and stop after protected submission.

```sh
for mode in diagnostics-preflight android-gather-draw indexed-blend-draw cube-array-draw srgb-decode-draw bounding-box-draw; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    --timeout 3600 "--public-gles32-$mode" || exit
done
for mode in resource-limits cube-array-texture-fetch runtime-gather four-attachments-independent-blend-draw; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
    --timeout 1800 "--public-gles31-$mode-preflight" || exit
done
```

### Combined shader output admission

The combined GSS7/GJP6 profile reports 12 shader output resources. Default
GLES 3.1 and GLES 3.2 both linked a fragment shader using four image
uniforms, four shader storage blocks and four color locations. The OpenGPU
ES linker counts the active images and storage blocks across linked stages
and the fragment color locations after Mesa synchronizes NIR output masks.
Depth and sample mask do not consume color locations.

With only the combined Gallium limit reduced, explicit GLES 3.2 accepted
four images, four blocks and three colors at 11 and rejected a fourth color.
At 4 it accepted one image, one block and two colors and rejected a third
color. Each rejected link reported the combined resource error. A limit of
3 rejected context creation with BAD_VERSION and preserved the original
context.

Default GLES 3.1 also executed all twelve resources in one 2×2 draw on
two CUs. The fragment shader read three RGBA32UI images at mip 1, wrote
the assembled vector to the center of a fourth image and added a different
read-only SSBO value to each of four integer color outputs. The controller
checked the GIR2 image and storage tables, page permissions, twelve distinct
original allocations, all 64 color words, the destination image border and
unchanged input bytes. Mesa read back all four renderbuffers and all four
image views.

Two further draws used four writable SSBOs. Each fragment atomically
incremented the first word of each block, added its old value to the
corresponding color and used the low two bits to index a store of one
image component. The four blocks need not agree on fragment order.
Each returned exactly four consecutive old values. The device and Mesa
readbacks matched for the four buffers, four images and four colors.

Default GLES 3.1 exposed 32 bytes per block and all 16 indexed stores
succeeded. Automatically negotiated robust GLES 3.2 used the same 391-word fragment program
with 4, 8, 12 and 16 bytes visible from offset 256. All 16 atomic adds
succeeded. Only 0, 1, 2 and 3 indexed stores respectively changed memory.
The ten excluded words and surrounding guards retained their original
bytes. These small draws do not measure product throughput.

Run with the combined model and use the pinned Linux environment for staging.

```sh
python3 -B scripts/test_mesa_uniform_index_patch.py --mesa "$OPENGPU_MESA_DIR" --out "$OUT/mesa-stage"
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
  --public-gles31-resource-limits-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles32-resource-bounds-preflight
```

Reproduce the combined draws on the resource-bounds model.

```sh
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles31-combined-outputs-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 --public-gles31-combined-outputs
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 --public-gles31-combined-stores
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 --public-gles32-robust-combined-stores
```

### Joint stage discovery

On the two-CU GSS7/GJP6 profile, Gallium reports a 512-word native
program limit for each of TCS, TES and GS. This is the code capacity,
not a guarantee that 512 source operations fit after lowering. Mesa
requires positive instruction budgets for both tessellation stages and
for geometry. The state cache also checks the corresponding bind callbacks.
The joint stages retain `EmitNoIndirectUniform` so Mesa's NIR path lowers
indirect uniform dereferences. The UBO check requires NIR support and
12 uniform blocks per joint stage. Native indirect constant addressing
is not advertised for these stages.

The ES 3.1 runtime also requires 16 sampler/view pairs independently in
VS, FS and CS. Reducing either count to 15 in any one of those stages
rejected both default ES 3.1 and explicit ES 3.2 requests with BAD_VERSION
(12 requests). Reducing only the compute sampler or view count from 32
to 16 allowed both versions (four controls). Each reported 16 compute
and 96 combined texture units. The original ES 3.2 context retained 32
and 112 respectively.

Thirty-four reduced joint profiles rejected explicit ES 3.2 with BAD_VERSION while preserving
the current context. For each joint stage, three requests removed instruction
capacity, constant buffers or supported IRs. Two more left a nonzero but
insufficient capability. With 12 constant buffers, slot zero holds default
uniforms and only 11 blocks remain. A TGSI-only mask lacks the NIR path for
indirect uniform lowering. Three further cases per stage reduced inputs or
outputs to 60 components (16 vectors required), or default uniforms to
1023 components (1024 required).

The remaining two cases per stage reduced either samplers or sampler views
to 15. Each OpenGPU GLES texture unit requires both, so the lower count
limits the stage. In all six cases an ES 3.1 context reported 111 combined
texture units. Indexed extension queries omitted both OES and EXT names for
the affected feature, retained both names for the other feature and omitted
the Android extension pack. Restoring the original ES 3.2 context restored
the combined count of 112.

Four screen limits were reduced independently to 255 GS output vertices,
1023 total GS output components, 31 GS invocations and 116 patch components.
Of the 34 reductions, the 12 that removed UBOs or NIR support from
an active stage also rejected ES 3.1. The other 22 profiles created
ES 3.1 contexts. Both extension APIs gave exactly the following subsets
of the original 109 names.

| Reduced feature | Profiles | Names retained | Names omitted |
|---|---:|---:|---|
| Geometry | 9 | 98 | EXT and OES geometry, tessellation, both point-size pairs, cube arrays and the Android pack |
| Tessellation | 13 | 104 | EXT and OES tessellation, both tessellation point-size names and the Android pack |

The [EXT](https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/extensions/EXT/EXT_tessellation_shader.txt)
and [OES](https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/extensions/OES/OES_tessellation_shader.txt)
tessellation extensions depend on geometry, as do
[EXT cube arrays](https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/extensions/EXT/EXT_texture_cube_map_array.txt)
and [OES cube arrays](https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/extensions/OES/OES_texture_cube_map_array.txt).
`glCreateShader` rejected each absent stage with `GL_INVALID_ENUM`.
The cube-array binding query and two independent ESSL 3.10
`usamplerCubeArray` programs succeeded with tessellation alone missing.
With geometry or cube arrays missing, the binding query preserved its
destination and both required extension directives failed compilation.

The combined TCS output limit is fixed at 2048 components
and has no independent Gallium cap to reduce. Default ES 3.1 resource
queries passed. The automatically negotiated ES 3.2 five-stage control preserved the
four cleared attachments in 24,947 service cycles. The [vertex fault
and redraw](CONTEXT_ROBUSTNESS.md#scheduler-timeout-and-recoverable-vertex-fault)
retired in 7,743 and 43,939 service cycles respectively, with no reset
and matching pixels on all four attachments. These draws do not qualify
arbitrary indirect uniform expressions or full ES 3.2 conformance.

Run the staging test in the pinned Linux environment and the remaining
checks with the combined resource model.

```sh
python3 -B scripts/test_gallium_resource_shapes.py
python3 -B scripts/test_mesa_uniform_index_patch.py --mesa "$OPENGPU_MESA_DIR" --out "$OUT/mesa-stage"
for mode in 31-resource-limits-preflight 32-resource-bounds-preflight 32-geometry-draw 32-vertex-fault-draw; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
    --timeout 10800 "--public-gles$mode" || exit
done
```

### Public GLES 3.1 resource limits and stage interfaces

The default GLES 3.1 context on the shared GSS6/GJP6 profile asserts the
complete discoverable limit set through `glGetIntegerv`, `glGetIntegeri_v`
and `glGetFloatv` (`--public-gles31-resource-limits-preflight`). Vertex
and fragment stages each report 12 uniform blocks, 1024 default uniform
components (256 vectors), 50176 combined uniform components and 16
texture units; combined limits are 72 uniform blocks and buffer bindings
and 112 texture units. Blocks are 16384 bytes with 64-byte binding
alignment. Varyings are 16 vectors and 64 components, with 64 vertex
output and 64 fragment input components. Compute reports 12 uniform
blocks, 1024 default components, 50176 combined components, 32 texture
units, 16384 bytes shared memory, 128 work-group invocations with a 128
per-axis limit and 2147483646 work-group count per axis, 1 atomic counter
buffer with 8 counters and a 32-byte buffer range, 4 shader storage
blocks with a 128 MiB block ceiling and 256-byte binding alignment, and 4
image uniforms. 2D and cube textures, renderbuffers and viewport
dimensions are 2048, 3D size and array layers are 256, and 16 vertex bindings
support a relative offset of 2047 and stride of 2048. The sample limit is 4
and gather offsets are −8..7. The OES geometry and
tessellation extensions report 12 uniform blocks, 1024 default uniform
components and 50176 combined uniform components per stage, 16 texture
units and 64 input/output components per stage; geometry also reports 256
output vertices, 1024 total output components and 32 shader invocations.
Tessellation reports 32 patch vertices, generation level 64, 120 patch
components and 2048 total control output components. The joint screen
exposes 30 patch vectors. The pinned Mesa state tracker applies the
combined word limit to OpenGPU, matching the protected patch store.
Indexed uniform and storage binding state is also checked:
the same buffer aliases two binding points, the last bindings (71 for
uniform, 3 for storage) accept aliases or ranges, and binding 72/4,
misaligned offsets (32 against 64, 128 against 256) and zero sizes raise
`GL_INVALID_VALUE` while preserving the previous bindings. Transform
feedback reports 4 separate components, 64 interleaved components and 4
separate attributes; image units are 192, combined shader output resources
are 12, and `MAX_ELEMENT_INDEX` is 4294967295.

The resource-limit preflight also binds distinct 2D textures at units 0
and 111. Selecting unit 112 returns `GL_INVALID_ENUM` and leaves unit 111
active with both bindings intact. The fully populated vertex and fragment
programs use sampler arrays mapped to 0–15 and 111–96 respectively.
For each stage, two-element writes to slots 14 and 15 with a valid first
unit and an invalid second unit (−1 or 112) return `GL_INVALID_VALUE`.
All 16 sampler values in that stage match their original assignments after
each rejected write, including slot 14.

A second preflight (`--public-gles31-stage-interfaces-preflight`) links
vertex/fragment, compute and five-stage vertex/tess-control/tess-evaluation/
geometry/fragment programs and queries the ES 3.1 program interface API.
It asserts active resource counts and maximum name lengths, vertex input
and fragment output types/locations, std140 block members with offsets,
strides, row-majority and block indices, per-stage referenced-by flags,
default uniform locations, block data sizes and bindings (including
`GL_INVALID_VALUE` at binding 72), transform feedback varying metadata,
compute uniform, shader-storage-block and buffer-variable metadata
(`ComputeBlock.offset`, `ComputeData` with `ComputeData.values[0]` at
offset 0 and 16-byte stride), and five-stage block/default-uniform
references for tessellation control, tessellation evaluation and geometry
blocks (`TessControlBlock.tc`, `TessEvalBlock.te`, `GeometryBlock.gb` and
the four stage defaults). Invalid interfaces and pnames, out-of-range
indices, negative buffer sizes, zero property counts, invalid properties,
invalid location interfaces and unlinked programs are asserted to return
their specified errors without altering valid results.

Two additional five-stage programs use 12 maximal 16 KiB blocks,
256 default vectors and 16 samplers in **each** stage. The distinct
layout uses all 60 bindings from 12 through 71. Sharing the first block
across all five stages leaves 56 linked blocks and 60 stage references.
The checks cover every member's block index, offset, stride, type and
stage flags. After all uploads, the last default vector in each stage
and all 80 sampler assignments on units 32–111 match their individual
values. For each stage, a thirteenth block, a 257th vector or a 17th
sampler fails linking with the corresponding stage and resource error.
All 15 rejections passed. These programs exercise Mesa 22.3.6 linking
and reflection. The five-stage device results above use the original
Gallium programs.

### Public five-stage resource draws

The ordinary GLES 3.2 context on the two-CU GSS7/GJP6 model reports 72
uniform buffer bindings, 16 KiB per block and 112 combined texture units.
Mesa 22.3.6 links both layouts described above as ESSL 3.20 programs.
After checking the linked resources, the application binds the original
buffer ranges and 80 distinct RGBA8 textures, calls
`glDrawArrays(GL_PATCHES, 0, 3)` and waits with `glFinish`. Each stage
adds the final word of each of its 12 blocks, the last default component
and the red bytes of its 16 textures. TCS reads the position at
`gl_InvocationID`. TES takes the middle control point index from
`defaults2[255].x` and uses all three control points for interpolation.
The patch and flat geometry outputs carry the results to four
RGBA32UI attachments.

The independent checks follow the actual Mesa block order, verify all
60 stage references and five default snapshots, and check sharing of
the common TCS/TES block. They map units 32–111 back to the original
read-only texels in the private address space. The device check compares
all 256 samples directly in RAM across four 4×4 targets at 4× MSAA.
The 64 samples in the scissor match the stage results and the other
192 keep their clear values. It also checks guards, retirement and
context cleanup.

| Layout | Linked blocks | VS, TCS, TES, GS, FS results | Service cycles |
|---|---:|---|---:|
| Distinct | 60 | 714, 1115, 1516, 1917, 2318 | 520,196 |
| Common first block | 56 | 714, 1103, 1492, 1881, 2270 | 520,196 |

A straight-line run of identical immediate 2D coordinates and LODs
can reuse the texture parameter registers. Each sample still selects
its unit and reads its own texel. The GS converts the scaled sum to an
unsigned integer with rounding toward zero. The signed conversion and
both integer-to-float encodings have separate CPU tests. The five
programs occupy 368, 388, 374, 472 and 415 words in stage order.
The existing 512-word limit still applies after lowering. TCS keeps
Mesa's indirect input lowering for nested arrays and matrices.
The [original TES endpoint tests](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#full-capacity-original-tes-patch-endpoints)
cover runtime selection across a full 32-vertex patch.

Set `DUT` to the [combined model](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-graphics-texel-fetches).
The ES 3.1 command checks reflection and the 15 link failures. Each
ES 3.2 preflight stops at protected submission. Omit the preflight
suffix to run the device checks.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 1800 \
  --resource-bounds --public-gles31-stage-interfaces-preflight
for layout in capacity shared; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 1800 \
    "--public-gles32-joint-$layout-draw-preflight" || exit
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 14400 \
    "--public-gles32-joint-$layout-draw" || exit
done
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/test_unified_completion_race.py
```

In the pinned Linux Mesa environment, run the emitter and front-end
checks with `BUILD` set to an empty temporary directory.

```sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_geometry_emit.py --negative-controls
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_tessellation_uniform_emit.py --language-negative-controls
for mode in scalar-geometry texture; do
  python3 -B scripts/test_tessellation_uniform_frontend.py --sanitize "--$mode" \
    --build "$BUILD/$mode" || exit
done
```

### Public tessellation and geometry output limits

The pinned Mesa linker checks assigned OpenGPU outputs before varying
packing. It counts scalars, including built-ins. The outer TCS array
dimension is the invocation count and the tessellation levels have
separate storage. The GS total uses the declared `max_vertices` even
when the program emits a single point. The ES 3.1 extension profile
and ES 3.2 profile passed these link checks with matching ESSL constants.

| Stage | Accepted | Rejected |
|---|---|---|
| TCS | 32 × 64, 32 × 60 + 120, 32 × 61 + 96 | 3 × 65, 32 × 60 + 121, 32 × 64 + 1, 32 × 61 + 97 |
| TCS with `gl_BoundingBox` (ES 3.2) | 112 user patch components + 8 | 113 + 8 |
| GS | 256 × 4, 16 × 64, 41 × 24 | 1 × 65, 41 × 25 including `gl_Layer` |

Each failing link must identify the exceeded limit. The scalar tail
cases distinguish a 2048-word store from one that rounds each vertex
to a multiple of four components. The [focused RTL tests](#focused-rtl-resource-boundaries)
exercise physical storage and admission separately.

The ASan/UBSan original Mesa producer also passed DRM and Sv32 preflight
for the 32 × 64 and 32 × 60 + 120 layouts in all three domains. Each
case uses 16 vertex attributes. These six submissions stop at a pending
fence. The [earlier endpoint runs](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#full-capacity-original-tes-patch-endpoints)
cover actual dynamic reads on the device.

Run staging and the original Mesa preflights in the pinned Linux
environment.

```sh
mkdir -p .artifacts
out="$(mktemp -d "$PWD/.artifacts/p25-mesa.XXXXXX")"
python3 -B scripts/test_mesa_uniform_index_patch.py --mesa "$OPENGPU_MESA_DIR" \
  --out "$out/staging"
for layout in full mixed; do
  build="$out/$layout"
  python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
    --geometry-pixel-mask --geometry-attribute-capacity "--geometry-$layout-patch" \
    --geometry-patch-endpoints --build "$build" || exit
  for domain in 0 1 2; do
    mkdir "$build/session-$domain"
    "$build/native-five-geometry" "$build/sources" --cpu-preflight "$build/session-$domain" \
      "--ordinary-$layout-patch-attributes-$domain" --gjp4-profile || exit
  done
done
```

The public ES 3.1 and ES 3.2 five-stage 4×4 draws also passed on the
shared model. They check the TCS constants in the shader and the matching
queries on the live context. Each geometry shader ends a triangle strip
after a single vertex. The four cleared targets, API readback, retirement
and cleanup matched. The capacity link tests above run in preflight.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-resource-limits-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stage-interfaces-preflight --timeout 10800
for version in gles31 gles32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    "--public-$version-geometry-draw-preflight" --timeout 10800 || exit
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    "--public-$version-geometry-draw" --timeout 10800 || exit
done
```

### Public OpenGL uniform blocks

Mesa 22.3.6 exposed `GL_ARB_uniform_buffer_object` in its OpenGL
compatibility context on the modeled GSS1–GSS5 profiles. It reported
12 blocks per shader stage, 24 combined blocks and binding points,
16 KiB per block and 64-byte binding offsets. The per-stage combined
component queries matched the default components plus the twelve block
capacities. Mesa rejected 13 active blocks in either stage and a
16,400-byte block at link time. The fixture also checked std140
reflection, application binding-point remapping, misaligned ranges and
the first out-of-range binding point.

The assertion-enabled dual-CU GSS4 Verilator replay at `dc88b28b4` used
all 24 live 16 KiB blocks from disjoint windows in a single original GEM.
The protected submission checked the byte ranges passed through
`glBindBufferBase` and `glBindBufferRange`. It snapshotted the addressable
prefix of the whole-buffer binding and of a range with a trailing byte.
Separate GUR1 roots and the shared GUB1 table mapped all original bytes
into distinct read-only Sv32 views. Both shaders used an index from a
default uniform to read the last word of a block through the checked
vector instruction. The first and last words from all 24 blocks contributed to
the pixels, along with sixteen vertex bindings.

The independent pixel reference and OpenGL `glReadPixels` matched all 64
RGBA8 pixels in four 4×4 single-sample renderbuffers. Allocation guards,
GNY2 retirement and acknowledged context cleanup passed. The public GLES 3.1
uniform-block draws are recorded [above](#public-gles-31-uniform-blocks);
product timing remains pending.

Use the [public GL producer build and GSS4 setup](#public-gles-vertex-attributes).

```sh
"$OUT/producer/native-gl-vertex" --uniform-block-capacity
"$OUT/producer/native-gl-vertex" --uniform-block-capacity "$OUT/gss4.bin"
```

Set `BRIDGE` to launch `native-gl-vertex --uniform-block-capacity` with
the observed profile and IPC directory as its next two arguments.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-uniform-block-capacity \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public GLES 3.1 four color attachments

The public GLES 3.1 four-attachment draw
(`--public-gles31-four-attachments-draw`) binds four separate 4×4 RGBA8
renderbuffers to `GL_COLOR_ATTACHMENT0..3` and selects all four with
`glDrawBuffers`. A full-frame draw samples a 1×1 white texture and writes
red, green, blue and (64, 128, 192, 255) through fragment outputs 0..3.
The oracle checks the four-attachment descriptor formats, channel masks and
row pitches, all 64 pixels across the four attachments, the original texture
guard, completion and acknowledged context cleanup. The shared model live
replay matched all pixels, API `glReadPixels` readback and observed cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-draw --timeout 10800
```

### Public GLES 3.1 four color attachments with scissor

The public GLES 3.1 four-attachments-scissor draw
(`--public-gles31-four-attachments-scissor-draw`) binds four separate 4×4
RGBA8 renderbuffers to `GL_COLOR_ATTACHMENT0..3`, selects all with
`glDrawBuffers`, clears the frame black, and enables `glScissor(1, 1, 2, 2)`
before a full-frame draw. The four fragment outputs may update only the
central 2×2 window region; every surrounding pixel remains black in all four
attachments, and the oracle also asserts the captured scissor descriptor
words. The shared model live replay matched all 64 pixels across the four
attachments, API `glReadPixels` readback, original guards, completion and
acknowledged cleanup.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-scissor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-scissor-draw --timeout 10800
```

### Public GLES 3.1 four-attachment blend and depth

The public GLES 3.1 four-attachment blend and depth draw
(`--public-gles31-four-attachments-blend-depth-draw`) binds four separate 4×4
RGBA8 renderbuffers to `GL_COLOR_ATTACHMENT0..3` plus a shared 4×4
`GL_DEPTH24_STENCIL8` renderbuffer to `GL_DEPTH_STENCIL_ATTACHMENT`, selects
all four color targets with `glDrawBuffers`, clears color to
`(64, 32, 16, 255)` and depth to 0.5, and enables `GL_LESS` depth testing with
depth writes plus indexed additive `GL_ONE/GL_ONE` blending with the green
channel masked out. The left half of the frame writes window depth 0.375,
passes the depth test and adds each attachment's source color while
preserving the cleared green value; the right half writes 0.625, fails and
retains the clear color. The oracle asserts the captured fragment state
version, indexed blend version, blend buffers (channel mask 13 and
ONE/ONE/ADD in all four buffers), LESS depth test with depth writes enabled,
the D24S8 frame depth format, the tightly-packed 4×4/16-pitch/64-byte
depth-stencil view, all 64 color pixels across the four attachments, API
`glReadPixels` readback, texture and attachment allocation guards, completion
and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-blend-depth-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-blend-depth-draw --timeout 10800
```

### Public GLES 3.1 four-attachment blend, depth and scissor

The public GLES 3.1 four-attachment blend-depth-scissor draw
(`--public-gles31-four-attachments-blend-depth-scissor-draw`) combines the
four RGBA8 color attachments and shared D24S8 depth-stencil attachment of the
blend-depth draw with `glScissor(0, 0, 1, 4)`. The frame is cleared to
`(64, 32, 16, 255)` with depth 0.5, then the scissor is enabled before the two
half-frame triangles are drawn under `GL_LESS` depth testing with depth writes
and indexed additive `GL_ONE/GL_ONE` blending with the green channel masked
out. The left half writes window depth 0.375 and passes the depth test, but
only column 0 lies inside the scissor, so only column 0 blends in every
attachment; columns 1–3 remain the clear color even though column 1 would pass
the depth test, and the right half fails the depth test at 0.625. The oracle
asserts the captured scissor enable and `(minX, minY, maxX, maxY) =
(0, 0, 1, 4)` words, fragment state version, indexed blend version, the four
`0x06802223` blend buffer words with channel mask 13, LESS depth testing with
depth writes, the D24S8 frame depth format and depth-stencil view, all 64
color pixels across the four attachments, API `glReadPixels` readback,
texture and attachment allocation guards, completion and acknowledged cleanup.
The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-blend-depth-scissor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-blend-depth-scissor-draw --timeout 10800
```

### Public GLES 3.1 four-attachment blend, depth and stencil

The public GLES 3.1 four-attachment blend-depth-stencil draw
(`--public-gles31-four-attachments-blend-depth-stencil-draw`) binds four
separate 4×4 RGBA8 renderbuffers to `GL_COLOR_ATTACHMENT0..3` and a shared 4×4
`GL_DEPTH24_STENCIL8` renderbuffer to `GL_DEPTH_STENCIL_ATTACHMENT`, selects
all four color targets with `glDrawBuffers`, clears color to
`(64, 32, 16, 255)`, depth to 0.5 and stencil to 0, and uses scissored stencil
clears to write stencil 1 on the left half (columns 0–1) and stencil 2 on the
right half (columns 2–3). The draw enables `GL_LESS` depth testing with depth
writes, `GL_EQUAL` stencil testing with reference 1, masks 0xff and KEEP
operations, indexed additive `GL_ONE/GL_ONE` blending on all four attachments,
and a green color mask (channel mask 13). The left half writes window depth
0.375 and carries stencil 1, passes both tests and blends to
`(192, 32, 48, 255)`, `(64, 32, 80, 255)`, `(96, 32, 144, 255)` and
`(255, 32, 16, 255)`; the right half writes depth 0.625 with stencil 2, fails
both tests and retains the clear color. The oracle asserts fragment state
version, indexed blend version, the four `0x06802223` blend buffer words with
channel mask 13, LESS depth testing with depth writes, EQUAL front/back
stencil state with reference 1 and KEEP operations, the D24S8 frame depth
format and 4×4/16-pitch/64-byte depth-stencil view, all 64 color pixels across
the four attachments, API `glReadPixels` readback, texture and attachment
allocation guards, completion and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-blend-depth-stencil-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-blend-depth-stencil-draw --timeout 10800
```

### Public GLES 3.1 four-attachment independent indexed blend

The public GLES 3.1 four-attachment independent-blend draw
(`--public-gles31-four-attachments-independent-blend-draw`) binds four
separate 4×4 RGBA8 renderbuffers plus a shared 4×4 D24S8 depth-stencil
attachment and uses `GL_EXT_draw_buffers_indexed` entry points to program a
different blend state and channel mask for each color attachment. The frame is
cleared to `(64, 32, 16, 255)` with depth 0.5 and draws two half-frame
triangles with fragment outputs `(128, 64, 32, 255)`, `(192, 128, 64, 128)`,
`(16, 0, 8, 64)` and `(192, 128, 0, 64)`. Attachment 0 enables `GL_FUNC_ADD`
with RGB `GL_ONE/GL_ONE` and alpha `GL_ONE/GL_ZERO` and mask 15; attachment 1
enables RGB `GL_FUNC_SUBTRACT`, alpha `GL_FUNC_ADD`, RGB `GL_ONE/GL_ONE` and
alpha `GL_ZERO/GL_ONE` with green masked out (mask 13); attachment 2 enables
RGB `GL_FUNC_REVERSE_SUBTRACT`, alpha `GL_FUNC_ADD`, all `GL_ONE/GL_ONE` and
mask 15; attachment 3 has blending disabled with alpha masked out (mask 7).
The left half writes window depth 0.375, passes `GL_LESS` and produces
`(192, 96, 48, 255)`, `(128, 32, 48, 255)`, `(48, 32, 8, 255)` and
`(192, 128, 0, 255)` respectively; the right half writes 0.625, fails the
depth test and retains the clear color in all four attachments. The oracle
asserts the captured fragment/blend/depth state, blend buffer words
`(0x07800223, 0x06822023, 0x07842223, 0x03800000)`, frame channel masks
`(15, 13, 15, 7)`, the D24S8 depth format and depth-stencil view, all 64 color
pixels, API `glReadPixels` readback, texture and attachment allocation guards,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-independent-blend-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-independent-blend-draw --timeout 10800
```

### Public GLES 3.1 four-attachment independent blend, depth and stencil

The public GLES 3.1 four-attachment independent-blend depth-stencil draw
(`--public-gles31-four-attachments-independent-blend-depth-stencil-draw`)
binds four separate 4×4 RGBA8 renderbuffers plus a shared 4×4 D24S8
depth-stencil attachment. It clears color to `(64, 32, 16, 255)`, depth to 0.5
and stencil to 0, then uses scissored stencil clears to write stencil 1 on
columns 0–1 and stencil 2 on columns 2–3. Four one-pixel-wide triangle pairs
write window depth 0.375 (columns 0 and 2) or 0.625 (columns 1 and 3) under
`GL_LESS`; `GL_EQUAL` reference 1 tests stencil, so column 0 passes both tests,
column 1 fails depth, column 2 fails stencil and column 3 fails both. The
per-attachment indexed blend state matches the independent-blend draw:
attachment 0 uses additive `GL_ONE/GL_ONE` (alpha `GL_ONE/GL_ZERO`) with mask
15, attachment 1 uses RGB `GL_FUNC_SUBTRACT` with `GL_ONE/GL_ONE` (alpha
`GL_ZERO/GL_ONE`) and mask 13, attachment 2 uses RGB
`GL_FUNC_REVERSE_SUBTRACT` with `GL_ONE/GL_ONE` and mask 15, and attachment 3
has blending disabled with mask 7. Only column 0 produces `(192, 96, 48, 255)`,
`(128, 32, 48, 255)`, `(48, 32, 8, 255)` and `(192, 128, 0, 255)`; columns 1–3
retain the clear color in all four attachments. The oracle asserts captured
fragment/blend/depth/stencil state, blend buffer words
`(0x07800223, 0x06822023, 0x07842223, 0x03800000)`, frame channel masks
`(15, 13, 15, 7)`, EQUAL front/back stencil state, D24S8 frame depth format and
depth-stencil view, all 64 color pixels, API `glReadPixels` readback, texture
and attachment allocation guards, completion and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-independent-blend-depth-stencil-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-four-attachments-independent-blend-depth-stencil-draw --timeout 10800
```

### Public GLES 3.1 additive blending

The public GLES 3.1 additive-blend draw
(`--public-gles31-additive-blend-draw`) clears the 4×4 RGBA8 target to
`(64, 32, 16, 255)`, enables `GL_BLEND` with `glBlendFunc(GL_ONE, GL_ONE)`
and `glBlendEquation(GL_FUNC_ADD)`, and draws a full-frame source
`(128, 64, 32, 255)`. Every pixel must become `(192, 96, 48, 255)`. The
oracle asserts the captured indexed blend buffer controls and state versions,
all pixels, API `glReadPixels` readback, allocation guard, completion and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-additive-blend-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-additive-blend-draw --timeout 10800
```

### Public GLES 3.1 separate RGB and alpha blending

The public GLES 3.1 blend-separate draw
(`--public-gles31-blend-separate-draw`) clears the 4×4 RGBA8 target to
`(64, 32, 16, 0)`, enables `GL_BLEND` with
`glBlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE)` and
`glBlendEquation(GL_FUNC_ADD)`, and draws a full-frame source
`(128, 64, 32, 255)`. RGB must become `(192, 96, 48)` while alpha remains
zero. The oracle asserts the captured indexed blend buffer controls and state
versions, all pixels, API `glReadPixels` readback, allocation guard,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-separate-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-separate-draw --timeout 10800
```

### Public GLES 3.1 constant-colour blending

The public GLES 3.1 blend-constant draw
(`--public-gles31-blend-constant-draw`) clears the 4×4 RGBA8 target to black,
sets `glBlendColor(0.25, 0.5, 1.0, 1.0)`, enables `GL_BLEND` with
`glBlendFunc(GL_CONSTANT_COLOR, GL_ZERO)` and `glBlendEquation(GL_FUNC_ADD)`,
and draws a full-frame white source. Every pixel must become
`(64, 128, 255, 255)`. The oracle asserts the captured indexed blend buffer
controls, the four blend-constant words and state versions, all pixels, API
`glReadPixels` readback, allocation guard, completion and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-constant-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-constant-draw --timeout 10800
```

### Public GLES 3.1 constant-alpha blending

The public GLES 3.1 blend-constant-alpha draw
(`--public-gles31-blend-constant-alpha-draw`) clears the target to black, sets
`glBlendColor(0.25, 0.5, 0.75, 0.5)`, enables `GL_BLEND` with
`glBlendFunc(GL_CONSTANT_ALPHA, GL_ZERO)` and `GL_FUNC_ADD`, and draws a
full-frame source `(128, 64, 32, 254)`. The 0.5 constant alpha scales every
source channel, so each pixel must become `(64, 32, 16, 127)`. The oracle
asserts the captured indexed blend controls `0x07801a1b`, the four blend
constant words, all pixels, API `glReadPixels` readback, allocation guard,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-constant-alpha-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-constant-alpha-draw --timeout 10800
```

### Public GLES 3.1 additive blending with colour mask

The public GLES 3.1 blend-mask draw (`--public-gles31-blend-mask-draw`)
clears the 4×4 RGBA8 target to `(64, 32, 16, 255)`, enables additive
`glBlendFunc(GL_ONE, GL_ONE)` blending with `glColorMask(TRUE, FALSE, TRUE,
FALSE)`, and draws a full-frame source `(128, 64, 32, 255)`. The blended RGB
value is `(192, 96, 48, 255)` but green and alpha writes are masked, so every
pixel must become `(192, 32, 48, 255)`. The oracle asserts the captured
indexed blend controls with channel mask 5, all pixels, API `glReadPixels`
readback, allocation guard, completion and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-mask-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-mask-draw --timeout 10800
```

### Public GLES 3.1 separate subtract RGB blending

The public GLES 3.1 blend-subtract draw (`--public-gles31-blend-subtract-draw`)
clears the 4×4 RGBA8 target to `(64, 32, 16, 255)`, enables `GL_BLEND` with
`glBlendFunc(GL_ONE, GL_ONE)` and
`glBlendEquationSeparate(GL_FUNC_SUBTRACT, GL_FUNC_ADD)`, and draws a
full-frame source `(192, 96, 48, 255)`. RGB subtracts to `(128, 64, 32)`
while alpha adds to 255. The oracle asserts the captured indexed blend
controls with the subtract RGB equation, all pixels, API `glReadPixels`
readback, allocation guard, completion and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-subtract-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-subtract-draw --timeout 10800
```

### Public GLES 3.1 additive blending with LESS depth testing

The public GLES 3.1 blend-depth draw (`--public-gles31-blend-depth-draw`)
clears the 4×4 RGBA8 target to `(64, 32, 16, 255)` and the D24 depth target
to 0.5, enables `GL_DEPTH_TEST` with `GL_LESS` plus additive
`glBlendFunc(GL_ONE, GL_ONE)` blending, and draws two full-height triangles.
The left half at NDC `z=0` maps to window depth 0.5 and is rejected, keeping
the clear colour; the right half at `z=-0.25` maps to 0.375, passes LESS and
blends to `(192, 96, 48, 255)`. The oracle asserts the captured indexed blend
and depth test controls, all pixels, API `glReadPixels` readback, allocation
guards, completion and acknowledged cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-depth-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-depth-draw --timeout 10800
```

### Public GLES 3.1 additive blending with LESS depth and scissor

The public GLES 3.1 blend-depth-scissor draw
(`--public-gles31-blend-depth-scissor-draw`) clears the 4×4 RGBA8 target to
`(64, 32, 16, 255)` and D24 depth to 0.5, enables centered
`glScissor(1, 1, 2, 2)` plus `GL_LESS` depth testing and additive
`glBlendFunc(GL_ONE, GL_ONE)` blending, and draws a full-frame triangle at
NDC `z=-0.25` (window depth 0.375). Only the central 2×2 scissor intersection
passes depth and blends to `(192, 96, 48, 255)`; all other pixels keep the
clear colour. The oracle asserts the captured scissor, indexed blend and
depth controls, all pixels, API `glReadPixels` readback, allocation guards,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-depth-scissor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-depth-scissor-draw --timeout 10800
```

### Public GLES 3.1 source-alpha blending

The public GLES 3.1 blend-alpha draw (`--public-gles31-blend-alpha-draw`)
clears the 4×4 RGBA8 target to opaque blue `(0, 0, 255, 255)`, enables
`GL_BLEND` with `glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)` and
`glBlendEquation(GL_FUNC_ADD)`, and draws an opaque red full-frame source
`(255, 0, 0, 255)`. Because the source alpha is 1, the source must replace the
destination and every pixel becomes red. The oracle asserts the captured
indexed blend controls `0x0780a8a9`, all pixels, API `glReadPixels` readback,
allocation guard, completion and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-alpha-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-alpha-draw --timeout 10800
```

### Public GLES 3.1 reverse subtract RGB blending

The public GLES 3.1 blend-reverse-subtract draw
(`--public-gles31-blend-reverse-subtract-draw`) clears the 4×4 RGBA8 target
to `(192, 96, 48, 255)`, enables `GL_BLEND` with `glBlendFunc(GL_ONE, GL_ONE)`
and `glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD)`, and
draws a full-frame source `(64, 32, 16, 255)`. RGB reverse subtracts to
`(128, 64, 32)` while alpha adds to 255. The oracle asserts the captured
indexed blend controls `0x07842223`, all pixels, API `glReadPixels` readback,
allocation guard, completion and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-reverse-subtract-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-reverse-subtract-draw --timeout 10800
```

### Public GLES 3.1 stencil test with scissored stencil clears

The public GLES 3.1 stencil-test draw (`--public-gles31-stencil-test-draw`)
attaches a D24S8 depth-stencil renderbuffer and seeds the 4×4 stencil target
with two scissored `glClear(GL_STENCIL_BUFFER_BIT)` operations: columns 0..1
receive value 1 and columns 2..3 receive value 2. With `GL_STENCIL_TEST`
enabled, `glStencilFunc(GL_EQUAL, 1, 0xff)` and `GL_KEEP` stencil ops, a
full-frame red triangle must pass only the left half and leave the right half
black. The oracle asserts the captured `stencilEnable`, EQUAL/KEEP front and
back state, all pixels, API `glReadPixels` readback, depth attachment guards,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-test-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-test-draw --timeout 10800
```

### Public GLES 3.1 separate MIN and MAX blending

The public GLES 3.1 blend-minmax draw (`--public-gles31-blend-minmax-draw`)
clears the 4×4 RGBA8 target to `(192, 96, 48, 0)` and enables
`GL_BLEND` with `glBlendFunc(GL_ONE, GL_ONE)` and
`glBlendEquationSeparate(GL_MIN, GL_MAX)`. A full-frame source
`(128, 64, 32, 255)` takes the RGB minimum `(128, 64, 32)` while alpha takes
the maximum 255, so every pixel must become `(128, 64, 32, 255)`. The oracle
asserts the captured indexed blend controls with the MIN RGB and MAX alpha
equations (`0x07c62223`), all pixels, API `glReadPixels` readback, allocation
guard, completion and acknowledged cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-minmax-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-minmax-draw --timeout 10800
```

### Public GLES 3.1 separate alpha subtract blending

The public GLES 3.1 blend-alpha-subtract draw
(`--public-gles31-blend-alpha-subtract-draw`) clears the 4×4 RGBA8 target to
`(64, 32, 16, 64)` and enables `GL_BLEND` with `glBlendFunc(GL_ONE, GL_ONE)`
and `glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_SUBTRACT)`. A full-frame
source `(128, 64, 32, 192)` adds RGB to `(192, 96, 48)` while alpha computes
`192 - 64 = 128`, so every pixel must become `(192, 96, 48, 128)`. The oracle
asserts the captured indexed blend controls with the ADD RGB and SUBTRACT
alpha equations (`0x07902223`), all pixels, API `glReadPixels` readback,
allocation guard, completion and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-alpha-subtract-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-alpha-subtract-draw --timeout 10800
```

### Public GLES 3.1 depth and stencil test combination

The public GLES 3.1 depth-stencil-combo draw
(`--public-gles31-depth-stencil-combo-draw`) attaches a D24S8 depth-stencil
renderbuffer, clears color to transparent black with depth 0.5, and seeds the
stencil columns with value 1 on the left half and 2 on the right half using
scissored clears. It enables `GL_DEPTH_TEST` with `GL_LESS`, `GL_STENCIL_TEST`
with `GL_EQUAL` reference 1 and `GL_KEEP` ops, then draws four one-pixel
columns: column 0 passes both tests and becomes red; column 1 fails LESS depth
(0.625 against 0.5); column 2 fails stencil (2 against 1); column 3 fails both
and stays black. The oracle asserts the captured `depthEnable`, LESS
`depthFunction`, `depthWrite`, `stencilEnable`, front/back EQUAL/KEEP state,
all pixels, API `glReadPixels` readback, depth attachment guards, completion
and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-stencil-combo-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-stencil-combo-draw --timeout 10800
```

### Public GLES 3.1 additive blending with stencil test

The public GLES 3.1 blend-stencil draw (`--public-gles31-blend-stencil-draw`)
attaches a D24S8 depth-stencil renderbuffer, clears the 4×4 target to
`(64, 32, 16, 255)`, and seeds the stencil columns with value 1 on the left half
and 2 on the right half using scissored clears. With `GL_STENCIL_TEST` enabled,
`glStencilFunc(GL_EQUAL, 1, 0xff)`, `GL_KEEP` ops, and additive
`glBlendFunc(GL_ONE, GL_ONE)` blending, a full-frame source
`(128, 64, 32, 255)` passes only the left half and blends to
`(192, 96, 48, 255)`, while the right half keeps the clear colour. The oracle
asserts the captured indexed blend control word `0x07802223`, `stencilEnable`,
front/back EQUAL/KEEP state, all pixels, API `glReadPixels` readback, depth
attachment guards, completion and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-stencil-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-stencil-draw --timeout 10800
```

### Public GLES 3.1 two-sided stencil state separation

The public GLES 3.1 stencil-two-sided draw
(`--public-gles31-stencil-two-sided-draw`) attaches a D24S8 depth-stencil
renderbuffer, clears the left stencil half to 1 and the right half to 0, then
draws two CCW front-face triangles on the left and two CW back-face triangles
on the right. It configures separate front state
(`GL_EQUAL`, reference 1, read mask `0xff`, write mask `0x3f`,
`KEEP/INCR/REPLACE`) and back state (`GL_NEVER`, reference 0, read mask `0x0f`,
write mask `0xc0`, `ZERO/DECR/INVERT`). Only the left front faces pass and
become red; the right back faces stay black. The oracle asserts both captured
front and back function/reference/mask/op tuples, all pixels, API
`glReadPixels` readback, depth attachment guards, completion and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-two-sided-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-two-sided-draw --timeout 10800
```

### Public GLES 3.1 destination-colour blending

The public GLES 3.1 blend-dst-color draw (`--public-gles31-blend-dst-color-draw`)
clears the 4×4 RGBA8 target to `(255, 255, 0, 0)` and enables `GL_BLEND` with
`glBlendFunc(GL_DST_COLOR, GL_ZERO)` and `GL_FUNC_ADD`. A full-frame red
source `(255, 0, 0, 255)` is scaled by the destination colour, so RGB becomes
`(255, 0, 0)` and alpha becomes 0, giving `(255, 0, 0, 0)` per pixel. The
oracle asserts the captured indexed blend controls `0x07800c0d`, all pixels,
API `glReadPixels` readback, allocation guard, completion and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-dst-color-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-dst-color-draw --timeout 10800
```

### Public GLES 3.1 stencil NOTEQUAL test

The public GLES 3.1 stencil-notequal draw (`--public-gles31-stencil-notequal-draw`)
attaches a D24S8 depth-stencil renderbuffer and seeds the 4×4 stencil target
with two scissored clears: columns 0..1 receive value 1 and columns 2..3
receive value 2. With `GL_STENCIL_TEST` enabled,
`glStencilFunc(GL_NOTEQUAL, 1, 0xff)` and `GL_KEEP` stencil ops, a full-frame
red triangle must pass only the right half and leave the left half black. The
oracle asserts the captured `stencilEnable` and NOTEQUAL/KEEP front and back
state, all pixels, API `glReadPixels` readback, depth attachment guards,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-notequal-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-notequal-draw --timeout 10800
```

### Public GLES 3.1 stencil LESS test

The public GLES 3.1 stencil-less draw (`--public-gles31-stencil-less-draw`)
attaches a D24S8 depth-stencil renderbuffer and seeds the left stencil half
with value 2 and the right half with value 1 using scissored clears. With
`GL_STENCIL_TEST` enabled, `glStencilFunc(GL_LESS, 1, 0xff)` and `GL_KEEP`
stencil ops, the reference comparison `1 < 2` passes only the left half and
the full-frame red triangle leaves the right half black. The oracle asserts
the captured `stencilEnable` and LESS/KEEP front and back state, all pixels,
API `glReadPixels` readback, depth attachment guards, completion and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-less-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-less-draw --timeout 10800
```

### Public GLES 3.1 stencil GREATER test

The public GLES 3.1 stencil-greater draw (`--public-gles31-stencil-greater-draw`)
attaches a D24S8 depth-stencil renderbuffer and seeds the left stencil half
with value 1 and the right half with value 2 using scissored clears. With
`GL_STENCIL_TEST` enabled, `glStencilFunc(GL_GREATER, 2, 0xff)` and
`GL_KEEP` stencil ops, the reference comparison `2 > 1` passes only the left
half and the full-frame red triangle leaves the right half black. The oracle
asserts the captured `stencilEnable` and GREATER/KEEP front and back state,
all pixels, API `glReadPixels` readback, depth attachment guards, completion
and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-greater-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-greater-draw --timeout 10800
```

### Public GLES 3.1 stencil GEQUAL test

The public GLES 3.1 stencil-gequal draw (`--public-gles31-stencil-gequal-draw`)
attaches a D24S8 depth-stencil renderbuffer and seeds the left stencil half
with value 1 and the right half with value 2 using scissored clears. With
`GL_STENCIL_TEST` enabled, `glStencilFunc(GL_GEQUAL, 1, 0xff)` and
`GL_KEEP` stencil ops, the reference comparison `1 >= 1` passes only the left
half and the full-frame red triangle leaves the right half black. The oracle
asserts the captured `stencilEnable` and GEQUAL/KEEP front and back state,
all pixels, API `glReadPixels` readback, depth attachment guards, completion
and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-gequal-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-gequal-draw --timeout 10800
```

### Public GLES 3.1 stencil LEQUAL test

The public GLES 3.1 stencil-lequal draw (`--public-gles31-stencil-lequal-draw`)
attaches a D24S8 depth-stencil renderbuffer and seeds the left stencil half
with value 1 and the right half with value 2 using scissored clears. With
`GL_STENCIL_TEST` enabled, `glStencilFunc(GL_LEQUAL, 2, 0xff)` and
`GL_KEEP` stencil ops, the reference comparison `2 <= 2` passes the right half
while the left half fails `2 <= 1`, so the full-frame red triangle leaves the
left half black. The oracle asserts the captured `stencilEnable` and
LEQUAL/KEEP front and back state, all pixels, API `glReadPixels` readback,
depth attachment guards, completion and acknowledged cleanup. The shared model
live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-lequal-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-lequal-draw --timeout 10800
```

### Public GLES 3.1 stencil and scissor combination

The public GLES 3.1 stencil-scissor draw (`--public-gles31-stencil-scissor-draw`)
attaches a D24S8 depth-stencil renderbuffer and seeds the stencil columns with
value 1 on the left half and 2 on the right half using scissored clears. It then
enables `GL_STENCIL_TEST` with `GL_EQUAL` reference 1 and `GL_KEEP` ops plus
`glScissor(1, 1, 2, 2)`. Only the intersection pixel column x=1 in rows 1..2
passes both tests, so the full-frame red triangle leaves exactly two red pixels
in the center-left column. The oracle asserts the captured scissor descriptor
`(1, 1, 3, 3)`, `stencilEnable`, front/back EQUAL/KEEP state, all pixels, API
`glReadPixels` readback, depth attachment guards, completion and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-scissor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-scissor-draw --timeout 10800
```

### Public GLES 3.1 inverse constant-colour blending

The public GLES 3.1 blend-inv-constant-color draw
(`--public-gles31-blend-inv-constant-color-draw`) clears the target to black,
sets `glBlendColor(0.5, 0.5, 0.5, 0.5)`, enables `GL_BLEND` with
`glBlendFunc(GL_ONE_MINUS_CONSTANT_COLOR, GL_ZERO)` and `GL_FUNC_ADD`, and
draws a full-frame source `(128, 64, 32, 254)`. The factor
`1 - constant = 0.5` scales every source channel, so each pixel must become
`(64, 32, 16, 127)`. The oracle asserts the captured indexed blend controls
`0x07801819`, the four blend constant words, all pixels, API `glReadPixels`
readback, allocation guard, completion and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-constant-color-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-constant-color-draw --timeout 10800
```

### Public GLES 3.1 inverse constant-alpha blending

The public GLES 3.1 blend-inv-constant-alpha draw
(`--public-gles31-blend-inv-constant-alpha-draw`) clears the target to black,
sets `glBlendColor(0.5, 0.5, 0.5, 0.5)`, enables `GL_BLEND` with
`glBlendFunc(GL_ONE_MINUS_CONSTANT_ALPHA, GL_ZERO)` and `GL_FUNC_ADD`, and
draws a full-frame source `(128, 64, 32, 254)`. The factor
`1 - constant alpha = 0.5` scales every source channel, so each pixel must
become `(64, 32, 16, 127)`. The oracle asserts the captured indexed blend
controls `0x07801c1d`, the four blend constant words, all pixels, API
`glReadPixels` readback, allocation guard, completion and acknowledged cleanup.
The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-constant-alpha-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-constant-alpha-draw --timeout 10800
```

### Public GLES 3.1 source-colour blend factor

The public GLES 3.1 blend-src-color draw (`--public-gles31-blend-src-color-draw`)
clears the 4×4 RGBA8 target to opaque red `(255, 0, 0, 255)` and enables
`GL_BLEND` with `glBlendFunc(GL_ZERO, GL_SRC_COLOR)` and `GL_FUNC_ADD`. A
full-frame source with white RGB and zero alpha `(255, 255, 255, 0)` scales the
red destination as the destination factor, so RGB remains `(255, 0, 0)` and
alpha becomes 0, giving `(255, 0, 0, 0)` per pixel. The oracle asserts the
captured indexed blend controls `0x07804041`, all pixels, API `glReadPixels`
readback, allocation guard, completion and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-src-color-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-src-color-draw --timeout 10800
```

### Public GLES 3.1 inverse source-colour blend factor

The public GLES 3.1 blend-inv-src-color draw
(`--public-gles31-blend-inv-src-color-draw`) clears the 4×4 RGBA8 target to
opaque white `(255, 255, 255, 255)` and enables `GL_BLEND` with
`glBlendFunc(GL_ONE_MINUS_SRC_COLOR, GL_ZERO)` and `GL_FUNC_ADD`. A full-frame
source `(255, 255, 255, 0)` uses the inverse source colour as its own factor,
so RGB becomes `(0, 0, 0)` and alpha becomes 0, giving transparent black
`(0, 0, 0, 0)` per pixel. The oracle asserts the captured indexed blend
controls `0x07800607`, all pixels, API `glReadPixels` readback, allocation
guard, completion and acknowledged cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-src-color-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-src-color-draw --timeout 10800
```

### Public GLES 3.1 destination-alpha blend factor

The public GLES 3.1 blend-dst-alpha draw (`--public-gles31-blend-dst-alpha-draw`)
clears the 4×4 RGBA8 target to transparent blue `(0, 0, 255, 0)` and enables
`GL_BLEND` with `glBlendFunc(GL_DST_ALPHA, GL_ZERO)` and `GL_FUNC_ADD`. An
opaque red full-frame source `(255, 0, 0, 255)` is scaled by the cleared
destination alpha 0, so every pixel becomes transparent black `(0, 0, 0, 0)`.
The oracle asserts the captured indexed blend controls `0x07801011`, all
pixels, API `glReadPixels` readback, allocation guard, completion and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-dst-alpha-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-dst-alpha-draw --timeout 10800
```

### Public GLES 3.1 inverse destination-alpha blend factor

The public GLES 3.1 blend-inv-dst-alpha draw
(`--public-gles31-blend-inv-dst-alpha-draw`) clears the 4×4 RGBA8 target to
opaque blue `(0, 0, 255, 255)` and enables `GL_BLEND` with
`glBlendFunc(GL_ONE_MINUS_DST_ALPHA, GL_ZERO)` and `GL_FUNC_ADD`. An opaque red
full-frame source `(255, 0, 0, 255)` uses the inverse destination alpha
`1 - 1 = 0` as its factor, so every pixel becomes transparent black
`(0, 0, 0, 0)`. The oracle asserts the captured indexed blend controls
`0x07801213`, all pixels, API `glReadPixels` readback, allocation guard,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-dst-alpha-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-dst-alpha-draw --timeout 10800
```

### Public GLES 3.1 fractional source-alpha blending

The public GLES 3.1 blend-src-alpha-fract draw
(`--public-gles31-blend-src-alpha-fract-draw`) clears the 4×4 RGBA8 target to
opaque blue `(0, 0, 255, 255)` and enables `GL_BLEND` with
`glBlendFuncSeparate(GL_SRC_ALPHA, GL_ZERO, GL_ONE, GL_ZERO)` and `GL_FUNC_ADD`.
A full-frame source `(255, 0, 0, 128)` scales RGB by source alpha
`128/255`, giving red `128`, while the alpha channel uses source factor ONE
and stays `128`. Every pixel must become `(128, 0, 0, 128)`. The oracle asserts
the captured indexed blend controls `0x07800209`, all pixels, API
`glReadPixels` readback, allocation guard, completion and acknowledged
cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-src-alpha-fract-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-src-alpha-fract-draw --timeout 10800
```

### Public GLES 3.1 alpha reverse-subtract blending

The public GLES 3.1 blend-reverse-alpha draw
(`--public-gles31-blend-reverse-alpha-draw`) clears the 4×4 RGBA8 target to
`(64, 32, 16, 192)` and enables `GL_BLEND` with `glBlendFunc(GL_ONE, GL_ONE)`
and `glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_REVERSE_SUBTRACT)`. A
full-frame source `(128, 64, 32, 64)` adds RGB to `(192, 96, 48)` while alpha
reverse-subtracts `192 - 64 = 128`, so every pixel must become
`(192, 96, 48, 128)`. The oracle asserts the captured indexed blend controls
`0x07a02223`, all pixels, API `glReadPixels` readback, allocation guard,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-reverse-alpha-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-reverse-alpha-draw --timeout 10800
```

### Public GLES 3.1 inverse destination-colour blend factor

The public GLES 3.1 blend-inv-dst-color draw
(`--public-gles31-blend-inv-dst-color-draw`) clears the 4×4 RGBA8 target to
opaque white `(255, 255, 255, 255)` and enables `GL_BLEND` with
`glBlendFunc(GL_ONE_MINUS_DST_COLOR, GL_ZERO)` and `GL_FUNC_ADD`. An opaque red
full-frame source `(255, 0, 0, 255)` uses the inverse destination colour
`(0, 0, 0, 0)` as its factor, so every pixel becomes transparent black
`(0, 0, 0, 0)`. The oracle asserts the captured indexed blend controls
`0x07800e0f`, all pixels, API `glReadPixels` readback, allocation guard,
completion and acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-dst-color-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-inv-dst-color-draw --timeout 10800
```

### Public GLES 3.1 depth, stencil and scissor combination

The public GLES 3.1 depth-stencil-scissor draw
(`--public-gles31-depth-stencil-scissor-draw`) uses a D24S8 attachment with
depth clear 0.5, stencil column clears left=1/right=2, LESS depth testing,
EQUAL reference 1 stencil testing and `glScissor(0, 1, 2, 2)`. Four one-pixel
columns exercise the pass/fail combinations; the scissor limits the draw to
column 0 (both tests pass) and column 1 (depth fails) for rows 1..2, leaving
exactly two red pixels at `x=0, y=1..2` and transparent black elsewhere. The
oracle asserts captured scissor descriptor `(0, 1, 2, 3)`, depth LESS/write,
EQUAL/KEEP stencil state, all pixels, API `glReadPixels` readback, depth
attachment guards, completion and acknowledged cleanup. The shared model live
replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-stencil-scissor-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-depth-stencil-scissor-draw --timeout 10800
```

### Public GLES 3.1 source-alpha-saturate blending

The public GLES 3.1 blend-src-alpha-saturate draw
(`--public-gles31-blend-src-alpha-saturate-draw`) clears the 4×4 RGBA8 target
to opaque blue `(0, 0, 255, 255)` and enables `GL_BLEND` with
`glBlendFunc(GL_SRC_ALPHA_SATURATE, GL_ZERO)` and `GL_FUNC_ADD`. The
`GL_SRC_ALPHA_SATURATE` source factor is `min(srcA, 1 - dstA) = 0` for RGB
while its alpha factor is 1, so the opaque red source `(255, 0, 0, 255)`
produces opaque black `(0, 0, 0, 255)` at every pixel. The oracle asserts the
captured indexed blend controls `0x07801415`, all pixels, API `glReadPixels`
readback, allocation guard, completion and acknowledged cleanup. The shared
model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-src-alpha-saturate-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-src-alpha-saturate-draw --timeout 10800
```

### Public GLES 3.1 additive blending with back-face culling

The public GLES 3.1 blend-cull draw (`--public-gles31-blend-cull-draw`) clears
the 4×4 RGBA8 target to transparent black, enables `GL_BLEND` with
`glBlendFunc(GL_ONE, GL_ONE)` and `GL_FUNC_ADD`, and enables `GL_CULL_FACE`
with default `glCullFace(GL_BACK)`. Two CCW front-face triangles cover the left
half and two CW back-face triangles cover the right half: the left half blends
opaque red to `(255, 0, 0, 255)`, while the right half is culled and remains
transparent black `(0, 0, 0, 0)`. The oracle asserts the captured indexed
blend controls `0x07802223`, raster cull mode BACK and CCW front faces, all
pixels, API `glReadPixels` readback, allocation guard, completion and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-cull-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-cull-draw --timeout 10800
```

### Public GLES 3.1 stencil wrap and separate two-sided operation encodings

The public GLES 3.1 stencil-ops-wrap draw
(`--public-gles31-stencil-ops-wrap-draw`) seeds a D24S8 stencil target with 1
on the left half and 2 on the right half and enables stencil-only testing. The
front face uses `EQUAL` reference 1, readMask `0xff`, writeMask `0x3f` and the
`INCR_WRAP`/`DECR_WRAP`/`REPLACE` operation triple; the back face uses `NEVER`
reference 0, readMask `0x0f`, writeMask `0xc0` and the `ZERO`/`INCR`/`KEEP`
triple. A full-frame red draw passes on the left half and leaves the right half
transparent black. The oracle asserts the captured front tuple
`(4, 1, 0xff, 0x3f, 6, 7, 2)`, back tuple `(7, 0, 0x0f, 0xc0, 1, 3, 0)`,
depth disabled with stencil enabled, all pixels, initial transparent rows, API
`glReadPixels` readback, texel/allocation guards and acknowledged cleanup. The
shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-ops-wrap-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-ops-wrap-draw --timeout 10800
```

### Public GLES 3.1 additive blending with depth and stencil testing

The public GLES 3.1 blend-depth-stencil draw
(`--public-gles31-blend-depth-stencil-draw`) attaches a D24S8 target, clears
color to `(64, 32, 16, 255)` and depth to 0.5, seeds the left and right stencil
halves to 1 and 2, and draws four one-pixel columns under `GL_LESS` depth and
`GL_EQUAL` reference-1 stencil testing with `GL_ONE/GL_ONE` additive blending.
Columns alternate `z=-0.25` (depth pass) and `z=+0.25` (depth fail). Only
column `x=0` passes both tests and blends its `(128, 64, 32, 255)` fragment to
`(192, 96, 48, 255)`; columns `x=1..3` retain the clear color. The oracle
asserts the captured indexed blend controls `0x07802223`, LESS depth/write and
stencil enable with front/back EQUAL/KEEP state, all pixels, initial clear rows,
API `glReadPixels` readback, depth attachment guards, completion and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-depth-stencil-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-depth-stencil-draw --timeout 10800
```

### Public GLES 3.1 zero color-mask draw

The public GLES 3.1 color-mask-zero draw (`--public-gles31-color-mask-zero-draw`)
clears the 4×4 RGBA8 target to opaque blue `(0, 0, 255, 255)`, enables
`GL_BLEND` with `GL_ONE/GL_ONE` and `GL_FUNC_ADD`, calls
`glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE)`, and draws a full-frame
opaque red `(255, 0, 0, 255)` source. Every pixel remains opaque blue. The
oracle asserts the captured frame channel mask `0`, all final pixels, initial
blue rows, API `glReadPixels` readback, texture guards, completion and
acknowledged cleanup. Mesa removes blending when every color channel is
masked, so the captured blend state remains baseline (`blend.version=1`,
`blend.enable=0`, `blend.buffers=(0, 0, 0, 0)`) rather than the indexed
`ONE/ONE` word. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-color-mask-zero-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-color-mask-zero-draw --timeout 10800
```

### Public GLES 3.1 stencil ALWAYS testing

The public GLES 3.1 stencil-always draw (`--public-gles31-stencil-always-draw`)
uses a D24S8 target seeded with stencil 1 on the left half and 2 on the right
half, enables stencil-only testing with depth disabled, and calls
`glStencilFunc(GL_ALWAYS, 0, 0xff)`, `glStencilMask(0xff)` and
`glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP)`. The full-frame red triangle passes
both halves, producing `(255, 0, 0, 255)` at all 16 pixels. The oracle asserts
depth disabled/write 0 with stencil enabled and exact front/back tuples
`(6, 0, 0xff, 0xff, 0, 0, 0)`, initial transparent rows, all pixels, API
`glReadPixels` readback, texel and depth attachment guards, completion and
acknowledged cleanup. The shared model live replay passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-always-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-stencil-always-draw --timeout 10800
```

### Public GLES 3.1 blend-color clamping

The public GLES 3.1 blend-color-clamp draw
(`--public-gles31-blend-color-clamp-draw`) clears the 4×4 RGBA8 target to
transparent black, calls `glBlendColor(-0.25, 1.5, -2.0, 2.0)`, enables
`GL_BLEND` with `glBlendFunc(GL_CONSTANT_COLOR, GL_ZERO)` and `GL_FUNC_ADD`,
and draws a full-frame source `(128, 64, 32, 255)`. Mesa forwards unclamped
blend color to Gallium, so the oracle asserts the captured raw FP32 constant
words `(-0.25, 1.5, -2.0, 2.0)` together with the indexed blend control word
`0x07801617`; hardware clamps the constants to `(0, 1, 0, 1)` for the
normalized RGBA8 target, producing `(0, 64, 0, 255)` at every pixel. It also
checks the initial transparent rows, API `glReadPixels` readback, texture
guards, completion and acknowledged cleanup. The shared model live replay
passed.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-color-clamp-draw-preflight --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-blend-color-clamp-draw --timeout 10800
```

### Public GLES instanced draws

Mesa 22.3.6 exposed `GL_EXT_draw_instanced` on the modeled GSS1–GSS5
profiles. The producer linked `gl_InstanceIDEXT` in its normal GLES
2.0 context. It checked the original non-indexed draw with first vertex
one, a 16-bit element buffer with a nonzero byte offset, and 16-bit
indices from client memory. Mesa rejected an invalid first vertex and
an invalid index type. Zero-instance calls produced no submission.
The legacy context kept the extension disabled. [Khronos EXT_draw_instanced](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_draw_instanced.txt)

The assertion-enabled dual-CU GSS4 Verilator replays at `a1a4aab7a`
ran the original `glDrawArraysInstancedEXT` and the
`glDrawElementsInstancedEXT` call with client indices. Each draw used
the same six vertices for all four instances. The vertex shader read
the native instance ID from its input payload and used it to position
and color one column per instance. The independent checks verified the
original shader and vertex bytes, the checked client index upload,
read-only Sv32 permissions and allocation guards. All 16 RGBA8 pixels
in each 4×4 attachment matched the independent reference and GLES
`glReadPixels`. Both draws completed GNY2 retirement and acknowledged
context cleanup.

Mesa uses instanced draw support as one of its GLES 3.0 requirements.
The [public uniform-block draws](#public-gles-31-uniform-blocks) exercise
the separate block requirement.

Use the [public GLES producer build and GSS4 setup](#public-gles-vertex-attributes).

```sh
"$OUT/producer/native-gl-vertex" --instanced-arrays
"$OUT/producer/native-gl-vertex" --instanced-arrays "$OUT/gss4.bin"
"$OUT/producer/native-gl-vertex" --instanced-elements "$OUT/gss4.bin"
"$OUT/producer/native-gl-vertex" --instanced-client-elements "$OUT/gss4.bin"
```

Set `MODE` to `arrays` or `client-elements`. Set `BRIDGE` to launch
`native-gl-vertex --instanced-$MODE` with the observed profile and IPC
directory as its next two arguments.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-instancing "$MODE" \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Single Gallium indirect draws

The Gallium `draw_vbo` callback can read one array or indexed indirect
command from its original buffer. It waits for prior rendering and publishes
accepted compute writes before reading the command on the CPU. The ordinary
protected draw handles the decoded range, instance count, base instance and
signed base vertex. A truncated command or zero-instance draw submits no work.

The same sanitized Mesa build and assertion-enabled dual-CU model
`b2413f8b5` passed both layouts. The indexed draw exercised a signed base
vertex of −1 and a nonzero index offset. Both matched the four instance
IDs, all 16 RGBA8 pixels, GLES readback, allocation guards, GNY2 retirement
and observed context cleanup. The producer starts with original GLES
instancing state and supplies CPU-written arguments at the Gallium
callback. Public GLES indirect calls still require device qualification.

On the shared dual-CU model at `b2413f8b5`, an original ESSL dispatch
produced both command layouts in one guarded 8192-byte buffer. The indexed
command crossed the page boundary at byte 4092 and encoded a base vertex
of −1. In each replay, the same Gallium context consumed the original buffer
after actual scheduler retirement, PTE revocation and cache publication.
One reset and one DUT RAM image covered the full sequence. Compute retired
in 2,827 service cycles per replay. The array and indexed draws retired in
42,142 and 42,298 service cycles, respectively. The independent checks
covered both command layouts, allocation guards, all 16 RGBA8 pixels, GLES
readback, GNY2 and both mapping cleanups.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --indirect-draw-args
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --gpu-indirect-draw arrays --gpu-indirect-draw elements
```

### Public OpenGL single indirect draws

The native sample runtime exposes `GL_ARB_draw_indirect` through the pinned
Mesa default desktop OpenGL profile. The public fixture exercises
`glDrawArraysIndirect` and `glDrawElementsIndirect` without a version override.
In the GPU-producer fixture, an original ESSL dispatch writes the command
into the same buffer allocated by the application with `glBufferData`.
The public OpenGL call consumes that buffer after compute retirement and
cache publication. The fixtures exercise the array and indexed layouts
independently. Both application-written layouts passed on the assertion-enabled
dual-CU model at `b2413f8b5`. Each matched four instance IDs, all 16 RGBA8
pixels, GNY2 retirement and observed context cleanup.

On the same model, both GPU-written layouts passed with one DUT RAM image
per replay. Compute retired in 2,827 service cycles for each layout, and
graphics retired in 42,142 cycles for arrays and 42,298 for elements.
The independent oracle checked the command bytes, buffer guards, all 16
RGBA8 pixels, OpenGL readback, GNY2 retirement and both mapping cleanups.

To reproduce the application-written command, use the Gallium replay
setup below with `--public-gl-indirect-draw "$MODE"` and
`native-gl-vertex --public-indirect-$MODE {ipc}/profile.bin {ipc}` in the
bridge. To reproduce the GPU-written command, run both layouts on the
same prepared model.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --gpu-indirect-draw arrays --gpu-indirect-draw elements --public-gl-indirect
```

The pinned Mesa GLES 3.1 profile also requires at least 128 compute
invocations per workgroup and compute SSBOs, atomic buffers and images.
The single-command Gallium replay leaves those public capabilities pending.
For the P22 public texture cases, Mesa gates `OES_texture_buffer` on
compute images, buffer ranges and RGB32 buffer views. Mesa gates
`OES_texture_cube_map_array` on its ES 3.1 compatibility or ESSL 3.10 path,
geometry shader support and cube-array formats. The full GLES 3.2 profile
also requires public ASTC LDR support, tracked in P23.

Build the same public GLES producer used for the [border texture replay](NATIVE_TEXTURE_BINDING_CAPACITY.md#public-gles-border-textures).
Use one prepared GSS6/GJP6 model for `DUT` and reuse the producer for both
layouts. Set `MODE` to `arrays` or `elements` with the matching `BRIDGE`
argv JSON and a unique container name for each run.
The bridge launches `native-gl-vertex --indirect-$MODE {ipc}/profile.bin {ipc}`.

```sh
"$OUT/producer/native-gl-vertex" --indirect-"$MODE" "$OUT/float-depth.bin"
python3 -B scripts/native_sample_owner_controller.py --gallium-indirect-draw "$MODE" \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public OpenGL mixed-size framebuffers

Mesa 22.3.6 exposed `GL_ARB_framebuffer_object` on the modeled GSS1–GSS5
profiles. The legacy compatibility context omitted the extension.
The protected draw uses the common attachment rectangle, keeps each
renderbuffer's row pitch and ends each read/write view at the last pixel
of that rectangle. [Khronos ARB_framebuffer_object](https://registry.khronos.org/OpenGL/extensions/ARB/ARB_framebuffer_object.txt)

The assertion-enabled dual-CU GSS4 Verilator replay at `69662f201`
rendered into four RGBA8 renderbuffers sized 20×4, 4×7, 36×6 and 52×5.
It kept the application’s 8×8 viewport, the 4×4 shared framebuffer
extent and original row pitches of 128, 64, 192 and 256 bytes.
The independent oracle checked the original shader and vertex bytes,
Sv32 permissions, the exact attachment ranges and all 64 pixels in
the shared area. The backing outside that area and allocation guards
retained their original bytes. OpenGL `glReadPixels` on the four original
renderbuffers, GNY2 retirement and acknowledged context cleanup passed.

Mixed framebuffer sizes satisfy one of Mesa's GLES 3.0 requirements.
Product timing remains pending.

Use the [public GL producer build and GSS4 setup](#public-gles-vertex-attributes).

```sh
"$OUT/producer/native-gl-vertex" --mixed-framebuffer
"$OUT/producer/native-gl-vertex" --mixed-framebuffer "$OUT/gss4.bin"
```

Set `BRIDGE` to launch `native-gl-vertex --mixed-framebuffer` with the
observed profile and IPC directory as its next two arguments.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gl-mixed-framebuffer \
  --executor "$GSS4/executors/native-sample/executor" \
  --executor-qualification "$GSS4/executors/native-sample/qualification.json" \
  --executor-checker "$PWD/scripts/prepare_owner_executor.py" \
  --executor-checker-python "$(command -v python3)" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Maximum sampled texture extents

Four original Mesa 22.3.6 Gallium `PATCHES` draws passed on the
assertion-enabled dual-CU GJP5 Verilator executor at `aada615ea`
and on the shared dual-CU GJP6 executor.
The 4×4 draws used four 4× MSAA color attachments. The five linked
graphics stages read through checked sampler views, and the geometry
shader checked the maximum dimension or layer count with `textureSize`.

| Texture | Device boundary | GJP5 cycles | GJP6 cycles |
| --- | --- | ---: | ---: |
| 2048×2048 ASTC 2D | Last base-level block and 1×1 mip 11 | 79,574 | 96,532 |
| 256-layer stencil array | Last texel of layer 255 | 83,280 | 100,204 |
| 2048×2048 ASTC cube | Last block and 1×1 mip 11 on the −Z face | 125,610 | 142,500 |
| 256×256×256 RGBA8 volume | Texel (255, 255, 255) and 1×1×1 mip 8 | 86,340 | 103,298 |

The producer and independent oracle checked one-past-limit rejections,
mip ranges, original texel guards and Sv32 read-only permissions. The
ASTC and volume stages shared their original backing. Attachment images,
allocation guards, GNY2 retirement and context cleanup passed in all four
draws. The first three GJP5 replays used source `0d24e17e6` and the volume
replay used `bc21dac50`. The final source also passed the ASan/UBSan DRM
and Sv32 preflight for the first three draws.

The 128 MiB allocation ceiling has metadata preflight coverage. Public
GLES 3.1 resource-limit and linked stage-interface preflight results are
recorded in [Public GLES 3.1 resource limits and stage interfaces](#public-gles-31-resource-limits-and-stage-interfaces);
native draw/product qualification of those interfaces remains pending.

Reuse the prepared GJP6 executor. The cycle counts measure service
through retirement with the original formats and mip layouts.

```sh
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 \
    --ordinary-texture-extents "$domain"
done
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800 \
  --ordinary-volume-extent
```

## F: framebuffer and viewport extent — partial

[GNC2](NATIVE_BINNED_GRAPHICS_PIPELINE.md) reports the configured frame extent;
[GTC1](NATIVE_TYPED_GRAPHICS_ABI.md) reports sample and resident attachment
capacities. The alignment performance target is two CUs at 640×480/60 FPS;
this does not reduce the 2048×2048 renderbuffer capacity requirement. The
explicit [two-CU VGA qualification profile](COMPILED_NATIVE_PRODUCT_QUALIFICATION.md#two-cu-vga-target)
retains four native engines, one texture cluster, the 65,536-entry directory
and the complete 2048-axis API capacity. Its smoke or emission result alone
cannot close the complete-frame or physical-clock gates. Larger descriptor
fields and small tile storage do not prove a larger native target. Qualify a supported full-size
configuration, extreme viewport/scissor coordinates, format/sample-specific
admission and complete backing/resolve bounds before advertising these limits.

The [GLES 3.1 resource-limit preflight](#public-gles-31-resource-limits-and-stage-interfaces)
passed with four RGBA8 color renderbuffers and one D24S8 depth/stencil
renderbuffer, all at four samples. At both 2048×1 and 1×2048, requests
for 2049 on the long axis returned `GL_INVALID_VALUE` and requests for
five samples returned `GL_INVALID_OPERATION`. Each attachment retained its
dimensions, format and sample count. The framebuffer remained complete
with one sample buffer and four samples. This checks storage and attachment
state without drawing, resolving or allocating a full 2048×2048 target.

The [independent native maximum](NATIVE_RENDER_TARGET_EXTENT.md) has an
explicit 2048-axis complete-host emission profile and 975 bounded production-
capacity image-admission checks. The subsequent
[version-2 API grid path](NATIVE_API_EXTENT_QUALIFICATION.md) carries a full
65,536-tile count, and the explicit profile selects that paged capacity for
2048×2048 targets with 8×8 tiles. Product defaults remain unchanged. Native
frame execution, independent stored-image verification and viewport/scissor
qualification remain required. Metadata and admission checks do not close F
or H6.

The [GLES 3.2 stage resource contract](GLES32_STAGE_RESOURCE_LIMITS.md) adds
geometry/tessellation limits and the larger combined resource namespaces;
its implementation remains open. The remaining format and compute/storage
limits remain in the original H0–H8 plan. This capacity map alone closes no milestone. The separate
[H0 acceptance record](MOBILE_GPU_MILESTONE_ACCEPTANCE.md) covers the contract
and measurement foundation; the implementation gaps above remain required.
