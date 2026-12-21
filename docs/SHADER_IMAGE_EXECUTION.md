# Vector shader image execution

`ShaderImageExecuteUnit` consumes captured vector instructions and uses the
[GPU image descriptor access path](SHADER_IMAGE_DESCRIPTORS.md) for typed loads
and stores. Operand tuples and load snapshots reside on chip, independently
for each warp and lane. No intermediate operand or result packet is written to
GPU memory.

`GpuComputeUnit(imageAvailable=true)` connects these operations to instruction
decode, vector issue, register writeback and trap retirement. Image permission
is independent of sampler permission and is captured with the accepted kernel.
The default CU and native MMIO host profiles keep this option disabled. The
opt-in shared system and [native AXI command transport](SHADER_IMAGE_COMMANDS.md)
carry image context through compute admission. Linux/API submission and compiler
lowering remain required before advertising an API image capability. Cross-client
coherence, barriers, full capacity and physical qualification remain H7 work.

For serviced load/store lanes, the fault mask identifies the failing lane.
Translation failures retain their page-fault cause through the CU; physical
memory and PTE-read failures remain access faults. A local four-lane Sv32 CU
case passed with a denied store, an unmapped load, a physical store error,
held traps and later reuse. Six image execution tests and the atomic-vector
service regression also passed locally. This does not qualify every image
fault combination or cross-domain ordering.

```sh
sbt -J-Xmx4G -J-XX:ActiveProcessorCount=2 -Dopengpu.simJobs=1 \
  -Dopengpu.productQualification=0 -Dopengpu.simHierarchy=GpuComputeUnit \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.core.GpuComputeUnitImageSpec -- -z "Sv32=true"' \
  'testOnly opengpu.graphics.ShaderImageExecuteUnitSpec' \
  'testOnly opengpu.graphics.ShaderImageAtomicVectorServiceSpec'
```

## Instruction contract

All operations use CUSTOM-1 (`0x2b`), with the function in bits 31:26. The caller
supplies the execution mask after active-lane, vector-length and predicate
filtering. Stores additionally intersect a trusted invocation side-effect mask,
excluding helper lanes. Loads and operand capture may execute for helpers.

| Function | Operation | Operands and result |
|---|---|---|
| 8 | Set parameter pair | Bits 14:12 select pair 0–3; `vd=0`. Capture `vs1` and `vs2` for participating lanes. A successful instruction acknowledges through scalar x0 without modifying v0. |
| 9 | Load image texel | Bits 14:12 are zero. `vs1=x`, `vs2=y`; return component R in `vd` and retain the complete RGBA result privately. |
| 10 | Store image texel | Bits 14:12 and `vd` are zero. `vs1=x`, `vs2=y`; write the captured RGBA tuple, then acknowledge through x0 after memory drain. |
| 11 | Read loaded component | Bits 14:12 select G/B/A as 1/2/3; both source-register fields are zero. Write the selected private component to `vd` without accessing memory. |

| Parameter pair | First word | Second word |
|---|---|---|
| 0 | Full 32-bit image-unit index | Control word |
| 1 | Full 32-bit z coordinate | Reserved, must be zero |
| 2 | Raw R word | Raw G word |
| 3 | Raw B word | Raw A word |

Control bits 2:0 contain the shader target, bits 4:3 the component type,
bit 5 indicates a format qualifier, and bits 13:6 contain the image format ID.
Bits 31:14 must be zero; the complete eight-bit format field is checked before
narrowing to the internal format width. Coordinates retain their signed
32-bit bit patterns through the checked address path.

Pair 0 starts a new tuple for its participating lanes and invalidates their
previous load snapshots. Loads require pairs 0 and 1; stores require all four
pairs. Every participating tuple is checked before the first access is offered.
Excluded store lanes require no tuple and issue no descriptor or texel request.
Inactive destination lanes retain their previous vector-register values.

One load instruction obtains all four components per participating lane.
Component reads observe that snapshot even if backing memory subsequently
changes. A failed or canceled load invalidates its participating snapshots and
suppresses the entire vector writeback. Results from other lanes and warps
remain independent. Subsequent component reads require a valid result for every
participating lane.

## Task ownership and retirement

The parent supplies a trusted `TextureImageLevelTable` and permission flag.
The table is captured at instruction admission. Every task launch must assert
`clearParameters` while the unit is idle, including launches that reuse an
identity; this clears tuples, snapshots and descriptor-cache validity. Descriptor
rebinding or VM identity reuse requires descriptor invalidation. These inputs
do not replace the parent's publication, VM or coherence lease.

The CU service captures the trusted image table and vector SATP on kernel
acceptance. Its image translator retains that root while later launch inputs
change. Each kernel starts with an invalidated descriptor cache and image TLB.
Every actual warp launch also clears that hardware slot's tuples and result
snapshots, including later workgroups within the same kernel. A new warp may
launch while another warp owns an image instruction, but it cannot replace
that instruction's slot.

With images enabled, the external CU memory port has eight transaction IDs:
0–3 retain ordinary CU traffic, 4/5 carry image descriptor/data traffic and 6
carries image page walks. A registered offer queue preserves physical requests
under backpressure. Descriptor and texel traffic use the captured Sv32 root and
remain uncached. Translation and physical-access failures retain the original
virtual address and use the image operation's load/store access-fault class.
The parent retains its descriptor publication and VM/coherence lease while
`imageLease` is asserted, through successful or failed kernel completion and
completion backpressure. Uncached transport alone does not establish visibility
against concurrent cached, texture or attachment clients.

An offered child request remains stable until accepted. Cancellation then drains
the child and any memory acknowledgement before producing one failed instruction
result. Wrong reply IDs cannot retire an owner; an actual descriptor or data
fault takes priority over cancellation. A completed, backpressured commit remains
immutable. No later lane begins after a fault or cancellation.

Stores are acknowledged operations, not rollback transactions: a fault on a
later lane does not undo earlier acknowledged stores. The parent must retain
memory ownership through failed retirement as well as successful retirement.

The CU forwards image fault metadata with its selected vector commit. A failed
store or parameter instruction does not release an unreserved v0 destination;
a failed load/component read releases its actual reserved destination, including
v0 when explicitly named. The fault address is preserved through the registered
trap path.

The focused validation command is:

```sh
sbt -J-Xmx2G -Dopengpu.simJobs=1 \
  'testOnly opengpu.graphics.ShaderImageExecuteUnitSpec'
sbt -J-Xmx4G -Dopengpu.simJobs=1 \
  'testOnly opengpu.core.frontend.decode.ImageExecutionAvailabilityDecodeSpec opengpu.core.GpuComputeUnitImageSpec'
sbt -J-Xmx4G -Dopengpu.simJobs=1 \
  'testOnly opengpu.core.frontend.decode.TextureExecutionAvailabilityDecodeSpec opengpu.core.frontend.decode.UniformExecutionAvailabilityDecodeSpec opengpu.core.frontend.decode.ExtensionDecoderSpec'
```

The fixture uses four lanes and two warps, real descriptor and typed-memory
accesses, four image units, split-line texels and no rendered frame. Its five
cases cover masked snapshots and warp isolation, store byte guards and helper
suppression, invalid tuples and task reset, held offers/acknowledgements and
fault priority, and 120 cancellation cuts. All five cases pass with no failed,
skipped or pending tests.

The decoder checks both hardware availability profiles, task permissions and
reserved encodings with sampling disabled. The CU fixtures execute actual
instructions on two four-lane warps in Bare/Sv32, with helper-store suppression,
delayed write acknowledgement, descriptor/root input changes after admission,
held faults/completions, same-identity rebinding and fresh task recovery. A
two-workgroup fixture skips tuple setup in the second group and requires a
fault before it can use the preceding group's state. All 28 checks pass: five
adapter cases, two image decoder cases, three actual CU cases and eighteen
texture/uniform/extension decoder regressions. No cases were skipped or pending.
The same 28 checks also pass with CI's
`-Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine`
mode. The image service receives kernel completion through an explicit input
and retains the ownership assertion locally, so verification does not reference
non-port signals across a Verilator hierarchical block.
Full host integration and physical qualification remain required.

## Queued compute command context

`GpuSystem(imageAvailable=true)` carries each command's `ShaderImageTask` through
the command queue, descriptor holds, grid expansion and physical CU selection.
It requires at least eight memory transaction IDs per CU. Both the direct
command processor and unified router capture the context on command acceptance;
GPU-memory indirect dispatch changes the launch dimensions while preserving that
context. Every child workgroup receives its parent's publication on the same
edge as the selected CU's kernel acceptance.

The system's `imageLease` retains enabled image publications and their VM
ownership from command acceptance through public completion consumption,
including locally rejected commands and held completions. Software must keep
those resources immutable while leased. Default graphics launches disable images;
the opt-in fragment publication path is described below. Command-path reset
retains the existing requirement to drain in-flight work before clearing IDs.

Validation passes 31 distinct checks with no failures, skips or pending cases.
The command/grid fixture checks twelve workgroups across three queued contexts,
changed input pins, backpressure, reordered child completion, held public
completion, ID reuse and path reset. The actual two-CU system fixture executes
direct and GPU-memory indirect image kernels with independent descriptor tables.
Six workgroups each write all four image units, producing 120 acknowledged
split-line store requests and eight exact 4 KiB guarded images. This compact
fixture uses four lanes and two warps per CU; full-profile resource coexistence
remains open. Contradictory submitted indirect dimensions must be replaced by
one actual GPU argument read. The remaining checks cover the existing command,
grid, shared-CU, payload and indirect-router behavior. The amended system case
replaces its earlier direct-only case in this count.

```sh
sbt -J-Xmx3G -Dopengpu.simJobs=1 -Dopengpu.productQualification=0 \
  -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.dispatch.GpuImageCommandContextSpec opengpu.system.GpuSystemImageSpec opengpu.dispatch.GpuCommandProcessorSpec opengpu.dispatch.ComputeGridDistributorSpec opengpu.dispatch.SharedCuKernelDispatcherSpec opengpu.dispatch.SharedCuGridPayloadDispatcherSpec opengpu.command.GpuCommandRouterSpec opengpu.command.GpuCommandRouterIndirectSpec'
```

These bounded checks render no frame. Linux/API/compiler submission,
general graphics image admission, image atomics, cross-domain visibility and barriers,
full resource limits and physical qualification remain required for H7 closure.
## Captured image stage

The image task carries a trusted shader stage alongside its table. The CU
captures both at task admission, and image instructions capture the stage for
binding permission checks. Compute MMIO submissions and the shared dispatcher
force the compute stage, including for direct compute callers. Default graphics
launches disable image access; opt-in graphics publication and stage ownership
are described below.

Ten bounded execution, queue and MMIO tests pass, including a changed stage
after instruction acceptance, denied and invalid stages, and later reuse. A
local actual-CU nontranslated compute case also passes with task inputs changed
after admission, delayed acknowledgements, fault handling and reuse. Reproduce:

```sh
sbt -J-Xmx4G -Dopengpu.simJobs=1 -Dopengpu.productQualification=0 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.ShaderImageExecuteUnitSpec opengpu.dispatch.GpuImageCommandContextSpec opengpu.graphics.GpuCommandMmioImageSpec' \
  'testOnly opengpu.core.GpuComputeUnitImageSpec -- -z "Sv32=false"'
```

This stage transport does not enable graphics image execution or establish API
conformance, image atomics, cross-domain barriers or H7 completion.

An opt-in shared shader-router sideband captures an image task at each client
launch and retains its table, identity, permission and stage through queued or
stalled pool launches. Nine bounded router tests pass, including concurrent
clients with equal local tags, changed inputs after acceptance, reordered
completions and slot reuse:

```sh
sbt -J-Xmx3G -Dopengpu.simJobs=1 \
  'testOnly opengpu.graphics.SharedShaderTaskRouterSpec opengpu.graphics.GeometryFragmentShaderRouterSpec opengpu.graphics.GeometryFragmentTessellationRouterSpec'
```

The opt-in geometry/fragment router carries independent image tasks alongside
its existing geometry, tessellation and payload ownership; both composition
tests pass, including held launches and changed inputs after acceptance.
The opt-in graphics and native host connections are described below; general
descriptor publication, lifetime and cross-domain ordering remain required.

An opt-in `GpuSystem` graphics image handoff passes the accepted task to the
shared CU dispatcher; the default configuration continues to disable graphics
image access. In the opt-in profile, the image lease conservatively covers every
accepted graphics task until its completion is consumed, including tasks that
do not enable images. A local one-CU test executes real image stores using a
fragment-only binding, changes the live task after launch, holds completion,
and checks every image and guard byte after delayed acknowledgements. A later
vertex-stage task against that binding faults without modifying image data.
Both the successful and faulted tasks retain the image lease through retirement:

```sh
sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 -Dopengpu.simHierarchy=GpuComputeUnit \
  -Dopengpu.simReleaseHeap=1 -Dopengpu.simSeparateBuild=1 \
  -Dopengpu.productQualification=0 'set Test / parallelExecution := false' \
  'testOnly opengpu.system.GpuSystemGraphicsImageSpec'
```

The one-CU router-to-system composition also passes with a queued launch held
before CU admission while its source inputs change, followed by the same
permitted and denied stage cases. The system image lease begins at CU-system
admission, so the upstream graphics owner must retain its publication while a
launch is queued in a router. The composed test checks that the router's
undrained state keeps the system VM-idle boundary closed during that interval.
Run the local composition with the same options
and `testOnly opengpu.system.GpuSystemGraphicsImageRoutedSpec`.

The opt-in shared `KernelShaderStage` can forward a validated image publication
with its launch. Its graphics stage is fixed at elaboration, overriding the
incoming task stage. The producer must hold the publication and launch stable
until the router accepts them, and retain their backing storage until the task
drains. The opt-in fragment path described below enables this handoff.
The bounded adapter handoff is covered by
`sbt 'testOnly opengpu.graphics.KernelShaderStageImageRoutingSpec'`.

The standalone fragment image publication reader accepts a disabled version-0
root or a 64-byte aligned version-1 GIR1 root. GIR1 uses the native typed
header, then identity at words 3–5, fragment stage at 6, image-table version
at 7, base at 8 and exclusive 33-bit limit at 9–10; all other words are zero.
It checks the complete record, identity, stage and aligned 256-byte table
envelope before producing an enabled task. Memory faults and cancellation
drain the outstanding read before the held result. The caller must retain and
validate the root, table, backing allocations and VM, including physical alias
provenance. The opt-in composed fragment-state reader described below connects
this reader to native fragment admission.

```sh
sbt 'testOnly opengpu.graphics.ShaderImagePublicationReaderSpec'
```

Opt-in vertex and fragment draw stages capture the supplied publication on
draw acceptance and retain it for every batch. An enabled publication must
match the draw identity; it cannot be combined with vertex-output reuse or
the fragment early-depth side-effect-free promise. The caller still validates
and pins the publication and backing storage through draw drain. Opt-in native
fragment admission connects this publication as described below. Capture,
rejection and enabled-stage elaboration are covered by
`sbt 'testOnly opengpu.graphics.GraphicsImageDrawCaptureSpec'`.

The opt-in `VertexFragmentPipeline` snapshots the fragment publication with
the outer draw, checks identity and the early-depth promise before starting
either child, and forwards the task through its shared-CU router. Its vertex
client remains image-disabled. The opt-in native renderer and host can supply
this publication as described below. Run the bounded 8x8 admission regression locally:

```sh
sbt -J-Xmx3G -J-XX:ActiveProcessorCount=2 -Dopengpu.simJobs=1 \
  'testOnly opengpu.graphics.VertexFragmentImageAdmissionSpec'
```

The composed fragment-state reader obtains the image-root version and address
from GFS1 words 13 and 14, which were previously reserved zero. Legacy readers
reject a nonzero image reference; only the opt-in composed reader accepts it.
It publishes neither state nor task until both have passed, and rejects the
early-depth side-effect-free promise when images are enabled. State-cache hits
still fetch and validate the image root. Cancellation drains the active reader
before returning a held error. Opt-in native fragment submission enables this
extension. The caller remains responsible for physical alias checks and
retaining both publications and their VM through draw drain.

```sh
sbt 'testOnly opengpu.graphics.TypedFragmentImageStateReaderSpec'
sbt 'runMain opengpu.elaboration.EmitTypedFragmentStateAbi --check' \
  'runMain opengpu.elaboration.EmitShaderImagePublicationAbi --check'
cc -std=c11 -Wall -Wextra -Werror driver/tests/opengpu_fragment_image_publication_abi_test.c \
  -o .artifacts/fragment-image-publication-abi-test
.artifacts/fragment-image-publication-abi-test
```

The opt-in tile renderer also snapshots the fragment publication with its
accepted draw and rejects a mismatched identity or early-depth promise before
offering the draw to its shader pipeline. The enclosing tile-image owner
forwards the publication in the same draw handshake. The caller must validate
physical aliases with attachments and keep the publication and backing memory
pinned through draw drain; the default native host leaves this path disabled.
Prepared and vertex tile/image configurations are elaborated locally by
`sbt 'testOnly opengpu.graphics.TypedTileFragmentImageElaborationSpec'`.

The opt-in typed replay owner retains the validated image task alongside its
fragment state and forwards both on the same tile draw. Its state-read line
counter excludes the additional image-root read. Default replay and host
profiles keep this option disabled; enabling it requires the publication lifetime
and physical alias guarantees above. The native binned memory owner can opt in
to carry the image sideband to its shared-CU port. The internal native host can
opt in with `nativeFragmentImages` when image execution and native binned
rendering are enabled; tessellation is excluded. This host option does not
establish physical alias or publication-lifetime guarantees and remains off in
product defaults. The submitter must establish both guarantees through drain.
Check the host guards and elaboration with
`sbt 'testOnly opengpu.system.TessellationNativeHostElaborationSpec -- -z "opt-in native fragment image host"'`.
The local native-host case executes an RGBA32UI fragment image store and
checks the written bytes and framebuffer with a 17x9 frame. A second draw
rejects a mismatched root identity before it can modify a valid image target.
A faulted root read leaves its target unchanged, and a later healthy draw
stores successfully and matches the framebuffer. Run it with
`sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 -Dopengpu.simJobs=1 'testOnly opengpu.graphics.NativeBinnedGraphicsHostAxiSpec -- -z "execute a fragment image store through the native host"'`.
A second local 17x9 native-host case reads RGBA32UI image values into fragment
outputs and checks both descriptor-backed reads and the exact framebuffer:
`sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 -Dopengpu.simJobs=1 'testOnly opengpu.graphics.NativeBinnedGraphicsHostAxiSpec -- -z "load fragment image values into native host framebuffer output"'`.
A companion local case stores an RGBA32UI texel and immediately reloads it in
the same fragment shader, checking the written image and exact framebuffer:
`sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 -Dopengpu.simJobs=1 'testOnly opengpu.graphics.NativeBinnedGraphicsHostAxiSpec -- -z "preserve fragment image store-to-load order through native host"'`.
Physical alias provenance and broader image-operation coverage remain open.
Check one- and two-engine native
owner elaboration with `sbt 'testOnly opengpu.graphics.TypedBinnedFragmentImageElaborationSpec -- -z "native binned owner"'`. The local 4x4 replay qualification and
RTL lowering use `sbt 'testOnly opengpu.graphics.TypedReplayFragmentImageElaborationSpec'`.
It checks rejection before launch and an accepted state/root pair at a held
shared-CU offer; it does not execute an image instruction in that replay test.

The opt-in binned image owner forwards each replay engine's captured image task
through the shared router, while its vertex/bin client remains image-disabled.
The one- and two-engine configurations are elaborated locally by
`sbt 'testOnly opengpu.graphics.TypedBinnedFragmentImageElaborationSpec'`.
`sbt 'testOnly opengpu.graphics.BinnedImageRoutingSpec'` checks independent
tile tasks and an image-disabled vertex task through held shared-CU offers.
This internal option remains disabled in native host submission; the enclosing
owner must still pin resources and prove physical alias safety.

The test does not provide graphics descriptor admission, host publication,
cross-domain barriers or API conformance. The full-system case remains local;
bounded shader, dispatcher and router cases provide routine CI feedback.

## Fragment buffer tasks

With `fragmentBuffersAvailable`, the shared fragment launch carries a storage
table and an atomic counter table. Both are optional. The configuration
requires the trusted graphics stage tag and both CU services. The draw owner
checks the enabled tables against the draw identity and rejects unsupported
versions, invalid aligned ranges and the early-depth side-effect-free promise.
The selected tables stay with the draw across batches. Vertex launches clear
both grants. The router snapshots each pair in its own slot, including while
the CU is blocked. The system checks the fragment stage and agreement between
all enabled table identities, including an enabled image table. It keeps the
storage and counter leases asserted while graphics work is queued or waiting
for completion consumption. The upstream owner must still validate and pin
the tables, backing allocations and address space through drain.

Two clients with the same local tag and different generations ran concurrently
on two CUs. Changing inputs after admission did not change the accepted
tables. Four lanes per task stored and read back 3, added 12 in total to a
different storage word and incremented the fourth counter by 4. The test checks
returned old values, every surrounding guard byte, write replies delayed by
17 clocks and stalled retirement. Vertex and compute tags, mismatched owners,
a stale descriptor, an inconsistent image and a disabled grant all trapped
without a write. A subsequent counter task succeeded. Helper lanes read
storage but only real lanes updated memory. An all-helper group issued no writes.

With version 2 tables, four lanes issued an out-of-range store, load,
atomic add and counter increment. All returned values were zero, both
guard regions were unchanged and the memory interface saw no request
to either data region. A concurrent strict task completed the same
operations with valid offsets, including the last storage word and
last counter. The short views trapped in strict mode. A stale generation
also trapped in bounded mode before a successful retry.

The option defaults off. These checks cover the supplied tasks and tile draw
admission. The [native host](#native-fragment-buffer-submission) also checks
the published tables before launch. The [Linux snapshot builder](#private-linux-fragment-buffer-snapshots)
sets up the private tables. Public fragment limits remain unchanged.

```sh
sbt -J-Xmx7G -J-Xss6M -Dopengpu.productQualification=0 -Dopengpu.simJobs=4 \
  -Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simLowMem=1 \
  -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.system.GpuSystemFragmentBuffersSpec opengpu.graphics.KernelShaderStageImageRoutingSpec opengpu.graphics.SharedShaderTaskRouterSmallSpec opengpu.system.GpuSystemGraphicsImageSpec opengpu.system.GpuSystemGraphicsImageRoutedSpec' \
  'testOnly opengpu.graphics.EarlyDepthFragmentShaderStageSpec opengpu.graphics.GraphicsImageDrawCaptureSpec opengpu.graphics.VertexFragmentImageAdmissionSpec opengpu.graphics.TypedTileFragmentImageElaborationSpec' \
  'testOnly opengpu.system.GpuSystemStorageSpec opengpu.system.GpuSystemAtomicCounterSpec opengpu.system.GpuSystemStorageAtomicSpec'
```

## GIR2 fragment publication

With `fragmentBuffersAvailable`, GFS1 words 13 and 14 select a version 2
publication and its 64-byte aligned address. The 64-byte GIR2 root has magic
`0x47495202` and version 2. Words 3–6 retain the GIR1 identity and fragment
stage. The reference and root versions must match. GIR1 still requires all of
words 11–15 to be zero, and a reader with the option disabled rejects a GIR2
reference before fetching the root.

| Words | Meaning |
| --- | --- |
| 7–10 | Optional image table with the GIR1 version, base and exclusive limit. All zeros disable it. |
| 11–12 | Storage table version and base for four 64-byte GSB1 slots. |
| 13–14 | Counter table version and base for one 64-byte GSB1 slot. |
| 15 | Reserved zero. |

At least one buffer table must be present. Version 0 requires a zero base,
version 1 selects strict access and version 2 selects bounded shader offsets.
The independent table versions never relax descriptor or address checks.
The reader computes the exclusive limits in 33 bits, requires aligned,
disjoint root and table intervals and checks the identity and stage before
publishing any task. The state reader checks the state arena, every active
scratch view and the early-depth promise. It re-reads the root on cache hits.
The replay owner retains all grants alongside the selected primitive state.
The C encoder leaves its destination unchanged on failure.

All 38 cases in the four suites below passed. They cover exact 4 GiB ends,
wrap, overlap, canonical encoding, versions, stage and generation mismatch,
cache hits, read failures, cancellation, drain and reuse. A 4×4 replay rejected
a stale root before render and held a valid image and both buffer tables
unchanged at a stalled CU offer even after the backing root changed. The
Linux C fixture passed ASan and UBSan. These checks end at the launch
interface. The publisher still owns descriptor contents, allocation
provenance, physical alias checks and VM retention through completion.
Public context versions and resource limits are unchanged.

```sh
sbt -J-Xmx6G -J-Xss6M -Dopengpu.productQualification=0 -Dopengpu.simJobs=3 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 \
  -Dopengpu.simReleaseHeap=1 'set Test / parallelExecution := false' \
  'runMain opengpu.elaboration.EmitTypedFragmentStateAbi --check' \
  'runMain opengpu.elaboration.EmitShaderImagePublicationAbi --check' \
  'runMain opengpu.elaboration.EmitShaderImagePublicationAbi --fragment-buffers --check' \
  'testOnly opengpu.graphics.ShaderImagePublicationReaderSpec opengpu.graphics.TypedFragmentImageStateReaderSpec opengpu.graphics.TypedFragmentStateReaderSpec opengpu.graphics.TypedReplayFragmentImageElaborationSpec'
docker run --rm --network none -v "$PWD/driver:/src/driver:ro" -w /src \
  gpu-gtk-ci-check-full sh -ec 'cc -std=c11 -Wall -Wextra -Werror -pedantic \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  driver/tests/opengpu_fragment_image_publication_abi_test.c -o /tmp/gir-test && /tmp/gir-test'
```

## Private Linux fragment buffer snapshots

The kernel job builder accepts an optional array of typed views indexed by
GFS state. Each active state has up to four storage views and a single view
of up to eight adjacent counters. The caller must retain the original GEMs,
wait for producers and keep these references through drain. Raw GFS root
addresses, injected versions, grants on unused states and early-depth
promises on active states are rejected. Draws referencing the same state
share one publication.

The builder constructs a private, read-only GIR2 root and GSB1 tables.
Descriptor views retain exact byte limits inside 64-byte allocation bounds,
including when a counter view crosses a page boundary. Only the required
pages of each original allocation are mapped, with execute disabled
and write permission derived from the view.
The storage base is 256-byte aligned and the counter base is word aligned.
Table version 1 is strict. A private bounds request selects version 2 for
the active tables. Neither choice relaxes physical ownership checks.
Writable lines are exclusive across states, programs, inputs, attachment
planes, scratch, textures, feedback and completion. Immutable reads may
share storage.

The validator derives access from the selected state. Atomic storage
operations require at least one slot that is both readable and writable.
Dynamic slot, offset and permission checks remain with the execution
service. Vertex programs and earlier validation entry points receive no
fragment grants.

The ten fragment ABI versions passed 20,480 combinations of access masks
and operation classes. Ordinary and layered Linux fixtures walked the
published Sv32 mappings, verified the exact copied instructions, sparse
and full tables, a cross-page counter view and both table versions. They
rejected physical aliases through distinct handles, invalid masks and
ranges, stale state references, unauthorized operations and lookup errors.
These CPU tests use modeled kernel primitives. The [DRM submission checks](NATIVE_DESCRIPTOR_PREFLIGHT.md#native-fragment-buffer-submission)
cover GEM references, dependencies and retirement.

```sh
set -e
export OPENGPU_TEST_SANITIZERS=1 UBSAN_OPTIONS=halt_on_error=1
out=$(mktemp -d)
cc -std=c11 -O1 -Wall -Wextra -Werror -Idriver -fsanitize=address,undefined \
  -fno-omit-frame-pointer driver/tests/opengpu_shader_validator_test.c -o "$out/check"
"$out/check"
rm -f "$out/check"
rmdir "$out"
python3 -B scripts/test_native_program_snapshot.py
python3 -B scripts/test_native_job_snapshot.py
python3 -B scripts/test_native_layered_snapshot.py
python3 -B scripts/test_native_submit.py
python3 -B scripts/test_protected_tessellation_submit.py
python3 -B scripts/test_native_sample_graphics.py
```

Run `python3 -B scripts/test_native_layered_submit.py` on macOS with
Clang or Linux with a compiler supporting both native and `-m32` layouts.

## Linked fragment buffer programs

The private `opengpu_native_fragment_uniform_compile_buffers` entry accepts
ordinary fragment ABI versions 4, 6 and 8. It returns the statically used
native storage slots for reads, writes and atomics, and the counter indices
read and updated. The program's linked storage block bindings map the slots
to application views. These masks never authorize a memory access.

The supported straight-line subset includes word and vector loads and
stores, ten integer word atomics, and direct counter reads, increments
and decrements. Component addressing prevents wraparound into a valid
view. Counter decrement converts the hardware result to TGSI's old
value. Discard, indirect resource selection, texture combinations and
unsupported memory qualifiers are rejected. Legacy entry points do not
enable buffer operations.

The Linux Mesa tests checked 12 programs on each ABI with and without
resource grants. They also checked malformed packets, counter indices,
undeclared slots and untouched outputs on failure. A linked ESSL 3.10
fragment shader read storage binding 3, added the value atomically to
binding 1 and used counter 3 to select a distinct output word per lane.
Mesa assigned slots 0 and 1 to those bindings. The two-CU test executed
the complete 68-word ABI4 program with four invocations per CU at a
physical capacity of 128 threads per CU. Each task had its own tables
and original data. The test checked the sums, all old values, counter
indices, indexed stores, color and control arrays and guard bytes.
A wrong binding identity trapped before any write. With a bounded 12-byte
output view, the same program added 7 four times, taking the sum from
1000 to 1028, and incremented the counter four times. Only the old-value
stores at indices 0 and 1 changed memory. The next 52 bytes were unchanged.
All four invocations exported the expected colors and control words.

These checks cover a compiler-only Mesa profile and routed RTL tasks.
They do not submit the linked shader through a public graphics context.
The [public draw](#public-gles-fragment-buffers) checks the default context separately.

Use the Mesa environment in [local qualification](LOCAL_QUALIFICATION_ENVIRONMENT.md).
Run the first commands in Linux with the output directory shared with
the RTL checkout. The optional property supplies the unmodified program.

```sh
out="$PWD/.artifacts/linked-fs"
python3 -B scripts/test_gallium_graphics_uniforms.py --sanitize \
  --native-kernel-root "$PWD" --build "$out"
python3 -B scripts/test_gallium_compute_atomics.py --sanitize --build "$out-compute"
python3 -B scripts/test_prepare_owner_executor.py
```

```sh
sbt -J-Xmx7G -J-Xss6M -Dopengpu.simJobs=4 -Dopengpu.simLowMem=1 \
  -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
  -Dopengpu.linkedFragmentBufferWords="$PWD/.artifacts/linked-fs/glsl/buffers.words" \
  'testOnly opengpu.system.GpuSystemFragmentBuffersSpec'
sbt 'testOnly opengpu.system.GpuSystemFragmentBuffersSpec'
```

## Gallium fragment buffer submission

The private `opengpu_native_graphics_program_create_buffers` entry compiles
an ordinary ABI4 fragment shader. Each source capture reads the current
Gallium fragment storage slots and the context-wide hardware counter
binding. The snapshot names only the slots used by the shader. Compute
storage has separate bindings. The driver retains incoming resources
before dropping any outgoing references, and a failed update invalidates
the affected slots until rebound.

Pass one captured `fragment_buffers` record per state in GFS order to
`opengpu_native_graphics_submit`. Keep the referenced bindings and program
alive through submission. This selects version 5. Compilation, capture
and submission each require the native fragment buffer query to return
exactly one. Without a buffer record array, ordinary submission stays
on version 1 and rejects an explicit fragment bounds flag.

The private `opengpu_pipe_set_fragment_buffer_bounds` control applies
to subsequent buffer submissions on the same pipe. The default is strict.
A single submission can also request bounded access using
`fragment_buffer_bounds`. Neither selection changes compute, uniform
block or unrelated draw behavior. Tests covered context isolation, loss
of support, retry, disabling the policy after submission and checking the
queued job's original policy.

For a short counter range, enable the context control before collecting
the program sources. The one-shot flag applies at submission, after
source collection. A shader referencing word three was rejected with
a 12-byte view in strict mode. With the context control enabled, the
same binding produced a version 2 table with an exact 12-byte extent.
Restoring strict mode and rebinding the full 32 bytes left the queued
descriptor unchanged. Bounded mode still rejected unbound or misaligned
ranges. This CPU test checks the submission and descriptor. The
[RTL task checks](#fragment-buffer-tasks) cover the accesses separately.

The [linked shader](#linked-fragment-buffer-programs) passed the real
Linux submit handler with strict and bounded tables on a 4×4 frame.
The test followed Sv32 mappings to the original input, output and
cross-page counter, compared the private RX words with all 68 compiler
words and checked permissions and exact view sizes. After closing the
handles and destroying the context, the queued job retained the original
resources until retirement. A second context, compute rebinding, an
unaligned offset, an oversized range, a short counter view, missing write
permission and loss of support were checked separately.

For layered draws, use `opengpu_native_sample_program_create_buffers` and
pass the per-state views to `opengpu_native_sample_graphics_submit`.
Version 6 requires both the layered capability and the native query.
It excludes texture tables and transform feedback. The fragment access
masks stay with the compiled variant, while each capture reads the current
bindings. In both sampled profiles a 4×4 RGBA32UI frame at 4× MSAA switched
from pixel ABI4 to sample ABI6 and back to ABI4. The test checked the
private code, the original view bytes and permissions, strict and bounded
tables, and that reusing the pixel program captured the replacement buffer.
The CPU fixture enables the optional capability in a separate context.

The Gallium `draw_vbo` preflight passes linked NIR through the normal
vertex and fragment state callbacks. The fragment shader declares storage
or counter use, so the driver selects the checked compiler and version 6.
Two indexed draws on a 4×4 surface kept the same program, replaced the read
buffer and passed the original storage and counter windows to Linux.
The first used strict access and the second selected bounded access. A
following draw using extended multiplication took version 2 with the old
buffers still bound. This check uses a standalone compiler with private
limits, a synthetic discovery bit and modeled retirement. It leaves public
GLES limits and device readback untested. With the feature both present
and absent, the original 1×, 2× and 4× draws and 2× and 4× resolves passed
with leak detection enabled.

Linux OS primitives and the hardware kick are modeled. RTL execution of
the same shader ran separately. The [public draw](#public-gles-fragment-buffers) uses a separate
opt-in owner. Neither test enables robust contexts. Reproduce the private
checks in the Linux Mesa environment with the following commands.

```sh
python3 -B scripts/test_gallium_graphics_uniforms.py --sanitize \
  --native-kernel-root "$PWD" --build "$PWD/.artifacts/fs-submit"
for sample in SAMPLE_WORDS SAMPLE_INTERPOLATION_WORDS; do
  profile="$PWD/.artifacts/$sample.ognp"
  PYTHONPATH=scripts python3 -B - "$sample" "$profile" <<'PY'
import sys
from pathlib import Path
import owner_resource_contract as records
from test_gallium_sample_graphics_bridge import profile
Path(sys.argv[2]).write_bytes(profile(getattr(records, sys.argv[1])))
PY
  python3 -B scripts/test_gallium_sample_graphics_uniforms.py --sanitize \
    --native-kernel-root "$PWD" --build "$PWD/.artifacts/fs-$sample" \
    --cpu-capture-only --profile-wire "$profile"
done
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize \
  --build "$PWD/.artifacts/fs-pipe"
PYTHONPATH=scripts python3 -B - <<'PY'
from pathlib import Path
from owner_resource_contract import SAMPLE_INTERPOLATION_WORDS
from test_gallium_graphics_uniforms import write_sources
from test_gallium_sample_graphics_bridge import profile
out = Path(".artifacts/fs-inputs")
out.mkdir()
write_sources(out)
words = [dict(w, value=w["value"] | 16) if w["address"] == 0x4f8 else w
         for w in SAMPLE_INTERPOLATION_WORDS]
(out / "buffers.ognp").write_bytes(profile(words))
(out / "strict.ognp").write_bytes(profile(SAMPLE_INTERPOLATION_WORDS))
PY
export ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1
.artifacts/fs-pipe/native-five-geometry --sample-fragment-buffers-preflight \
  .artifacts/fs-inputs .artifacts/fs-inputs/buffers.ognp
for profile in strict buffers; do
  .artifacts/fs-pipe/native-five-geometry --sample-draw-preflight \
    userspace/tests/native_sample_essl ".artifacts/fs-inputs/$profile.ognp"
done
unset ASAN_OPTIONS UBSAN_OPTIONS
python3 -B scripts/test_gallium_compute.py
python3 -B scripts/test_gallium_compute.py --fixture framebuffer-blit
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_submit.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_job_snapshot.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_sample_graphics.py
```

## Public GLES fragment buffers

The opt-in two-CU GSS7/GJP6 model publishes GNP1 bit 4 at `0x4f8`.
The Gallium fragment stage requires that bit, the kernel query, a
reported storage alignment and the dedicated counter transport. The
default Mesa 22.3.6 context reported GLES 3.1, four fragment storage
blocks, eight counters and one 32-byte counter buffer. GSS6 and the
original GSS7 profile keep these fragment limits at zero.

An ESSL 3.10 draw used all four blocks in declaration order 3, 1, 0, 2.
The test used the linked block indices to match each range to its
original GL binding. Mesa rejected a fifth block, a ninth counter, a
misaligned range and both one-past binding points. The version 6 layered
submission used four SSBO offsets of 256 and a counter offset of 16.
The checker followed the read-only GIR2 and GSB1 records through the
page tables and verified the original executable programs, allocation
identities, access rights and guarded ranges.

Each of the four fragments added 599 to a sum initialized to 11.
The final value was 2407. The returned values were 11, 610, 1209 and
1808 in unspecified order. A separate counter selected each indexed
store. The checker matched it to the corresponding RGBA32UI pixel
without assuming a common arbitration order. The eight final counters
were 5, 5, 11, 7, 10, 6, 16 and 4. After the barrier and completion,
`glReadPixels` and five `glMapBufferRange` calls agreed with the
independent memory checks. Guard bytes were unchanged.

This 2×2 draw covers SSBOs and counters. It does not establish robust
context behavior, simultaneous texture sampling or GLES 3.2 support.
Use the [pinned build and Mesa environment](LOCAL_QUALIFICATION_ENVIRONMENT.md)
and a new model directory in a clean topic worktree. The SRAM source
comes from the main checkout.

```sh
set -e
GPU=$(cd "$(git rev-parse --git-common-dir)/.." && pwd)
DUT="$PWD/.artifacts/fragment-buffers"
python3 -B scripts/prepare_joint_geometry_verilator.py --fragment-buffers \
  --output "$DUT" --firtool "$HOME/Library/Caches/org.chipsalliance.llvm-firtool/1.158.0/bin/firtool" \
  --sram-source "$GPU/depends/asap7_sram_0p0" --jobs 8 --build-memory-mib 32768
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-fragment-buffers --timeout 10800
```

## Public GLES fragment images

On the [same two-CU model](#public-gles-fragment-buffers), a default
Mesa 22.3.6 GLES 3.1 context reported four fragment image uniforms,
eight combined image uniforms and twelve combined shader output
resources. Without the kernel image query, the fragment image limit
was zero and buffer limits were unchanged. A fifth image failed to link.

The ESSL 3.10 draw used four immutable RGBA32UI textures. Each original
binding pointed to the 4×4 mip at offset 1024 of an 8×8 texture, with
a row pitch of 64 bytes. The version 8 submission published three
read-only images and one write-only image. The checker walked the
read-only GIR1 and four GIU1 records, matched the level contents to
the original GEMs and verified the mapped pages and both original
shader programs in read-only executable memory.

For each of the four active pixels, the shader took R and A from
binding 3, G from binding 0 and B from binding 2. It added a load at
X = −1 and attempted a store at X = 4. If either crossed a row, it
would read nonzero texels or overwrite the destination border.
The original program contained four image loads and two stores.
Each pixel matched the three valid sources. Only the center 2×2
texels of binding 1 changed. After the memory barrier and completion,
`glReadPixels` matched both the color target and all four mip levels.

This draw covers 2D unsigned integer images with ordinary single
sampling. Mixed storage and image publication, optional atomic
permissions and buffer image queries have separate CPU checks.
The draw does not establish those operations on the device, a robust
context or GLES 3.2. See [Linux submission](NATIVE_DESCRIPTOR_PREFLIGHT.md#native-fragment-buffer-submission)
for the retained resource and bounds checks.

Reuse `DUT` from the [fragment buffer build](#public-gles-fragment-buffers)
with the same RTL and model driver sources.

```sh
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-fragment-images --timeout 10800
```

## Cached image-store publication

A private-cache reader that joins an already-published L2 miss must still be
added to the directory before its refill response is released. The miss table
republishes its accumulated sharers, and the L2 merges that update with any
readers recorded by later cache hits. The shared lower port reserves an ID
when its request is queued, so a held offer remains stable when an unrelated
response releases another ID.

A local four-CU test exercises two consecutive R32UI image-store publications
with sixteen lanes and eight warps per CU. All four CUs first cache the old
value; the writing CU fences and reads its own store, then publishes a separate
polling flag. Three peer CUs fence and load the new value after observing the
flag. The fixture delays the physical write acknowledgement, checks exact
guard words, holds public completions and verifies owner and memory drain.
Directed L2 regressions cover late readers before and on the fill handshake,
plus stable held lower requests and correct response routing.

The lower-response path now uses a two-entry registered queue before bank
routing. Store acknowledgements remain stable under backpressure, and a
held miss response retains its transaction while late readers merge; a merge
on the retirement edge is preserved for a subsequent directory update.
A clean build passed 47 focused L2 and four-CU visibility cases, with no
failures or skips. Seven additional store-table cases passed after updating
them to check the held response before later acknowledgements.

Reproduce the focused L2 and local system checks:

```sh
sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 -Dopengpu.productQualification=0 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.core.memory.L2LateSharerSpec opengpu.core.memory.L2SimultaneousFillSharerSpec opengpu.core.memory.L2HeldLowerRequestRoutingSpec opengpu.core.memory.L2BankedHeldLowerRequestSpec opengpu.core.memory.L2FourBankLowerQueueSpec opengpu.core.memory.L2MergeResponseGuardSpec opengpu.core.memory.L2MshrTableSpec opengpu.core.memory.L2MissEngineSpec opengpu.core.memory.L2StoreTransactionTableSpec opengpu.core.memory.SharedL2CacheSpec'
```

The four-CU qualification is excluded from test discovery and must be invoked
explicitly after compiling test classes:

```sh
gpu_test_classpath="$(sbt --error 'export Test / fullClasspath')"
java -Xmx5G -XX:ActiveProcessorCount=2 -Dopengpu.productQualification=0 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit -cp "$gpu_test_classpath" \
  org.scalatest.tools.Runner -oD \
  -s opengpu.system.GpuSystemImageCachedVisibilityQualification
```

This bounded hardware test renders no frame. It does not establish general
cross-domain barriers, API/compiler conformance, image atomics, physical timing
or product frame rate; H7 and the overall mobile GPU target remain open.

A previous image-enabled L2 synthesis screen at a 1,000 ps period with 25%
I/O delay measured +9.253 ps core slack and −156.814 ps I/O slack. The I/O
path fails this screen; it does not establish routed or whole-GPU timing.

The prior image-enabled L2 synthesis screen used a
1,000 ps period and 25% I/O delay. It measured −8.595 ps core slack and
+30.177 ps I/O slack. The core path fails the screen; routed and whole-GPU
timing, and H7 closure, remain unproven.

Parallel per-entry duplicate-waiter checks remove line matching from the wide
waiter-array selection on admission. The current complete image-enabled L2
synthesis screen passes at 1,000 ps with 25% I/O delay: +90.038 ps core and
+30.177 ps I/O slack. A clean build passed 54 L2 cases and the explicitly
invoked four-CU qualification, with no failures or skips. This component
synthesis result does not establish routed or whole-GPU timing, product frame
rate or H7 completion.

## Native fragment buffer submission

`NativeBinnedGraphicsConfig.fragmentBuffers` defaults to false. The opt-in
host requires the native fragment image reader, storage and counter services.
It checks every draw's typed state and referenced GIR2 root before launching
the frame. For each draw, command records, completion, vertex and tile
scratch, bins and the producer arena must be disjoint from the root and its
tables. Virtual attachment intervals are checked when image translation is
enabled. The publisher must still keep all tables immutable, validate their
contents, exclude physical aliases across mappings and draws, and retain
the backing allocations through drain.

On a 17×9 two-CU host, two draws shared a frame and used separate roots,
tables and data within one Sv32 address space. A reserved word in the second
root and a second storage table overlapping the job returned status 1 and
2 respectively. Neither submission wrote memory. On retry, each fragment
loaded its draw's storage value, added it atomically to a different word and
incremented counter 3. The test checked the expected passing sample count,
all 192 bytes per allocation, table traffic, write addresses and frame
contents. The original image-only store also passed with the option off.

Both ordinary and layered datapaths elaborated. The geometry router grants
buffers only to its fragment client. The tessellation router passes the
native client's grants and clears the separate patch owner's grants.
The layered path has router and preflight coverage. The end-to-end buffer
draw used the ordinary path. The [Linux snapshot checks](#private-linux-fragment-buffer-snapshots)
cover publication separately. [Linked fragment programs](#linked-fragment-buffer-programs)
exercise the private compiler.

```sh
sbt -J-Xmx7G -J-Xss6M -Dopengpu.productQualification=0 -Dopengpu.simJobs=4 \
  -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 \
  -Dopengpu.simReleaseHeap=1 'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.GeometryFragmentShaderRouterSpec opengpu.graphics.GeometryFragmentTessellationRouterSpec opengpu.system.TessellationHostShaderRouterSpec opengpu.graphics.TypedBinnedFragmentImageElaborationSpec' \
  'testOnly opengpu.graphics.NativeBinnedGraphicsJobReaderSpec opengpu.graphics.NativeLayeredGraphicsJobReaderSpec' \
  'testOnly opengpu.graphics.NativeBinnedGraphicsHostAxiSpec -- -z "preflight GIR2" -z "execute a fragment image store"'
```

## Image dimensions

Fragment and compute TGSI RESQ lower each requested component to CUSTOM1
function 27. The existing buffer count uses funct3 0. Values 1 and 2
return width and height of the selected mip for 2D, 2D array, cube and
3D images. Value 3 returns the array layer count or mip depth for 3D.
A single slice bound as 2D has no third component. A cube returns two
components. The image unit checks the captured binding with either read
or write permission and returns metadata without fetching a texel.

GCR1 bit 27 controls these additional encodings independently of the
buffer count. Linux checks the transport capability and the protected
program's resource grants. The combined two-CU GSS7/GJP6 profile enables
the feature. The [robust fragment draw](CONTEXT_ROBUSTNESS.md#robust-fragment-image-boundaries)
checks a write-only 2D mip, a two-layer array and a 3D mip with half
the base depth. The compute unit test distinguishes the axes
on an 8×1 view under physical and Sv32 addressing. Compiler acceptance
for other shapes does not establish end-to-end GLES coverage.

Use the [local environment](LOCAL_QUALIFICATION_ENVIRONMENT.md) and set
`DUT` to the combined resource-bounds model. Run the Mesa compiler test
in the pinned Linux environment with a writable temporary build path.

```sh
sbt -batch 'testOnly opengpu.graphics.ShaderImageExecuteUnitSpec opengpu.core.GpuComputeUnitImageSpec opengpu.core.frontend.decode.ImageExecutionAvailabilityDecodeSpec'
python3 -B scripts/test_gallium_typed_images.py --sanitize --build /tmp/typed
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles32-resource-bounds-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles32-robust-fragment-images
```
