# Concurrent native texture binding capacity

Four explicit local hardware cases pass: two retain the original unbanked
concurrent-stage path, and two exercise the production banked pool. Each stage
executes a real CU program with 128 invocations, sixteen lanes and eight warps.
Vertex and fragment tasks overlap on separate CUs and retain independent roots
containing 32 distinct bindings each.

The shader derives its binding index from the invocation ID, covering all 32
indices four times in each healthy task, and samples every RGBA component.
Every result matches the independent image-format reference. Distinct stage
colors and actual texel-line reads check all 64 native binding records.
The vertex shader also exports its selected binding ID.

| Qualification boundary | Result |
|---|---|
| Original namespace path | Two CUs; 128 invocations per stage; concurrent disjoint ownership and both root reads |
| Banked path | Four configured CUs, two physical clusters, five pool clients, 128 response rows per cluster and 28 characterized SRAMs; both native stages require successful nonfallback banked replies for all 32 bindings |
| Local payloads | Fixed 64 KiB pool, 16 KiB lease ceiling; one local batch per healthy stage task |
| Controlled spill | The same pool and lease ceiling; one spilled batch per healthy stage task with larger private prefixes |
| Address boundary | Two full binding tables occupy the final 4 KiB of the 32-bit address space; the fragment table ends at exclusive 4 GiB |
| Invalid index and recovery | Vertex index 32 and fragment index 32 independently fault without exports; the peer completes and subsequent healthy tasks succeed |
| Lifetime | Submitted root mutations cannot replace captured resources; completion values remain held; memory, payload reservations and task ownership drain |

Each payload profile executes five draws per stage: healthy, vertex fault,
healthy reuse, fragment fault and healthy reuse. Each pair of local/spill cases
executes 20 native stage tasks, including four expected faults, 1,024 vertex
exports, 256 fragment quads and 8,192 checked RGBA component results. Both pairs
finish with zero failures, errors or skips.

The banked fixture uses aligned RGBA8 views with bilinear sampling. A real
compute loop occupies CU0 so the dispatcher places the graphics tasks on CU1
and CU2, reaching opposite physical clusters without forged ownership masks.
Public pool handshakes check selected binding, tag, identity and exact RGBA;
a fallback response cannot count as banked coverage. Both cluster data ports
must issue reads. The blocker is reset only after all five draws and every
graphics, texture, payload and external-memory owner have drained.

This qualifies the native stage namespace through actual CU execution. It does
not declare 64 combined API texture units: API unit sharing, active-sampler
accounting and linker/binding rules remain separate contracts. The fixtures use
small caches, bare translation and synthetic fragment inputs. The banked check
configures four CUs but runs two graphics owners alongside its compute blocker;
it does not qualify four simultaneous graphics tasks, a full host framebuffer,
general resource visibility,
whole-host timing or product frame rate. H6 remains open.

Run each qualifier and payload profile in a fresh JVM outside PR/nightly lanes:

```sh
git submodule update --init depends/asap7_sram_0p0
for qualifier in NativeTextureBindingCapacity NativeBankedTextureBindingCapacity; do
  for profile in local spill; do
    sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 \
      -Dopengpu.productQualification=0 -Dopengpu.simJobs=1 \
      -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
      -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
      -Dopengpu.simHierarchy=GpuComputeUnit \
      -Dopengpu.textureBindingPayload="$profile" \
      "Test / runMain opengpu.graphics.Qualify${qualifier} --reports .artifacts/${qualifier}/${profile}" || exit
  done
done
```

Keep `opengpu.simHierarchy=GpuComputeUnit`; the banked pool and its assertions
remain together in the top model. Its fixture includes the pinned SRAM models.

Each entry point checks exact selected test names and counts and rejects failed,
errored or skipped XML cases. Each suite is excluded from automatic discovery.
Remove the temporary outputs after validation and diagnosis finish.

## Six-stage checked texture namespace

The internal GXR2/GXB2 records retain API units 0–95 and map them to 32 private
slots per stage. Each active stage and unit pair counts toward the combined
limit of 96, so six stages may use the same 16 API units. The map requires a
unique private slot for each active API unit within a stage.

The layouts retain version 1 at word 2 and use resource selector 2. The
generated C records and JSON layouts use the Chisel field widths and offsets.
The C table builder checks the active map against the supplied immutable
entries and writes full API units into the mapped binding records. Linux
ASan/UBSan checks covered all six stages, sparse slots, shared units, the
96-pair boundary and rejection before writing the destination.

The Verilator suite checks the actual native sample, fetch and size engines
in all six stages. It verifies API unit 95 in slot 17 and API unit 17 in
slot 31, with independent memory addresses and return values. It also checks
the 97th active pair, a duplicate API unit, malformed map records, a held
memory request, cancellation, delayed memory faults and healthy reuse.
The legacy suite covers the earlier native texture paths.

These component tests supply instructions and memory replies through peers.
The isoline system fixture also runs actual TCS and TES vector sample
instructions on a two-CU model with four lanes and two warps per CU. The TCS
sample changes the segment count to two and the TES sample supplies an exact
vertex export. Both stages use API 95 with distinct slots and memory credits.
Cancellation holds completion until the texel reply drains, distinguishes a
late physical read fault, and permits healthy reuse without a reset.

Mesa 22.3.6 also linked original ESSL TCS and TES shaders using API unit 95
in both stages. The compiler emitted 120 TCS words and 127 TES words, which
passed the Linux ASan/UBSan RX snapshot fixture. The same words ran on the
two-CU isoline fixture. The TCS sample generated two segments. Both TES
vertices exported the original patch position and the exact floating-point
sum of sample, fetch and size results. The fixture supplied the input patch
and external memory replies.

The same Mesa programs also passed with bilinear RGBA8 through a shared
texture pool. Both stages issued actual texel-line reads and retired grouped
results with the fallback flag clear. The pool held its outstanding reply
through cancellation and distinguished a late physical fault before reusing
the task. This fixture used one two-CU cluster and 16 response rows.

The checked joint geometry reader captures all six stage maps and roots in a
GGA2 attachment. All three domains check the attachment version before using
the range. Verilator checks a held 96-pair attachment, an exclusive 4 GiB
root limit, map padding, duplicate units and overlap with another root.

The private owner fixture checks GXR2 and GXB2 built from retained original
GEMs. TCS and TES bind API unit 95 in different slots at different byte
offsets. The fixture reads the placed descriptor words and the actual Sv32
leaf permissions, checks a source mutation during capture, and verifies
rollback and reuse after a mapping failure.

The protected joint geometry BUILD and prepare fixture covers GGA2 in all
three domains. It verifies stage-root relocation, matching maps, physical
read/write alias rejection across distinct GEM handles, and command
admission only with the corresponding profile.

The version-3 DRM fixture captures a 96-pair binding list, then submits a
TCS view of the original GEM. It checks the producer fence before BUILD,
the GGA2 placement, the reference after the file handle closes, and whole
owner cleanup on queued cancellation.

In the checked three-domain renderer, the captured GGA2 scope is retained
with the range and reaches the TCS, TES and GS clients. The renderer
elaboration verifies the nine grouped client connections. The GS transport
fixture checks both physical reply tags under stalls, with fault status held
until response retirement.

The opt-in GJP5 factory connects the later-stage clients and the native
graphics clients to one physical texture pool. The C and Scala codecs check
the four discovery words. The replay probe also requires the GCR1 resource
flags `0x18b67ff`, including checked compute texture support. Host elaboration
checks the connection and cancellation path.

The linked Mesa GS emitted 106 words with sample, fetch and size instructions
at API unit 95. The Linux ASan/UBSan fixture verified the immutable RX
snapshot. The same words on a two-CU Verilator model with scalar FP32 and the
shared texture pool exported exactly 2.25. The fixture also checked
cancellation with a held texel reply, a physical read fault and healthy reuse
without reset.

The five-stage Mesa producer compiled original VS, TCS, TES, GS and FS texture
instructions into a version-3 DRM draw in each tessellation domain. Linux
ASan/UBSan verified all 96 retained bindings from their actual read-only Sv32
windows after the producer released its texture reference. Each stage maps
API unit 95 to private slot 15. The independent replay oracle checks the
placed GGA2 table and the original texel bytes. The TES fetch, GS sample, GS
size and VS fetch affect distinct channels. The FS sample changes only MRT3.

The two-CU vertex patch fixture executes a literal checked VS fetch at
API unit 95 in private slot 31 and verifies the actual texel read and patch
value. It also exercises a held reply during cancellation and healthy
reuse while the independent compute CU awaits memory.

The checked renderer retains the fragment map for the frame after range
capture, including replay after the geometry range retires. A two-CU fragment
fixture samples API unit 95, drains a delayed physical texel fault, and
reuses the shader path successfully. The legacy sampler fixture also passes.

The checked compute route publishes an immutable stage-2 table from the
version-2 texture views. The API unit and private table slot are independent.
The DRM fixture checks the API 95 mapping, backing reference deduplication,
unbound and duplicate units, and protected VM admission. The two-CU RTL
fixture executes a compute texture fetch through read-only Sv32 pages,
holds and faults a physical texel response, and reuses the original v1
texture table path on the same model.

The assertion-enabled compact GJP5 Verilator host executed all three original
Mesa draws at source revision `942bae385`. The two 16×8 CUs rendered each 4×4
fixture. Independent checks verified all four attachments, the 96-pair GGA2
map, original RX and read-only views, physical guards, ordered retirement and
final context cleanup. Isoline, triangle and quad took 83,188, 87,844 and
120,824 service cycles, respectively. The compact host uses an eight-set,
two-way L2. Clock, throughput and VGA60 qualification are tracked separately.

Emit the checked geometry fixture with the compact GJP5 factory. Run the
protected scene recipe with a qualified GJP5 executor and its prepared DUT.

```sh
sbt -batch -Dopengpu.productQualification=0 \
  "Test / runMain opengpu.system.PrepareProtectedJointOwnerHost $GJP5_FIRRTL --compact-joint-geometry-checked-textures"
python3 -B scripts/qualify_native_joint_geometry_live.py --checked-textures \
  --executor-build "$GJP5_EXECUTOR_BUILD" --dut-dir "$GJP5_DUT" --timeout 14400
```

The Verilator route elaborates the same compact factory with inline assertions
and the pinned SRAM simulation models. Use the pinned Mesa build environment
for replay. Set `FIRTOOL` to the Chisel-pinned firtool executable and initialize
the `depends/asap7_sram_0p0` submodule. A linked worktree can pass the submodule
checkout with `--sram-source`. The preparer reads the macro sources from the
pinned commit.

With the RTL at `786461d701`, an ordinary Gallium isoline PATCHES draw
validated border sampling and four multisampled color attachments on the
assertion-enabled dual-CU GJP5 Verilator host. The original Mesa record retired
in 76,684 service cycles. The extended target/domain matrix and product
throughput qualification remain pending.

```sh
gjp5_out="$PWD/.artifacts/gjp5-verilator"
python3 -B scripts/prepare_joint_geometry_verilator.py \
  --firtool "$FIRTOOL" --output "$gjp5_out" --jobs 4 --build-memory-mib 16384
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --checked-textures \
  --executor-build "$gjp5_out/verilator" --dut-dir "$gjp5_out/rtl" --timeout 14400
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --ordinary-border-textures isoline \
  --executor-build "$gjp5_out/verilator" --dut-dir "$gjp5_out/rtl" --timeout 14400
```

### Shared five-stage border replay

On the assertion-enabled dual-CU GSS6/GJP6 model at `bd1dfe20b`, an
ordinary Gallium triangle PATCHES draw verified RGBA8UI border sampling
and gathers in the linked five-stage program. The quad PATCHES draw
verified linear footprints containing both texel and float border taps.
The triangle and quad retired in 102,040 and 147,192 service cycles
respectively. Each draw passed independent pixel checks on four
multisample attachments, original allocation guards and acknowledged
device cleanup.

Use the prepared shared GSS6/GJP6 model for `DUT`.
[Shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

```sh
for domain in triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --ordinary-border-textures "$domain" \
    --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 10800
done
```

### Public GLES border textures

Default OpenGL ES 3.0 on pinned Mesa 22.3.6 exposed
`GL_EXT_texture_border_clamp`. The original fragment shader sampled RGBA8
with linear filtering and RGBA8UI with nearest filtering in one 4×4 draw.
The producer set and queried both border colors through GLES and assigned the
samplers to distinct nonzero texture units. [EXT_texture_border_clamp](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_texture_border_clamp.txt)

The assertion-enabled dual-CU GSS6/GJP6 model at `bd1dfe20b` matched the
protected GXS2 colors and filters, both original read-only texture views,
and all RGBA8 pixels. The four columns cover partial border footprints,
interior sampling and a full border footprint. The producer's
`glReadPixels` matched the device bytes after GNY2 retirement and observed
cleanup.

The current 4×1 fixture checks Mesa's 2,048-byte vertex stride limit and
submits three positions at that stride through `glVertexAttribPointer`.
The sanitized preflight and protected input check preserve the original
4,112-byte read-only range, including the last position across a page
boundary. The four X coordinates retain the original border footprints.
The shared assertion-enabled dual-CU model at `b2413f8b5` matched the
protected sampler state, all four pixels, `glReadPixels`, device retirement
and observed cleanup using the fixture from `57cc8745f`.

Build the sanitized public Mesa producer and the modeled `float-depth.bin`
profile in the pinned Linux Mesa environment.
[Floating-point depth preflight](SAMPLE_RATE_SHADING.md#public-opengl-floating-point-depth-attachments)

```sh
"$OUT/producer/native-gl-vertex" --border-textures "$OUT/float-depth.bin"
```

Set `DUT` to the prepared shared GSS6/GJP6 model. Set `BRIDGE` to the Docker
argv JSON that mounts the active IPC directory and launches
`native-gl-vertex --border-textures {ipc}/profile.bin {ipc}`. Use the same
container name in the controller and the bridge. The controller forwards
its receipt timeout to the Docker producer.
[Shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gles-border-textures \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Public GLES standalone stencil texture

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` replayed the
default Mesa GLES fragment shader sampling a 2×2 `GL_STENCIL_INDEX8` texture.
The protected descriptor covered the original read-only GEM. The independent
oracle matched all eight RGBA8 pixels, and the producer matched
`glReadPixels` after GNY2 retirement and observed cleanup.

Build the public Mesa producer using the pinned Linux environment described
above. Set `PROFILE` to an observed shared profile with packed stencil and
use it for the CPU preflight. That preflight also allocates the advertised
X24S8 2D-array sampler format and verifies that a scissored GLES clear changes
only the selected stencil texel in the subsequent draw's sampled storage.

```sh
python3 -B scripts/test_native_five.py --public-gl-vertex-producer --build "$OUT/producer"
"$OUT/producer/native-gl-vertex" --stencil-texture-preflight "$PROFILE"
```

Use the shared model and Docker bridge setup described above. Launch the
producer with `--stencil-texture-live {ipc}/profile.bin {ipc}` in the bridge.

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gles-stencil-texture \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

For the scissored clear variant, use `--stencil-clear-live` in the bridge and
`--public-gles-stencil-clear` in the controller. The same dual-CU model
matched the selected stencil texel changing from 19 to 23, the three
preserved texels, all eight pixels, GLES readback and observed cleanup.

The array preflight uploads two distinct 2×2 stencil layers, checks layer 1
as a framebuffer attachment, and verifies both layers in the original
texture submission. Run it with
`"$OUT/producer/native-gl-vertex" --stencil-array-preflight "$PROFILE"`.
Use `--stencil-array-live` in the bridge and
`--public-gles-stencil-array` in the controller for device playback.
The original signed-coordinate shader exercises negative, zero and positive
operands. The device returned the expected texels from both layers, all eight
pixels matched the oracle and `glReadPixels`, and retirement and cleanup
were observed.

Run `"$OUT/producer/native-gl-vertex" --stencil-raster-preflight "$PROFILE"`
to check submission of a masked `GL_REPLACE` draw targeting a standalone
stencil texture. Use `--stencil-raster-live` in the bridge and
`--public-gles-stencil-raster` in the controller to verify the stored bits,
preserved depth values, scissor boundaries and GLES color readback.
The dual-CU model matched both attachment images byte for byte. The
scissored fragments replaced the low six stencil bits with 37, preserved the
upper stencil bits and packed depth, and left the outer columns untouched.
GLES color readback and GNY2 retirement and cleanup also matched.

### Public GLES vertex and fragment texture capacity

With protected GSS6 vertex texture discovery, the ordinary path reports
sixteen texture units and sampler views for each raster stage. The default
Mesa state tracker reported sixteen vertex, sixteen fragment and eighty
combined texture units. The Linux ASan/UBSan preflight verified the previous
limits of eight vertex and sixteen fragment units against a modeled driver
that rejects the new query. On the GSS6 path the Mesa linker rejected a
seventeenth active sampler in each stage.

One 4×1 public draw binds the same sixteen original RGBA8UI allocations to
both ESSL 3.00 stages at the highest distinct API units. The vertex shader uses
explicit LOD zero and adds one nonzero texel from each view. A flat varying
carries the sum into the fragment result. Four fragment X coordinates expose
each fragment sampler's contribution. The input oracle checks sixteen
red-component sample instructions per stage, independent GXR1 roots and the
original read-only texels.

The guest driver passed AArch64 Linux 7.2 Kbuild, MODPOST and module linking
with GCC 15.2. Guest module loading and a full Linux graphics run remain
pending.

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` verified all
sixteen original views in both stages, the four RGBA8 pixels,
`glReadPixels`, GNY2 retirement and observed context cleanup. The final
capability-gated producer captured byte-identical execution inputs.

The graphics-only Mesa profile reported GLES 3.0 and ESSL 3.00. It rejected a
uniform sampler-array index and rejected an ESSL 3.10 `textureGatherOffset`
shader at the version check. The pinned Mesa `st_extensions` patch now exposes
`GL_EXT_gpu_shader5` on the combined GLES 3.1 profile, so an ESSL 3.10 shader
may index a sampler array with a dynamically uniform expression. The public
`--gles31-sampler-array` preflight binds sixteen integer views and submits one
draw that selects the last entry through a uniform index. The rebuilt shared
GSS6/GJP6 model (head `2e92b1948`) accepted the preflight: ES 3.1,
`GL_EXT_gpu_shader5`, the original sixteen-entry binding table and the native
`GTO1` selector lowering. The public live replay passes on the same model: the original ESSL 3.10 shader selects entry 15 through a uniform index, and all four pixels, API readback, device retirement and context cleanup matched.
[EXT_gpu_shader5](https://registry.khronos.org/OpenGL/extensions/EXT/EXT_gpu_shader5.txt)

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-sampler-array-preflight --timeout 3600
```

Build the sanitized public Mesa producer and use the shared model's GSS6/GJP6
profile with the observed texture capabilities.
[Modeled profile reproduction](SAMPLE_RATE_SHADING.md#public-opengl-floating-point-depth-attachments)

```sh
python3 -B scripts/test_native_five.py --public-gl-vertex-producer --sanitize --build "$OUT/producer"
"$OUT/producer/native-gl-vertex" --texture-capacity "$PROFILE"
python3 -B scripts/test_compute_feature_query.py
python3 -B scripts/test_native_layered_submit.py
python3 -B scripts/test_native_sample_owner_oracle.py
scripts/build_arti_guest_driver.sh "$OUT/guest-driver"
```

Set `BRIDGE` to launch
`native-gl-vertex --texture-capacity {ipc}/profile.bin {ipc}`.
[Shared model preparation](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)

```sh
python3 -B scripts/native_sample_owner_controller.py --public-gles-texture-capacity \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Focused sampler and host tests

```sh
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.SixStageTextureSpec opengpu.graphics.NativeShaderTextureUnitSpec opengpu.system.TessellationNativeRecordKernelAbiSpec'
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.system.TessellationCuIsolineSystemClientSpec -- -z "route real TCS and TES samples"'
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.system.TessellationJointGeometryAttachmentReaderSpec opengpu.system.TessellationJointGeometryJobCaptureReaderSpec'
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.system.TessellationJointThreeDomainGeometrySpec -- -z "elaborate GGA2"' \
  'testOnly opengpu.graphics.TessellationGeometryClientTransportSpec opengpu.system.TessellationGeometryVertexTypedRangeTagSpec'
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_private_snapshot.py
python3 -B scripts/test_protected_tessellation_joint.py --negative-controls
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_submit.py
python3 -B scripts/test_protected_tessellation_joint_geometry_host.py
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TessellationJointGeometryHostProtocolSpec' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "opt-in checked joint geometry factory"'
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.TessellationVertexPatchSourceSpec -- -z "read a checked texture"'
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.FragmentShaderStageQualificationSpec -- -z "sample a retained fragment texture"'
python3 -B scripts/test_compute_texture_ioctl_flow.py
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "execute checked compute sampler selection"'
```

With the configured Mesa and DRM compiler inputs, build and replay the
original linked programs.

```sh
texture_out="$PWD/.artifacts/checked-texture-essl"
python3 -B scripts/test_tessellation_uniform_frontend.py --texture --sanitize \
  --build "$texture_out"
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  -Dopengpu.tessellationTexturePrograms="$texture_out/programs/texture" \
  'testOnly opengpu.system.TessellationCuIsolineSystemClientSpec -- -z "route real TCS and TES samples"'
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  -Dopengpu.tessellationTexturePrograms="$texture_out/programs/texture" \
  -Dopengpu.tessellationGroupedTexture=1 \
  'testOnly opengpu.system.TessellationCuIsolineSystemClientSpec -- -z "route real TCS and TES samples"'
gs_out="$PWD/.artifacts/checked-geometry-essl"
python3 -B scripts/test_tessellation_uniform_frontend.py --scalar-geometry --sanitize --build "$gs_out"
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  -Dopengpu.geometryTextureProgram="$gs_out/programs/geometry-texture/native-gs.words" \
  'testOnly opengpu.system.NativeGeometrySharedCuSpec -- -z "execute checked GS texture"'
joint_out="$PWD/.artifacts/checked-joint-geometry"
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-checked-textures --sanitize --build "$joint_out"
mkdir "$joint_out/session"
"$joint_out/native-five-geometry" "$joint_out/sources" --cpu-preflight \
  "$joint_out/session" --checked-textures
```

Run the table fixture with sanitizers on Linux.

```sh
(
  texture_test_bin="$(mktemp)"
  trap 'rm "$texture_test_bin"' EXIT
  cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all driver/tests/opengpu_compute_texture_tables_test.c \
    -o "$texture_test_bin" && "$texture_test_bin"
)
```
