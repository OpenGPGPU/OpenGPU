# Protected five-stage geometry BUILD

GNQ7/8/9 version 3 is a separate protected entry for isoline/triangle/quad
geometry attachments. GNQ1–6, GNT7–9 and GVM2 retain their existing formats and
validators. The [word contract](abi/protected-tessellation-joint-geometry-v1.json)
is explicit little-endian data; Scala Bundle packing is not a wire ABI.

The schema freezes the private host command, GNZ3 completion and GJP2/GJP3/GJP4
profile probes. The command uses tag `0x474a0200`. GNZ3 has 46 words and
retains the GNZ2 prefix addresses. The four profile words start at `0x600`.
The codec, wide-field validation, address map and test results are recorded in
[the geometry host ABI section](GEOMETRY.md#private-geometry-host-abi-codec).
The schema alone enables no route; the opt-in Scala transport is described
below.

The root retains the original sequence/frame/directory structure and adds an
exact GGA1 table. Its 64-byte header binds count and context/pass/generation.
Each 1,024-byte entry binds sequence index, state handle, domain, GS command ID,
GS task/input-primitive bases, independent input/output sequences, a separately
bounded GNG1 record and 64 TES-packed-to-GS-input mappings. Entry flags and
words 80..179 are reserved and must be zero. The initial BUILD profile checks
covered GS-aware ABI5 and the sample-input ABI7. Their full
16-varying/four-color prefixes are 47,104 and 48,640 bytes. GJP3 adds the
dedicated ABI10 pixel-mask permission.

BUILD captures every nested input before invoking callbacks, checks exact source
and identity relationships, rejects physical cache-line aliases across the five
stages, VS scratch and frame resources, and appends private RO/NX program,
uniform, GNG, GGA, directory, sequence, state, frame and root segments. Prepare
then validates the placed owner graph, actual GGA/GNG links, executable ranges,
uniform roots, fragment ABI and every segment/resource envelope. Full-record
scratch is heap allocated; allocation failure closes publication. Output remains
unchanged on failure and the whole partially built owner must be retired.

The CPU fixture exercises all three domains with ABI5/7, independent catalog
permutations, semantic maps, private MMU placement, source/identity rejection,
ABI10 rejection, feedback-reserved rejection, physical alias rejection,
post-prepare corruption and heap-allocation failure. It does not execute shaders
or prove GPU behavior.

Subsequent GPU PRs #961 and #962 added the no-TF ABI5/7 geometry RTL/readers and a
direct typed-isoline `full5`/`pointcoord` two-CU retained Verilator replay. Those
results are separate from this BUILD/prepare contract and predate the private
host transport; they do not enable driver submission or public discovery.

The three thin `TessellationSystem*JointGeometryVertexImage` parents connect
the GNQ7/8/9 controller, typed range and native-geometry image internally, with
default-closed admission and real invalidation peer ports.
`TessellationJointThreeDomainGeometryJobImage` now composes them over one shared
geometry image bank/owner/mux, three-domain memory/payload fabrics, a
three-client shader router and sample mux. Its physical images enable geometry
input and empty states; each domain's native-geometry memory/payload capacity is
computed independently and required to match. Each typed range now performs an
owner-aware all-lines L1 invalidation and waits for done before begin. The thin
parent arbitrates this gate with the external geometry invalidate peer, retains
accepted invalidate/done through cancellation, and never broadcasts to another
domain. The bank owner retires after outer completion fire plus complete
physical drain.

The new composition spec passed 3/3, existing bank/memory/payload/sample/parent
and elaboration checks passed, `TypedReplayEmptyStateSpec` passed 3/3, and one DUT
completed GNQ7→GNQ8→GNQ9 4×4 clear-only without reset. The run used independent
image/padding/directory/guard oracles, a delayed physical write fault with
cancellation, held outer completion, held invalidate/done and healthy reuse.
The existing geometry controller does not propagate the image fault address, so
that negative case checks status 3/stage 6 rather than the address. See
[joint parent results](TESSELLATION_JOINT_NATIVE_PARENT.md#shared-gnq789-geometry-owner).
This enables only the default-closed Scala host transport. It does not enable a
driver queue, public submission, TF or ABI10, and does not claim original-shader
CU/frame execution or product acceptance.

## Private-host live front bridge

The exact `NativeAlignmentHostProfile.protectedJointGeometryTarget` now freezes
the two-CU/16-lane/eight-warp/four-engine geometry host, 65536 paged capacity and
524288/69632-byte five-owner/twelve-port payload. Advanced blend, sample shading,
legacy joint tessellation and geometry-command feedback remain closed. The
profile exposes 100 discovery words plus five auxiliary registers, GCR1
`0x8b67ff` and the exact four GJP2 words. `PrepareProtectedJointOwnerHost`
accepts mutually exclusive `--full-factory` and `--joint-geometry`; the latter
emits the full geometry target.

`OGCAP007` and `OGNP0004` are independent geometry capture/profile wires.
`native_owner_driver` supports geometry profile probing and active owner series.
GNZ3 receipts contain 46 words and are emitted/compared by report kind; the MMIO
fixture maps the complete prefix, legacy tail, geometry tail and zero padding.
The test-only `native_kernel_submit_joint_geometry` wrapper runs the real
snapshot/BUILD/prepare/publish/scheduler composition without a DRM ioctl or UAPI
registration. Under `OPENGPU_NATIVE_MMIO` it uses the extracted production
geometry profile/async bodies; the non-MMIO CPU fixture retains its stub.

The geometry batch supports normal held/retired completion, source cancellation
and physical write-fault capture. Geometry cancel emits an OGCAP009 cancel-read
capture (no held checks) drained through `native_kernel_cancel_joint` +
`native_kernel_drain_joint_reset` + `native_kernel_observe_joint_reset_retired`
with `-ECANCELED`, mixed GNZ2/GNZ3 pending still failing closed; physical
write-fault emits an OGCAP008 replay capture with an aligned owned writable
physical line, GNZ3 status 3/stage 6, `-EIO`, and no propagated fault address.
`native_kernel_capture_joint_uniform_read_fault` produces an OGCAP010 uniform-read-
fault replay capture (GNZ3 status 1/stage 5, `-EIO`). The existing GNZ2
cancel/read-fault formats and behavior are unchanged. No geometry ioctl/DRM UAPI
is added.

### Stage A synthetic live bring-up

`userspace/tests/native_joint_geometry_live_flow.c` is the missing private-host
caller. It accepts `PROFILE_BIN SESSION_DIR [--cpu-preflight]` (and the existing
`--cpu-preflight SESSION_DIR` form), creates one profile/session, and submits
exactly three normal records for domains 0/1/2. Each record has distinct code and
default GEMs. The original Stage A run used a synthetic 19-word GS and the base four-stage fixture.
The fixture contains literal programs, not original Mesa shaders. It still runs
the actual snapshot, geometry BUILD/prepare/publish, scheduler, MMIO drain and
owner/MMU composition. `original-inputs.json` records the actual physical image
GEM allocation returned by `native_kernel_original_physical`; one `union.memory`
is exported for all three records.

`scripts/build_native_joint_geometry_live_producer.py` compiles that caller and
the fixture/frame units directly with the extracted production MMIO bodies and
existing stubs. It requires no Mesa build or SDK and supports `--sanitize`.
`scripts/qualify_native_joint_geometry_live.py` probes the exact geometry profile,
validates `OGNP0004`, launches the producer in the pinned compiler image, and
runs `--active-joint-geometry-owner-series`. For every record it checks OGCAP007,
discovery/domain/context/pass/generation, unique command identity, owned image
coverage and exclusion of foreign image allocations. Held and retired receipts
must match all 46 GNZ3 words. The executor validates the actual driver retirement
trace before publishing retirement; the controller then compares physical RAM,
requires every changed byte to be writable, and preserves all image-allocation
bytes outside the declared image view. Synthetic image payload semantics are not
independently predicted: acceptance requires actual `writeBusBytes>0` plus these
byte guards.

Cleanup is separately authorized only after all three output/guard checks and
input hashes pass. The controller requires `cleanup.json` with one reset, no RAM
replacement, nonzero PTE clears/shootdowns/batches, executor exit 0, final
authorization and producer exit 0. The producer destroys its session/profile
only after that final authorization. CPU preflight emits only admission/capture
artifacts, prints `DUT=false; fence=pending`, and intentionally leaves the fence
pending without fabricating held or retired completion.

The exact-target live DUT passed all three synthetic records on one exported RAM
image and one reset. Isoline/triangle/quad retired in 11,552 / 10,768 / 10,632
service cycles; every held/retired GNZ3 word, physical guard, retirement trace and
acknowledged owner/context cleanup check passed. The source-bound run used GPU
`a6c5501e`, FlashSim `bfe7f2c`, DUT header
`6431cc058c7e3229bbd244eae00197541d165107b2b0d81cd8ec170843c4f443` and executor
`c6d2f84bb8ec1ea56df917d7e9c01e6def1c78f1088c0a0f8ab73ceea7c49fb2`.
This remains synthetic private-host bring-up, not original Mesa evidence, and does
not close P16/P17/P39/P40 or change 15/40. The original-shader replay and negative cases below have separate results. Product FPS and physical timing remain unqualified.

### Stage B opt-in recovery

Stage B adds `--recovery`. The default remains three normal records. Both recipes
use a non-empty synthetic patch and a point-producing geometry program. The producer and executor submit 15 records, grouped as five records per
isoline/triangle/quad domain: normal, physical write fault, GS-code physical read
fault, held-read cancellation/reset, then normal healthy reuse. The controller
requires distinct command identities and the `records=15` recovery success marker.
It derives the exact GNZ3 completion (`0x18700`, `0x11f00` or `0x10f00`) and flags
(`0x80`/`0xc0`, `0xb3` or `0xa9`), zero GNZ3 fault address, zero retired ranges for
the read fault, and exactly one injected physical fault for each negative bus
record. The write fault targets the stored frame image line at offset 64 within
the owned view.

Read-fault and cancel plans select the physical line containing the GS PC through
the exact root word37 → GGA1 base → 64-byte entry → entry word12 GNG1 base → GNG1
word16 PC walk. The controller requires an RX Sv32 leaf and backed physical line.
Cancellation retains one reset request, the held AXI read response through reset,
external drain, unchanged SATPs, idle/IRQ retirement, zero stale GNZ3 words and
zero reserved completion words `0x5d8..0x5e4`. Read/cancel records and the failed
frame image write must preserve the complete image; normal records permit
only declared writable changes. Cleanup and final release remain gated on all 15
records, RAM/image checks and input hashes.

This changes runtime/capture headers, the synthetic producer/controller and tests
only. It requires an executor rebuild against the existing model, not RTL/model
regeneration. The synthetic fixture has no controlled uniform-data load: its
negative read case qualifies a GS-code physical read fault and reset drain, not
uniform-data behavior.

The exact geometry host completed all 15 recovery records on one DUT and one
exported RAM image. Each domain passed the normal, write fault, GS-code read
fault, held-read reset and healthy follow-up sequence. In order, service cycles
were 15,788 / 11,788 / 9,442 / 9,349 / 11,788 for isoline,
11,890 / 11,890 / 9,544 / 9,458 / 11,890 for triangle, and
12,842 / 12,876 / 9,442 / 9,337 / 12,808 for quad. The independent controller
accepted every fault count, reset observation, physical guard, retirement and
cleanup receipt. The executor and producer both exited successfully after
acknowledged PTE and context cleanup. The default three-record replay with the
updated fixture also passed, with 12,572 / 11,890 / 12,842 service cycles and
acknowledged cleanup.


### Original Mesa three-domain replay

The private geometry host executes three original linked Mesa 22.3.6
VS/TCS/TES/GS/FS owners on one two-CU FlashSim DUT, one RAM image and one reset.
Each owner renders a 4×4 indexed PATCHES draw into four RGBA32UI attachments.
The original UINT8 index 255 remains a vertex reference with fixed-index
restart enabled and base vertex −1. The producer links each domain and retains
the five code GEMs, 60 UBO views and five default blocks through BUILD. The
protected route independently checks all five RX executables and the exact
read-only GUR1/GUR3/GUR2 views, including API binding 71 and all original UBO
and default bytes.

A GNT uniform scope's private bounds describe writable shader scratch. The
geometry BUILD now relocates only the GUR3 root for each tessellation stage.
Both scratch bounds stay zero, which lets the checked load service read the
read-only root. The original replay identified the wrong bounds when the TCS
fetched its first code line and retired with a stage-5 fault before requesting
its uniform root. The protected BUILD fixture checks both stage roots and all
six scratch-bound words for every domain.

The fixed isoline, triangle and quad records retired in 80,508, 86,152 and
112,332 service cycles. The independent point raster oracle matched the
PointCoord-dependent payload and the clear values for every pixel on all four
attachments. Row padding, allocation guards and foreign owners' memory
matched byte for byte. The run passed held/retired GNZ3, acknowledged PTE
clears, shootdowns and context cleanup, input rechecks and successful executor
and producer exits. The Mesa producer compiled 38 translation units with
392 bound dependencies under ASan/UBSan. The earlier four-stage BUILD suite
passed its eight linked cases, all three domains and three negative controls.

This result covers the private ABI5 path at 4×4. The full resource and
configuration matrix, public submission, ABI10, transform feedback and the
2-CU VGA60 product gate remain pending. The alignment count remains 15/40.

Use the pinned Mesa SDK described in [compiler reproduction](NATIVE_JOINT_COMPILER_SOURCE.md)
and the prepared exact geometry DUT from the Stage A reproduction. Rebuild the
executor for the current checkout and run the original Mesa recipe.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --build-only --shared-model \
  --shard-opt=-O1 --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/qualify_native_joint_geometry_live.py --original-mesa \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_protected_tessellation_joint.py --sanitize --negative-controls
```

### Original Mesa uniform sharing and rebinding

The assertion-enabled two-CU 128 KiB GJP4 model passed six original Mesa
VS/TCS/TES/GS/FS draws on one DUT and RAM. Each draw used five default
blocks and 60 UBO references, with 12 16 KiB UBOs and 1,024 default
components per stage. The quad GS used API bindings 48 through 59. Together
the three domains exercised every API binding from 0 through 71.

The producer retained both source snapshots before releasing the Gallium
bindings. The rebound draw used the same five executables, moved fragment
binding 71 to another window of the original GEM, replaced the FS default
block, and shared TCS binding 23 and TES binding 35 through one read-only
GUB3 entry with stage mask 0x30. The independent Sv32 walk checked all bytes,
including the original distinct windows and both sets of fragment inputs.
Each 4×4 draw matched its four MRT images and physical guards and passed
GNZ3 retirement and acknowledged owner and context cleanup.

| Domain | Original service cycles | Rebound service cycles |
| --- | ---: | ---: |
| Isoline | 81,480 | 79,488 |
| Triangle | 86,152 | 86,118 |
| Quad | 112,366 | 112,332 |

Build the full-capacity executor from this checkout.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
  --original-uniform-rebind --executor-build "$GJP4_FULL_OUT/executor" \
  --dut-dir "$GJP4_FULL_OUT/resharded"
python3 -B scripts/test_native_joint_geometry_live_oracle.py
```

### Original GS uniform-data recovery

The same two-CU geometry DUT passed 27 original Mesa records in one RAM image.
Each domain ran five healthy commands, two physical read faults and two
cancellations. A healthy command followed each fault and each reset. The
controller independently walked the placed GNG1 and GUR2 views through Sv32
to resolve the original GS cache lines containing `defaults[255].w` and
`block11.data[1023].w` at API binding 47. These are the final words of the
4,096-byte default block and the 16,384-byte UBO view.

Each fault injected exactly one physical RRESP error on the selected line.
All six faults returned GNZ3 status 1, stage 5, with zero retired ranges.
Each cancellation held the selected R response through unified reset,
observed idle external drain and unchanged SATP roots, and checked zero
stale GNZ3/reserved words and 32 quiet cycles. The twelve negative commands
preserved all four MRT allocations. All fifteen healthy draws matched the
independent PointCoord and clear-value oracle on four MRTs.

The run also verified all five executables and 65 uniform views per command,
foreign allocation guards, acknowledged owner/context cleanup and both process
exits. The executor reused the prepared model and verified the replay driver
inputs byte for byte against the original three-domain run. The 15-record
synthetic recovery regression, 19 geometry oracle tests, ASan/UBSan MMIO
capture/parser and 183 selector tests also passed. The alignment count remains
15/40.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --original-uniform-recovery \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/test_native_joint_geometry_live_oracle.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py --executor-root .
```

### Original TCS and TES uniform-data recovery

The same two-CU geometry DUT passed 27 original Mesa records each for TCS
and TES across isoline, triangle and quad. The controller resolved
`defaults[255].w` and `block11.data[1023].w` through each stage's relocated
GNT7/8/9 GUR3 root and the placed read-only Sv32 mappings. The linked UBO
uses API binding 23 for TCS and 35 for TES.

Each stage ran six exact physical RRESP faults, six delayed-read cancellations
and fifteen healthy draws in the same DUT and RAM. The faults returned GNZ3
status 1 at stage 5 with zero retired ranges. The resets drained the selected R
response and passed the stale-completion, quiet-window and SATP checks. All
negative commands preserved the four MRT allocations. Every healthy draw
matched the independent image oracle, and both runs passed guard checks,
retirement and acknowledged PTE, shootdown and context cleanup.

The runs reused the prepared model after checking the native driver and model
input hashes. The default GS path passed its 27-record regression and synthetic
Stage B passed all 15 records. The 20 geometry oracle tests, ASan/UBSan MMIO
capture and suite selector checks also passed.

```sh
for stage in tcs tes; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --original-uniform-recovery \
    --uniform-stage "$stage" --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut || exit
done
```

The compact two-CU GJP4 DUT passed the same 54 original Mesa records with
4×4 frames. Both stages passed the physical faults, delayed-read cancellation,
healthy reuse, image and guard checks, and acknowledged cleanup. Reproduce the
GJP4 run by adding `--gjp4-profile` and selecting the GJP4 executor and model.
The full 128 KiB L2 GJP4 replay remains pending.

### Original VS and FS uniform-data recovery

The two-CU geometry DUT passed 27 original Mesa commands each for VS and FS.
Each stage ran the default block and final UBO read faults and delayed-response
cancellations for isoline, triangle and quad. The UBO is at API binding 11 for
VS and 71 for FS. The controller walked the original GUR1, GUB1 and Sv32 mappings
to the 64-byte lines containing `defaults[255].w` and `block11.data[1023].w`.

Each negative command selected its own physical read line. The six VS RRESP
errors reported GNZ3 status 2 at stage 5 with zero retired ranges and no patch
or image output. The six FS RRESP errors reported status 3 at stage 6 after
one range and one patch had retired. FS reported zero image-store and resolve
bytes. All twelve cancellations drained the held response across reset with
no stale completion. The 24 negative commands preserved all four MRT
allocations. The 30 healthy commands matched the independent image and guard
checks. The owner and context cleanup receipts passed for both runs.

The recompiled executor verified the prepared DUT, model library and current
driver inputs. The 27-record default GS and 15-record synthetic regressions
passed with that executor. The C MMIO drain passed ASan/UBSan. The C++ capture
parser checked the range, VS and FS read-fault cases.

```sh
for stage in vs fs; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --original-uniform-recovery \
    --uniform-stage "$stage" --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut || exit
done
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py --executor-root .
```

### Original vertex shader mutation

A baseline and a VS source variant ran back to back for each domain in a
single DUT and RAM. The variant XORs `0x5aa55aa5` into the original vertex
payload. The controller verified that each pair changed the placed RX
instructions for VS and preserved the four other compiled programs exactly.
The original driver retired all six indexed PATCHES draws. The single
covered pixel on every MRT changed by the expected XOR in each channel.
Clear colors, padding, allocation guards and foreign owner bytes also
matched the independent oracle. Both the paired replay and the three-record
original baseline passed the PTE, shootdown and context cleanup checks.

The Mesa geometry oracle suite passed 23 tests and the suite selector passed.
These 4×4 results cover private ABI5. Full resource and configuration
coverage, independent concurrent owners and 2-CU VGA60 remain pending.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --original-vertex-mutation \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/test_native_joint_geometry_live_oracle.py
```

### Full-capacity original vertex shader mutation

The assertion-enabled GJP4 model reported 128 KiB of L2 and used two
16-lane, eight-warp CUs with four render engines. It passed the six original
and mutated VS draws on one DUT and RAM with a single reset. Each variant
changed only the original VS executable and changed the independently
expected pixel on all four 4×4 MRTs. Physical guards, GNZ3 retirement and
acknowledged PTE, shootdown and context cleanup passed.

| Domain | Original service cycles | Mutated service cycles |
| --- | ---: | ---: |
| Isoline | 81,480 | 79,624 |
| Triangle | 86,152 | 86,254 |
| Quad | 112,366 | 112,434 |

Prepare the [full GJP4 model](#joint-gs-transform-feedback) and build its
executor from this checkout.

```sh
python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
  --original-vertex-mutation --executor-build "$GJP4_FULL_OUT/executor" \
  --dut-dir "$GJP4_FULL_OUT/resharded"
```

### Full-capacity original TES patch endpoints

The same full-capacity GJP4 executable passed nine original Mesa draws per
layout on 4×4 MRTs. Each draw supplied 32 original UINT8 indices with base
vertex −1. The Sv32 oracle checked the original index stream and every
position. The TCS used the VS payload from the final indexed vertex, so the
expected pixel depended on that vertex's source position.

In every domain, one bit of the original TES default block switched from
vertex 31 to vertex 0 without changing any executable. The third draw used
the high selector and changed only the TES source and its RX executable.
With the 32×64 layout, the TES reads per-vertex components 0 and 63 and
tessellation levels 0 and 5. With the 32×60 + 120 layout, it reads
per-vertex components 0 and 59 and per-patch words 0 and 119. The independent
oracle checked all four images, physical guards, GNZ3 retirement and
acknowledged owner and context cleanup.

| TCS output layout | Isoline high / low / mutation cycles | Triangle high / low / mutation cycles | Quad high / low / mutation cycles |
| --- | ---: | ---: | ---: |
| 32 × 64 | 94,692 / 91,762 / 91,864 | 101,452 / 101,452 / 101,588 | 134,024 / 134,024 / 134,296 |
| 32 × 60 + 120 | 95,542 / 92,612 / 93,054 | 102,472 / 102,472 / 103,118 | 135,622 / 135,622 / 136,880 |

A second sequence of nine mixed-layout draws paired each TES variant with
an independent compute owner under the same Sv32 root. The compute owner
retired while the TES default-block read response was still held, after
262–289 held cycles. Geometry then produced the expected four images and
retired. Each sequence kept its DUT and RAM across records with one reset
and passed final acknowledged cleanup.

The RTL source was `1e300cde2`. Preparation used firtool 1.158.0,
assertion-enabled FlashSim `bfe7f2c1d8` with changes `e0dca132` and
`b30ffb8e`, and the full GJP4 factory. Use the
[model preparation](TESSELLATION_DYNAMIC_PATCH_READ.md#full-patch-geometry-dut-replay)
with `PrepareProtectedJointOwnerHost --joint-geometry-feedback` and reshard
at 32 MiB with 32 commit parts and 24 MiB invalidation outlining. Reuse
the resulting executor for all recipes.

```sh
python3.13 -B scripts/qualify_native_joint_geometry_live.py --build-only \
  --shared-model --jobs 3 --shard-opt=-O0 --link-flag=-Wl,-ld_classic \
  --link-flag=-isysroot --link-flag="$(xcrun --show-sdk-path)" \
  --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded"
for layout in full mixed; do
  python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
    "--original-$layout-patch" --patch-endpoints --executor-build "$GJP4_FULL_OUT/executor" \
    --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
  --original-mixed-patch --patch-endpoints --with-companion --companion-read-stage tes \
  --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded"
python3.13 -B scripts/test_native_joint_geometry_live_oracle.py
sbt -batch 'testOnly opengpu.graphics.TessellationVertexPatchPublisherSpec opengpu.system.TessellationEvaluationPatchProviderSpec opengpu.graphics.TessellationEvaluationVectorAccessSpec opengpu.graphics.tessellation.TessellationOwnedPatchStoreSpec'
```

### TES patch replay across two Sv32 contexts

The assertion-enabled full-capacity GJP4 DUT passed 36 original indexed
Mesa replay records using 32×64 and 32×60 + 120 patches. Each layout
executed six records per domain for isoline, triangle and quad. Two
Gallium contexts alternated protected submissions in one driver session.

The first two draws in each layout used the same TES default-uniform
virtual address through distinct Sv32 roots, ASIDs and physical lines.
The first context cancelled with a held TES read response. The second
received a physical read fault. Both then completed healthy draws using
their original roots. The verifier checked both hardware SATP registers,
fault and reset drain, all four 4×4 attachments, physical guards and
acknowledged teardown for both ASIDs.

```sh
for layout in full mixed; do
  python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
    "--original-$layout-patch" --patch-endpoints --cross-context \
    --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
```

### Concurrent completion interrupts

The compact AXI test submits a kernel while a GNQ geometry request is live
under the same Sv32 root. It puts both completion orders through the production
host routing and holds the first result while the second queues. Before the
IRQ fix, POP followed by W1C lowered the IRQ while the successor occupied the
slot. The live unified slot now keeps the IRQ asserted until its own POP.
Both completion orders passed with the expected tags, processed bytes, all
46 GNZ3 words, the retained SATP and an idle state after retirement.

The test drives the geometry and compute completion ports of `GpuHostAxi`.

```sh
sbt -batch -J-Xmx4G -J-Xss4m -J-XX:ActiveProcessorCount=3 \
  -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=0 -Dopengpu.simSeparateBuild=1 \
  -Dopengpu.simReleaseHeap=1 -Dopengpu.simWorkspace=.artifacts/joint-owner-irq-sim \
  'testOnly opengpu.system.GpuHostAxiOwnershipSpec -- -z "keep the next joint geometry"'
```

### Same-VM driver fences

The private GJP2 transport can submit a protected geometry command and a
one-work-item kernel back to back under one Sv32 root. The kernel producer
supplies its own published RX code and read-only arguments. Both owners must
belong to the same context. A shared physical resource is eligible only for
concurrent reads. Cache maintenance finishes before either doorbell.

The two fences use distinct timelines and match both command ID and opcode.
The held GNZ3 report is captured before POP. Either command can finish first,
and a foreign or duplicate record leaves the live fences intact. If the queue
refuses the second doorbell, the kernel fence returns `-EBUSY` and geometry
continues. Timeout and cancellation retire unfinished fences. The driver blocks
mapping retirement until the command path and any safe reset have drained.

The CPU MMIO composition checks both completion orders, isolated kernel
failure, queue refusal, writable aliases, duplicate records and cancellation
with the kernel still live. It also publishes a valid compute owner in a
second Sv32 VM with the same numeric context ID. The driver rejects the pair
before any MMIO write, returns no fence, and accepts the valid same-VM pair
after releasing the foreign snapshot and VM. Linux ASan/UBSan passed this
admission check. The completion-race fixture covers abort and timeout with
both commands live and with either already retired. ARM64 Linux 7.2 Kbuild
compiles both edited driver objects with a 2,048-byte stack-frame limit.

```sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py --executor-root .
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_unified_completion_race.py
make -C /path/to/configured/linux-build ARCH=arm64 M=/path/to/staged-driver \
  KCFLAGS=-Werror=frame-larger-than=2048 opengpu_hw.o opengpu_private_snapshot.o
```

This entry point is limited to kernel-produced pairs. General DRM scheduling and per-owner unmapping during peer execution remain pending.

### Paired original Mesa replay

The paired fixture submits the original indexed Mesa draw and a read-only
one-work-item kernel under the same Sv32 root. It holds the first MRT's AXI
write response, submits the captured kernel doorbell, and requires the
kernel's IRQ and fence to retire while geometry still owns the write.
It then releases the write and checks the full GNZ3 report, four MRT images,
padding, physical guards and acknowledged mapping cleanup for each domain.

The assertion-enabled two-CU 4×4 DUT passed all three domains on one reset
and one RAM image. The kernel retired while the geometry write response had
been held for 270, 274 and 268 cycles for isoline, triangle and quad,
respectively. Geometry retired in 62,826, 68,404 and 94,618 service cycles.
All four MRT images, physical guards and acknowledged mapping cleanup passed.
The replay used the compact 1 KiB L2 profile. The resource/configuration
matrix, physical clock and two-CU VGA60 qualification remain pending.

The original Mesa producer compiled with Linux ASan/UBSan across 38 objects
and 392 bound dependencies. The Linux ASan/UBSan MMIO fixture covers the paired enqueue, separate kernel
POP, rejection of premature geometry retirement, duplicate kernel drain and
final owner cleanup. The C++ parser rejects a companion that writes SATP.
The Python oracle checks the paired wire, exact read-only companion mapping
and held and retired witnesses.

The single-sample GJP3 paired recipe also passed Linux ASan/UBSan CPU
preflight. It admitted the original ABI10 draw in each domain and prepared
the separate read-only compute owner under the same Sv32 root.

On the compact GJP3 DUT, the paired recipe passed all three original Mesa
domains at `7a94f07b311a` using one reset. Compute retired with the geometry
write held for 270, 274 and 268 cycles in isoline, triangle and quad order.
Four MRT images, physical guards, independent kernel and GNZ3 retirement,
and acknowledged mapping cleanup passed.

Generate the two-CU 4×4 GJP2 host with the compact profile. Lower the FIRRTL
and prepare an assertion-enabled FlashSim DUT using the
[geometry replay instructions](TESSELLATION_DYNAMIC_PATCH_READ.md#full-patch-geometry-dut-replay).
The compact profile uses inferred memories, so its RTL file list is sufficient.

```sh
sbt -batch 'Test / runMain opengpu.system.PrepareProtectedJointOwnerHost /path/to/host.fir --compact-joint-geometry'
python3 -B scripts/qualify_native_joint_geometry_live.py --build-only --shared-model \
  --jobs 3 --shard-opt=-O0 --link-flag=-Wl,-ld_classic --link-flag=-isysroot \
  --link-flag="$(xcrun --show-sdk-path)" \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/qualify_native_joint_geometry_live.py --original-paired \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/test_native_joint_geometry_live_oracle.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py --executor-root .
```

With the pinned Mesa compiler inputs available, reproduce the GJP3 preflight
in Linux.

```sh
out="$PWD/.artifacts/paired-gjp3"
mkdir -p "$out/session"
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$out/build"
"$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight "$out/session" --paired --gjp3-profile
```

#### Paired replay during an original shader read

The read-hold recipe selects the last default-uniform line from one of the five
original graphics stage mappings. The independent compute owner shares the draw's Sv32
root. The runner waits for the selected geometry read response to be held
before ringing the compute doorbell. It waits for the compute argument
response to reach its own hold, then releases that response and requires
its IRQ and fence to retire while the geometry response is still held.
It then checks GNZ3, four MRTs, image
guards and mapping cleanup.

The AXI memory agent can return responses for other IDs while holding the
selected line. Its Linux ASan/UBSan tests check same-ID ordering, burst data
and stable VALID under backpressure. The Python checks bind the held receipt
to the selected channel and address.

The shared L2 uses distinct lower transaction IDs for two uncached read
slots when its ID budget permits. The 38 shared-L2 RTL tests passed, including
younger fault delivery under response backpressure and same-line store and
fence ordering. The dual-read case stalled before issuing a second lower
request on the original single-slot RTL and passed on the two-slot RTL.
Another 20 RTL tests passed across the AXI master and the L2
lower-memory routing, including interleaved read replies and four-bank
backpressure.

The assertion-enabled compact GJP4 DUT passed six original Mesa records on
the same two-CU, four-engine configuration with 4×4 attachments. The MMIO
probe reported 1 KiB of L2. In isoline, triangle and quad order, the compute
owner retired after 281, 281 and 295 cycles of held VS default-uniform
response for the 32×64 patch layout, and after 271, 286 and 288 cycles of held
TES default-uniform response for the 32×60 + 120 layout. Both recipes checked
all four MRT images, physical guards, actual GNZ3 retirement and acknowledged
mapping cleanup.

The assertion-enabled 128 KiB GJP4 model passed 15 original Mesa records.
The independent compute fence retired while the selected shader response
remained held in each domain. VS, TCS, GS and FS used the 32×64 layout.
TES used the 32×60 + 120 layout. The oracle checked four MRTs at 4×4,
physical guards, actual GNZ3 retirement and acknowledged mapping cleanup.

| Held shader read | Isoline cycles | Triangle cycles | Quad cycles |
| --- | ---: | ---: | ---: |
| VS | 281 | 281 | 295 |
| TCS | 263 | 263 | 284 |
| TES | 271 | 286 | 288 |
| GS | 273 | 292 | 276 |
| FS | 282 | 291 | 280 |

The VGA60 product qualification remains pending.

Generate the compact model with
`PrepareProtectedJointOwnerHost --compact-joint-geometry-feedback`.
Use the [geometry replay preparation](TESSELLATION_DYNAMIC_PATCH_READ.md#full-patch-geometry-dut-replay)
and rebuild the executor from the checkout used for replay.

```sh
sbt -batch 'testOnly opengpu.core.memory.SharedL2CacheSpec opengpu.system.ComputeMemoryAxiMasterSpec opengpu.core.memory.L2HeldLowerRequestRoutingSpec opengpu.core.memory.L2BankedHeldLowerRequestSpec opengpu.core.memory.L2FourBankLowerQueueSpec'
python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile \
  --original-full-patch --with-companion --companion-read-stage vs \
  --executor-build "$GJP4_OUT/executor" --dut-dir "$GJP4_OUT/resharded"
python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile \
  --original-mixed-patch --with-companion --companion-read-stage tes \
  --executor-build "$GJP4_OUT/executor" --dut-dir "$GJP4_OUT/resharded"
```

Use the full-capacity model for the five-stage replay.

```sh
for stage in vs tcs tes gs fs; do
  recipe=--original-full-patch
  if test "$stage" = tes; then
    recipe=--original-mixed-patch
  fi
  python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
    "$recipe" --with-companion --companion-read-stage "$stage" \
    --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
```

### Original base-instance and divisor replay

The original Mesa VS, TCS, TES, GS and FS ran five indexed PATCHES instances
per domain on the assertion-enabled compact GJP2 host. It has two 16-lane,
eight-warp CUs, four rendering engines and a 1 KiB L2. The three submissions
shared one reset, one Sv32 context and physical RAM.

With base instance 7 and divisor 2, the retained attribute rows selected
three positions. The protected GVM, GNT, GVS and GND records kept the five
patches, the original index view, base instance and divisor. Each domain
retired all five patches and admitted five GS outputs. The independent
4×4 oracle checked three distinct point positions on each of four MRTs,
row padding, physical guards and acknowledged mapping and context cleanup.

| Domain | Service cycles |
| --- | ---: |
| Isoline | 283,896 |
| Triangle | 316,060 |
| Quad | 448,456 |

The 128 KiB GJP4 model passed the same five-instance replay in 283,930, 316,094, 448,456
service cycles for isoline, triangle and quad. The remaining resource and
configuration matrix and the two-CU VGA60 product gate remain pending.

Use the compact assertion-enabled model and executor from the preceding
replay instructions.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --original-instance-divisor --timeout 900 \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
  --original-instance-divisor --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded"
python3 -B scripts/test_native_joint_geometry_live_oracle.py
```

### Original 16-slot vertex input

The GJP4 fixture links all 16 vertex input locations in the original Mesa VS.
Location 0 supplies the position. Locations 1–15 use an interleaved unsigned
four-component view in a second GEM. The shader folds one component from
each extra location into the color payload in location order. A separate
oracle checks the original attribute descriptors, both indexed vertex rows,
and the expected color on each of the four attachments.

Linux ASan/UBSan CPU preflight compiled the 488-word VS and prepared the
protected draw in isoline, triangle and quad. A separate walk of the first
Sv32 graph checked all 16 descriptors and both original attribute rows.
This preflight ends with a pending fence. The full-capacity GJP4 replay
passed the four-MRT image, physical guard, GNZ3 retirement and cleanup
checks for all three domains.

With the pinned Mesa compiler inputs, build the original producer and run the
same preflight.

```sh
out="$PWD/.artifacts/gjp4-attribute-capacity"
mkdir -p "$out/session"
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-attribute-capacity \
  --sanitize --build "$out/build"
"$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight "$out/session" \
  --attribute-capacity --gjp4-profile
python3 -B scripts/test_native_joint_geometry_live_oracle.py
```

Use the prepared full-capacity model to run the image and retirement checks.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
  --original-attribute-capacity --executor-build "$GJP4_FULL_OUT/executor" \
  --dut-dir "$GJP4_FULL_OUT/resharded"
```

The ordinary Gallium `draw_vbo` fixture also passed Linux ASan/UBSan
preflight with the 488-word VS in each domain. The independent Sv32 walk of
all three submissions checked the 16 attribute descriptors, both actual
indexed vertex rows, the original UINT8 index view, all 65 uniform views and
four RGBA32UI attachments at 4× MSAA. The fixture checks that a pending
application fence blocks a buffer map. The full-capacity GJP4 model also
passed the original Gallium draw in each domain. Independent checks covered
colored and masked samples on four 4× MSAA attachments, physical guards,
the application fence, GNZ3 retirement and mapping cleanup.

| Domain | Protected draw service cycles | Ordinary Gallium service cycles |
| --- | ---: | ---: |
| Isoline | 86,009 | 86,601 |
| Triangle | 91,626 | 93,265 |
| Quad | 117,806 | 119,445 |

```sh
out="$PWD/.artifacts/gjp4-ordinary-attribute-capacity"
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --geometry-attribute-capacity --sanitize --build "$out/build"
for domain in 0 1 2; do
  mkdir -p "$out/session-$domain"
  "$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight "$out/session-$domain" \
    "--ordinary-attribute-capacity-$domain" --gjp4-profile || exit
done
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
    --ordinary-attribute-capacity "$domain" --executor-build "$GJP4_FULL_OUT/executor" \
    --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
```

### Paired compute argument fault

The assertion-enabled two-CU 128 KiB GJP4 model replayed original Mesa
draws in isoline, triangle and quad with a 32×64 patch layout and 4×4
attachments. While the VS default-uniform response was held, each compute
owner received exactly one physical AXI SLVERR on its private argument
read. The driver retired the compute fence with `-EIO` while the geometry
fence and original Sv32 root stayed live. After
releasing the geometry response, all three draws passed GNZ3 retirement,
four-MRT image checks, physical guards and acknowledged mapping cleanup.

| Domain | Held VS cycles at compute completion | Draw service cycles |
| --- | ---: | ---: |
| Isoline | 281 | 86,754 |
| Triangle | 281 | 94,848 |
| Quad | 295 | 125,890 |

Build the full-capacity executor from this checkout before running the replay.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
  --original-full-patch --with-companion --companion-read-stage vs --companion-read-fault \
  --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded"
```

#### Geometry retirement during a held compute argument read

The assertion-enabled, two-CU GJP4 factory with 128 KiB L2 passed 36
paired original Mesa draws using the 32×64 and 32×60 + 120 TES layouts.
Each layout ran the high and low TES selectors and the TES-only mutation
in isoline, triangle and quad. The suite ran once with a successful
delayed compute argument read and once with a physical read fault.

The GPU retired geometry and the driver acknowledged its fence while
the compute argument response remained held. After release, the compute
fence reported the expected success or physical fault. The verifier
checked four 4×4 attachments, physical guards, the shared Sv32 root,
independent command retirement and acknowledged cleanup.

```sh
for layout in full mixed; do
  for outcome in success fault; do
    set --
    if [ "$outcome" = fault ]; then set -- --companion-read-fault; fi
    python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
      "--original-$layout-patch" --patch-endpoints --with-companion --hold-companion-read "$@" \
      --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
  done
done
```

#### Geometry recovery during a held compute argument read

The assertion-enabled, two-CU GJP4 factory with 128 KiB L2 passed 42
original Mesa paired recovery records. Each TES layout, 32×64 or
32×60 + 120, ran seven records in each of isoline, triangle and quad. Each
sequence included a normal draw, one physical VS position read fault, one
physical TES default-uniform read fault, and cancellation during a held
TES default-uniform response. A healthy draw followed every fault or
cancellation on the same DUT and RAM.

For each draw fault, the geometry fence retired with the expected stage
failure while the unrelated compute response remained held. Compute
retired successfully after release. During cancellation, the reset
stayed busy for another 96 held cycles after the geometry response
drained. It acknowledged only after the compute response drained. The
verifier checked four 4×4 attachments, physical guards, the shared Sv32
root and acknowledged mapping and context cleanup for both layouts.

The companion fault regression also passed across all three domains with
the 32×64 layout. Each geometry fence retired with the argument response
still held. After release, compute retired with exactly one physical
argument read fault, and the four attachments, guards and cleanup passed.

```sh
for layout in full mixed; do
  python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
    "--original-$layout-patch" --patch-endpoints --with-companion --hold-companion-read \
    --paired-recovery --timeout 900 --executor-build "$GJP4_FULL_OUT/executor" \
    --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
  --original-full-patch --with-companion --hold-companion-read --companion-read-fault \
  --timeout 900 --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded"
```

#### Held VS patch writes and TES reads

The assertion-enabled full-capacity GJP4 factory passed all 14 scenarios
and 126 original Mesa replay records across the 32×64 and 32×60 + 120
TES layouts. The verifier checked independent compute retirement, four
4×4 images, physical guards and acknowledged cleanup. This qualification
covers patch-reply behavior in simulation. The VGA60 product result is
still pending.

The qualification ports can hold the actual VS input-patch write reply or
TES evaluation-patch read reply in the full two-CU GJP4 simulation.
The replay checks that the invocation, status and data stay stable until
the selected reply transfers. It also checks that VS cannot seal the
input patch while its write reply is held. An independent compute command
stays active with its argument read held while the geometry fence retires.
The same DUT and RAM remain in use for healthy replay after cancellation
or rejection. When cancellation is accepted before a rejected TES reply
transfers, the geometry fence reports cancellation after the reply drains.

Prepare the assertion-enabled full factory using the
[FlashSim model instructions](TESSELLATION_DYNAMIC_PATCH_READ.md#full-patch-geometry-dut-replay).
Pass `--joint-patch-replies` to `PrepareProtectedJointOwnerHost` and use the
same reshard and shared-model executor settings as the full GJP4 replay
above. The commands use four 4×4 attachments and exercise both complete
TES layouts in isoline, triangle and quad.

```sh
run_held_patch_reply() {
  layout=$1
  reply=$2
  shift 2
  python3.13 -B scripts/qualify_native_joint_geometry_live.py \
    --gjp4-profile --full-capacity "--original-$layout-patch" --patch-endpoints \
    --with-companion --hold-companion-read --hold-patch-reply "$reply" \
    --timeout 900 --executor-build "$GJP4_FULL_OUT/executor" \
    --dut-dir "$GJP4_FULL_OUT/resharded" "$@"
}
for layout in full mixed; do
  for reply in input-write evaluation-read; do
    run_held_patch_reply "$layout" "$reply" || exit
    for outcome in cancel reject; do
      run_held_patch_reply "$layout" "$reply" --patch-reply-recovery "$outcome" || exit
    done
  done
  run_held_patch_reply "$layout" evaluation-read --patch-reply-recovery reject-during-cancel || exit
done
```

For compute-first retirement, add `--patch-compute-first` to the
`run_held_patch_reply` command and use the same matrix. The executor
releases the compute argument read and verifies compute completion, IRQ
and POP while the patch reply stays stable. It releases the patch reply
after compute retires, then verifies the geometry completion and fence.
In each recovery scenario, the low endpoint in every domain exercises
the held-reply fault or cancellation. The other endpoints cover healthy
draws on the same DUT and RAM.

The four normal compute-first scenarios passed 36 original Mesa records.
Both TES layouts exercised both reply sources in all three domains. In
every record, compute completed while the patch reply was still held
after 295 service cycles. All geometry fences, image checks and cleanup
acknowledgments passed after the reply was released.

The ten recovery scenarios passed another 90 records. Compute retired
with a patch reply still held in all 30 failure records, at 295 cycles
for rejection and 360 cycles for cancellation. A rejected TES reply
released after cancellation produced the cancellation status. The other
60 records passed healthy replay without a reset. All 14 scenarios
passed the geometry fences, four 4×4 image checks, physical guards and
acknowledged cleanup. VGA60 product qualification remains pending.

Two earlier compute-first AXI recipes also passed on the same full-capacity
factory. Three original Mesa draws in each recipe verified compute retirement
during a held image write or a held VS default-uniform read. The VS read recipe
injected one physical compute argument read fault per draw. Both passed
MRT4, physical guard, GNZ3 retirement and acknowledged cleanup checks.

```sh
replay_paired_axi() {
  python3.13 -B scripts/qualify_native_joint_geometry_live.py \
    --gjp4-profile --full-capacity --original-full-patch --with-companion \
    --timeout 900 --executor-build "$GJP4_FULL_OUT/executor" \
    --dut-dir "$GJP4_FULL_OUT/resharded" "$@"
}
replay_paired_axi
replay_paired_axi --companion-read-stage vs --companion-read-fault
```

### Typed DRM submission and discovery

The render-node ioctl `DRM_IOCTL_OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY`
uses command `0x1b`. Its 160-byte version-1 request uses the common joint
arrays and points to one 1,568-byte GS plan per range. Each plan names the
original GS executable and uniform views, an unbound GNG1 record and its exact
TES export map. Empty clears carry no GS plans. The driver exposes the four
verified GJP2 or GJP3 words at GET_PARAM `0x120–0x123` and the eight matching
GNC5 words at `0x124–0x12b`. The driver advertises feature bit 45 after
verifying the provider. Devices without a verified joint geometry provider
return zero for both blocks. GJP3 adds ABI10 pixel-mask admission as
described in [the fragment mask contract](FRAGMENT_GEOMETRY_PIXEL_MASK.md).

The driver checks the provider and GNQ7/8/9 root before copying the variable
arrays. It retains the original GEMs, takes their reservations and waits for
producer fences before BUILD. After prepare and private MMU publication,
the existing scheduler attaches the output fence and returns its sequence.
GNZ3 feeds the whole-owner retirement path. Validation or enqueue failure
revokes the private graph, and revocation failure retains the original GEMs
in quarantine.

The verified Gallium screen selects NIR for graphics shader creation. The
five ordinary shader create and bind callbacks retain eight linked interface
maps before TGSI conversion. The context compiles the bound pipeline for the
probed profile and discards its cached executable when the shader bindings or
patch vertex count change. Mesa's state tracker binds the stage-local
constants through `set_constant_buffer`. A per-submission snapshot retains
the compiled program, original GEM views and uploaded default blocks.

Isoline, triangle and quad passed Linux ASan/UBSan preflight for the GJP2
instance-divisor and GJP3 pixel-mask recipes through the ordinary Gallium
shader and constant callbacks and typed DRM submission. Removing application
binding 71 rejects a new snapshot. Rebinding it and the fragment default
block updates the active context views. The first Sv32 capture of each recipe
matched the earlier snapshot's five executables, 65 uniform views and placed
GS attachment after the caller unbound and deleted the shader states and
released the constant bindings. The preflights ended with pending fences.
The 15 shader executables per profile matched the earlier linked-program
producer byte for byte.
The Linux sanitizer fixtures also passed producer waits,
GS reference retention across handle close, GJP2 rejection of ABI10 and
enqueue-failure cleanup. ARM64 Linux 7.2 Kbuild passed MODPOST and linked
`gpu_drv.ko` with `-Werror=frame-larger-than=2048`. The staged ARM64 Gallium
archive and DRI shared library cross-built from clean Mesa 22.3.6. The
existing compute, ordinary graphics and four- and five-stage compiler
regressions passed, including their source mutations.

The same Gallium shader callbacks passed the three-domain GJP2 preflights
for the `32×64` and `32×60 + 120` patch layouts. They compiled 455- and
498-word TES programs respectively. Independent Sv32 inspection checked
the first protected graph for each layout. The
[patch reproduction](TESSELLATION_DYNAMIC_PATCH_READ.md#full-patch-geometry-cpu-preflight)
covers both commands.

The GJP2 and GJP3 producers capture their original vertex elements and
buffers through Gallium's ordinary binding callbacks. Both profiles passed
the three-domain Linux sanitizer preflight with the captured inputs.
The fixture checks all 16 attribute slots, a shared buffer with different
element divisors, a second view into the same GEM, and 8-, 16- and 32-bit
indices alongside direct array draws and an out-of-range rejection.
Independent Sv32 inspection of each profile's first protected graph
checks the two bytes selected by the original UINT8 index start and count,
the signed base vertex, the retained vertex data, and the uniform windows.

The original Mesa GJP3 pixel-mask draws also passed the assertion-enabled
compact FlashSim DUT through the production ioctl's validation, scheduler,
and retirement bodies in the Linux bridge. The independent oracle checked
the exact UINT8 index window, five original executables, 65 uniform views
and four 4×4 color attachments for each domain. Samples 0 and 2 received the
shader colors. Samples 1 and 3, row padding and allocation guards retained
their expected values. All three records completed with GNZ3 retirement
and acknowledged owner cleanup.

On the same compact GJP3 model, the original `32×64` and `32×60 + 120`
dynamic TES layouts passed the production DRM replay in isoline, triangle
and quad. These six draws used single-sample ABI10 without shader-written
sample masks. All four MRT images, original program and uniform views,
physical guards, GNZ3 retirement and acknowledged owner cleanup passed.
The full joint multi-owner and failure matrix remains pending.

### Ordinary Gallium PATCHES

`draw_vbo` captures the bound five-stage program, stage constants, vertex
elements, index slice and framebuffer, then submits each direct PATCHES draw
through the protected geometry ioctl. The framebuffer uses original linear
RGBA32UI render targets with the exact verified GNC5 sample count, dimensions
and tile storage. Bound viewport and raster state feed the GNT sequence. The
submission loads and stores the original attachment bytes. Color clears
populate each sample and publish the written cache lines before submission.

Accepted jobs retain their original GEMs in the kernel. The context waits for
the actual DRM syncobj and checks its completion status. A timed-out draw
keeps the outstanding fence available through `flush` and blocks dependent
CPU accesses until it signals.

Linux ASan/UBSan preflight passed across isoline, triangle and quad. Each
ordinary draw submitted four 4×4 RGBA32UI attachments at 4× MSAA. Independent
Sv32 inspection checked the original index slice, five executables, 65
uniform views, four attachments, scissor and viewport depth. The fixture
injected a wait timeout and observed the pending fence through Gallium
`flush`, `fence_finish` and a blocked buffer map.

The assertion-enabled GJP3 FlashSim DUT also passed the ordinary draw in
all three domains at `7a94f07b311a`. Each run reset the compact two-CU DUT
and submitted one indexed draw through the Gallium callback. All four
4× MSAA images matched the independent oracle, including masked samples,
padding and guards. The real GNZ3 IRQ retired the job and signaled the
application's syncobj. The device acknowledged owner and context cleanup.

| Domain | Service cycles |
| --- | ---: |
| Isoline | 62,790 |
| Triangle | 69,420 |
| Quad | 95,634 |

The implemented route accepts direct draws with the admitted RGBA32UI
attachments. Additional framebuffer formats, depth/stencil, indirect draws,
Y-flipped viewports, multisample resolves, transform feedback and app-facing
tessellation capabilities remain pending.

Framebuffer binding retains all four original color surfaces. The callback
fixture releases the caller's references, reorders an attachment whose last
reference belongs to the context, and checks that replaced GEMs are released.
Transfers, depth, viewport, surface views, resource shapes and the existing
vertex and index fixtures pass with the updated framebuffer state.

Run the driver checks with a Linux sanitizer toolchain. Set up the pinned
Mesa inputs from the [compiler reproduction](NATIVE_JOINT_COMPILER_SOURCE.md)
for the two producer invocations.

```sh
export OPENGPU_TEST_SANITIZERS=1
python3 -B scripts/test_compute_feature_query.py
python3 -B scripts/test_native_submit.py
python3 -B scripts/test_protected_tessellation_submit.py --negative-controls
python3 -B scripts/test_protected_tessellation_joint_geometry_host.py
python3 -B scripts/test_native_mmio_capture.py --executor-root .
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_gallium_compute.py
python3 -B scripts/test_gallium_transfers.py
python3 -B scripts/test_gallium_resource_shapes.py
python3 -B scripts/test_gallium_vertex_bindings.py
python3 -B scripts/test_gallium_index_buffers.py
out="$PWD/.artifacts/joint-geometry-drm"
mkdir -p "$out/instance-session" "$out/mask-session"
python3 -B scripts/test_native_five.py --joint-geometry-producer \
  --sanitize --build "$out/instance"
"$out/instance/native-five-geometry" "$out/instance/sources" \
  --cpu-preflight "$out/instance-session" --instance-divisor
python3 -B scripts/test_native_five.py --joint-geometry-producer \
  --geometry-pixel-mask --sanitize --build "$out/mask"
"$out/mask/native-five-geometry" "$out/mask/sources" \
  --cpu-preflight "$out/mask-session" --pixel-mask
for domain in 0 1 2; do
  mkdir "$out/ordinary-$domain"
  "$out/mask/native-five-geometry" "$out/mask/sources" --cpu-preflight \
    "$out/ordinary-$domain" "--ordinary-draw-$domain"
done
```

Use the assertion-enabled GJP3 executor from the
[fragment mask qualification](FRAGMENT_GEOMETRY_PIXEL_MASK.md). The prepared
model and executor must match the RTL and native executor sources being
qualified.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --original-pixel-mask \
  --executor-build "$GJP3_OUT/executor" --dut-dir "$GJP3_OUT/resharded"
for layout in full mixed; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --gjp3-profile \
    "--original-${layout}-patch" --executor-build "$GJP3_OUT/executor" \
    --dut-dir "$GJP3_OUT/resharded"
done
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --ordinary-draw "$domain" \
    --executor-build "$GJP3_OUT/executor" --dut-dir "$GJP3_OUT/resharded"
done
```

For the Gallium archive, stage an isolated Mesa 22.3.6 checkout with
`scripts/stage_mesa_opengpu.sh` and configure it with the cross-build options
from `scripts/build_mesa_opengpu.sh`. Build
`src/gallium/drivers/opengpu/libopengpu_gallium.a` and
`src/gallium/targets/dri/libgallium_dri.so` with Ninja.

#### Complete TES patch layouts with four samples

The full-capacity, assertion-enabled GJP4 DUT passed ordinary Gallium
PATCHES draws in all three domains for both the 32×64 and 32×60 + 120
layouts. Each of the six draws used 32 original indexed inputs and
four 4×4 multisample attachments. The independent verifier checked the
protected shader code and patch layout, stores to samples 0 and 2,
clear values in samples 1 and 3, physical guards, fence retirement and
acknowledged mapping cleanup.

```sh
for layout in full mixed; do
  for domain in isoline triangle quad; do
    python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
      --ordinary-draw "$domain" --ordinary-patch-layout "$layout" \
      --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
  done
done
```

#### Ordinary patch index widths

The assertion-enabled full-capacity two-CU GJP4 DUT passed all 18 ordinary
Gallium PATCHES replays across UINT8, UINT16 and UINT32 indices, both TES
layouts and all three domains. Each draw used 32 indexed control points and
four 4×4 attachments at 4× MSAA. The wide-index cases placed the last
control point above the corresponding 8-bit or 16-bit range and filled its
truncated slot with invalid data. The independent verifier checked the
protected index format, offsets, index bytes and vertex payload, and the
DUT replay verified the sample images, fence retirement and acknowledged
cleanup. The 640×480 at 60 FPS product qualification remains pending.

```sh
for layout in full mixed; do
  for domain in isoline triangle quad; do
    for width in 1 2 4; do
      python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
        --ordinary-draw "$domain" --ordinary-patch-layout "$layout" --ordinary-index-bytes "$width" \
        --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
    done
  done
done
```

#### Runtime selection of tessellation levels

The assertion-enabled full-capacity two-CU GJP4 DUT passed 18 original
Gallium PATCHES draws across both TES layouts. A TES uniform selected all
defined outer levels in each domain and both inner levels in the quad
domain. The triangle cases also read the defined inner level. Each draw
checked the unclamped level values through the four 4×4 MSAA attachments,
the GS primitive counts, fence retirement, and acknowledged cleanup.
Changing the selector preserved the emitted program for each domain and
layout in the CPU preflight. The largest TES program occupied 465 of the
512 instruction words. Both patch layouts retained their full capacity.

This exercises runtime indexing in original ESSL after Mesa lowers compact
array accesses. The 640×480 at 60 FPS product qualification remains pending.

```sh
for layout in full mixed; do
  for domain in isoline triangle quad; do
    case "$domain" in
      isoline) levels="0 1" ;;
      triangle) levels="0 1 2" ;;
      quad) levels="0 1 2 3" ;;
    esac
    for level in $levels; do
      python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
        --ordinary-draw "$domain" --ordinary-patch-layout "$layout" --tessellation-mode "dynamic-level-$level" \
        --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
    done
  done
done
```

#### Wide patch indices with all sixteen vertex attributes

The assertion-enabled full-capacity two-CU GJP4 DUT passed all 12 original
Gallium PATCHES draws across UINT16 and UINT32 indices, both TES layouts,
and all three domains. Each 32-control-point draw used all sixteen vertex
attributes. The captured graph preserved the high index bits and all
attributes at the selected vertex. The position and auxiliary slots that
index truncation would address retained their guard bytes. Independent
checks passed for the four 4×4 attachments at 4× MSAA, fence retirement
and acknowledged mapping cleanup. The 640×480 at 60 FPS product
qualification remains pending.

```sh
for layout in full mixed; do
  for width in 2 4; do
    for domain in isoline triangle quad; do
      python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
        --ordinary-attribute-capacity "$domain" --ordinary-patch-layout "$layout" --ordinary-index-bytes "$width" \
        --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
    done
  done
done
```

#### Array patches from a nonzero first vertex

The assertion-enabled full-capacity two-CU GJP4 DUT passed six ordinary
Gallium PATCHES array draws across both TES layouts and all three domains.
Each draw submitted 33 vertices starting at vertex 256 and used all sixteen
vertex attributes. The protected capture preserved the first vertex and count,
with a zero index pointer. The verifier checked the original vertex payload,
physical guards and every sample of the four 4×4 MSAA attachments. Exactly
one 32-control-point patch retired. The application fence signaled, and the
DUT acknowledged owner and context cleanup.

Prepare the full model with `--joint-patch-replies`.
[Model preparation](#held-vs-patch-writes-and-tes-reads)

```sh
for layout in full mixed; do
  for domain in isoline triangle quad; do
    python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
      --ordinary-attribute-capacity "$domain" --ordinary-patch-layout "$layout" --ordinary-index-bytes 0 \
      --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
  done
done
```

#### Two patches in one ordinary Gallium draw

The assertion-enabled full-capacity two-CU GJP4 DUT passed all six ordinary
Gallium PATCHES replays spanning both complete TES layouts and all three
domains. Each call submitted two 32-control-point patches. The protected
graph preserved all 64 index entries and both sets of endpoint data. The
original TES incorporated its patch ID into the output, and the independent
oracle checked distinct pixels for the two patches in all four 4×4, 4× MSAA
attachments. The retirement receipt accounted for both patches and all GS
primitives. Each replay confirmed the application fence and mapping cleanup.
The 640×480 at 60 FPS product qualification remains pending.

```sh
for layout in full mixed; do
  for domain in isoline triangle quad; do
    python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
      --ordinary-draw "$domain" --ordinary-patch-layout "$layout" --ordinary-two-patches \
      --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
  done
done
```

#### Instanced patches with a divisor binding

The full-capacity assertion-enabled two-CU GJP4 DUT passed six ordinary
Gallium replays covering both TES layouts and all three domains. Each draw
used base instance seven, three instances, and two 32-control-point patches
per instance. An original vertex attribute with divisor two selected the
same row for the first two instances and advanced to the next row for the
third. The independent verifier checked the original binding and input data,
both rows of output pixels including patch and primitive IDs, all six patch
retirements and all GS primitives, and the final fence and mapping cleanup.
The four 4×4 attachments used 4× MSAA. The 640×480 at 60 FPS product
qualification remains pending.

Six further replays used an original Mesa vertex shader that reads
`gl_VertexID` and `gl_InstanceID` from the existing vertex payload. The
image oracle checked the final control-point IDs 32 and 33 after applying
base vertex −1. Instance IDs 1 and 2 appeared in separate output rows,
with base instance seven selecting the attribute rows independently. Both
TES layouts passed across all three domains, including all six patch
retirements per draw, image guards and acknowledged cleanup.

```sh
for layout in full mixed; do
  for domain in isoline triangle quad; do
    python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
      --ordinary-draw "$domain" --ordinary-patch-layout "$layout" --ordinary-instanced-patches \
      --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
  done
done
```

#### Maximum VS-to-TCS input patch

The assertion-enabled full-capacity two-CU GJP4 DUT passed six ordinary
Gallium PATCHES draws across both TES layouts and all three domains. Each
draw executed the original Mesa VS for 32 indexed control points and
published 64 components per control point. The protected capture checked all
64 GVS component mappings. The TCS consumed position and the final component
of each of the fifteen linked user varyings. Its result contributed to the
independently checked images in all four 4×4 attachments at 4× MSAA. Application
fences, physical guards, retirement and acknowledged cleanup passed.

All six original Mesa ASan/UBSan preflights passed. The original linked TCS
emitter overflowed its 512-word code buffer for the same mixed-layout
shader. The compact retry emitted 511 TCS words for the full TES layout and
425 for the mixed layout. The VS used 505 words in both layouts.

Prepare the full model with `--joint-patch-replies`.
[Model preparation](#held-vs-patch-writes-and-tes-reads)

```sh
for layout in full mixed; do
  for domain in isoline triangle quad; do
    python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
      --ordinary-draw "$domain" --ordinary-patch-layout "$layout" --ordinary-full-input-patch \
      --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
  done
done
```

#### Complete TES layouts with all vertex attributes

The same full-capacity GJP4 DUT passed six ordinary Gallium PATCHES draws
with all 16 linked vertex attributes and 32 indexed inputs. The two TES
layouts each ran isoline, triangle and quad with four 4×4 attachments at
4× MSAA. The verifier checked the bound attribute descriptors and the
original attribute bytes for all 32 vertices. The expected pixel signature
uses the last indexed vertex's attributes. All sample values, allocation
guards, fence retirement and acknowledged mapping cleanup passed.

```sh
for layout in full mixed; do
  for domain in isoline triangle quad; do
    python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
      --ordinary-attribute-capacity "$domain" --ordinary-patch-layout "$layout" \
      --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
  done
done
```

#### TES spacing, winding and point mode

Gallium translates the TES spacing property when serializing the protected GNT
sequence. The GNT encodings for equal, fractional-even and fractional-odd are
0, 1 and 2. Gallium assigns 2 to equal and 0 to fractional-odd.

The full-capacity dual-CU GJP4 DUT passed 24 ordinary Gallium draws across both
complete TES layouts, all three domains, and the four configurations below.
Each draw used 32 original indexed inputs, all 16 vertex attributes and four
4×4 attachments at 4× MSAA. Outer level index 1 was 1.25 for equal,
fractional-odd and point mode, and 2.25 for fractional-even. All other levels
were 1.0. Fractional-odd used clockwise winding in triangles and quads. The
other triangle and quad cases used counterclockwise winding.

| Configuration | Isoline GS primitives | Triangle GS primitives | Quad GS primitives |
| --- | ---: | ---: | ---: |
| Equal | 2 | 4 | 5 |
| Fractional-even | 4 | 8 | 10 |
| Fractional-odd | 3 | 9 | 12 |
| Equal with point mode | 3 | 5 | 6 |

The verifier checked the original protected spacing, winding and point mode
fields and the GS input shape. The independent primitive totals matched the
published, received and admitted GNZ3 counts. The final masked samples matched
the pixel oracle, including the last forwarded primitive ID. All allocation
guards, application fences and mapping cleanup passed. Six level-one
regressions and four Linux ASan/UBSan preflights also passed.

Both layouts passed all eight replay cases that check the exact ordered X
coordinates of a single isoline. The original TES forwards the bits of
`gl_TessCoord.x` and the GS assigns a separate pixel to each primitive ID.
The two endpoint values of each line and the value of each point matched an
independent Q0.24 and FP32 reference in every masked attachment. The two
additional Linux ASan/UBSan preflights and 43 geometry-oracle tests passed.
Ordered coordinates in the remaining domain and level combinations and the
joint owner fault matrix remain pending.

```sh
python3.13 -B scripts/test_native_joint_geometry_live_oracle.py
for layout in full mixed; do
  for domain in isoline triangle quad; do
    python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
      --ordinary-attribute-capacity "$domain" --ordinary-patch-layout "$layout" \
      --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
    for mode in equal fractional-even fractional-odd point; do
      python3.13 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
        --ordinary-attribute-capacity "$domain" --ordinary-patch-layout "$layout" \
        --tessellation-mode "$mode" \
        --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
    done
  done
done
```

#### Ordered level-one triangle and quad corners

The full-capacity two-CU GJP4 FlashSim model passed 24 ordinary Gallium
PATCHES draws. The matrix covers triangle and quad, both winding orders,
all three `gl_TessCoord` components, and both patch layouts (32×64 and
32×60 plus 120 per-patch components). Every draw uses 32 indexed inputs
and all 16 vertex attributes. The original TES exports one coordinate
component per run, and the original GS writes the ordered vertex values
to a separate pixel for each primitive. An independent FP32 oracle
checks the three triangle corners and the two quad triangles, including
the quad's diagonal and zero Z. Each draw also checks emitted primitive
counts, four 4×4 MRT images with four samples each, guards, the Gallium
fence, and acknowledged mapping and context cleanup.

After rebasing over the paired recovery changes, all 45 host oracle tests
passed. The full-layout triangle CCW X and mixed-layout quad CW Z also
passed a fresh native driver build and hardware replay with the same RTL.

The matrix covers equal spacing with all levels set to one. The next
section covers an asymmetric subdivision at non-unit levels.

```sh
python3.13 -B scripts/test_native_joint_geometry_live_oracle.py
for layout in full mixed; do
  for domain in triangle quad; do
    for winding in ccw cw; do
      for axis in x y z; do
        python3.13 -B scripts/qualify_native_joint_geometry_live.py \
          --gjp4-profile --full-capacity --ordinary-attribute-capacity "$domain" \
          --ordinary-patch-layout "$layout" --tessellation-mode "level-one-$winding-$axis" \
          --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
      done
    done
  done
done
```

#### Ordered coordinates on subdivided triangles and quads

The full-capacity two-CU GJP4 model passed 24 ordinary Gallium PATCHES
draws across triangle and quad, both patch layouts, both winding orders,
and all three `gl_TessCoord` components. The original Mesa draws used
32 indexed inputs, all 16 vertex attributes, and four 4×4 MRT attachments
with four samples each.

With equal spacing, outer level 1 set to 1.25 and the other levels set
to one, four triangles share a barycentric center and the quad produces
five triangles around its center. The independent image oracle checks
the ordered slots of every primitive, including the split edge midpoint,
the triangle center rounded to Q0.24, and zero quad Z. The GS assigns
each primitive a separate pixel. The quad fixture uses the full-frame
Gallium scissor to retain the fifth pixel. The replay checks primitive
counts, application fences, attachment guards, and acknowledged mapping
and context cleanup. All 24 Mesa CPU preflights and 47 host oracle tests
passed.

This matrix covers a single asymmetric equal-spacing level selection.
The following section covers ordered point output at the same levels.

```sh
python3.13 -B scripts/test_native_joint_geometry_live_oracle.py
for layout in full mixed; do
  for domain in triangle quad; do
    for winding in ccw cw; do
      for axis in x y z; do
        python3.13 -B scripts/qualify_native_joint_geometry_live.py \
          --gjp4-profile --full-capacity --ordinary-attribute-capacity "$domain" \
          --ordinary-patch-layout "$layout" --tessellation-mode "$domain-fan-$winding-$axis" \
          --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
      done
    done
  done
done
```

#### Ordered point output on subdivided triangles and quads

The full-capacity two-CU GJP4 FlashSim model passed 24 ordinary Gallium
PATCHES draws across both patch layouts, triangle and quad, both winding
qualifiers, and all three `gl_TessCoord` components. The original
point-mode TES emits five triangle-domain points or six quad-domain
points. The independent image oracle checks their boundary order,
the split-edge midpoint and the interior point. Both winding qualifiers
yield the same point order. Each draw uses 32 indexed inputs, all 16
vertex attributes and four 4×4 MRT attachments with four samples each.
The replay checks all GS primitive counts, the application fence, image
guards and acknowledged mapping and context cleanup. All 24 original
Mesa CPU preflights and 48 host oracle tests passed.

The point matrix uses equal spacing with outer level 1 set to 1.25 and
all other levels set to one.

```sh
python3.13 -B scripts/test_native_joint_geometry_live_oracle.py
for layout in full mixed; do
  for domain in triangle quad; do
    for winding in ccw cw; do
      for axis in x y z; do
        python3.13 -B scripts/qualify_native_joint_geometry_live.py \
          --gjp4-profile --full-capacity --ordinary-attribute-capacity "$domain" \
          --ordinary-patch-layout "$layout" --tessellation-mode "point-$winding-$axis" \
          --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
      done
    done
  done
done
```

#### Ordered fractional-even coordinates

The full-capacity two-CU GJP4 FlashSim model passed 24 ordinary Gallium
PATCHES draws with fractional-even spacing. This matrix covers triangle
and quad, both patch layouts, both winding orders, and all three
`gl_TessCoord` components. Outer level 1 is 2.25, and the other levels
clamp from one to two. The independent image oracle checks each slot of
all eight triangle-domain and ten quad-domain primitives, including the
short edge gaps and interior center. Every draw checks GS counts, four
4×4 attachments with four samples each, image guards, the original fence,
and acknowledged mapping and context cleanup. All 24 original Mesa CPU
preflights also passed.

#### Ordered fractional-odd coordinates

The same model passed 24 ordinary Gallium PATCHES draws with
fractional-odd spacing across the same domains, layouts, winding orders
and coordinates. Outer level 1 is 1.25 and the inner levels are 3.0.
The oracle checks the ordered slots of all nine triangle-domain and
twelve quad-domain primitives, including the short edge gaps and
interior edges. Each fractional draw uses all 32 indexed inputs and all
16 vertex attributes. The four 4×4 four-sample attachments, GS counts,
image guards, application fences and acknowledged cleanup passed.
All 24 fractional-odd Mesa CPU preflights and 50 host oracle tests passed.

Reproduce both fractional matrices with the full-capacity GJP4 model.

```sh
python3.13 -B scripts/test_native_joint_geometry_live_oracle.py
for spacing in fractional-even fractional-odd; do
  for layout in full mixed; do
    for domain in triangle quad; do
      for winding in ccw cw; do
        for axis in x y z; do
          python3.13 -B scripts/qualify_native_joint_geometry_live.py \
            --gjp4-profile --full-capacity --ordinary-attribute-capacity "$domain" \
            --ordinary-patch-layout "$layout" --tessellation-mode "$spacing-$winding-$axis" \
            --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
        done
      done
    done
  done
done
```

#### Tessellation amplification and clipping

The amplification fixture submits ordinary Gallium PATCHES with all relevant
levels set to 8 or 64 and equal spacing. The original GS emits one point per
tessellated primitive and places all but the final point behind the near clip
plane. The GNZ3 oracle checks the published total and the single point
that reaches the bin. The four 4×4 MSAA images encode the final primitive ID.

| Level | Isoline primitives | Triangle primitives | Quad primitives |
| ---: | ---: | ---: | ---: |
| 8 | 64 | 96 | 128 |
| 64 | 4096 | 6144 | 8192 |

Linux ASan/UBSan preflight passed all 12 domain, level and patch-layout
combinations. The Sv32 walk checked the original five programs, GNT layout
and image owner. All 53 Python oracles and 19 focused Verilator checks passed.
The component checks covered 4160 isoline points, 3169 triangle points,
maximum quad subdivision and per-domain primitive ID and sequence overflow.
The full-capacity two-CU GJP4 replay passed level 8 in all three domains.
Isoline, triangle and quad retired in 1,511,817, 2,994,931 and 3,925,681 service
cycles, respectively. Each original draw used 32 indexed inputs, the mixed TES
layout, 16 vertex attributes and four 4×4 MSAA attachments at 4× sampling. The
independent oracle checked the exact GS count, the surviving point, every
attachment and fence cleanup.

The full-capacity two-CU GJP4 factory at `a96314701` also passed the original
Mesa level 64 replays in all three domains. Isoline emitted 4,096 GS points
in 90,696,333 service cycles, triangle emitted 6,144 in 185,591,795 cycles,
and quad emitted 8,192 in 245,243,095 cycles. The independent oracle checked
the exact GS counts, the single surviving point, all four attachments,
device retirement and context cleanup in each replay.

```sh
python3.13 -B scripts/test_native_joint_geometry_live_oracle.py
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator \
  'testOnly opengpu.graphics.tessellation.TessellationIsolineGeneratorSpec opengpu.graphics.tessellation.TessellationTriangleGeneratorSpec opengpu.graphics.tessellation.TessellationQuadGeneratorSpec opengpu.system.TessellationViewportPublicationEndpointSpec'
for level in 8 64; do
  timeout=3600
  if test "$level" = 64; then timeout=43200; fi
  for domain in isoline triangle quad; do
    python3.13 -B scripts/qualify_native_joint_geometry_live.py \
      --gjp4-profile --full-capacity --ordinary-attribute-capacity "$domain" \
      --ordinary-patch-layout mixed --tessellation-mode "amplification-$level" \
      --timeout "$timeout" --executor-build "$GJP4_FULL_OUT/executor" \
      --dut-dir "$GJP4_FULL_OUT/resharded" || exit
  done
done
```

#### TCS primitive bounding box

The original ESSL compiler assigns `gl_BoundingBox` two per-patch TGSI slots
before lowering. TCS writes and reads use the owned patch service and count
all eight components against the existing limits. The rasterizer uses its
ordinary clip and viewport rules. [OpenGL ES 3.2, §§11.2.1.2.3 and 13.2](https://registry.khronos.org/OpenGL/specs/es/3.2/es_spec_3.2.pdf)

Linux ASan/UBSan preflight passed three ordinary Gallium draws with 32×60
per-vertex components, 112 user patch components and eight bounding-box
components. The original TCS writes the box in invocation 0 and reads its
minimum X in invocation 31 after the barrier. The Sv32 verifier checked the
120-component protected GNT layout. The mixed layout with 128 patch
components and the full 32×64 layout with eight patch components were
rejected before protected submission. The literal emitter check also
exercised the high patch-semantic slots at the 120-component limit.
The original draw passed the full-capacity two-CU GJP4 replay in all three
domains. Isoline, triangle and quad retired in 116,967, 125,059 and 163,887
service cycles, respectively. The independent oracle checked all four 4×4
attachments at 4× sampling and the fence cleanup.

```sh
python3 -B scripts/test_tessellation_uniform_emit.py --language-negative-controls
for domain in isoline triangle quad; do
  python3.13 -B scripts/qualify_native_joint_geometry_live.py \
    --gjp4-profile --full-capacity --ordinary-attribute-capacity "$domain" \
    --ordinary-patch-layout mixed --tessellation-mode bounding-box \
    --executor-build "$GJP4_FULL_OUT/executor" --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
```

### Joint GS transform feedback

The optional joint geometry pipeline sends original GS output through the
existing feedback exporter before flat interpolation and clipping. It retains
the accepted feedback scope, GS provenance and each in-flight write through
the acknowledgement. Raster discard retires the captured primitive without
emitting a viewport result. The three-domain owner transfers live feedback
objects between isoline, triangle and quad at drained boundaries.

A Verilator fixture supplies a typed isoline TES result and runs the
original GNG mapping and GS program on the physical CU pool. Its separate
memory peer holds the feedback write acknowledgement. The test checks the
raw per-vertex words, the flat viewport values, raster discard, the write
fault that arrives after cancellation, overflow before the first store,
and healthy reuse. The feedback-enabled host elaborates with shared legacy
and geometry feedback control. Its AXI test checks preservation of the
accepted program, cookie, context and Sv32 root across subsequent MMIO
writes. Admission tests exercise malformed roots, cancellation during the
feedback owner switch and healthy reuse.

The shared image owner passed the 4×4 GNQ7/8/9 test with one feedback object.
The test pauses and resumes the object on each domain, holds an invalidate
through the first retirement, and observes a delayed physical frame-store
fault during cancellation on the second domain. The third domain retires
successfully and ends the same feedback object.

The compact GJP4 factory elaborated with four render engines, two CUs,
ABI10 pixel-mask support and the three-domain feedback bridge. GJP4 exposes
words `474a5004 00807cff 08100207 8ce58b2c`. The kernel checks the full
GFC1 record and safe-reset capability before reporting that profile. An
AXI simulation read both blocks and retained the accepted feedback identity
through later MMIO writes. The compact factory can be emitted with
`PrepareProtectedJointOwnerHost --compact-joint-geometry-feedback`.
The replay verifier selects the exact GJP4 profile with `--gjp4-profile`
for original Mesa recipes, including single-sample ABI10 draws. Discovery
tests reject a changed transport word or a missing safe-reset capability.

The assertion-enabled compact GJP4 DUT passed an ordinary Gallium triangle
draw with four multisample attachments. It also passed six original
single-sample draws across the three domains using the `32×64` and
`32×60 + 120` patch layouts. For each patch draw, the independent compute
fence retired while the first image write response was held. The oracle then
checked all four attachments and the physical guards, and the driver
acknowledged GNZ3 retirement and mapping cleanup. Six additional records
checked the image changes from replacing the original VS in each domain.
The rendering fixtures use 4×4 frames.

```sh
python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile \
  --ordinary-draw triangle --executor-build "$GJP4_OUT/executor" --dut-dir "$GJP4_OUT/resharded"
for layout in full mixed; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile \
    "--original-$layout-patch" --with-companion \
    --executor-build "$GJP4_OUT/executor" --dut-dir "$GJP4_OUT/resharded" || exit
done
python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile \
  --original-vertex-mutation --executor-build "$GJP4_OUT/executor" --dut-dir "$GJP4_OUT/resharded"
```

The full GJP4 factory uses a 640×480 display configuration, two CUs, four
render engines, and 128 KiB of L2. Use `--joint-geometry-feedback` in the
four-engine preparation command to enable the SRAM black boxes and
performance ports. The Scala discovery test checks the compact 1 KiB
and full 128 KiB L2 declarations and matches the remaining discovery words.
Add `--full-capacity` to the GJP4 replay commands to require a 128 KiB L2
discovery result before starting the Mesa producer.
The full factory passed FIRRTL elaboration and firtool 1.158 RTL lowering
with the pinned SRAM models. The assertion-enabled FlashSim executor reported
131,072 bytes of L2 in an independent probe. The same executable passed two
continuous original Gallium draws in each of isoline, triangle and quad.
The second draw restored the first GTF1 checkpoint and appended with no
intervening reset. The replay checked the original GS bytes and guards,
checkpoint counters and offsets, four MSAA attachments, both application
fences and final PTE and context cleanup. Quad preserved all framebuffer
bytes during raster discard. These recipes used 4×4 attachments. The
matched dual-CU VGA60 product result remains pending.

The same full-capacity executor passed the original Mesa 32×64 and
32×60 + 120 patch recipes across all three domains. The independent compute
fence retired while the draw's first external image write response remained
held for 263–294 cycles. Both recipes passed the four-MRT byte oracle,
physical guards, actual GNZ3 retirement and acknowledged mapping cleanup.
The [shader-read overlap recipes](#paired-replay-during-an-original-shader-read)
passed for all five graphics stages on an updated full-capacity DUT with
two uncached read slots per L2 bank.

The full-capacity executor passed 135 uniform recovery records across VS,
TCS, TES, GS and FS, with 27 records per stage. Each stage covered six
physical read faults, six delayed-response cancellations and fifteen healthy draws across isoline,
triangle and quad. The controller checked reset drain, four MRTs and physical
guards, reuse in the same DUT and RAM, and acknowledged mapping and context
cleanup.

[Four-engine preparation](PROTECTED_TESSELLATION_JOINT_BUILD.md#four-engine-target-replay)

```sh
sbt -batch 'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "describe the protected joint geometry feedback factory"'
python3 -B scripts/test_native_joint_geometry_live_oracle.py
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --full-capacity \
    --original-feedback-append "$domain" --executor-build "$GJP4_FULL_OUT/executor" \
    --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
for layout in full mixed; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
    "--original-$layout-patch" --with-companion --executor-build "$GJP4_FULL_OUT/executor" \
    --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
for stage in vs tcs tes gs fs; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --gjp4-profile --full-capacity \
    --original-uniform-recovery --uniform-stage "$stage" --executor-build "$GJP4_FULL_OUT/executor" \
    --dut-dir "$GJP4_FULL_OUT/resharded" || exit
done
```

The kernel GTF1 control uses an unexported, uncached RW/NX page. Its Sv32
lease excludes aliases in every registered context. Capture targets resolve
to writable byte views of the owner's original resource pages. Disjoint
views may share backing. The driver checks the exact GFC1 capability words,
unified completion identity and flags, and the committed record before
accepting a checkpoint. Pause and eviction preserve acknowledged primitive
counts and per-target offsets across owners. An ambiguous completion
requires safe reset and drain before the driver can revoke the mappings.

The ARM64 kernel module built against Linux 7.2. The Linux ASan/UBSan CPU
fixtures passed the owner handoff, wrong-permission and cross-context alias
rejection, same-backing bounds, forged completion and reset quarantine checks.
The fixtures use the production MMU, command staging and completion paths
with a CPU control peer.

The render-node feedback ioctl holds the original GS and target GEMs in its
context. Version-2 joint geometry submission binds that object and preserves
the version-1 request prefix. BUILD checks the exact GS program and output
topology, then rejects cache-line conflicts with the rest of the graph.
The output fence stays pending through geometry completion, GTF1 pause,
verified checkpoint commit and eviction. A new capture can reuse its drained
output GEMs after a fault. Other failed producers still block submission.

The Linux ASan/UBSan composition test passed target handle close before
enqueue, writable GEM reservation waits, disjoint targets on one GEM,
append after pause/resume, raster discard, queued cancellation and reuse
after a draw fault.

The Gallium five-stage compiler now preserves the original Mesa stream-output
order and resolves linked GS position and generic components to GNG slots.
The raw transport keeps capture-only GS outputs and the FS reads its original
inputs. The current layout supports dense stream-zero buffers with up to 64
interleaved components or four separate components per buffer. Linux
ASan/UBSan checks passed for original ESSL in all three tessellation domains,
including separate and interleaved declarations and an output unused by the
FS.

On the verified GJP4 profile, Gallium binds stream-output targets through
the version-2 protected PATCHES ioctl. A paused capture retains its original
GS GEM across a pipeline recompile. Target offsets advance from the driver's
committed checkpoint after the draw fence completes. Raster discard and an
empty viewport or scissor still allow feedback capture. This route requires
the admitted bound framebuffer and a five-stage program.

The Linux ASan/UBSan Gallium preflight passed four triangle-domain draws with
three disjoint targets on one GEM. It checked pause and append across an FS
rebind, raster discard, retention of the previous checkpoint after a draw
fault, explicit restart on the same output GEM, and target release. The
preflight uses a CPU completion peer.

The compact GJP4 DUT passed the kernel's BEGIN, PATCHES draw, PAUSE and EVICT
sequence independently for isoline, triangle and quad. The runner held the
checkpoint commit response until the other seven writes were acknowledged
and verified that completion and the application write fence stayed pending
while the commit response was held. Final POP cleared validity, IRQ and GNZ3
detail while retaining the last raw completion. The independent oracle
checked the original GS output words, target padding, the four multisample
attachments and the acknowledged checkpoint. Quad enabled raster discard
and preserved every image byte. Each domain passed acknowledged driver and
context cleanup.

The compact DUT also passed two continuous original Gallium draws in each
domain. The second draw reused the same feedback object and target GEM.
The driver restored the first paused GTF1 checkpoint into a fresh private
record, resumed capture, and evicted the updated checkpoint. The replay kept
one DUT reset and the original RAM, adding only the second draw's allocations
and its new Sv32 mappings. The independent oracle checked both writes and
their byte guards, both checkpoint offsets and counters, four multisample
attachments, both application fences and final PTE and context cleanup.
Quad preserved the framebuffer throughout raster discard. Full-capacity
qualification and the two-CU VGA60 product gate remain pending.

```sh
for domain in isoline triangle quad; do
  python3 -B scripts/qualify_native_joint_geometry_live.py \
    --original-feedback "$domain" --executor-build "$GJP4_OUT/executor" \
    --dut-dir "$GJP4_OUT/resharded" || exit
  python3 -B scripts/qualify_native_joint_geometry_live.py \
    --original-feedback-append "$domain" --executor-build "$GJP4_OUT/executor" \
    --dut-dir "$GJP4_OUT/resharded" || exit
done
```

With the pinned Mesa compiler inputs configured, reproduce the link and
Gallium preflight checks in Linux.

```sh
out="$PWD/.artifacts/joint-feedback-link"
mkdir -p "$out/link-session" "$out/draw-session"
python3 -B scripts/test_native_five.py --joint-geometry-producer \
  --geometry-feedback --geometry-pixel-mask --sanitize --build "$out/build"
"$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight \
  "$out/link-session" --feedback-link
"$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight \
  "$out/draw-session" --feedback-draw
```

Run the focused feedback and GS ownership checks with JDK 21 and Verilator.

```sh
sbt -batch -Dopengpu.simJobs=2 -Dopengpu.simLowMem=1 \
  'testOnly opengpu.system.TessellationGeometryViewportFeedbackSpec opengpu.system.TessellationGeometryPatchDispatchSpec opengpu.graphics.GeometryTransformFeedbackStageSpec'
sbt -batch -Dopengpu.simJobs=2 -Dopengpu.simLowMem=1 \
  'testOnly opengpu.system.TessellationFeedbackAdmissionSpec opengpu.system.TessellationHostAxiCommandSpec' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "elaborate joint geometry feedback"'
sbt -batch -Dopengpu.simJobs=2 -Dopengpu.simLowMem=1 -Dopengpu.simReleaseHeap=1 \
  'testOnly opengpu.system.TessellationJointEmptyFrameSpec -- -z "retain one feedback object"'
sbt -batch 'runMain opengpu.elaboration.EmitNativeTransformFeedbackAbi --check'
python3 -B scripts/test_protected_tessellation_joint_geometry_host.py
python3 -B scripts/test_compute_feature_query.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_private_snapshot.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py --executor-root .
```

## Validation

- The generated ABI/schema suite passes all 10 tests, including exact header
  regeneration and fail-closed schema mutations.
- JDK21 production/test compilation passes. The private host transport, MMIO,
  GCR1, protocol, geometry-only top, controller/range invalidation and shared
  owner checks pass 52 focused cases. The changed-suite selector passes 183
  tests plus both integration/large-PR catalogs; `bash -n` and
  `git diff --check` pass.
- The Clang ASan/UBSan owner/MMU runner passes the existing joint suite and all
  three geometry domains. It compiles 28 translation units, checks 128 distinct
  dependencies and 398 consumed inputs, and rejects all 16 existing plus 9 new
  geometry semantic controls. The same positive fixture passes Ubuntu GCC13 with
  `-O2 -Wall -Wextra -Werror` and ASan/UBSan.
- The sanitizer host lane passes every `scripts/test_scripts.sh` command except
  the optional LLVM ISA smoke. That smoke already passed on the unchanged pinned
  LLVM `2ba9912b981d8819ffecda059cc41872f986bcf3` in GPU PR #957; its ended build
  tree was not retained, so this delivery does not claim a fresh LLVM rebuild.
- The initial GJP2/GNZ3 private host codec passed. The three-domain actual
  owner/MMU BUILD/prepare/command/enqueue fixture and all 16 existing plus nine
  geometry semantic negative controls pass under ASan/UBSan. The unified
  completion race passes 256 iterations with 46-word GNZ3 reads, IRQ/poll/abort,
  cancel, timeout, delayed completion and mixed-report fail-closed checks. The
  actual native submit/owner/MMU and MMIO production-body fixtures also pass
  under ASan/UBSan.
- The live-front exact target passes profile 4/4, exact-profile elaboration 1/1
  and geometry-only elaboration 1/1 after JDK21 `Test / compile`. The GNZ3 Python
  oracle and Stage A host checks pass 11/11, including row/allocation validation,
  writable/read-only/image guards, cleanup fields, a real
  producer build and pending-fence CPU preflight. The synthetic producer also
  compiles with ASan/UBSan and passes CPU preflight in the pinned Linux compiler
  image. Native submit and native MMIO capture with the `OGCAP007` parser pass
  under ASan/UBSan. The exact-target three-record live DUT replay and acknowledged
  cleanup passed; the controller/oracle suite now passes 12/12 after fixing the
  retired-response magic and full domain-bearing `PATTERN` comparison.
- Stage B validation passes the geometry oracle 18/18, changed-suite selector
  183/183 and ASan/UBSan native submit and MMIO capture/parser. The sanitized synthetic
  producer builds and executes the 15-record series in the pinned Linux image.
- A fresh ARM64 Linux 7.2/GCC 15.2 Kbuild compiles every `gpu_drv` module object,
  including `opengpu_protected_tessellation_joint_geometry.o`, then MODPOST and
  `gpu_drv.ko`. `-Werror=frame-larger-than=2048` passes. The module was not loaded.

## Limits

Joint geometry submission uses the dedicated GJP2/GJP3/GJP4 blocks. The version-1
plan requires zero raster discard and reserved fields. Transform feedback and
raster discard need their own joint admission and execution coverage.

The remaining P16/P39/P40 gates cover the full joint resource and
configuration matrix.
P36–P38 require two-CU VGA60 product qualification at a measured host
frequency.

## Reproduction

```sh
export JAVA_HOME=/opt/homebrew/opt/openjdk@21
export JAVA_OPTS='-Xms1G -Xmx6G -Xss6M -XX:+UseG1GC -Dfile.encoding=UTF-8'
export JVM_OPTS="$JAVA_OPTS"
bash scripts/scala_autofix.sh origin/main
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simJobs=2 \
  'set Test / parallelExecution := false' 'Test / compile' \
  'testOnly opengpu.graphics.TessellationJointGeometryHostProtocolSpec opengpu.system.TessellationHostAxiCommandSpec opengpu.graphics.TileBinHostCommandPortSpec opengpu.system.TessellationJointGeometryRangeInvalidationGateSpec opengpu.system.TessellationJointGeometryNativeControllerSpec opengpu.graphics.GpuCommandMmioSpec opengpu.system.ComputeResourceCapabilitiesAxiSpec opengpu.system.NativeAlignmentHostProfileSpec' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "exact geometry profile"' \
  'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "geometry-only"'
sbt -batch 'testOnly opengpu.system.TessellationJointThreeDomainGeometrySpec'
sbt -batch 'testOnly opengpu.system.TessellationJointEmptyFrameSpec -- -z "GNQ7 GNQ8 GNQ9"'
python3 -B scripts/generate_protected_tessellation_joint_geometry_abi.py --check
python3 -B scripts/test_protected_tessellation_joint_abi.py
python3 -B scripts/test_protected_tessellation_joint_geometry_host.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/build_native_joint_geometry_live_producer.py --sanitize \
  --build .artifacts/joint-geometry-producer
mkdir -p .artifacts/joint-geometry-preflight
.artifacts/joint-geometry-producer/native-joint-geometry \
  --cpu-preflight .artifacts/joint-geometry-preflight
python3 -B scripts/qualify_native_joint_geometry_live.py \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut --build-only
python3 -B scripts/qualify_native_joint_geometry_live.py \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/qualify_native_joint_geometry_live.py --recovery \
  --executor-build /path/to/native-build --dut-dir /path/to/prepared-dut
python3 -B scripts/test_protected_tessellation_joint.py --sanitize --negative-controls
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_unified_completion_race.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_submit.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py --executor-root .
python3 -B scripts/test_changed_test_suites.py
python3 -B scripts/test_test_selection.py
bash -n scripts/scala_autofix.sh scripts/select_tests.sh scripts/ci_shard_tests.sh scripts/test_scripts.sh
git diff --check
python3 -B scripts/test_protected_tessellation_joint.py --sanitize --negative-controls
OPENGPU_TEST_SANITIZERS=1 PYTHONDONTWRITEBYTECODE=1 bash scripts/test_scripts.sh
```

The full host command requires an explicit source-matching LLVM build for its
ISA-smoke step. Without that optional build, record the omission explicitly; do
not weaken the smoke's source/build pin checks. For the module build, stage the
current top-level driver inputs under `.artifacts`, then run:

```sh
stage=$(mktemp -d "$PWD/.artifacts/joint-geometry-kbuild-XXXXXX")
cp driver/*.c driver/*.h driver/*.inc driver/Makefile "$stage/"
gmake -C /path/to/configured/linux-build M="$stage" ARCH=arm64 \
  CROSS_COMPILE=aarch64-linux-gnu- \
  KCFLAGS='-fstack-usage -Werror=frame-larger-than=2048' -j1 gpu_drv.ko
rm -rf "$stage"
```

The owner/MMU runner bounds each process group and removes its temporary build
inputs after completion. Keep the broad `Scala regression` workflow disabled.

### Single-layer attachmentless patches

The pinned Mesa producer submitted a single-layer attachmentless triangular patch
at 1×, 2× and 4× sampling through the private GJP4 Linux DRM and Sv32 CPU
preflight. Each submission encoded the requested sample mode and carried no
frame image resources.

The standard controller used the source-qualified, assertion-enabled two-CU
GSS6/GJP6 executor built from `84b1bf937` with `--joint-sample-inputs`. The
original Gallium patch retired in 83,294 service cycles at each of 1×, 2×
and 4×. The controller checked the original shaders and protected frame,
the requested sample mode, disabled color/depth/stencil attachments,
zero image addresses, memory guards, retirement and cleanup. This is a
single-layer private Gallium result. Public framebuffer capability and
layered patch execution remain pending.

```sh
out="$PWD/.artifacts/attachmentless-patch"
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-pixel-mask \
  --build "$out/build"
for mode in 0 1 2; do
  mkdir -p "$out/mode-$mode"
  "$out/build/native-five-geometry" "$out/build/sources" --cpu-preflight "$out/mode-$mode" \
    "--attachmentless-patch-sample-mode-$mode" --gjp4-profile || exit
done
```

Use the shared GSS6/GJP6 Verilator build directory and its matching RTL:

```sh
for samples in 1 2 4; do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --attachmentless-patch-samples "$samples" --executor-build "$out_verilator" \
    --dut-dir "$out_rtl" --timeout 3600 || exit
done
```
