# Dynamic TES patch reads (P40 source)

The opt-in `evaluationPatchAvailable` path supplies TES reads from the actual
owned `TessellationPatchContext`. It serializes each selected vector lane over
that context's inspection port; it does not expand the 61-word static input
snapshot or accept patch values from a CPU. The option defaults to false in
all constructors. No default host factory, discovery word, serialized GNT
record or protected-program admission is enabled by this change.

## Internal instruction and launch contract

This instruction belongs to the checked stage-5 program version 2.
Old program version 1 must continue to reject it. The internal launch binding
has its own **binding version 1**, which is not a program-ABI version.

| Field | Contract |
| --- | --- |
| Instruction | `opengpu.vtes.patch.read vd,vs1,vs2[,v0.t]`; CUSTOM-1 opcode `0x2b`, bits 31:26 = 33, funct3 = 0; bit 25 retains ordinary vector mask semantics |
| Sources / result | `vs1` supplies a full uint32 vertex per lane; `vs2` supplies a full uint32 address descriptor; `vd` receives uint32 raw patch words |
| Address bit 0 | Must be 1: TCS output only; this service cannot read the original input bank or write either bank |
| Address bits 1 / 2 | Per-patch / tessellation-level selection; a level also requires per-patch selection |
| Address bits 9:3 | Component index; bits 31:10 must be zero |
| Vertex output | Vertex < captured outputVertices and component < outputComponents |
| Per-patch | Vertex = 0, component < patchComponents |
| Tessellation level | Vertex = 0, component < 6 (outer[0..3], inner[0..1]) |
| Binding | Version 1, stage 5, taskId, generated primitive sequence and the actual captured patch layout |
| Layout | 1..32 input/output vertices; 0..64 components including applicable builtins; 0..120 per-patch components; input product <= 2048 and output product + per-patch <= 2048 |

Full-width operands are checked before SRAM address truncation. An invalid
selected lane faults the entire instruction without publishing any lane's
result. Inactive lanes retain old `vd`. A malformed instruction/operand or
mismatched reply remains a fault even when cancellation also arrives.

The shared task router retains the binding with the accepted launch. The CU
accepts it only for an actual single-invocation geometry/TES launch; it captures
the physical warp and independently enables decode from the checked binding.
The ordinary geometry fn32/33/35/36/37 instructions are unchanged: CUSTOM-1
fn33 is distinct from the existing CUSTOM-0 geometry-output fn33.

## Ownership, arbitration and retirement

The provider checks the actual CU owner and command tag, and compares the
complete request scope with the current evaluation binding. The old static
reader, new vector provider and external inspection port share one arbiter.
A stalled offer retains its issuer, and an accepted request owns the response
credit until that issuer accepts its reply. This consumes no external memory
transaction IDs and does not change P15's two uniform-memory IDs.

Cancellation retains already offered requests and drains accepted inspection
replies. A failed/canceled instruction suppresses writes before its commit is
offered. Once commit is offered, Decoupled stability keeps its payload unchanged;
a later cancellation relies on actual parent kernel/frame cancellation and
retirement to suppress publication. Normal retirement
uses the real vector commit arbiter and fault path. If physical kernel
retirement has already been proven, only the orphaned commit is discarded;
its patch traffic must still drain. CU completion, shared-owner completion and
frame retirement remain blocked while this work or an inspection credit is
outstanding. PatchContext continues checking inspection reads during
cancellation. A failed reply retains fault status through the drain, and a
successful reply to the canceled operation returns cancellation status.

Input publication replies (context source 0) return directly to the original
publisher; only inspection replies (source 2) consume inspection arbitration
credit. This applies to all three dynamic shared evaluators. See the
[input reply routing results](TESSELLATION_INPUT_REPLY_ROUTING.md) for the
actual patch-store regression and original-source negative controls.

The new mode selects `zeroOnBegin=true` along all three real hierarchies:
SharedEvaluator -> CuPatch -> ControlWarpScheduler -> PatchContext ->
PatchStore. It initializes the current legal input/output ranges and six levels
before opening the patch, using each bank's original write port. Legacy mode
keeps its false default. Dynamic mode rejects a nonzero old static selection
count or selection array; fn32 still supplies TessCoord components 0..2.

## Native admission and remaining connection

This stage allocates no new magic, word offsets or MMIO bits. Previously
delivered GNQ/GNT source BUILD records retain their contracts. Runtime
connection must still derive all of the following from their accepted owners:

- Independently verified stage-5 program version 2 and dynamic-read capability;
  exact original code/entry/RX extent and the retained TES resource roots.
- Actual task identity, primitive sequence and legal coupled patch layout.
  These must derive from the accepted owned patch, not shader operands.
- Explicit choice of dynamic reads versus the frozen legacy static selections.
- Independent TCS/TES checked uniform roots and scope bounds from P15/GUR3.
- P39's original VS program, original draw/index/attribute views, slice ordinal
  and instance range, component mapping, and acknowledged patch publication.
  A precomputed CPU patch cannot establish that provenance.

The compiler and independent P16 validator now implement the internal v2
contract described below. CPU BUILD can retain versioned original programs, but the public getter,
queue and factory route for this execution service remain closed. A built
source graph does not prove that the shader executed.

## Staged source validation and limits

The exact P40 delivery freshly compiled all 771 production and all 1116 test
Scala sources with Scala 2.13.18/Chisel 7.15.0, in 88.873/174.177 seconds.
There was no old GPU class provider. The source union preserves the four
previously registered joint-metadata suites; the new load-reply fixture uses
this stage's existing interfaces and does not require a future language-ID
binding before seal.

All fourteen component/structural cases passed in 113.212 seconds: launch
contract, decoder/vector service, owner/provider, legacy/dynamic initialization
in all three domains, and actual source-0 load replies. They cover full-width
indices, stage/version/coupled bounds, held requests/commits, cancellation,
inspection ownership and no-reset reuse. The launch guard still raises actual
RTL assertion failures for missing geometry and multiple invocations.

The initial actual-CU test passed in 235.986 seconds, including model generation
and native build. `TessellationDynamicPatchSystemSpec` contains two physical
CUs with 16 lanes/eight warps and compact caches. Literal TCS instructions
produce the tested patch values; TES obtains its runtime vertex from generated
TessCoord and reads CUSTOM-1 fn33 through the actual context/provider/CU path.
Both expected primitive vertex words (`0x1003`/`0x1103`), held-result
cancellation/drain, held completion and healthy reuse pass without reset.
The initial run covers a single graphics owner at compact capacity. The
concurrent test below exercises both physical CUs.

The launch assertion uses a port-only contract module. The former direct
internal signal reference prevented Verilator hierarchical builds; the contract
preserves its conditions while keeping assertions enabled inside that boundary.
All tests use fresh classes, enabled assertions, native one-job builds and no
executable/object caches. The CU build uses `GpuComputeUnit` hierarchy and
`opengpu.simLowMemOpt=1`; component builds use optimization zero.

Production/test compilation had separate 600-second/6144-MiB sampled aggregate
bounds (observed 3534992/4266016 KiB). Components used 600 seconds/1536 MiB
(observed 669072 KiB); the actual CU case used 1200 seconds/3072 MiB with a
1536-MiB JVM heap (observed 2334880 KiB). Sampled RSS is not an absolute peak.
Source/tool/HEAD/index checks passed before and after each command. Ended
classes, mutants, models and logs are removed after consumer checks.
All 157 affected-suite selector checks and integration/large-PR catalog checks
pass. The unchanged evaluator and load-reply sources also pass the three
original-routing semantic controls described in the
[input reply guide](TESSELLATION_INPUT_REPLY_ROUTING.md).

The patch-provider component also checks divergent active lanes and bounds:
an invalid inactive lane is ignored, an active per-patch component 120 request
is rejected before inspection with zero retired lanes, and two active lanes
return distinct legal per-vertex/per-patch words with an exact retired-lane
count and inactive zero result. The existing held/cancel behavior remains
covered. Five focused suites passed 14 tests, and the complete sanitized host
regression passed. This is component evidence only; it does not qualify
original Mesa execution, the complete three-domain CU chain, full-capacity
dynamic accesses, native protected admission, the final host profile or the
two-CU VGA60 product. P39/P40 and the whole alignment target remain open.

### Failed inspection replies during cancellation

Verilator checks both outcomes of a delayed reply to an accepted TES read.
The provider holds the request stable through backpressure, drains the reply,
preserves a late fault for the original CU, and accepts a healthy request
without reset. The CU vector commit suppresses writeback for both a canceled
read and a failed read. The former provider logic returned cancellation
status 2 for the delayed failed reply. The regression expects fault status 1.
Nine component checks passed, including isoline, triangle, quad and legacy
input write acknowledgments. The compact two-CU system test also passed.
CU1 canceled and reused its TES task without reset while an unrelated CU0
command retained an outstanding memory read. Full protected GJP4
qualification remains pending.

```sh
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=0 -Dopengpu.simHierarchy=GpuComputeUnit \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.system.TessellationEvaluationPatchProviderSpec opengpu.graphics.TessellationEvaluationVectorAccessSpec opengpu.system.TessellationSharedLoadReplySpec' \
  'testOnly opengpu.system.TessellationDynamicPatchSystemSpec'
```

### TES instruction guards with a held compute owner

The compact two-CU Verilator test ran real TCS and TES instructions with the
32×64 and 32×60 + 120 patch layouts. CU1 reported one load-access trap at the
original TES instruction for vertex 32, vertex component 64, per-patch
component 120, level 6, the input selector and a reserved selector bit. A TCS
patch write opcode in TES reported an illegal-instruction trap. Each case
retired the original graphics tag with evaluator failure, issued zero shared
TES patch requests and published zero primitives.

A legal TES reply held its complete payload through cancellation. Graphics
retired after the reply drained and reused the same task and command IDs
without a reset. The unrelated CU0 read stayed outstanding throughout and
the compute command retired with its expected store after release. This
test uses the isoline owner and a literal instruction fixture. The original
Mesa, protected three-domain fault and product gates are tracked separately.

Reproduce with the focused `TessellationDynamicPatchSystemSpec` command above.

### Standalone patch store

For routine patch storage development, the two standalone PatchStore suites
passed on the full 2048-word bank. They cover the last vertex/component,
tessellation levels, reply backpressure and initialization across owners.

```sh
sbt -batch -J-Xms256m -J-Xmx3G -J-Xss4m -J-XX:ActiveProcessorCount=2 \
  -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator -Dopengpu.simJobs=1 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.tessellation.TessellationPatchStoreSpec opengpu.graphics.tessellation.TessellationOwnedPatchStoreSpec'
```

Use the focused component and actual-CU suites for changes to the provider,
launch contract or instruction execution.

```sh
sbt -J-Xmx4G -J-XX:ActiveProcessorCount=1 compile 'Test / compile'
sbt -J-Xmx768m -J-XX:ActiveProcessorCount=1 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=0 \
  -Dopengpu.simCache=off -Dopengpu.simCcache=off \
  'testOnly opengpu.core.TessellationEvaluationKernelContractSpec opengpu.graphics.TessellationEvaluationVectorAccessSpec opengpu.system.TessellationEvaluationPatchProviderSpec opengpu.system.TessellationDynamicPatchElaborationSpec opengpu.system.TessellationSharedLoadReplySpec'
sbt -J-Xmx1536m -J-XX:ActiveProcessorCount=1 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simSeparateBuild=1 \
  -Dopengpu.simReleaseHeap=1 -Dopengpu.simCache=off -Dopengpu.simCcache=off \
  -Dopengpu.productQualification=0 \
  'testOnly opengpu.system.TessellationDynamicPatchSystemSpec'
python3 -B scripts/test_changed_test_suites.py
python3 -B scripts/test_test_selection.py
git diff --check
```

The production `OpenGPGPU/llvm-project` `opengpu` branch is pinned at
`2ba9912b981d8819ffecda059cc41872f986bcf3` after LLVM PR #4. A complete
Release Clang/LLVM 24 build passed all 14 focused MC/TableGen/Clang tests. The
GPU ISA smoke and full shader/fatbin corpus also passed with that compiler.
This integrates fn33/fn37 assembly and inline assembly only; automatic lowering,
task-resource dependencies and complete P39/P40 acceptance remain pending.

## Concurrent owners on compact RTL

Both Verilator cases use two 16-lane, eight-warp CUs, reduced cache geometry
and small instruction fixtures. Each holds a physical read from an unrelated
compute command on CU0 while CU1 executes graphics.

- `TessellationVertexPatchSourceSpec` starts CU0 at the final VS staging
  clear acknowledgement, then runs three sliced draws on CU1. The first holds
  a successful input patch SRAM reply through cancellation. It retires only
  after consuming that reply and leaves exactly one written word in the
  unsealed patch. The second holds the actual SRAM rejection of component 64
  and retires the failure with no written words and no seal. During both
  stalls the reply stays unchanged and completion stays pending. The third
  reuses the same vertex task ID without reset, seals the patch, and checks
  all eight words per vertex. Each compute command remains pending through the
  corresponding patch retirement and drains before the next staging clear,
  which traverses every L2 bank.
- `TessellationDynamicPatchSystemSpec` holds a real TES patch result on CU1
  during cancellation. The graphics owner waits for that result to drain and
  retires with status 4 and zero additional primitives. A new TCS program then
  reuses the same tags without reset and produces TES vertex words
  `0x2003` and `0x2103` while CU0 still waits.

In both cases, releasing CU0's read completes its compute command. The test
verifies one four-byte store of `0x12345679` per compute command and unchanged
surrounding bytes. The remaining joint gate combines these patch reply holds
with protected GNQ7/8/9 submission and original Mesa programs. The remaining
configuration matrix and two-CU 640×480 at 60 FPS also remain pending.

The VS source suite passed all four draws, including its initial healthy
draw. The prior three-suite run passed seven cases.

```sh
python3 -B scripts/run_owner_bounded.py --memory-mib 8192 --timeout-seconds 1200 -- \
  sbt -batch -J-Xms128m -J-Xmx1536m -J-Xss4m -J-XX:ActiveProcessorCount=2 \
  -Dopengpu.productQualification=0 -Dopengpu.simBackend=verilator -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=0 -Dopengpu.simHierarchy=GpuComputeUnit \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simWorkspace=.artifacts/concurrent-owner-sim \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.system.TessellationDynamicPatchSystemSpec opengpu.graphics.TessellationVertexPatchSourceSpec opengpu.graphics.WindowPrimitiveRecordsSpec'
```

## Real Mesa dynamic TES compiler

The opt-in `opengpu_native_tess_dynamic_reflect/emit` API accepts only stage 5,
program version 2 and a legal captured `tes_patch_layout`. Its five fields describe
TCS input/output/per-patch storage; the separate `output_components` field still
describes TES exports. Both the static selection count and all 61 entries stay
zero. The old reflect/emit and private-context APIs retain their v1 contract and
do not admit dynamic programs. TCS remains program version 1.

The real linked Mesa 22.3.6 frontend copies NIR variable spans after assigning IO
locations and before `nir_to_tgsi` discards ArrayID. The owned metadata records
original variable/matrix/array boundaries and semantic packing, excluding the
outer per-vertex array. The compiler cross-checks it with actual TGSI declarations;
it never merges adjacent variables merely because they have the same semantic
kind. These spans describe compiler semantics and grant no kernel permission.

The emitted fn33 descriptor checks the full original ADDR value before accepting
shift/add calculations. An out-of-range matrix-column or patch-array offset
produces an invalid high-bit sentinel rather than borrowing an adjacent variable
or wrapping into a legal descriptor. Vertex offsets receive the same full-width
check. Bounds checks are reused only within one TGSI instruction while their
physical scratch value remains valid. The service independently checks every
received full-width vertex/descriptor against its captured layout.

Actual Mesa lowers GLSL dynamic vector-component selection to ISLT/UCMP selection
trees after loading the vector. The v2 emitter preserves that real TGSI behavior;
this is not a direct dynamic-component token or an additional guarantee for GLSL's
undefined out-of-range vector indexing. Three-source UCMP remains rejected by the
legacy v1 parser.

Mesa also emits compact tessellation-level backing placeholders whose numeric
slots overlap real per-patch variables. The explicit TCS `control_emit` API may
normalize them only when the actual NIR compact declaration proves the canonical
four outer or two inner components. Wrong compact kind/index/extent/mask, real
semantic overlaps and unproven placeholders fail. Semantic inventory is 64 slots;
physical TEMP/ADDR/VGPR limits, 512 instruction words, 32 vertices, 64 components,
120 per-patch words and the coupled 2048-word SRAM limit are unchanged.

Final real ESSL compiler results (TCS/TES instruction words):

| Case | Captured input vertices/components; output vertices/components; per-patch | Words |
| --- | --- | --- |
| Dynamic vertex, matrix column and per-patch array | 2/4; 2/12; 8 | 300/239 |
| Adjacent independent matrices and patch arrays | 2/4; 2/20; 16 | 427/354 |
| Large coupled layout and dynamic 30-slot patch array | 32/4; 32/60; 120 (2040 total) | 360/433 |
| Exact full bank | 32/4; 32/64; 0 (2048 total) | 288/360 |
| Dynamic vector component lowered by Mesa | 2/4; 2/4; 0 | 151/154 |

All cases export eight TES components. These tests prove original ESSL compilation,
declared capacities and code/metadata construction, not execution of any shader
or correct values from unwritten patch components. They include actual token
truncations, wrong v2 permission/version, forged/overlapping span metadata and
output-unchanged-on-error checks. The original v1 uniform/full/conditional ESSL
cases also passed through the same current frontend, with their original
228/149, 292/201 and 340/149 instruction counts. The small ASan/UBSan parser test also checks old
VS/TCS/TES isolation, unused metadata tails and the illegal 2049-word combination.
A first-instruction UCMP literal TGSI regression requires explicit result-scratch
initialization; it cannot inherit old-vd definedness from a previous compare.
The strict independent validator rejected the prior uninitialized form, so the
emitter now initializes each select from its already-defined false operand.
No validator guard was relaxed. The original P16 validator/RX/MMU consumer
accepted all five final original-byte pairs with their exact nested layouts,
TES exports eight and zero static words. It also accepted the initialized
76-word literal UCMP program under its separate exports-four profile. These
checks neither interpret instructions nor prove shader results.

Validation reused immutable configured Mesa libraries in a network-disabled,
read-only-source container with one CPU and combined memory/swap capped at 512MiB.
The frontend's 24 translation-unit MMD dependencies plus the alternate legacy
frontend test unit (25 MMD files total), generated source and binaries,
GPU sources and 8101 external Mesa/DRM/library inputs were checked around execution.
Only GPU/frontend units needing changed source/header inputs were rebuilt; Mesa
libraries were not rebuilt. This is a CPU compiler/source result, not a DUT run.

Reproduce with actual configured Mesa 22.3.6 libraries and DRM headers:

```sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_tessellation_uniform_emit.py
python3 -B scripts/test_tessellation_uniform_frontend.py --dynamic --sanitize --build .artifacts/p40-front-end
python3 -B scripts/test_tessellation_program_snapshot.py --sanitize --programs .artifacts/p40-front-end/programs/edge --tcs-layout 32 4 32 64 0 --tes-layout 0 8 --tes-program-version 2 --tes-patch-layout 32 4 32 64 0
```

The frontend command is opt-in and needs the immutable Mesa/DRM/link environment
and bounded container recipe in [the static frontend instructions](TESSELLATION_MESA_UNIFORMS.md),
adding `--dynamic` and choosing a fresh output directory. Remove its outputs
after consumers finish. The independent validator/RX test checks program
admission. The protected execution checks below use the same original Mesa
frontend and add an independent image oracle. The LLVM MC declaration uses the
mnemonic above.


Source dependencies include the two original P17 compiler/resource-plan commits
and the P16 validator/RX commits `7f07da63a`, `56a0d9451`, `e031887c1` and
`41de38440`. Their cherry-picks preserve provenance. The unrelated complete
`PROTECTED_TESSELLATION_OWNER.md` and absent P16 builder test were not imported
into this compiler-only dependency tree; the original P16 topic retains them.
This does not register the complete P16 Linux/native submission path.

### TES temporary register pressure

The straight-line TES emitter records the last source or destination reference
to each TGSI temporary component. When the eighteen vector slots are occupied,
it can reuse a slot whose component has no remaining references. The Mesa
token regression uses twenty components over the course of a program while
keeping the first one live to the end. It verifies that the first register is
written once and rejects the same twenty components when their lifetimes
overlap.

The source check passed with ASan/UBSan, including the existing language
negative controls. The original five-stage baseline and the six VS mutation
draws passed on the prepared two-CU geometry DUT with the updated emitter.

```sh
OPENGPU_MESA_DIR=/path/to/mesa OPENGPU_TEST_SANITIZERS=1 \
  python3 -B scripts/test_tessellation_uniform_emit.py --language-negative-controls
```

[Original Mesa baseline and VS mutation replay commands](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#original-mesa-three-domain-replay).

### Full patch geometry CPU preflight

When straight-line TES emission reaches its word limit, the emitter retries
using assigned vector registers directly for defined TGSI temporary operands.
The 512-word limit applies to both passes. The literal regression checks 130
arithmetic operations encoded with their assigned registers and rejects its
immediate-operand variant, which still exceeds the limit.

Both original linked Mesa five-stage layouts passed private DRM/Sv32 CPU
preflight. The packed GNT records agreed with the original TCS and TES layouts
for isoline, triangle and quad. The three domains used the same word counts
for each layout.

| Per-vertex output | Per-patch components | TCS words | TES words |
| --- | ---: | ---: | ---: |
| 32 × 64 | 0 | 483 | 455 |
| 32 × 60 | 120 | 501 | 498 |

The second recipe folds per-patch components 0 and 119 into separate color
channels. Both recipes link all five stages and retain 65 uniform views.
Each CPU preflight leaves its execution fence pending.

Use the configured Mesa and DRM environment from
[compiler reproduction](NATIVE_JOINT_COMPILER_SOURCE.md).

```sh
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-full-patch \
  --sanitize --build .artifacts/p40-geometry-preflight/build
mkdir .artifacts/p40-geometry-preflight/session
.artifacts/p40-geometry-preflight/build/native-five-geometry \
  .artifacts/p40-geometry-preflight/build/sources --full-patch-preflight \
  .artifacts/p40-geometry-preflight/session
python3 -B scripts/test_native_five.py --joint-geometry-producer --geometry-mixed-patch \
  --sanitize --build .artifacts/p40-mixed-patch-preflight/build
mkdir .artifacts/p40-mixed-patch-preflight/session
.artifacts/p40-mixed-patch-preflight/build/native-five-geometry \
  .artifacts/p40-mixed-patch-preflight/build/sources --cpu-preflight \
  .artifacts/p40-mixed-patch-preflight/session --mixed-patch
```

### Full patch geometry DUT replay

The two recipes passed all six original Mesa 4×4 indexed PATCHES on one
assertion-enabled GJP2 model with two 16-lane, eight-warp CUs and four rendering
engines. Each recipe shared one DUT reset and physical RAM across its three
domains. The controller checked the original five RX programs, 65 uniform
views, physical GNT patch layout, all four RGBA32UI images and their allocation
guards, actual GNZ3 retirement and acknowledged PTE/context cleanup.
The baseline original Mesa replay also passed on the same executor in all
three domains.

| Domain | 32 × 64 service cycles | 32 × 60 plus 120 per-patch service cycles |
| --- | ---: | ---: |
| Isoline | 85,778 | 87,580 |
| Triangle | 93,938 | 96,454 |
| Quad | 124,946 | 129,672 |

The GJP4 paired recipes admit the original full and mixed layouts with
single-sample ABI10 in all three domains. Each recipe adds a read-only
compute owner under the draw's Sv32 root. The controller requires its
completion while the geometry draw still owns its first MRT write response.
Linux ASan/UBSan preflight passed three original Mesa admissions per layout
and verified the first paired command, protected graph and pending fence.
Use `--paired-full-patch --gjp4-profile` or `--paired-mixed-patch --gjp4-profile`
with the respective CPU preflight recipe above. The compact and full-capacity
GJP4 DUTs also passed independent compute retirement during the held image
write in each domain. Cross-context isolation, the remaining resource and
configuration matrix, and two-CU 640×480 at 60 FPS remain pending.
[GJP4 replay results](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#joint-gs-transform-feedback)

```sh
for layout in full mixed; do
  python3 -B scripts/qualify_native_joint_geometry_live.py \
    --gjp4-profile "--original-$layout-patch" --with-companion \
    --executor-build "$GJP4_OUT/executor" --dut-dir "$GJP4_OUT/resharded" || exit
done
```

Prepare the GJP2 host with `PrepareProtectedJointOwnerHost` and
`--joint-geometry`, using the FIRRTL lowering, SRAM model list and CIRCT
library overlay from the documented four-engine build. Use the compatible
`CIRCT d21a21e51` importer with `--top=GpuHostSystemAxi` and FlashSim
`bfe7f2c1d8`. The assertion-enabled build used two CIRCT threads, two Python
module workers, largest-first scheduling, preflattened wires, deferred GC and
128 initial shards under a 20 GiB process-tree memory budget. Reshard and verify
with `--max-mib 24`, `--commit-parts 32` and `--outline-invalidation-mib 24`.
[Model preparation](PROTECTED_TESSELLATION_JOINT_BUILD.md#four-engine-target-replay)

```sh
python3.13 -B scripts/qualify_native_joint_geometry_live.py --build-only \
  --shared-model --jobs 4 --shard-opt=-O0 --link-flag=-Wl,-ld_classic \
  --link-flag=-isysroot --link-flag="$(xcrun --show-sdk-path)" \
  --dut-dir "$OUT/resharded" --executor-build "$OUT/executor"
for recipe in --original-full-patch --original-mixed-patch --original-mesa; do
  python3.13 -B scripts/qualify_native_joint_geometry_live.py "$recipe" --timeout 900 \
    --dut-dir "$OUT/resharded" --executor-build "$OUT/executor" || exit
done
```

## Protected Mesa patch endpoints

The compact 4×4 protected host executed eight original Mesa 22.3.6 submissions
on a FlashSim model with two physical 16-lane, eight-warp CUs and one rendering
engine. Each submission passed the independent RGBA32UI image and guard checks,
actual driver retirement and acknowledged cleanup. The driver snapshots TES
selectors through the stage-5 GUR3 root. For each domain and layout, both
selector sets use the same original VS and TES executable bytes.

| Domain | TCS output layout | First endpoint cycles | Last endpoint cycles |
| --- | --- | ---: | ---: |
| Isoline | 32 × 60 vertex words + 120 per-patch words | 83,960 | 82,832 |
| Triangle | 32 × 60 vertex words + 120 per-patch words | 127,950 | 127,950 |
| Quad | 32 × 60 vertex words + 120 per-patch words | 651,686 | 651,516 |
| Quad | 32 × 64 vertex words | 576,070 | 575,594 |

The low/high selector pairs exercise vertices 0/31, components 0/63 across the
tested layouts, and per-patch words 0/119 in each of the three domains. Both
recipes read tessellation levels 0 and 5. The 2040-word recipe took 136.49 seconds
and the 2048-word recipe took 102.13 seconds of host time, including original
producer compilation and protected submission. Peak charged memory was about
578 MiB and 541 MiB, respectively.

The `--full-patch-mutation` recipe adds a second original TES source at the
same 32×64/2048-word endpoint. Both records select vertex31/component3 and
patch column2, while only the second source XORs `0x5a5a5a5a` into `shade.z`.
The independent oracle requires different TES executable hashes and exact
original/mutated RGBA32UI images. On a fresh compact model the pair passed in
66.44 seconds at 281 MiB peak charged memory; service cycles were 576,070 and
581,952. The original full-capacity pair and three-domain endpoint recipe also
passed on that model in 72.12 and 85.42 seconds. The assertion-enabled model
used FlashSim `e8039c6768`, split64 generation and a two-job `-O2` executor.

The complete four-engine factory also passed all three recipes. The 2040-word
three-domain pair set completed in 161.23 seconds at 728 MiB peak charged memory,
the 2048-word original pair in 128.98 seconds at 691 MiB, and the source-mutation
pair in 128.56 seconds at 694 MiB. Their service cycles were:

| Recipe | Record cycles |
| --- | --- |
| `--patch-endpoints` | 75,396; 73,876; 111,276; 111,276; 624,914; 624,812 |
| `--full-patch-endpoints` | 549,474; 548,856 |
| `--full-patch-mutation` | 549,474; 555,214 |

The assertion-enabled model used FlashSim `38e050ebe2`, split128 generation and
a two-job `-O1` shared-model executor. Model generation took 4,178.45 seconds
at 15.56 GiB peak charged memory; verified resharding and the executor build
also passed.

The joint BUILD had used the read-only GUR3 snapshot bounds as the GNT interval
for excluding writable shader scratch. The uniform loader rejected the root
before reading it. BUILD now publishes the stage roots with empty scratch
intervals for protected TCS and TES. The ASan/UBSan joint BUILD test checks
both intervals and the original read-only Sv32 graph. Sixteen semantic
negative controls passed.

Prepare the routine 4×4 protected model with FIRTool 1.158 and FlashSim
`bfe7f2c1d8`. The measured build used the CIRCT overlay with two CIRCT
threads, `FLASHSIM_CIRCT_LARGEST_FIRST=1`,
`FLASHSIM_MODULE_JOBS=2`, `FLASHSIM_PREFLATTEN_WIRES=1` and
`FLASHSIM_GC_POLICY=defer`. Keep assertions enabled and use a file with a
`__main__` guard when invoking `compile_file` with multiple module workers.
The Darwin executor used two build jobs, `--shard-opt=-O0`, `--shared-model`
and the classic linker. [4×4 model preparation](PROTECTED_TESSELLATION_JOINT_BUILD.md#protected-drm-submission)
[CIRCT overlay setup](OWNER_FULL_FACTORY_REPRODUCTION.md#flashsim-compiler-prerequisite)

```sh
python3.13 -B scripts/test_protected_tessellation_joint.py --sanitize --negative-controls
python3.13 -B scripts/test_native_joint_live_oracle.py
for recipe in --patch-endpoints --full-patch-endpoints --full-patch-mutation; do
  python3.13 -B scripts/run_owner_bounded.py --memory-mib 4096 --timeout-seconds 7200 -- \
    python3.13 -B scripts/qualify_native_joint_live.py "$recipe" --timeout 900 \
    --dut-dir "$OUT/resharded" --executor-build "$OUT/executor" || exit
done
```

The original ten-record 4×4 regression also passed on this model. Full-capacity
endpoint and source-mutation recipes now pass on both the compact host and the
complete four-engine factory. Production LLVM integration, complete P39/P40
acceptance and the two-CU VGA60 product qualification remain pending.
