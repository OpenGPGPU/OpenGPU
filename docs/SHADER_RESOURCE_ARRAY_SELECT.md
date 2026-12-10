# Dynamic shader resource-array selection

`ShaderResourceArraySelectUnit` validates one dynamically selected entry of a
shader resource array and publishes its logical slot:

- the 32-bit index must be below the array length, the 33-bit `base + index`
  sum must stay below the stage descriptor limit, and the entry must be marked
  bound in a sixteen-entry bitmap;
- sampler arrays require a dynamically uniform index; uniform blocks, images
  and storage buffers may use divergent indices;
- zero lengths, lengths above sixteen, out-of-range indices and unbound
  entries are rejected without publishing a slot;
- the result distinguishes out-of-range, unbound and divergent-sampler faults.

300 random cases plus directed boundary cases cover the standalone selector
(`RESOURCE_ARRAY_SELECT`).

## Checked graphics sampler arrays

The five graphics emitters lower Mesa's indirect sampler operands to a
selection from the reflected array. They require one to sixteen declared,
type-compatible entries mapped to contiguous API units. The selected API
unit is then used by the existing checked sample, fetch or size instruction.

The private selector uses custom-0 `tex.select` and custom-1 `vtex.select`,
with function 62 and `funct3=0`. The vector form sets `vm=1`. `rs1` holds the
full 32-bit index. `rs2[6:0]` holds the first API unit, `rs2[11:7]` holds the
array length, and the upper bits must be zero. The result is the API unit in
`rd`. The checked texture owner admits the result only for a legal stage
namespace and bound slot, and verifies that all active lanes of a vector
issue supply the same index and descriptor. Invalid selections issue no
sampler or texel memory requests.

Original Mesa isoline, triangle and quad programs passed ASan/UBSan DRM and
Sv32 preflight. All 15 original RX programs contain the expected selector
before the texture operation. Each graphics stage bound the full sixteen
entries at API units 80 through 95. Dynamic indices reached entries 0 and
15, which had different original texels and widths. The scalar geometry
validator accepts the `lui` and `addi` that encode this descriptor while
still rejecting a range that extends beyond unit 95. A directed Verilator
test checked the maximum range in scalar and vector programs, a subsequent
fetch, and divergent indices on inactive lanes. It checked that active-lane
divergence, unbound slots and malformed ranges fail before any texture read.
The independent replay oracle
checks both selected bindings and all four attachments. Composed GJP5
execution, noncontiguous API-unit mappings, the public GLES limits and
other resource classes in the original compiler path remain pending.

Use the pinned Mesa build environment described in
[Native five-stage sources](NATIVE_FIVE_STAGE_SOURCE.md#reproduction).

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-sampler-arrays --sanitize --build "$SAMPLER_OUT"
mkdir "$SAMPLER_OUT/session"
"$SAMPLER_OUT/native-five-geometry" "$SAMPLER_OUT/sources" \
  --cpu-preflight "$SAMPLER_OUT/session" --sampler-arrays
python3 -B scripts/test_native_joint_geometry_live_oracle.py
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "select checked sampler arrays"'
python3 -B scripts/qualify_native_joint_geometry_live.py --sampler-arrays \
  --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
```

## Ordinary fragment sampler arrays

On sample hosts with the GTO1 fragment sampler-array capability, the ordinary
Gallium draw retains the linked NIR array extents and lowers an indirect
fragment sampler to the same native array selector. The ordinary path uses 32
stage-local GXR1 slots and accepts arrays of up to sixteen entries. The selector
checks the full index and active lanes before reading the immutable root and
selected binding. An empty slot fails before sampler, image or texel reads.
The DRM driver reports `OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_SAMPLER_ARRAYS`
after sample and descriptor discovery and gates the selector at code admission.
The feature-query test verifies joint discovery with vertex transform feedback
in every combination of the two capabilities.

The original ESSL 3.20 sampler program passed the sanitized Mesa and Linux
CPU preflight through ordinary `draw_vbo`. Two indexed draws changed the
uniform between 0 and 15. The native fragment code contained the vector
selector and the binding list retained only the two original RGBA8 views.
The RTL test checked both endpoints in a grouped fragment engine alongside
the unbound slot, full-width index, invalid descriptor and divergent active
lanes. It checked the subsequent fetch and reuse after rejection. The existing
checked graphics and compute selector tests also passed. Shared-model pixel
replays of indices 0 and 15 passed on the assertion-enabled dual-CU
GSS6/GJP6 model at `56286b415`. Both original Mesa draws retained their
protected sampler and uniform views and matched all 4×4 output pixels,
allocation guards, device retirement and context cleanup.

The default Mesa GLES 3.1 combined profile now advertises
`GL_EXT_gpu_shader5` through the pinned `st_extensions` patch, so ESSL 3.10
accepts a dynamically uniform sampler-array index. The public
`--gles31-sampler-array` preflight binds sixteen integer sampler views and
submits one draw that selects the last entry through a uniform index. The
rebuilt shared GSS6/GJP6 model (head `2e92b1948`) accepted the preflight: ES
3.1, the observed extension string, the original protected sixteen-entry
binding table and the GTO1 selector lowering. The public live replay passes on the same model: the original ESSL 3.10 shader selects entry 15 through a uniform index, and all four pixels, API readback, device retirement and context cleanup matched.
[EXT_gpu_shader5](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_gpu_shader5.txt)

Build the sanitized Gallium producer in the pinned Mesa environment. The
CPU preflight models GTO1 on the combined `float-depth.bin` profile.
[Modeled profile reproduction](SAMPLE_RATE_SHADING.md#public-opengl-floating-point-depth-attachments)

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$OUT/geometry"
python3 -B - "$OUT/float-depth.bin" "$OUT/sampler-array.bin" <<'PY'
from pathlib import Path
from struct import pack_into, unpack_from
import sys

profile = bytearray(Path(sys.argv[1]).read_bytes())
assert profile[-104:-96] == b'OGGTO001'
features = len(profile) - 8
pack_into('<I', profile, features, unpack_from('<I', profile, features)[0] | 256)
Path(sys.argv[2]).write_bytes(profile)
PY
"$OUT/geometry/native-five-geometry" --sample-sampler-array-preflight \
  userspace/tests/native_sample_essl "$OUT/sampler-array.bin"
python3 -B scripts/test_compute_feature_query.py
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TextureSampleExecuteUnitSpec -- -z "authorize ordinary sampler arrays"'
```

### Nested fragment sampler arrays

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` replayed two
ordinary Gallium draws from an original ESSL 3.20 shader with a 4×4 sampler
array at API binding 23. The uniform supplied the row in its low bits and
the column in its high bits. The `[1][2]` draw selected the red texture at
flattened slot 6. The `[2][1]` draw selected the blue texture at slot 9.
Each replay checked sixteen pixels, the original shader and uniform bytes,
both read-only texture views, the sparse binding table through slot 9,
allocation guards, device retirement and context cleanup. Public GLES
version qualification remains pending.

Use the sanitized `native-five-geometry` producer from the build above.
Set `REPLAY_SLOT` to 6 and then 9. The Linux bridge command for each run
invokes `native-five-geometry --sample-nested-sampler-array-live SHADERS
{ipc}/profile.bin {ipc} REPLAY_SLOT`, with the original
`userspace/tests/native_sample_essl` directory at `SHADERS`. The controller
reads the sampler-array capability from the bound executor.

```sh
python3 -B scripts/native_sample_owner_controller.py \
  --executor "$BUILD/model/native_product_driver" \
  --executor-qualification "$BUILD/executor.json" --joint-verilator-rtl "$RTL" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_CONTAINER" \
  --gallium-nested-sampler-array "$REPLAY_SLOT" --samples 1 --timeout 3600
python3 -B scripts/test_native_sample_owner_oracle.py
```

## Checked compute sampler arrays

The compute selector checks the index and active-lane agreement before reading
the immutable GXR2 task root. It validates the root identity and binding map,
then returns the selected API unit. The subsequent fetch resolves that unit
to its private binding slot. The driver preserves the LUI and ADDI constant
for a full sixteen-entry descriptor.

The two-CU Sv32 Verilator test verified scalar selection of the first entry
and four-lane vector selection of both endpoints. It checked rejection of an
unbound entry and index 16, held root and texel read faults, and successful
checked and legacy reuse after retirement. The version-2 ioctl fixture
admitted the full descriptor and rejected length 17 and a scalar load without
pointer provenance. The compute RTL fixture uses explicit instruction words.

On a screen with the version-2 compute resource transport, Gallium reads the
linked NIR sampler extents before Mesa lowers the shader to TGSI. It lowers
Mesa's unsigned index clamp and indirect fetch or size query to native
instructions. The submission packs the bound stage-local views and retains
their original buffer ranges beside the SSBOs. A missing dynamic entry is
absent from the root map. A missing static sampler or a view with the wrong
return class fails Gallium validation before submission.

The sanitized Mesa 22.3.6 and Linux fixture compiled an ESSL 3.20 shader with
a sixteen-entry buffer sampler array and an adjacent static sampler. It
verified that API units 8, 23 and 43 mapped to Gallium slots 0, 15 and 16, and
checked the driver-published root after binding both endpoints, removing one
and rebinding it in the same context. A two-CU Sv32 Verilator replay consumed
the four original shader and Linux resource snapshots on one DUT. It checked
24 output words and their byte guards for both endpoints and the rebind. The
unbound selection produced a precise trap on each CU before any texel read
or SSBO write. The following dispatch completed without a device reset.

Drivers advertise combined submissions with
`OPENGPU_DRIVER_FEATURE_COMPUTE_CHECKED_TEXTURE_RESOURCES`. The image ioctl
selects the compact checked views through `texture_version`. The uniform,
counter-source and indirect ioctls use
`OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_VIEWS` in the nested resource flags.
The checked texture root accompanies the existing per-resource records.

The sanitized Mesa and Linux fixture verified a write-only R32UI image at
API unit 2, a UBO at API binding 9, and an independent counter alongside the
array and SSBOs. It checked both direct and indirect submission, the retained
counter window, and the immutable 12-byte dispatch snapshot. A driver exposing
the original direct capability rejects the combined shader before binding
resources.

The two-CU Sv32 Verilator replay ran nine original submissions on one model.
Five combined cases exercised a writable image, an image plus UBO with
direct and indirect dispatch, and both forms with an independent atomic
counter. The oracle checked 104 image and SSBO words, their guards, 16
acknowledged counter increments, two precise unbound-entry traps, and
same-DUT recovery. Full-host integration and public GLES qualification remain
pending.

Use the pinned Mesa build environment described in
[Native five-stage sources](NATIVE_FIVE_STAGE_SOURCE.md#reproduction).

```sh
python3 -B scripts/test_compute_texture_ioctl_flow.py
python3 -B scripts/test_gallium_texture_namespace.py --checked-texture-arrays --sanitize \
  --build "$CHECKED_COMPUTE_OUT" --artifacts "$CHECKED_COMPUTE_INPUTS"
sbt -batch -Dopengpu.simBackend=verilator -Dopengpu.galliumCheckedTextureArrayQualification=1 \
  -Dopengpu.galliumTextureNamespaceInputs="$CHECKED_COMPUTE_INPUTS" \
  'Test / runMain opengpu.system.QualifyGalliumTextureNamespace'
sbt -batch -J-Xmx6g -Dopengpu.simBackend=verilator -Dopengpu.simJobs=2 \
  -Dopengpu.galliumCheckedTextureArrayQualification=1 \
  -Dopengpu.galliumCheckedTextureResourcesQualification=1 \
  -Dopengpu.galliumTextureNamespaceInputs="$CHECKED_COMPUTE_INPUTS" \
  'Test / runMain opengpu.system.QualifyGalliumTextureNamespace'
sbt -batch -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "execute checked compute sampler selection"'
```

## Gallium draw bindings

On a verified GJP5 screen, the ordinary PATCHES draw uses the sampler slots
and array lengths from the linked NIR. Gallium binds the actual view for
each stage slot after resolving the application's texture units. The
protected build retains each original RGBA8 2D allocation and its sampler
state. Buffer sampler views retain their exact byte range and use no sampler
table when the stage has only buffers.

The original Mesa sampler-array and buffer programs passed sanitized
ordinary `draw_vbo` DRM and Sv32 preflight in all three domains. An
independent walk verified 80 sampler-array slots across five stage maps,
original textures for each element, both dynamic endpoints, and the
eight-byte buffer windows at offset 64 with read-only mappings. Gallium
released the texture bindings while the original draw fence was pending.
The protected owner still held the original texels and sampler state.
Three untextured draws also passed preflight.

The assertion-enabled two-CU GJP5 Verilator model at `786461d701` ran all
three original Mesa sampler-array programs through the protected draw path.
The oracle checked the selected elements on all five stages, four
multisampled attachments, allocation guards and acknowledged retirement.
Isoline, triangle and quad took 83,154, 92,536 and 125,414 service cycles,
respectively. The ordinary Gallium triangle draw took 91,503 service cycles
at `786461d701`. The ordinary isoline and quad draws took 78,311 and
124,415 service cycles on the dual-CU model at `ba71bf952`. All three passed
the same attachment and lifetime checks. Public GLES limits remain pending.

### Shared GSS6/GJP6 device replay

The original linked source at `4a2a39505` replayed all three tessellation
domains on the assertion-enabled dual-CU GSS6/GJP6 model at `b2413f8b5`.
The independent oracle checked the selected elements across VS, TCS, TES,
GS and FS, the original read-only sampler views, four multisampled
attachments, allocation guards, retirement and acknowledged context cleanup.

| Tessellation domain | Service cycles |
| --- | ---: |
| Isoline | 109,370 |
| Triangle | 118,752 |
| Quad | 150,814 |

Use the [shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)
and set `DUT` to that build directory.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --sampler-arrays \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --producer-memory-mib 6144 --timeout 10800
```

### Gallium draw reproduction

In the pinned Mesa build environment, run each ordinary domain for the
sampler-array sources above and build the buffer sources in a separate
directory.

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-buffer-textures --sanitize --build "$BUFFER_OUT"
for domain in 0 1 2; do
  mkdir "$SAMPLER_OUT/draw-$domain" "$BUFFER_OUT/draw-$domain"
  "$SAMPLER_OUT/native-five-geometry" "$SAMPLER_OUT/sources" \
    --cpu-preflight "$SAMPLER_OUT/draw-$domain" "--ordinary-sampler-arrays-$domain"
  "$BUFFER_OUT/native-five-geometry" "$BUFFER_OUT/sources" \
    --cpu-preflight "$BUFFER_OUT/draw-$domain" "--ordinary-buffer-textures-$domain"
done
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --sampler-arrays \
  --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --ordinary-sampler-arrays "$domain" \
    --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
done
python3 -B scripts/qualify_native_joint_geometry_live.py --ordinary-buffer-textures triangle \
  --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
```
