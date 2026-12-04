# Tessellation execution work packages

P39 and P40 meet joint acceptance on the full-capacity two-CU protected
GNQ7/8/9 geometry path. Completion takes effect when the qualification PR
merges through the protected CI. The alignment plan tracks the P16 admission
closeout and the product gates separately.
[Alignment plan](ALIGNMENT_PR_PLAN.md)

## P39: execute the original vertex shader before patch publication

The legacy `TessellationSystemIsolineInputImage` task contains a raw
`VertexInputView` and stride. It sends those words through
`TessellationPatchInputDma` and seals the patch after DMA success; no original VS
is launched by that path. The merged owned typed parent instead uses the actual
`VertexShaderStage`/shared-CU interfaces and has bounded GNQ4/5/6 protected
three-domain replay. A CPU-generated patch can diagnose downstream stages but
cannot qualify the full VS→TCS/TES graphics chain.

The production bridge must use the actual `VertexShaderStage` draw, shared CU,
payload and memory interfaces. Its raw `ShadedVertexRecord` position/varying
stream and independent `VertexShaderCompletion` supply the publication input
and retirement boundary. Map linked components into the owned patch, without
silently truncating applicable built-ins or user values. Keep the limits and
packing rules in [the stage resource contract](GLES32_STAGE_RESOURCE_LIMITS.md).

Required acceptance:

- Preserve draw identity, vertex/instance/index/restart order and linked input
  layout; publish only actual successful VS outputs.
- Seal input only after every accepted patch write has an acknowledged reply,
  the original VS has completed successfully and its required traffic has
  drained. A held output or reply keeps the complete source owner alive.
- Carry an explicit, versioned original-VS source descriptor through protected
  admission and discovery. Existing raw-input GNQ/GNT records do not authorize
  this new path; raw caller PCs and addresses cannot supply that authority.
- Cover held offers, first fault, source/patch bounds, cancellation, shared-CU
  arbitration, late responses, whole-owner cleanup and healthy no-reset reuse
  with two physical CUs and unrelated owners.
- Execute original ESSL VS→actual CU→owned patch→actual TCS/TES→image on all
  three domains. Mutating the original VS computation must change the
  independently checked final result. Precomputed CPU patch words are not
  execution evidence.

Implementation depends on P15–P17; full-chain acceptance also requires P40 and
a fresh P04 factory/model binding. P18, P25, P32, P37 and P38 retain this
dependency for their joint tessellation/graphics acceptance.

## P40: dynamically read the complete owned patch from TES

The legacy `IsolinePatchInputReader` selects at most 61 patch words before each
evaluation, and `IsolineGeometryCuExecutor` places them after three tessellation
coordinate words in geometry input vertex 0. That transport cannot implement
general dynamically indexed `gl_in[]`; raising 61 to 64 leaves the coordinate
collision unresolved. Main now has a separate TES task-owned, checked,
read-only dynamic patch service and matching ISA/compiler/validator path, with
bounded protected endpoint replay. Keep coordinates independently accessible.
The executing evaluation owns its patch and resource identity through accepted
requests, replies, writeback, actual CU completion and cancellation drain. It
cannot inherit TCS write/barrier permissions or unrelated GS emission/ID/layer
permissions. Version and discover the new interface explicitly; preserve old
record and instruction contracts. ISA additions require matching work in the
independent LLVM repository, including emission, decoding and tests.

Required acceptance:

- Read all legal 32-vertex, 64-component layouts, 120 per-patch components and
  six tessellation levels with dynamic vertex/component selection. Preserve
  the combined TCS output bound of 2048 counted components: `32*64+0` and
  `32*60+120` fit; `32*61+120` does not.
- Exercise vertices 0/31, components 0/63, per-patch 0/119 and levels 0/5;
  reject vertex 32, component 64, patch component 120, level 6, wrong identity,
  illegal selectors and any write before accessing another owner's storage.
- Keep divergent active-lane requests, inactive lanes, held requests/results,
  faults, first-fault priority, cancellation and late responses correct. Drain
  accepted traffic before freeing or reusing the patch, CU slot or command ID.
- Run original dynamically indexed ESSL through the real Mesa/native path and
  actual CU for isoline, triangle and quad evaluation. Use independent source
  arithmetic and final geometry/image oracles, source mutation, two owners and
  healthy no-reset reuse. A descriptor parser, CPU interpreter or selected-word
  fixture does not satisfy this gate.

Implementation depends on P15–P17. P18, P25, P26, P32, P37 and P38 retain the
full-patch service as an explicit dependency. Any new RTL/ABI requires a fresh
P04 binding before target execution or product qualification is reported.

## Joint qualification results

- **P39 original source and packing.** Three-domain original Mesa replays
  executed the original VS, checked source mutation, and preserved positions,
  all 16 attributes, array starts, wide indices, instancing, divisor and
  vertex/instance IDs. The full 32×64 input patch passed with both TES output
  layouts. The independent protected capture checked the versioned GVS
  layout and all 64 original component mappings.
  [Original VS mutation](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#full-capacity-original-vertex-shader-mutation)
  [Maximum input patch](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#maximum-vs-to-tcs-input-patch)
  [Original instance inputs](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#instanced-patches-with-a-divisor-binding)
- **P40 dynamic TES reads.** Original Mesa programs passed the 32×64 and
  32×60 + 120 layouts across all three domains. Runtime selectors exercised
  vertices 0/31, the end of each layout, per-patch words 0/119 and levels 0/5.
  Independent images verified the results and a TES-only source mutation.
  The production LLVM pin contains the matching ISA support.
  [TES endpoints](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#full-capacity-original-tes-patch-endpoints)
  [Runtime levels](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#runtime-selection-of-tessellation-levels)
  [LLVM pin](https://github.com/OpenGPGPU/OpenGPU/pull/957)
- **Ownership, drain and reuse.** Full-capacity replays exercised both
  retirement orders with an unrelated compute owner, held VS and TES
  replies, cancellation, rejection, physical read faults and healthy
  reuse of the same DUT and RAM. The tests checked that VS seal waits for
  its write acknowledgment, along with application fences and mapping
  cleanup. The separate two-context replays checked ASID isolation.
  [Patch replies](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#held-vs-patch-writes-and-tes-reads)
  [Sv32 isolation](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#tes-patch-replay-across-two-sv32-contexts)
- **Bounds and initialization.** Compact actual-CU checks rejected bad TES
  operands and a write opcode before issuing a shared patch request.
  Provider and vector-access checks covered binding scope, stage/version,
  divergent active lanes and held responses. All three protected evaluators
  select zero-on-begin. The owned store clears reachable input/output words
  and all six levels before acknowledging a new patch.
  [Instruction guards](TESSELLATION_DYNAMIC_PATCH_READ.md#tes-instruction-guards-with-a-held-compute-owner)
  [Owned store](TESSELLATION_DYNAMIC_PATCH_READ.md#standalone-patch-store)

## Source inspection

The commands locate the legacy and protected source paths.

```sh
rg -n 'VertexInputView|inputDma|seal|patch.layout' \
  src/main/scala/opengpu/system/TessellationSystem*InputImage.scala
rg -n 'ShadedVertexRecord|VertexShaderCompletion|kernelDone|payload' \
  src/main/scala/opengpu/graphics/vertex/VertexShaderStage.scala
rg -n '61|patchWords|patchCount|inputComponents' \
  src/main/scala/opengpu/system/geometry/IsolinePatchInputReader.scala \
  src/main/scala/opengpu/system/geometry/IsolineGeometryCuExecutor.scala
```

Rendering tests follow `GraphicsTestResolution` and remain at or below 640×480.
The mandatory product target remains 2 CUs, 640×480 and 60 FPS. Keep
`Scala regression` disabled; use existing protected PR CI, focused local tests
and explicitly scoped qualification, leaving every unexecuted gate pending.
