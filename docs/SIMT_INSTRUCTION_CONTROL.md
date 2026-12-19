# Instruction-driven SIMT control

## Instructions and scope contract

The six existing custom-2 B-type vector branches now read the vector register
file and compare full 32-bit operands. Their existing encodings and `join`
encoding are unchanged. RVV VL, v0 and bit 25 do not mask these comparisons:
bit 25 belongs to the signed 13-bit branch displacement. Pending requests
preserve warp, PC, active mask and results under backpressure.

`opengpu.sync join-target` establishes an explicit reconvergence scope. It uses
the previously reserved custom-2 funct3 `011`, a B-type signed displacement,
and zero rs1/rs2 fields. Nonzero register fields are illegal. Its target is
the scope's join instruction; restoring the original-mask marker resumes at
that target plus four. Targets must be word-aligned on this implementation.
No ABI register is reserved or repurposed.

The scope marker and alternate paths occupy the existing physical per-warp
SIMT stack bank. GpuComputeUnitCore, vector operand issue, branch execution, scheduler
and WarpSystemControl now execute the complete instruction path. Legacy
externally supplied branch frames share the bank through exclusive ownership
and cannot masquerade as instruction scopes. A branch without an established
scope faults rather than comparing scalar register aliases or inventing a
reconvergence PC.

At divergence, the taken path runs first and an alternate path is retained
where needed. A join restores that alternate before the original-mask
marker. Nested scopes restore in LIFO order. Lanes taking a loop exit to the
current scope's join can park in the marker without allocating an entry per
iteration. The compiler must emit properly structured scopes and joins;
arbitrary unstructured shader control flow is not admitted by this work.

Missing scopes, exhausted capacity and misaligned taken targets produce
attributed faults before a partial push. The trap offer remains stable under
backpressure. Fault retirement clears the owning warp; peer stacks and a
healthy successor kernel remain usable.

## Mesa and Linux integration

The Gallium integer compiler lowers forward conditionals, fixed and uniform
loop bounds, nested loops and conditional breaks. The Linux validator checks
each scope's own join and backedge, invalidates proofs for registers written
inside nested loops at the outer backedge, and rejects storage capture reused
across a loop exit. Negative tests reject inner exits and backedges that
target the outer scope.

Mesa lowered the arithmetic ESSL `continue` fixture to a conditional select
and the SSBO fixture to a conditional inside the loop. Direct TGSI `CONT`
remains unsupported. This work adds no Gallium capability bit.

The sanitizer-enabled [Mesa/Gallium control-flow test](GALLIUM_COMPUTE.md#forward-ifelse-cpu-acceptance)
checks the actual submitted compiler words against an independent ESSL oracle.
All thirteen original submissions passed the
[native 16-lane, eight-warp CU replay](GALLIUM_COMPUTE.md#explicit-forward-ifelse-cu-qualification).
For the loop cases, the replay checked outputs, guards, held completion,
stable address spaces and zero traps. The dynamic loop issued 56 checked
uniform loads. The storage loop observed 384 reads, writes and acknowledgements.
The masked storage loop observed 256 reads, writes and acknowledgements.

## Complete dual-CU execution

The assertion-enabled `two-cu-vga60-owner-v2-image-float-stage` FlashSim
executor passed all nine cases at source `cbf8e2b72`. Each ran original
Mesa ESSL compilation and production Linux driver submission. The independent
oracle checked returned bytes and every other physical byte. Observed command
retirement and context cleanup passed for each case.

| Case | Native words | Checked result |
| --- | ---: | --- |
| `constant-loop` | 73 | 128 results |
| `dynamic-loop` | 81 | 128 results and original 16-byte default uniform view |
| `loop-break` | 89 | 128 per-lane early-exit results |
| `storage-loop` | 86 | 384 results and unchanged original SSBO input |
| `nested-loop` | 110 | 128 results with lane-dependent inner trip counts |
| `continue-loop` | 97 | 128 results with lane-dependent skipped arithmetic |
| `masked-storage-loop` | 116 | 256 selected results and 256 skipped words preserved |
| `loop-branch` | | 12 results after conditional SSBO fences and preserved skipped words |
| `indexed-uniform-loop` | 191 | 128 results and unchanged original 4096-byte default view |

Follow the [owner CPU capture setup](COMPLETE_OWNER_COMPUTE_EXECUTOR.md) or
[complete owner qualification setup](P12_RESOURCE_COEXISTENCE.md#reproduce)
with a FlashSim executor built from the checked-out source. Run each listed case.

```sh
for case in constant-loop dynamic-loop loop-break storage-loop nested-loop \
  continue-loop masked-storage-loop loop-branch indexed-uniform-loop; do
  qualify_p12 --case "$case" || exit
done
```

The compiler admits workgroup execution barriers at reconverged points and
inside control flow proved uniform across the workgroup. For loops, Linux
admission checks the condition at the backedge and requires each exit to be
uniform. The proof tracks vector values and packed masks independently.

## Checked textures before a compute loop

The linked Gallium compute path admits direct gathers and their accompanying
buffer fetches and size queries before the first conditional or loop. It
preserves the linked texture targets and shadow mask and rebuilds the fetch
parameters at each use. The Linux validator requires checked texture units,
storage access and the full launch vector length. Existing operand, descriptor
and parameter checks still apply. The first SIMT boundary discards the
parameter state. Indirect samplers, filtered samples, shared memory combined
with checked sampling, and texture operations inside or after a scope remain
outside this compiler path. The ISA and capability bits are unchanged.

The public GLES 3.1 shader uses the [original buffer and gather inputs](GALLIUM_COMPUTE.md#public-gles-31-compute-texture-replay).
For lane `j`, the trip count is `(j + 27 + 1) & 3`. The starting accumulator
is 65,536 plus the first or last buffer texel, 11 or 37. Iteration `i` updates
it to `3 * acc + 43 + i` and writes Y. Only odd iterations write Z. After
`memoryBarrierBuffer()`, every lane writes X and W. A dash denotes the
unchanged initial word `0xdeadbeef`.

| Lane | Trips | X | Y | Z | W |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | 0 | 65,547 | — | — | 27 |
| 1 | 1 | 196,762 | 196,762 | — | 28 |
| 2 | 2 | 590,096 | 590,096 | 590,096 | 29 |
| 3 | 3 | 1,771,035 | 1,771,035 | 590,330 | 30 |

The oracle decodes the loop backedge, exit and nested conditional in the
original code allocation. It checks the four storage captures and stores,
their individual fences, the distinct post-loop fence and the final fence
before `CEASE`. It evaluates each lane using a weighted sum and checks the
remaining physical bytes. The producer uses `glMemoryBarrier` with
`GL_BUFFER_UPDATE_BARRIER_BIT`, `glFinish` and `glMapBufferRange` to
check the returned SSBO. After command retirement and the independent byte
checks, the controller returns each original GEM under its original handle
and physical extent. The barrier must submit a single 64-byte invalidate
on the compute context. Its completion, POP and IRQ acknowledgement precede
API readback. The executor checks that the invalidate leaves RAM unchanged
and requires PTE revocation, shootdowns and context closure.

The assertion-enabled dual-CU GSS6/GJP6 replay passed with a 204-word
program including `CEASE`, four invocations and 19,569 service cycles
through compute retirement. The ordinary texture case took 15,603 cycles.
Both passed all 16 results, physical guards, API readback and cleanup. The
cycle counts exclude the subsequent publication and cleanup commands.
This single workgroup checks divergent control flow and buffer visibility.
Cross-workgroup ordering and execution-time fault injection in this dispatch
remain separate.

The shared publication path also passed both public 4×4 indirect draws.
The compute producer retired in 2,827 service cycles for each layout.
Arrays and indexed draws retired in 41,470 and 41,626 cycles respectively.
Both passed the original argument, image, readback and two context cleanup
checks. All six compute modes passed submission preflight. The Linux
ASan/UBSan runs passed the linked texture and control-flow compiler fixtures
and the 581 SIMT validator cases.

Use the [pinned Mesa environment and shared model](LOCAL_QUALIFICATION_ENVIRONMENT.md).
Run the two compiler fixtures in the Linux producer environment.

```sh
python3 -B scripts/test_gallium_texture_namespace.py --checked-texture-arrays \
  --sanitize --build .artifacts/compute-textures
python3 -B scripts/test_gallium_compute_control_flow.py --sanitize --build .artifacts/compute-control
cc -std=c11 -O2 -Wall -Wextra -Werror -Idriver driver/tests/opengpu_compute_simt_validator_test.c \
  -o .artifacts/compute-simt-validator && .artifacts/compute-simt-validator
python3 -B scripts/test_compute_owner_oracle.py
python3 -B scripts/test_compute_indirect_owner.py
python3 -B scripts/test_compute_host.py --sample-stage
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-compute-flow-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-compute-flow
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-compute
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --gpu-indirect-draw arrays --gpu-indirect-draw elements --public-gl-indirect
```

## Structured graphics faults and reset

Two native AXI tests passed across 24 small frames, 12 with local shader
payload storage and 12 without it. Each configuration used two CUs with
four lanes and two warps per CU. In both vertex and fragment programs,
the test checked a lane-dependent loop and an odd/even branch against an
independent scalar reduction. Healthy 1× and 4× images matched the reference.

Corrupting the branch result or overflowing the SIMT stack produced eight
failed completions across the two configurations. Four resets interrupted
an outstanding instruction fetch with a live scope. None of these twelve
frames published image writes. Each reset was followed by a healthy draw
on the same host. The tests checked VM ownership during held completion,
reset drain and payload release. These native programs exercise the AXI
host directly. The public Mesa dispatch above has a separate execution path.

```sh
sbt -batch -J-Xmx10G -J-XX:ActiveProcessorCount=4 -Dopengpu.simJobs=3 \
  -Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simLowMem=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.NativeTypedStructuredSimtHostAxiSpec -- -z "drain live-scope faults"'
```

## Indexed uniforms inside a masked loop

The `indexed-uniform-loop` fixture compiles through Mesa to 191 native
words. Different lanes and iterations select 128 distinct array elements,
including element 255. The sanitizer-enabled Gallium CPU run checked all
128 lane results. Native CU replay verified 1,536 checked uniform word
reads, 128 stores and acknowledgements, and zero traps. Mesa evaluates
the uniform reads each iteration and selects the lane's accumulator
afterwards. The complete owner fixture passed original Linux CPU
capture with its 4096-byte default uniform view. The independent oracle
evaluates selected loads from original physical bytes and rejected unchanged
RAM. The assertion-enabled two-CU float owner passed this case at source
`f91f860e7` in 95,486 service cycles. All 128 returned results, the original
uniform bytes, physical guards, command retirement and context cleanup
passed. Reproduce with the complete owner command and
`--case indexed-uniform-loop`.

The loop producer also compares Gallium's TGSI block and shared-memory limits
against production driver queries before submission. It checks the 512-word
and four-SSBO limits and, for uniform cases, the 13 constant-buffer slots and
4096-byte default view. The full float-profile CPU capture passed these checks
for storage, masked storage, uniform-bound and indexed-uniform loops. The
public compute feature remains disabled while the wider API contract is open.

At `2614c2b65`, all nine cases in `COMPUTE_LOOP_CASES` passed the original
Mesa/Linux CPU capture using the 112-word float-profile fixture. The sanitized
capture parser accepted each submission. The independent byte oracle rejected
unchanged output memory for every case. Reuse the
[complete owner CPU capture procedure](COMPLETE_OWNER_COMPUTE_EXECUTOR.md)
with `IMAGE_FLOAT_PROFILE`, `IMAGE_FLOAT_STAGE` and `IMAGE_FLOAT_WORDS` in the
profile wire. Compile the parser with `-DOPENGPU_OWNER_IMAGE_FLOAT_STAGE=1`.
Run each case in `COMPUTE_LOOP_CASES` with `--capture-only`.

### Workgroup barriers with a divergent branch

The `shared-barrier-mask` ESSL case runs 128 invocations in a 1D workgroup.
Every lane writes one shared word and orders that write with
`memoryBarrierShared()` before the first execution barrier.
Each lane atomically adds three to a different warp's word. A divergent
branch uses each returned old value in one of two disjoint output ranges.
After the branch reconverges, a second shared memory barrier and execution
rendezvous precede the readback. The byte oracle requires 256 words and checks
all skipped writes and physical guards.

The sanitized Mesa/Linux capture and float-owner capture parser passed. The
oracle rejected a wrong peer warp, modifications to skipped words and
unchanged returned memory. Reproduce with the CPU capture procedure above and
`--case shared-barrier-mask --capture-only`.

At source `e28e76da4`, the assertion-enabled dual-CU FlashSim owner ran the
original Mesa/Linux submission in 15,118 service cycles. The oracle checked
all 256 results and the physical guards. The command held its completion and
IRQ through external memory drain, then retired. Context cleanup cleared five
page-table entries and observed all seven shootdowns while preserving RAM.
Reproduce with `qualify_p12 --case shared-barrier-mask` using the complete
owner built from the checked-out source.

### Workgroup-uniform branch and loop barriers

Two original Mesa ESSL shaders dispatched two workgroups of 128 invocations
with 512 bytes of shared allocation per workgroup. The workgroup ID selects
the branch or loop behavior independently in each group. Each shader orders
shared writes with `memoryBarrierShared()` before each execution barrier.

| Case | OpenGPU execution source | Native words | Service cycles |
| --- | --- | ---: | ---: |
| `workgroup-barrier-if` | `e24182430` | 78 | 9,082 |
| `workgroup-barrier-loop` | `899d35eee` | 86 | 11,458 |

Both used the complete assertion-enabled dual-CU FlashSim float owner.
The independent oracle checked 256 returned words and the physical guards
in each run. Both runs verified completion and IRQ retirement. Context cleanup
cleared five page-table entries and observed seven shootdowns while retaining RAM. The CPU compiler and
kernel admission tests rejected barrier paths with lane-dependent conditions.
The ARM64 Linux 7.2 module compiled and linked with GCC 15.2 after shrinking
the validator's branch state.

After rebasing onto `0cf8b1251`, the image-float factory was exported again
from `b068c9136`. All 2,310 RTL and bind inputs and the factory manifest were
checked against the exercised model. The 32 files with changed bytes
differed only in generated source-location comments. The fresh export took
226 seconds with a 6.30 GiB process-tree peak. The Java process wrote FIRRTL
with a 5 GiB heap and exited before CIRCT lowered it.

Set `OWNER_OUTPUT` to a new directory under `.artifacts` and prepare the
complete owner.

```sh
python3 -B scripts/prepare_native_owner_flashsim.py --stage prepare \
  --image-float-resources --output "$OWNER_OUTPUT"
```

Use the [P12 replay setup](P12_RESOURCE_COEXISTENCE.md#reproduce).

```sh
qualify_p12 --case workgroup-barrier-if
qualify_p12 --case workgroup-barrier-loop
```

These results qualify the documented native compute path. Public API
integration and product clock and FPS are covered by their respective work
packages.
