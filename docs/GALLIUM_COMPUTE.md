# Bounded Gallium compute submission

The out-of-tree Mesa 22.3.6 driver registers `create_compute_state`,
`bind_compute_state`, `delete_compute_state`, `set_shader_buffers(COMPUTE)`
and `launch_grid`. Supported TGSI is compiled to native instructions and
submitted through the production private pipe and library to the existing
Linux `COMPUTE_STORAGE` or `COMPUTE_UNIFORM_RESOURCES` ioctl. Shader admission
retains the 512-word/four-forward-branch kernel sandbox.

The native linked compiler reports `PIPE_CAP_COMPUTE` when discovery
confirms checked texture resources, image backings, original-GEM counters,
uniforms, at least 128 invocations per workgroup and at least 16 KiB of
shared memory. The screen reports four compute image uniforms, one counter
buffer and eight counters when their respective native paths are available.
Legacy bounded profiles keep the compute capability disabled. Public GL,
GLES and OpenCL compute profiles remain pending.

The original ESSL checked gather replay verified these Gallium capability
queries before its dispatch on the dual-CU GSS6/GJP6 model at `b2413f8b5`.
The device matched the four output words, guards, retirement and cleanup
in 8,613 service cycles. Reproduce with
`python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --case checked-gather`.

## Accepted contract

* Straight-line uint32 `MOV`, `UADD`, `UMUL`, `AND`, `OR`, `XOR`, `SHL`,
  `USHR`, `USEQ`, `USNE`, `USLT`, `USGE`, three-source `UCMP` and checked
  buffer `LOAD`/`STORE`, with static buffer indices 0–3. Comparisons produce
  a full `0xffffffff` or zero per component. `UCMP` selects its second source
  for any nonzero first source and its third source otherwise. Native packed
  predicates are materialized before becoming TGSI values.
  Components and swizzles retain parallel TGSI assignment semantics. Register
  pressure or expansion beyond 512 native words fails compilation.
* Straight-line FP32 uses the native vector arithmetic, comparison and
  conversion instructions. TGSI float source modifiers and saturation apply
  before source use and after result calculation respectively. Float
  comparisons produce full-width boolean words. Float results and conversions
  discard any prior integer shared-address proof for the destination.
* Integer `UIF`/`ELSE`/`ENDIF` lower to canonical forward native SIMT scopes.
  Conditions use per-lane full-width values; the hardware warp mask is separate
  from packed v0 scratch predicates. Four nested scopes consume at most eight
  physical stack entries. TEMP definitions and `ADDR[0].x` lifetime intersect
  across both arms, retaining all twenty native TEMP components. Warp-shared
  x10 must be redefined in each arm and after convergence. Resource capture
  credits cannot cross these boundaries. Admission permits only the bounded
  full-lane integer/resource dialect before and within these scopes; earlier
  short-VL or lane-zero-only definitions cannot authorize a full-warp branch.
  VL/CSR changes, barriers, scalar CFG mixing and early native `CEASE` inside
  a scope are rejected. A GLSL early return is usable when Mesa lowers it to
  this finite structured form. Loops, break and continue remain unsupported.
* `THREAD_ID.xyz`, `BLOCK_ID.xyz`, `BLOCK_SIZE.xyz` and `GRID_SIZE.xyz` use
  the actual compute initialization contract: local-linear `v1`, group
  scalars x2–4 and local-size scalars x5–7. Local coordinates use unsigned
  divide/remainder; graphics ABI conversion is not applied.
* Four distinct storage views, each at most 128 MiB, retain exact offsets,
  byte limits and read/write permissions. No range is rounded upward. Legacy
  kernel storage admission requires 4096-byte offsets and 64-byte sizes.
  `OPENGPU_DRIVER_FEATURE_COMPUTE_STORAGE_BYTE_VIEWS` authorizes 256-byte
  offsets and exact positive byte lengths; absent that negotiated bit the
  legacy restrictions remain. [Byte-view admission](COMPUTE_STORAGE_BYTE_VIEWS.md)
  independently proves complete transport-line backing in the same GEM.
  Gallium's logical buffer size also bounds every view, independently of GEM
  transport padding.
* With `OPENGPU_DRIVER_FEATURE_COMPUTE_UNIFORMS`, compute constant buffer 0
  holds up to 1024 default components; buffers 1–12 hold twelve 16 KiB UBO views.
  TGSI `CONST[slot][vec4].swizzle` reads use the existing checked uniform
  instruction. The CB dimension remains static; element indirection supports
  one defined `ADDR[0].x`, written by unsigned `UARL`. Its complete uint32 value
  is checked before vec4 scaling/base addition. Invalid lanes request the
  aligned out-of-view offset 16384, instead of wrapping into a valid word.
  Each dispatch validates its required byte extents and requests a
  fresh GUM1 immutable snapshot. GEM-backed buffers retain their original
  handles/ranges so the kernel waits producers before copying. User defaults
  are copied into a fresh owned GEM at bind, including replacement after a
  failed job. Exact logical and GEM bounds are separate; neither is rounded.
  Unused bound constants do not change storage-only dispatches. Without the
  feature bit the compute constant limits remain zero and CONST is rejected.
* Direct grids retain all three uint32 axes and use the discovered local
  axis/product limits, including the native 128-item capacity. Fixed block
  properties must match. Zero grid axes submit no work. `work_dim == 0`
  accepts Mesa's unspecified dimension metadata; explicit dimensions require
  unused axes padded with one.
* A lazily allocated, separate compute context protects graphics shader and
  resource slots. Buffer bindings own pipe references. Successful launches
  wait for the real syncobj and completed status before reusing kernargs.
  A backend failure destroys the private context. Existing kernel context
  references preserve an accepted job's VM and bindings through cancellation
  and retirement, even if teardown's bounded wait expires. Healthy reuse
  allocates a fresh context and private buffers.
* CPU `PIPE_BUFFER` maps require level zero and a positive one-dimensional
  byte box within both the logical buffer and actual GEM allocation. Write
  unmap invalidates only the mapped interval's complete 64-byte line envelope
  and waits for its completion. GEM padding does not enlarge a shader view.
  Read-only maps submit no invalidation; textures retain their existing
  addressing and whole-GEM publication path.

NIR/native input, floating point, unstructured control flow and loops,
private/input memory requests, extra memory qualifiers, indirect CB dimensions
or other address registers, grid bases and partial final blocks fail closed.
Nonzero shared/local requests use the separately checked
[bounded shared frontend](GALLIUM_SHARED_COMPUTE.md), which requires actual
device discovery and converged full-warp uint32 stripes. General shared
pointers and divergent shared barriers remain unsupported. Texture, image and
counter support is described in the scoped resource qualifications below.

The bounded pipe callback can also snapshot three uint32 grid counts from a
four-byte-aligned buffer span within both its logical size and its GEM. Before
the CPU reads those counts it publishes pending writes from the same compute
context. A zero count launches no work; nonempty indirect launches use the
snapshot rather than the unused direct-grid fields. This does not establish
cross-context producer ordering, live GPU-side indirect reads, a GL/GLES API or
general H7 conformance. On a 16x16 Linux guest with a two-CU native RTL model,
the GPU-produced indirect counts launched two consumer groups, preserved the
result guards and produced no work for a zero count; the native observer saw
both CUs active. Run the same bounded guest workload with:

```sh
OPENGPU_GALLIUM_INDIRECT_ONLY=1 /path/to/gallium_compute
```

The Linux callback fixture covers bounds, unsigned
offset overflow, foreign screens, unused-axis padding, zero counts, modeled
producer publication and recovery after a publication failure:

```sh
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 OPENGPU_DRM_INCLUDE=/path/to/include \
  CC='cc -fsanitize=address,undefined -fno-omit-frame-pointer' \
  python3 scripts/test_gallium_compute.py
```

## Forward if/else CPU acceptance

The explicit CPU fixture links the real ESSL310 parser, NIR/TGSI passes,
Gallium callbacks, private pipe and library. The original kernel word validator
checks every submitted program. Only OS/GEM/fence primitives are modeled; an
independent mask/stack decoder checks arithmetic results against source formulas.
It does not establish hardware reconvergence, job fault order or drain.

```sh
# Use the matching configured native Mesa objects and the exact checked
# nir_lower_io.c in a private Mesa worktree; shared Mesa/build stays read-only.
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 \
OPENGPU_MESA_BUILD=/path/to/matching-mesa-build \
OPENGPU_DRM_INCLUDE=/path/to/drm-headers \
python3 scripts/test_gallium_compute_control_flow.py \
  --build .artifacts/compute-cf-cpu \
  --mesa-nir-lower-io /path/to/private-mesa/src/compiler/nir/nir_lower_io.c
# Repeat in a new output directory with --sanitize for ASan/UBSan.
python3 scripts/test_driver.py
```

GCC `-O2 -Werror` and ASan/UBSan pass the original 51-submit/54-wait corpus,
divergent stores, if without else, four-level nesting, Mesa-lowered early
return, path definitions, all twenty TEMP components and rejection of a
twenty-first component. Dynamic default reads and `UCMP` inside an arm change
v0 without changing the outer lane mask; invalid indices in inactive lanes
cause no CPU dereference. These CPU fault probes do not establish device trap
or cancellation order; the separate CU qualification below supplies native
evidence. Damaged TGSI labels and missing
structure fail before output publication. Fixed/runtime loops, break and a
fifth nested scope fail closed through the real frontend/callback path.

Two 439-word programs retain 1024 default components, twelve independent 16KiB
UBOs and four independent 128MiB SSBO views, with two workgroups and 128/125
local items. Per-word output and unchanged guards pass after immutable snapshot
publication and four injected failure/recovery paths. Smaller branch-shape
probes bind their actual 64KiB prefixes. These bounds do not imply exhaustive
512MiB data traversal. Forty-one actual TGSI/native/GUM1/CB output files match
byte-for-byte between GCC and sanitizer runs.

All legacy driver tests and 48 canonical SIMT validator cases pass. Prepared
Linux7.2 AArch64 GCC15.2 module builds use the same current driver inputs with
only the validator changed. Both build successfully with `-j1`; the validator
frame is 2016 bytes before and 2064 bytes after (`-fstack-usage`). The existing
four snapshots are reused without another scope/state array. On the current
driver, `opengpu_submit_test` is 304 bytes in both builds. Reproduce against a
configured kernel using a private copy of `driver/`:

```sh
gmake -C /path/to/prepared-arm64-kernel M=/path/to/private-driver \
  ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
  KCFLAGS=-fstack-usage -j1 gpu_drv.ko
```

## Explicit forward if/else CU qualification

Five actual ESSL310/Mesa/Gallium/private-pipe/kernel-validator exports passed
`QualifyGalliumComputeControlFlow` on one default 16-lane/8-warp CU with native
SRAM, FPU, default caches, real checked uniform/storage services and Sv32.
The real kernel controller accepts five parents and dispatches seven groups;
the fixture observes 56 warp starts and checks 762 healthy workitems. It does
not decompose or rewrite the exported grids or replace their instructions.

| Parent | Words | Local / grid | Writes and ACKs | Uniform data reads | Warp traps | Cycles |
| --- | ---: | --- | ---: | ---: | ---: | ---: |
| full128 | 439 | 8×4×4 / 2×1×1 | 1024 | 416 | 0 | 63738 |
| nested | 194 | 8×4×4 / 1×1×1 | 128 | 0 | 0 | 8473 |
| masked | 222 | 8×4×4 / 1×1×1 | 256 | 256 | 0 | 23804 |
| selected-fault | 222 | 8×4×4 / 1×1×1 | 64 | 0 | 8 | 6938 |
| fresh125 | 439 | 5×5×5 / 2×1×1 | 1000 | 416 | 0 | 63153 |

The full cases retain thirteen independent CB publications: 1024 default
components and twelve 16KiB blocks, plus four independent 128MiB storage views.
They sample both uniform endpoints and exercise all four storage descriptors;
the final uniform allocation ends exactly at 4GiB. The smaller shapes retain
their actual 64KiB views and consume only their emitted descriptor subset.
Sparse backing and guards cover the accessed bytes without traversing the
untouched 512MiB interior. Every result is checked against an independent source
formula; all immutable code, records, page tables, input and guard bytes remain
unchanged. The 128/125 shaders retain their different local-ID arithmetic.

Four nested scopes exercise the default eight-entry stack capacity. The masked
case checks an outer divergent mask while dynamic CONST and `UCMP` alter v0.
Its real vec4 CONST load makes four component instructions: 64 selected lanes
produce 256 raw loads, each with a fresh checked root and binding. The fault
case requires eight unique accepted warp traps at the first selected-invalid
uniform instruction, mask `2`, cause `5`, tval `0`, eight root/view checks and
zero uniform data reads. Exact preceding even-lane stores survive; a fresh
context, roots and generation then execute the 125-item task with thirteen
active lanes in its final warp.

All five cases hold completion valid and bits for thirteen cycles, block the
next admission, retain leases and active I/V SATP, and drain offered/accepted
memory before reuse. Requests see backpressure; reads and write ACKs are delayed
and reordered. Actual response-ready hold cycles were 0/0/2/2/1; these are
observations rather than a forced coverage promise. The run totals 166106
cycles under fixed per-parent cutoffs 524288/131072/196608/131072/524288 and a
1507328-cycle total cutoff. These are bounded fixture cycles, not a product
throughput or frame-rate measurement.

One fresh model was built. Its first run stopped on an incorrect test demand
for kernarg reads: all five actual programs contain zero scalar load words and
use initialized builtins instead. The corrected test requires zero extra reads.
A bounded natural-cache HIT then ran the five cases on the identical binary,
with generation forbidden, and the JVM exited zero. Its outer recorder retained
a failure verdict because it compared transient staging-SV collections. A
separate replay of the actual file list and complete literal-include closure
verified all 359 consumed SV files and both C++ drivers byte-for-byte; the
original failure records were preserved. No RTL, input, delay or correctness
oracle was changed to obtain these results.

Reproduce outside regular PR/nightly lanes, using new output directories and
the matching Mesa configuration from the CPU instructions above:

```sh
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 \
OPENGPU_MESA_BUILD=/path/to/matching-mesa-build \
OPENGPU_DRM_INCLUDE=/path/to/drm-headers \
python3 scripts/test_gallium_compute_control_flow.py \
  --build .artifacts/cf-cpu --artifacts .artifacts/cf-inputs \
  --mesa-nir-lower-io /path/to/private-mesa/src/compiler/nir/nir_lower_io.c
cf_manifest=$(shasum -a256 .artifacts/cf-inputs/manifest.properties | cut -d' ' -f1)
sbt -J-Xmx3G -J-XX:ActiveProcessorCount=2 -J-XX:+ExitOnOutOfMemoryError \
  -Dopengpu.galliumComputeControlFlowQualification=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.simReleaseHeap=1 -Dopengpu.simSeparateBuild=1 \
  'set Test / sources := (Test / sources).value.filter(f => Set("GpuSim.scala", "QualifyGalliumComputeControlFlow.scala").contains(f.getName))' \
  "Test / runMain opengpu.core.QualifyGalliumComputeControlFlow --artifacts .artifacts/cf-inputs --manifest-sha256 $cf_manifest --reports .artifacts/cf-reports"
```

Retain original process ownership and enforce a 1800-second outer limit and
7GiB sampled aggregate task RSS stop, including surviving descendants. Require
all five case markers, XML success, exact words/guards/ACKs/traps, unchanged
inputs and complete producer exit. No frame, guest or routine GPU CI case is
added. Final current-main GCC/ASan exports match all 73 hardware input files;
both ARM64 modules and the full driver CPU tests pass. The two upstream Main
changes affect discovery/ABI emission outside this CU's dependency graph; this
is a static source/class bridge, not another hardware run.

This is direct-CU evidence. Linux execution of the new GLSL/uniform/control-flow
chain, loops/break, complete compiler and GL/GLES APIs, whole-system ordering,
four-CU coexistence, physical acceptance and full H7 remain open. Capability
declarations stay disabled.

## Explicit GLSL constant-buffer CPU acceptance

With matching native Mesa 22.3.6 configured static objects, this opt-in test
links the actual GLSL parser/linker, `glsl_to_nir`, NIR uniform/buffer passes,
`nir_to_tgsi`, `st_bind_cs_ubos` and `st_bind_cs_ssbos` to the current driver.
It privately compiles the small official standalone scaffold and required
utility sources; it does not rebuild or modify the shared Mesa build. The
compiler-only context accepts actual `#version 310 es` source without changing
the product's CAP_COMPUTE, ESSL or LOAD_CONSTBUF settings. It is not a GL context.

Production `stage_mesa_opengpu.sh` applies the pinned Mesa 22.3.6
`nir_lower_io.c` patch before staging the driver. It checks the complete upstream
preimage or exact patched postimage, is idempotent, and refuses unknown local
changes. The normal `build_mesa_opengpu.sh` uses this path. The CPU fixture
privately compiles the same patched file before the existing real `libnir`
archive; it refuses an unpatched/unknown source. To leave shared Mesa untouched,
apply it to a separate Mesa 22.3.6 worktree and pass that one source file:

```sh
python3 scripts/apply_mesa_uniform_index_patch.py --mesa /path/to/private-mesa-22.3.6
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 \
OPENGPU_MESA_BUILD=/path/to/matching-mesa-build \
OPENGPU_DRM_INCLUDE=/path/to/libdrm/include \
  python3 scripts/test_gallium_compute_uniforms.py --build /tmp/new-gum-cpu \
    --mesa-nir-lower-io /path/to/private-mesa-22.3.6/src/compiler/nir/nir_lower_io.c
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 \
OPENGPU_MESA_BUILD=/path/to/matching-mesa-build \
OPENGPU_DRM_INCLUDE=/path/to/libdrm/include \
  python3 scripts/test_gallium_compute_uniforms.py --sanitize --build /tmp/new-gum-sanitized \
    --mesa-nir-lower-io /path/to/private-mesa-22.3.6/src/compiler/nir/nir_lower_io.c
python3 scripts/test_mesa_uniform_index_patch.py --mesa /path/to/mesa-22.3.6 \
  --out /tmp/new-private-stage-test
```

GCC `-O2 -Werror` and ASan/UBSan passed with one CPU/768MiB. Both full-capacity
ESSL shaders produce 309 real TGSI tokens and 381 native words. Thirteen
distinct constant GEMs provide all 1024 defaults and twelve full 16 KiB views
alongside four independent 128 MiB storage descriptors. Independent slot/word
data and an ordered arithmetic formula check the sampled first/last words,
128- and125-item groups, all four output views and untouched guards. A smaller
87-token/124-word shader checks all four constant swizzles. Actual Mesa maps
global UBO binding 35 to its program-local CB and reorders SSBO slots; the test
uses those functions instead of assuming identity mappings.

Every accepted shader GEM passes the unchanged real kernel
`opengpu_compute_shader_validate_words_uniform_resources` before the independent
CPU word decoder runs. Twenty-seven uniform submissions take 158 source snapshots.
The fixture checks per-dispatch copying, source mutation after the modeled
snapshot, modeled producer publication before copying, GEM-backed defaults,
both ownership modes, replacement/unbind/teardown and allocation/map/submit/
wait/status failures followed by healthy reuse. Actual ESSL rejects 1028 default
components, thirteen blocks and a 16400-byte block. Malformed dimensions,
undefined/unsupported address forms and expansion beyond 512 native words fail
closed in the driver; ESSL310 itself rejects a nonconstant uniform-block-array index.

Eight real ESSL programs (187–219 native words) check dynamic defaults/UBO
elements, signed indices, nested arrays, a nonzero member base, and intentional
explicit masks in both default and named blocks. Two fresh epochs check all
four full-size storage descriptors, results/guards and source mutation after
each modeled snapshot. Eighty-four additional CPU word-decoder probes cover
first/last elements and mixed valid/invalid lanes, including `2^28`, `2^30` and
`0xffffffff`; 64 fail as expected and 20 intentionally masked cases remain
valid. `UARL` captures survive TEMP overwrites and are replaced by later `UARL`;
nine malformed/unsupported address cases leave compiler output unchanged.

The Mesa patch compares each sized typed-array index at its original NIR width
before offset narrowing, then selects an out-of-view offset after the relevant
base/stride arithmetic. This fixes the observed original lowering where
`2^28 * 16` became zero before TGSI/native admission. Default uniform and
32-bit index/offset UBO loads are covered; pointer/unsized forms and dynamic CB
selection are outside this supported shader subset. Legal shader arithmetic
and explicit index masks retain their uint32 semantics.
Relinking the same CPU fixture with the original `libnir` object reproduced
that invalid-index alias and failed the fault assertion; the patched path passes.

ESSL310 leaves dynamic array out-of-bounds accesses undefined; robust buffer
confinement does not itself promise this project's stronger no-wrap view fault.
CAP_COMPUTE and API robustness remain disabled.
([ESSL310 §4.1.9](https://registry.khronos.org/OpenGL/specs/es/3.1/GLSL_ES_Specification_3.10.pdf),
[KHR robust buffer behavior](https://registry.khronos.org/OpenGL/extensions/KHR/KHR_robust_buffer_access_behavior.txt))

The output directory contains the actual source, NIR/reflection, TGSI, native
words, GUM1 requests, snapshot payloads, compiler commands/dependencies and link
map. No generated output is committed. OS/GEM/fence and the kernel snapshot
boundary are modeled in this CPU fixture. Existing Mesa archives are not
sanitizer-instrumented; leak checking for compiler process globals is disabled,
while explicit teardown requires every modeled resource/job/ref to be released.
The default 51-submission/54-wait corpus remains unchanged. This adds no regular
GPU/CI case and establishes no new running Linux or hardware result for GLSL
uniforms. CPU fault probes establish mathematical failure without invalid
dereferences; their all-lane precheck/next-warp progression does not model
hardware fault order, cancellation or drain. Source inspection of the existing
vector scoreboard/RF issue and uniform operand capture supports the load's
destination/selector alias; this is not a new native execution result.
Public GL/GLES compute admission, general indexing/control flow,
remaining resource/API coexistence and ordering, four-CU and physical/H7
acceptance remain open.

## Protected FP32 arithmetic

Original Mesa 22.3.6 linked an ESSL 3.20 compute shader and submitted its NIR
through the Gallium compute entry point. The assertion-enabled dual-CU
GSS6/GJP6 Verilator model at `84b1bf937` executed one 8×4×4 workgroup. The
independent oracle matched all 896 SSBO words, including add, multiply,
division, fused rounding, signed and unsigned conversions, min/max,
saturation, square root and reciprocal square root, and float predicates.
The inputs distinguish fused from separately rounded multiplication and
addition. The dispatch took 45,532 service cycles. Original allocation
guards, device retirement and context cleanup also passed.

The Linux ASan/UBSan compute uniform tests also passed with the existing
integer shaders. Default public GLES version qualification remains pending.
Use the matching qualified shared model and controller source for the replay.

```sh
python3 -B scripts/qualify_compute_checked_gather.py \
  --dut "$DUT" --fp32 --compiler-image "$MESA_IMAGE" --timeout 1800
python3 -B scripts/test_gallium_compute_uniforms.py --sanitize --build "$OUT/compute-uniforms"
```

## FP32 boundary operands

The linked ESSL 3.20 `fp32-edges` dispatch reads 16 operand triples from
the original input SSBO. Each lane stores its rounded product, the sum
of that product and its bias under a precise consumer, and an explicit
FMA. The dual-CU GSS6/GJP6 run took 6,275 service cycles. All 48 words
matched, including both signs of cancellation, overflow before cancellation,
subnormal ties, the smallest normal, signed zeros, infinity, invalid
operations and signaling and quiet NaN inputs. The NaN result checked here
is the hardware's canonical 0x7fc00000. This is a device-specific bit check.

The independent oracle accumulates finite operands in integer units of
2^-298 and rounds to nearest, ties to even. It checks both original
allocations and all bytes outside the result window. Retirement and
acknowledged context cleanup passed. The test uses the existing linked
compute frontend and the [shared model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model).

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --fp32-edges --timeout 1800
python3 -B scripts/test_compute_owner_oracle.py
```

## Protected half packing

The shared Gallium NIR conversion lowers `packHalf2x16` and `unpackHalf2x16`
to integer and FP32 operations with round-to-nearest-even packing. The
original ESSL 3.10 compute shader ran on the assertion-enabled dual-CU
GSS6/GJP6 Verilator model at `84b1bf937`. An independent oracle matched 48
SSBO words from 16 invocations covering signed zero, subnormal and normal
boundaries, overflow, infinity and NaN payloads. The dispatch took 14,765
service cycles. Allocation guards, device retirement and context cleanup passed.

The Linux ASan/UBSan producer also linked an original ESSL 3.10 fragment
shader using both builtins. On the same dual-CU model, its protected
4×4 draw matched all sixteen RGBA32UI pixels. The four columns covered
rounding at the largest subnormal to smallest normal transition and
negative overflow to infinity. The original shader and memory guards,
GNY2 retirement and context cleanup passed. Default public GLES version
qualification remains pending.

Use the matching qualified shared model and controller source for compute.
Build the fragment producer in the pinned Mesa environment and generate the
profile using the [sample draw preflight](SAMPLE_RATE_SHADING.md#ordinary-gallium-sample-submission).
For the fragment replay, set `BRIDGE_JSON` to the Linux producer command
with arguments `--sample-half-packing-live /source/userspace/tests/native_sample_essl
{ipc}/profile.bin {ipc}`. Supply the exact `--bridge-container-name` for a Docker bridge.

```sh
python3 -B scripts/qualify_compute_checked_gather.py \
  --dut "$DUT" --half-packing --compiler-image "$MESA_IMAGE" --timeout 1800
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$OUT/build"
"$OUT/build/native-five-geometry" --sample-half-packing-preflight \
  userspace/tests/native_sample_essl "$OUT/profile.bin"
python3 -B scripts/native_sample_owner_controller.py --gallium-half-packing \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" \
  --joint-verilator-rtl "$DUT/rtl" --bridge-command "$BRIDGE_JSON"
```

## Protected normalized packing

Original ESSL 3.10 compute shaders exercised the signed and unsigned 2×16
and 4×8 packing and unpacking builtins. The assertion-enabled dual-CU
GSS6/GJP6 Verilator model at `84b1bf937` matched all 320 SSBO words from
the four 16-invocation dispatches. The input pairs covered saturation,
rounding ties and the most negative signed encodings. The unsigned and
signed 2×16 dispatches took 10,778 and 11,858 service cycles. The unsigned
and signed 4×8 dispatches took 15,284 and 17,402 service cycles. Allocation
guards, retirement and context cleanup passed in each case.

The Linux ASan/UBSan Gallium producer compiled and submitted original ESSL
3.10 vertex and fragment shaders for all four layouts. The same dual-CU
model matched all 128 RGBA32UI pixels across the eight 4×4 draws. The
packed word and both unpacked 2×16 components were checked. The 4×8
draws checked the packed word and unpacked X, Y and W. The oracle also
checked original program and index views, allocation guards, GNY2
retirement and context cleanup. Default public GLES version qualification
remains pending.

```sh
python3 -B scripts/qualify_compute_checked_gather.py \
  --dut "$DUT" --normalized-packing --compiler-image "$MESA_IMAGE" --timeout 1800
python3 -B scripts/test_tessellation_uniform_emit.py
```

Build the graphics producer in the pinned Mesa environment and prepare the
profile as in [ordinary Gallium sample submission](SAMPLE_RATE_SHADING.md#ordinary-gallium-sample-submission).
Choose `STAGE=vertex` or `fragment` and one of `pack-snorm2x16`,
`pack-unorm2x16`, `pack-snorm4x8` and `pack-unorm4x8`.

```sh
PYTHONPATH=scripts python3 -B -c 'import sys
from pathlib import Path
from test_gallium_compute_control_flow import write_normalized_packing_graphics_sources
write_normalized_packing_graphics_sources(Path(sys.argv[1]))' "$OUT/packing-shaders"
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$OUT/producer"
"$OUT/producer/native-five-geometry" --sample-normalized-packing "$STAGE" \
  "$OUT/packing-shaders/$STAGE/$CASE" "$OUT/profile.bin"
```

For device replay, set `BRIDGE_JSON` to the Linux producer command with its
last two arguments set to `{ipc}/profile.bin` and `{ipc}`. Mount the same IPC
directory writable and supply `--bridge-container-name` when using Docker.
The controller checkout must match the model's qualified RTL and native
executor sources.

```sh
python3 -B scripts/native_sample_owner_controller.py --gallium-normalized-packing "$STAGE" "$CASE" \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" \
  --joint-verilator-rtl "$DUT/rtl" --bridge-command "$BRIDGE_JSON" --timeout 1800
```

## Protected integer bitfields

Original ESSL 3.10 uses protected native integer operations for extraction,
insertion, reversal, population count and bit scans. The highest-bit lowering
propagates the most significant set bit toward the low bits and counts the
result. Native compute ALU sources reuse resident registers while each
instruction still stages all destination channels before writing them.

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` matched all 320
SSBO words across five sixteen-invocation dispatches. The inputs cover
zero-width and full-width fields, signed extension, zero, signed minus
one, the signed minimum and signed and unsigned bit searches. The shaders
fit the 512-word native limit. Input and output guards, retirement and
context cleanup passed for every dispatch.

| Original ESSL case | Service cycles |
| --- | ---: |
| Signed and unsigned extraction | 11,144 |
| Signed and unsigned insertion | 11,786 |
| Reversal and population count | 11,663 |
| Lowest-bit scan | 11,450 |
| Signed and unsigned highest-bit scan | 13,922 |

The pinned Mesa ASan/UBSan producer passed protected submission preflight
for five original vertex and five original fragment shaders. The same
dual-CU model independently matched sixteen RGBA32UI pixels in each of the
ten draws. The five cases for each stage covered field extraction and
insertion, reversal and population count, lowest-bit scan, signed highest-bit
scan and unsigned highest-bit scan. The oracles also verified the original
programs, guards, GNY2 retirement and context cleanup. The vertex programs
returned their results through a flat integer varying and exercised float
absolute value and truncating unsigned conversion on their input.
Default public GLES version qualification remains pending.

Use the matching qualified shared model and the
[sample draw preflight](SAMPLE_RATE_SHADING.md#ordinary-gallium-sample-submission)
to prepare the observed profile for the graphics producer.

```sh
python3 -B scripts/qualify_compute_checked_gather.py \
  --dut "$DUT" --integer-bitfields --compiler-image "$MESA_IMAGE" --timeout 2400
PYTHONPATH=scripts python3 -B -c 'import sys
from pathlib import Path
from test_gallium_compute_control_flow import write_bitfield_graphics_sources
write_bitfield_graphics_sources(Path(sys.argv[1]))' "$OUT/bitfield-shaders"
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$OUT/producer"
"$OUT/producer/native-five-geometry" --sample-integer-bitfields "$STAGE" \
  "$OUT/bitfield-shaders/$STAGE/$CASE" "$OUT/profile.bin"
```

For a device replay, give the producer the controller's `{ipc}/profile.bin`
and `{ipc}` as its last two arguments. Select the same stage and case with
`native_sample_owner_controller.py --gallium-integer-bitfields "$STAGE" "$CASE"`.

## Integer arithmetic in graphics stages

Three original ESSL 3.10 shader pairs ran through Mesa and Gallium on the
dual-CU GSS7/GJP6 resource model. Each case ran once in the vertex stage
and once in the fragment stage. Each 4×4 draw matched all four words of
every RGBA32UI pixel, byte guards, GNY2 completion and context cleanup.
These six draws check the Gallium path. They do not qualify the default
public GLES version.

The fragment shader used columns 0 through 3. The flat vertex result
used column 2 because both possible provoking vertices have X = −1.
Carry and borrow inputs included a sum of exactly 2³², unsigned underflow
and a subtraction without borrow. The same inputs tested opposite signed
and unsigned orderings across the sign bit. The final case returned the
absolute values and signs of (column − 3, column − 1).

```sh
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --gallium-integer-arithmetic carry-borrow minmax abs-sign
```

## Protected integer carry and borrow

The pinned Mesa frontend lowers original ESSL 3.10 `uaddCarry` and
`usubBorrow` to unsigned comparisons and wrapping arithmetic. Native
emitters implement the integer negation in the subtraction as a subtract
from zero.

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` matched 128
SSBO words from sixteen vector invocations in 14,348 service cycles. The
inputs include exact wraparound, equal operands, unsigned underflow and
values on both sides of the signed boundary. Both arithmetic results and
both flag vectors passed, along with the input and output guards, retirement
and context cleanup. The CPU tessellation and scalar geometry emitter
checks passed. Default public GLES version qualification remains pending.

```sh
python3 -B scripts/qualify_compute_checked_gather.py \
  --dut "$DUT" --carry-borrow --compiler-image "$MESA_IMAGE" --timeout 1800
python3 -B scripts/test_tessellation_uniform_emit.py
python3 -B scripts/test_native_geometry_emit.py
```

## Protected integer minimum and maximum

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` matched all
128 SSBO words from an original ESSL 3.10 compute shader in 13,661 service
cycles. The shader computed signed and unsigned minimum and maximum on
two-component inputs, including ties, zero and values on both sides of the
signed boundary. Input and output guards, retirement and context cleanup
passed. The graphics replay above also covered all four operations.

```sh
python3 -B scripts/qualify_compute_checked_gather.py \
  --dut "$DUT" --integer-minmax --compiler-image "$MESA_IMAGE" --timeout 1800
```

## Protected signed integer absolute value and sign

The pinned Mesa frontend lowers signed integer `abs` and `sign` into
negation and signed minimum and maximum operations. The lowering options
also prevent algebraic optimization from reconstructing the original opcodes.

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` matched all
128 SSBO words from an original ESSL 3.10 compute shader in 12,419 service
cycles. The shader clamps `INT_MIN` before taking the absolute value and
uses the original value for `sign`. The oracle checked negative, zero and
positive inputs, both buffer guards, device retirement and context cleanup.
The graphics replay above also checked negative, zero and positive values.

```sh
python3 -B scripts/qualify_compute_checked_gather.py \
  --dut "$DUT" --integer-abs-sign --compiler-image "$MESA_IMAGE" --timeout 1800
```

## Local validation

With the pinned actual Mesa and libdrm headers available, run on Linux:

```sh
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 \
OPENGPU_DRM_INCLUDE=/path/to/libdrm/include \
  python3 scripts/test_gallium_compute.py
CC='cc -fsanitize=address,undefined -fno-omit-frame-pointer' \
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 \
OPENGPU_DRM_INCLUDE=/path/to/libdrm/include \
  python3 scripts/test_gallium_compute.py
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 \
OPENGPU_DRM_INCLUDE=/path/to/libdrm/include \
  python3 scripts/test_driver.py
bash scripts/test_scripts.sh
```

Local GCC `-O2 -Werror` and ASan/UBSan runs passed 51 compute submissions and
54 waits each. The fixture links the actual Mesa parser,
registered callbacks, private pipe, library ioctl implementation and unchanged
kernel shader validator. Only OS/GEM/sync primitives are modeled. An independent
native-word CPU decoder checks every result and untouched guard for block
shapes 128×1×1, 8×4×4, 33×1×1, 1×128×1 and 5×3×7 over a 2×2×2 grid.
Changed shader constants change the actual compiled program and results.
An additional 20 compiler/validator/word-decoder cases cover 4860 work-items
across five boundary seeds and four local shapes, including 125-item and
105-item groups. They check comparison masks, arbitrary nonzero conditions,
three-source destination aliases and every guard without adding submissions.
Eight further shaders directly store all four comparison results: 4096 words
must equal exactly zero or `0xffffffff`, before any `UCMP` or bit extraction.
Ten predicate-specific malformed/unsupported cases retain the unchanged
caller output, register limit and 512-word sandbox on failure.

Coverage includes four 128 MiB views and full uint32 grids as bounded metadata
cases, malformed/unsupported TGSI, exact view bounds, held references,
cross-slot ownership transfer, fixed-block mismatch, disabled discovery,
14 allocation/map/bind/sync/submit/wait/status failure and recovery types in
both legacy and byte-view modes, and graphics shader/clear → compute → clear
context isolation. Final teardown
requires no live buffer, context, job, mapping, syncobj or exported sync fd.

The same CPU fixture separately checks eight buffer publication ranges,
including unaligned and page-crossing writes and a logical partial final
line in a larger padded GEM. A sparse 128MiB mapping tests its last byte and
full-range metadata while touching only two endpoint bytes. Nineteen invalid
map cases issue no ioctl. Read-only and texture isolation, six invalidate/
fence failure and recovery paths, retained job ownership after a wait timeout,
and preserved error reporting pass GCC and ASan/UBSan. These add 22 invalidate
attempts, 21 accepted jobs and 21 waits independently of the original 51
compute submissions/54 waits. This verifies the requested maintenance ranges
through the real callbacks, pipe and library; it does not measure hardware
maintenance latency or prove running Linux/GPU cache visibility.

These CPU fixtures establish compiler/submission behavior; the explicit Linux
qualification below separately exercises the running callbacks and ioctl chain.
Broader shader/API coverage, resource coexistence and ordering through those
APIs, and full H7/physical qualification remain open. The CPU fixture starts no
GPU, guest, frame or nightly job; `test_driver.py` includes it when the actual
Mesa headers are available on Linux.

## Explicit compiler-to-CU qualification

An opt-in preparation mode exports four additional **actual** callback/lib
submissions after the unchanged kernel validator accepts their shader BOs:

```sh
OPENGPU_MESA_DIR=/path/to/mesa-22.3.6 \
OPENGPU_DRM_INCLUDE=/path/to/libdrm/include \
  python3 scripts/test_gallium_compute.py --artifacts /tmp/gallium-cu-inputs
```

The output directory must be new. Each capture contains the actual padded
shader words, TGSI tokens, kernarg bytes and ioctl grid/local/view metadata;
`manifest.properties` pins every file. Default invocation still performs
51 compute submissions/54 waits. Export mode adds four submissions/four waits
and independently checks both healthy shaders with the CPU word decoder. Its
modeled OS fault status is not evidence of a GPU fault.

`QualifyGalliumComputeStorage` is an explicit local `@DoNotDiscover`
qualification, excluded from routine PR/nightly GPU cases. It uses one real
default 16-lane/8-warp CU, native SRAM, FPU and default caches, real instruction
fetch/initialization, checked storage and Sv32, with sparse lower RAM. It
consumes the captured words and metadata without replacing the exported grid.
Two healthy 2×1×1 grids with 8×4×4 and 5×5×5 local sizes, separated by exact
three-byte bounds and denied-PTE tasks, retain four independent 128MiB views (except the
intentional three-byte negative view). Four actual kernel admissions dispatch
six workgroups/48 warps. Every healthy result, write ACK and untouched guard is
checked; fault retirement requires eight unique physical warp traps, held
completion/drain and subsequent fresh-root reuse. Instruction/vector SATP
remain stable throughout each active task.
The actual exported shaders include all four comparisons and `UCMP`, with
mixed lane predicates and overlapping source/destination swizzles. The fresh
125-item group still uses eight physical warps; its last warp has thirteen
active lanes. Expected traffic comes from the captured grid/local sizes:
256 reads/768 writes for A, 250 reads/750 writes for B.

After CPU preparation and within an explicitly allocated native-model window:

```sh
artifact_sha=$(shasum -a 256 /tmp/gallium-cu-inputs/manifest.properties | cut -d' ' -f1)
GPU_SIM_DEBUG=1 sbt -J-Xmx3G -J-XX:ActiveProcessorCount=2 -J-XX:+ExitOnOutOfMemoryError \
  -Dopengpu.galliumComputeStorageQualification=1 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simCcache=off \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  'set Test / unmanagedSources := Seq(baseDirectory.value / "src/test/scala/opengpu/testutil/GpuSim.scala", baseDirectory.value / "src/test/scala/opengpu/core/QualifyGalliumComputeStorage.scala")' \
  "Test / runMain opengpu.core.QualifyGalliumComputeStorage --artifacts /tmp/gallium-cu-inputs --manifest-sha256 $artifact_sha --reports /tmp/gallium-cu-reports"
```

The hard limit is 131072 cycles per parent/524288 total, with one model and no
automatic retry. All four predicate tasks passed on one fresh native model,
totaling 89320 cycles and 506 healthy work-items:

| Parent | Native words | Cycles | Data reads | Writes / ACKs | Unique warp traps |
| --- | ---: | ---: | ---: | ---: | ---: |
| Healthy A | 210 | 42935 | 256 | 768 / 768 | 0 |
| Exact three-byte bounds | 210 | 2365 | 0 | 0 / 0 | 8 |
| Denied Sv32 PTE | 210 | 2451 | 0 | 0 / 0 | 8 |
| Fresh healthy B | 208 | 41569 | 250 | 750 / 750 | 0 |

The second seed legally lowers to two fewer instructions; both actual outputs
also passed the independent CPU decoder. Requests encountered backpressure;
replies were delayed and selected out of order. Response-ready stalls were
0, 1, 0 and 1 cycles in table order; extended response-backpressure
qualification remains open. Traps were held for nine
cycles, public completion for thirteen, and every accepted write was ACKed
before completion. The lower port retains 64-byte lines and four-bit IDs:
base traffic allocates IDs 0–3 dynamically; storage descriptor/data/PTW uses
8/9/10. The native FPU backend is present; this workload exercises integer
instructions.

This qualifier establishes direct-CU execution of compiler output. It does not
exercise the running Gallium/Linux ioctl chain or L2/CPU visibility; those have
the separate bounded witness below. Cross-CU/cross-domain ordering, four-CU
whole-product execution, API resource coexistence, full GLES3.1, physical
qualification and H7 completion remain open. The sparse backing proves full
descriptor authority and touched bytes without traversing the complete
512MiB range.

## Explicit headless Linux qualification

`userspace/examples/gallium_compute.c` uses the real screen and compute
callbacks, private pipe and library against a DRM device. Its five
compute parents are producer/consumer at local8×4×4/grid2×1×1, an exact
three-byte input fault, then fresh producer/consumer contexts at
local5×5×5/grid2×1×1. Four distinct 128MiB GEMs retain full view authority.
The final item selects the actual last word with `UCMP`; other items use the
prefix. CPU initialization/readback touches only an 8192-byte prefix and
64-byte tail per GEM. Full allocation/security zeroing still covers 512MiB.
The producer completes before the consumer, with no intervening CPU source
write. This targets synchronous original-GEM visibility, not a forced pending
reservation wait. `PIPE_CAP_COMPUTE` remains zero.

On Linux/AArch64, with an existing configured Mesa 22.3.6 AArch64 build:

```sh
python3 scripts/build_gallium_compute_runtime.py \
  --mesa-source /path/to/mesa-22.3.6 --mesa-build /path/to/mesa-build \
  --out /tmp/new-gallium-runtime --run-preflight --sanitize-preflight
```

The isolated builder compiles the eight current application/production units
and reads real Mesa auxiliary/util/format/C11 archives. It does not stage,
reconfigure or rebuild the shared Mesa tree. The final static AArch64 ELF
linked seven required real Mesa helpers, with no shared-library dependency,
uploader/OS/TGSI stubs or CPU word decoder. The ordinary link trace selected
29 actual Mesa objects; their original Ninja dependencies included generated
sources/headers and were current. No GLSL/NIR compiler archive was needed.

The actual ELF's device-free preflight passed the unchanged kernel validator
for four programs of 161/210/160/208 words, plus short-kernarg and illegal-word
rejection. A separate ASan/UBSan CPU decoder/emitter executable checked all
1012 producer/consumer item executions and every prefix/tail guard, including
the true final word and thirteen active lanes in the last 125-item warp.
Local compilation/linking used one CPU and 768MiB. The original default
51-submission/54-wait fixture is unchanged.

The actual static executable also passed its DRM path on Linux 7.2, using the
current production module and one fresh `EmitNativeLinuxResourceGuest` model.
The model has two default 16-lane/8-warp CUs, 128-item capacity, native SRAM,
FPU, default caches/L2, 32-byte lower AXI and all compute resource services.
This integer workload exercises four SSBOs through the real Mesa callbacks,
private pipe, library ioctl, kernel validator, MMIO submission, Sv32 and
checked storage. It does not substitute a word interpreter or fake OS in the
guest.

| Parent | Native words | Local size | Grid | Observed result |
| --- | ---: | --- | --- | --- |
| Producer, seed `0x12345` | 161 | 8×4×4 | 2×1×1 | 256 results and guards pass |
| Consumer, original GEMs | 210 | 8×4×4 | 2×1×1 | 256 results and guards pass |
| Exact three-byte input | 210 | 8×4×4 | 1×1×1 | public `EIO`, new fault identity, guards intact |
| Fresh producer, seed `0xffffffff` | 160 | 5×5×5 | 2×1×1 | 250 results and guards pass |
| Fresh consumer, original GEMs | 208 | 5×5×5 | 2×1×1 | 250 results and guards pass |

Each readback checks all 8256 bounded prefix/tail words against an independent
C formula, including unchanged guards. The last item accesses offset 134217724
in every full-size view. Five compute submissions account for nine metadata
workgroups/72 metadata physical warps, 1012 healthy producer/consumer item
executions and 506 distinct result items. The public Linux interface does not
observe individual warp traps or scheduling. The observer verifies the actual
GCR1 two-CU/native-capacity profile and lifecycle peak of two active CUs; this
peak is not attributed to a particular resource kernel. Both epochs publish
33024 CPU bytes in 516 complete maintenance-line envelopes, rather than
traversing 512MiB of GPU maintenance. Full GEM allocation/security zeroing is
retained.

The single guest exited zero after normal powerdown in about 200 seconds,
with peak owned RSS 0.94 GB and unchanged input identities. This is qualification
wall time, not hardware execution time or an FPS measurement. The fresh native
build used one compiler worker and explicit 3GiB/two-CPU Java arguments, with
peak aggregate owned RSS 5.37 GB. The final serial/host checks include exact
fault status/sequence/command identity, fresh contexts after failure, all word
oracles and normal shutdown. No retry, extra guest or frame was required.

To reproduce outside routine CI, use a configured Linux 7.2/AArch64 kernel and
matching compiler, real Mesa archives, ARTI with the 256-bit memory bridge,
existing QEMU link objects/firmware, and the pinned SRAM submodule. Use new,
private module/model/rootfs output directories. Build the production module:

```sh
make -f "$kernel_source/Makefile" O="$private_prepared_objtree" \
  M="$absolute_driver_copy" MO="$new_module_out" ARCH=arm64 \
  CROSS_COMPILE="$cross_prefix" \
  'KCFLAGS=-DOPENGPU_DRAW_WAIT_MS=900000 -DOPENGPU_FENCE_SLICE_MS=4 -DOPENGPU_DEFAULT_WIDTH=16 -DOPENGPU_DEFAULT_HEIGHT=16' \
  -j1 gpu_drv.ko
"${cross_prefix}gcc" -static -O2 -Wall -Wextra -Werror \
  -DARTI_TEST_HOLD_SECONDS=1 driver/tests/arti-linux-init.c -o "$rootfs/init"
cp "$new_module_out/gpu_drv.ko" "$rootfs/arti_driver.ko"
cp /tmp/new-gallium-runtime/gallium_compute "$rootfs/opengpu_drm_test"
```

Create `proc`, `sys`, `dev` and `tmp` directories in that rootfs. Copy the
matching `backlight`, `drm`, `drm_kms_helper`, `drm_dma_helper`, `gpu-sched`,
`drm_exec` and `drm_client_lib` modules as `arti_dep_NAME.ko`; list their absolute
rootfs names, in that order, one per line in `arti_driver_deps`. Package and
build the explicit model:

```sh
(cd "$rootfs" && find . -print0 | cpio --null -o --format=newc) | gzip -n9 > "$initramfs"
PYTHONPATH="$arti_root/src" OPENGPU_NATIVE_LINUX_RESOURCE_QUALIFICATION=1 \
  python3 scripts/build_arti_native_compute_model.py --run \
    --qemu-build "$qemu_build" --arti "$arti_root" \
    --sram "$sram_root" --firmware "$qemu_firmware" --dtc "$dtc" \
    --output "$new_model_out" --flashsim "$FLASHSIM_DIR"
```

Within an explicit guest window, retain the original process handle, enforce
a 7200-second outer timeout and 8GiB aggregate task RSS cap, and run exactly once:

```sh
qemu="$(python3 -B scripts/arti_flashsim.py "$new_model_out/qemu-system-aarch64")" || exit 1
env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin LANG=C LC_ALL=C TZ=UTC \
  ARTI_NATIVE_REQUIRE_TWO_CUS=1 "$qemu" \
  -machine virt -accel tcg -cpu cortex-a53 -m2048M -L "$qemu_firmware" \
  -display none -monitor none -serial "file:$serial_log" \
  -kernel "$kernel_image" -initrd "$initramfs" -dtb "$new_model_out/guest.dtb" \
  -append 'console=ttyAMA0 cma=768M@0x60000000'
```

Require the ordered producer/consumer, exact-fault and fresh-reuse `PASS`
markers, final `GALLIUM_LINUX_RUNTIME` counts, normal Linux powerdown, observer
`actualProfile=true peakActiveCUs=2 status=PASS`, exit 0, unchanged input hashes
and no remaining owned process. The module's 900000ms fence timeout is fixture
configuration; it does not change production defaults. This legacy
fixture uses `PIPE_CAP_COMPUTE=0` and its original resource limits.

This proves bounded synchronous visibility of original GEM storage through
running Linux and actual hardware. It does not force a pending reservation
wait or establish arbitrary cached cross-domain barriers. Uniform, texture,
image, counter and shared-resource coexistence through Gallium, broader
compiler/GL/GLES APIs, four-CU product execution, physical qualification and
full H7 remain open. No regular PR/nightly GPU case is added.

## Explicit GLSL/uniform/control-flow Linux application

`userspace/examples/gallium_compute_glsl.c` is a separate headless application.
It compiles the five authored ESSL 3.10 sources in `examples/glsl_compute`
through actual Mesa GLSL, NIR and TGSI, then uses the real Gallium callbacks,
state-tracker UBO/SSBO mapping, private pipe and DRM library. It does not create
an EGL/GL context or enable `PIPE_CAP_COMPUTE`. The default TGSI runtime and
51 compute-submission cases remain. With current cache publication, the
callback fixture records 62 waits before indirect cases. In both legacy
and byte-view modes, a barrier during a pending timeout preserves the
private context and reports EIO through a different debug ID slot from
launch failures. The CPU callback deliberately overwrites errno. The
caller still observes EIO. The [public GLES replays](DEBUG_MESSAGE_LOG.md#compute-driver-errors)
check filtering and recovery through Mesa.

Each program retains 1024 default components, twelve 16KiB UBOs and four
128MiB SSBO views. Producer and consumer use distinct uniform values. Both
arms of their mixed-lane `if/else` contain a real storage operation; the last
item addresses the final word of every SSBO. The fault program selects odd
lanes and performs an invalid full-width default-uniform access before its
only output store. Its original API buffer bindings are mapped by actual
`st_bind_cs_ssbos`; native masks `reads=8,writes=1` are not API binding numbers.
Fresh reuse explicitly creates new pipe contexts.

The current CPU gate passes GCC `-O2 -Werror`, ASan/UBSan on the new application
frontend/cleanup and separate decoder, and the actual kernel word validator:

| Program | Local items / grid | Native words | TGSI temporaries |
| --- | --- | --- | --- |
| Producer 1 | 128 / 2×1×1 | 473 | 5 |
| Consumer 1 | 128 / 2×1×1 | 507 | 5 |
| Selected fault | 128 / 1×1×1 | 426 | 4 |
| Fresh producer | 125 / 2×1×1 | 473 | 5 |
| Fresh consumer | 125 / 2×1×1 | 507 | 5 |

The independently decoded actual words match every bounded output and guard:
8256 words per parent, including each view's final word, and 1012 healthy item
executions. The CPU fault check prevents invalid dereferences; it does not
model hardware job cancellation, warp trap order or drain. Prebuilt Mesa
archives are not fully sanitizer-instrumented. The guest ELF includes no CPU
decoder, modeled OS/GEM boundary or TGSI parser substitute. Its real dynamic
loader and transitive library closure are recorded and copied to
`runtime-rootfs` by the builder. The matching current Linux 7.2 ARM64 module
compiles against the prepared kernel without reconfiguring it.

The software refresh onto `65dfd2cb` rebuilt the actual ARM64 application and
its eight changed compiler/callback/winsys inputs. All thirty exported program
files remain byte-identical; the newly linked ELF is a distinct 22,848,000-byte
artifact. Relevant GCC and ASan/UBSan callback, uniform, control-flow and buffer
checks pass. The composed kernel fixture now extracts the production command
event initializer, including both event fields, instead of leaving them
uninitialized in a partial mock. Its full buffer sanitizer check and direct
uniform GCC/sanitizer checks pass with all completion assertions retained.
Production module sources are unchanged by this software refresh.

Run this explicit CPU-only builder in a matching AArch64 Linux environment
with the actual configured Mesa objects and exact privately staged checked
`nir_lower_io.c`. It writes a fresh private directory and opens no DRM device:

```sh
python3 scripts/build_gallium_compute_runtime.py --glsl-control-flow \
  --mesa-source "$mesa_source" --mesa-build "$mesa_build" \
  --mesa-nir-lower-io "$private_checked_nir_lower_io" \
  --drm-include "$drm_headers" --cc gcc --cxx g++ \
  --out /tmp/new-glsl-runtime --run-preflight --sanitize-preflight
```

The focused composed buffer and command-initialization checks are also CPU-only:

```sh
export OPENGPU_MESA_DIR="$mesa_source" OPENGPU_MESA_BUILD="$mesa_build"
export OPENGPU_DRM_INCLUDE="$drm_headers"
export OPENGPU_MESA_LINK_LIBS='/lib/aarch64-linux-gnu/libz.so.1 /lib/aarch64-linux-gnu/libexpat.so.1'
python3 scripts/test_gallium_buffer_flow.py --build /tmp/new-buffer-san \
  --mesa-nir-lower-io "$private_checked_nir_lower_io" --sanitize
python3 scripts/test_compute_uniform_flow.py
CC='gcc -fsanitize=address,undefined -fno-omit-frame-pointer' \
  ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  python3 scripts/test_compute_uniform_flow.py
```

For a later explicitly authorized guest, copy the actual new
`gallium_compute_glsl` ELF to `/opengpu_drm_test`, the five authored `.comp`
files to `/opengpu_glsl_sources`, and its recorded `runtime-rootfs` closure
into the rootfs. Use the same prepared Image/dependency modules and explicit
two-CU `EmitNativeLinuxResourceGuest` factory described above. The full-size
GEM allocation/security zeroing is still 512MiB; CPU publication touches only
33024 SSBO bytes in 516 maintenance-line envelopes per epoch. Every dispatch
also snapshots all thirteen constant buffers; that existing GUM1 publication
is not elided. The producer check performs pure mapped CPU reads and the
intervening uniform updates do not rewrite or invalidate the original SSBOs.
Current winsys code separately retains writable resources and invalidates their
complete declared ranges at per-context publication boundaries, including a
later launch or teardown. The producer and consumer have distinct contexts;
this does not establish a forced cross-context publication barrier or a chain
without GPU cache maintenance. The fault must preserve all bounded outputs;
successful fresh reuse must follow it in explicitly new contexts.

The CPU-only result above precedes the later
[bounded two-CU Linux / ESSL resource validation](COMPUTE_SHARED_PROTECTION.md).
That actual guest passes all five parents with complete public PFN/private PTE
joins using a private privileged-pagemap observation kernel. Nine workgroups
and 72 physical warp invocations remain launch metadata, not a runtime per-warp
observation. The native model and guest remain outside routine CI.
Full API/compiler support including loops/break, concurrent full
resource coexistence, forced dependency waits, general cached cross-domain
ordering, four-CU product execution, physical qualification and full H7 remain
open.

## Optional physical-layout qualification tools

The explicit ResourceGuest builder includes a disabled-by-default memory
observer. `ARTI_NATIVE_MEMORY_PROOF` enables it and names a fresh output
directory; `ARTI_NATIVE_RAM_BASE` and `ARTI_NATIVE_RAM_END` must describe the
actual RAM interval verified independently from QEMU argv and the DTB. These
variables do not change guest RAM, RTL, cache policy or memory responses.

The hook samples pins after low-clock evaluation, before ARTI consumes
responses and before the rising edge. It independently pairs accepted MMIO
AW/W and records successful B/R, SATP, staged submission and POP transactions.
Lower 32-byte AXI requests/responses retain IDs, burst shape, byte strobes and
accepted-beat counts, including split AW/W, held offers and legal response
reordering. API timeout return values do not establish acceptance. Outstanding
transactions or a valid unaccepted channel prevent a drained terminal record.

Immediately before each private compute SUBMIT edge, the observer reads the
root and every linked L1 page through the existing read-only guest-RAM callback.
It validates the current private Sv32 format, RAM/32-bit bounds, unique table
pages and the 384-table limit. Raw 4096-byte table files and staging metadata
are saved separately from `events.jsonl`. Snapshot files are provisional until
the later successful MMIO B and final drained terminal; they do not prove
hardware command completion. No BO payload is read by this page-table walk.
Observer callback bytes and actual DUT read/write bytes have separate counters.

The GLSL application's optional `OPENGPU_QUALIFICATION_PAGEMAP=1` mode reads
`/proc/self/pagemap` for all pages of its four public SSBOs and twelve UBOs.
It maps them READ-only, does not dereference BO data and does not publish or
invalidate them. Lossless contiguous PFN runs identify actual resource handles
and API bindings; a separate record preserves the real per-program native SSBO
slot mapping. UBO labels are global API bindings 24..35; their program-local
CB order comes from actual frontend reflection, not from the label or handle.
Hidden PFNs, missing/swapped pages, short reads or physical-range
violations fail closed. Partial stdout records are not a layout proof. The
internal default-uniform upload GEM is not exposed as a public BO. Job-private
metadata/default CB snapshots have no pagemap labels; their installed mappings
must instead be checked against the captured page tables.

The focused CPU checks pass GCC `-O2 -Wall -Wextra -Werror`, ASan/UBSan,
35 observer checks and 15 pagemap checks. They cover all 384 L1 tables, two-beat
traffic, independent AW/W, stalls, errors, drain, 4GiB boundaries and all-page
128MiB metadata without allocating or touching a 128MiB payload. They also
exercise the actual ARTI generator's insertion point, a synthetic-pin adapter,
and syntax-check the app against configured Mesa headers. They do not link a
new app ELF, elaborate RTL, instantiate a model or run a Linux guest. Run them
explicitly in one CPU/768MiB with source/tool trees mounted read-only:

```sh
python3 scripts/qualification/check_guest_memory_observer.py \
  --out /tmp/new-observer-checks --arti-root "$arti_root" \
  --mesa-source "$mesa_source" --mesa-build "$mesa_build" \
  --drm-include "$drm_headers"
```

A later authorized qualification must rebuild the app with this source and
enable both sides with matching RAM bounds, for example for the existing
2GiB profile:

```sh
# In the guest, before executing the newly linked application:
export OPENGPU_QUALIFICATION_PAGEMAP=1
export OPENGPU_QUALIFICATION_RAM_BASE=0x40000000
export OPENGPU_QUALIFICATION_RAM_END=0xc0000000
# On the host, for the separately authorized QEMU invocation:
export ARTI_NATIVE_MEMORY_PROOF="$fresh_proof_directory"
export ARTI_NATIVE_RAM_BASE=0x40000000
export ARTI_NATIVE_RAM_END=0xc0000000
```

Actual qualification still requires joining every expected BO page/PFN to its
installed GPU VA/PTE, checking permissions and consumed endpoints, successful
public command/fault/fresh-reuse oracles, normal shutdown and unchanged inputs.
This CPU-only tooling result proves neither actual allocation/CMA headroom nor
guest layout, hardware ordering, resource coexistence, physical qualification
or full H7. Product capacities and API capability declarations are unchanged.

## Mesa version query

### Default GLES uniform blocks with compute discovery

Mesa 22.3.6 uses the compute stage's indirect constant addressing capability
when deciding whether to expose uniform blocks for the context. Gallium now
reports this capability when the native compute uniform path is discovered.
The compiler supports dynamic element addresses within the bound constant
buffer.

The Linux ASan/UBSan preflight used graphics and compute discovery from the
same assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937`. The
protected vertex and fragment sampler paths, attachmentless draw support,
texture gather, multisample views and compute limits qualify the shader
capabilities used for default GLES 3.1 negotiation. The graphics-only
profile continues to report GLES 3.0. Both profiles keep twelve uniform
blocks per vertex and fragment stage with a 16 KiB block limit. Mesa
observes 128 compute invocations per workgroup, four compute SSBOs, one
compute atomic-counter buffer and four compute images. The combined
profile reports OpenGL ES 3.1 and GLSL feature level 1.30, with arrays of
arrays, packing and integer functions.
[Public texture replay](TEXTURE_GATHER_ISA.md#public-gles-31-buffer-multisample-and-gather-textures)

Set `DUT` to the qualified GSS6/GJP6 build. The preflight reads its graphics
and compute capabilities, builds the sanitizer-enabled pinned Mesa producer
and queries the default context with version and extension overrides unset.

```sh
python3 -B scripts/qualify_compute_checked_gather.py \
  --dut "$DUT" --gles-version-preflight --compiler-image "$MESA_IMAGE"
python3 -B scripts/test_gallium_resource_shapes.py
```

### Public GLES 3.1 compute texture replay

The default Mesa 22.3.6 GLES 3.1 context compiled an ESSL 3.10 shader and
submitted one `glDispatchCompute` with four invocations. `glTexBufferRangeOES`
bound 65,536 RGB32UI texels starting four bytes before a page boundary.
The shader combined `textureSize` and first- and last-texel fetches with
`textureGatherOffset` at a constant offset on a 2×2 RGBA8UI texture.
The Linux ASan/UBSan preflight confirmed protected admission of the two original
texture views and the pending fence.

The assertion-enabled dual-CU GSS6/GJP6 model at `84b1bf937` replayed the
original command. The oracle verified the executable program, the original
Sv32 texture pages outside the command's writable ranges, and all 16 output
words in the original SSBO. The output used buffer values 11 and 37, a
reported size of 65,536, and gather values 27 and 43. The command retired
after 15,603 service cycles. Allocation guards and observed context cleanup
passed.
The producer also imports the returned union memory into the original GEM and reads the SSBO back through the public `glMapBufferRange` API; all 16 words matched. Write publication through a second dispatch remains pending. The signed RGB32I variant and the floating-point RGB32F variant replay through the same public compute path on the shared model at `2e92b1948`; the float dispatch stores `floatBitsToUint` of the first and last texels (11.0 and 37.0) with the same 65,536-texel range, gather results, API readback, guards, retirement and cleanup. The integer border-color variant binds the gather texture with clamp-to-border wrapping and border color `{77, 88, 99, 111}`; a `(2, 2)` gather offset selects the border texel for all four taps, and the dispatch retired in 12,399 service cycles with the same guards and cleanup. The multisample-array variant stores `GL_TEXTURE_2D_MULTISAMPLE_ARRAY_OES` through `GL_OES_texture_storage_multisample_2d_array` and fetches `sampler2DMSArray` samples selected per lane by layer and sample, seeded in the original allocation; it retired in 11,772 service cycles.

Use a qualified shared GSS6/GJP6 model and the pinned Linux Mesa compiler image.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-compute --compiler-image "$MESA_IMAGE" --timeout 5400
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-compute-f --compiler-image "$MESA_IMAGE" --timeout 5400
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-compute-border --compiler-image "$MESA_IMAGE" --timeout 5400
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles31-compute-msaa --compiler-image "$MESA_IMAGE" --timeout 5400
```

Use `--public-gles31-compute-preflight`, `--public-gles31-compute-f-preflight`, `--public-gles31-compute-border-preflight` or `--public-gles31-compute-msaa-preflight` for the host submission check.

The [per-lane loop case](SIMT_INSTRUCTION_CONTROL.md#checked-textures-before-a-compute-loop)
uses these same inputs to control divergent exits, conditional stores and
buffer publication through the public GLES 3.1 context.

### Legacy version queries

The sanitizer-enabled `test_gallium_compute_control_flow.py` run calls the
pinned Mesa state tracker's DRI version query using the real OpenGPU Gallium
screen and modeled Linux queries. With Mesa version overrides unset, it
reports no desktop core version, desktop compatibility 1.3, ES1 1.1 and
ES 2.0. Mesa's GL extension-string generator also omits
`GL_ARB_compute_shader` from the desktop compatibility and GLES2 profiles.
The test covers Mesa capability calculation and extension-string generation.

The framebuffer-blit guest binary has a capability-only mode. It opens the
OpenGPU GBM device, checks that its EGL config offers GLES 2 and creates a
GLES 2.0 context. It verifies the GL version and extensions, and expects
`EGL_BAD_CONFIG` when the same config is used to request GLES 3.1.
The AArch64 probe passed in a Debian 12 arm64 guest with a fresh 64×64
`GpuHostSystemAxi` model from the RTL at OpenGPU `8a1919172`. The emitter used
two compute CUs with sixteen lanes and eight warps each, the legacy graphics
path and a 32-byte AXI interface. FlashSim `670b3a9` generated the
assertion-enabled model. The linked ARTI bridge used `f1b2c29`.
Linux 7.2 discovered hardware ABI 11 and registered OpenGPU DRM. Mesa 22.3.6
reported OpenGL ES 2.0. The probe, the staged DRI library and the kernel module
matched the fresh AArch64 build. The guest powered down normally and QEMU exited
zero. The complete 640×480 owner has its own execution qualification.

Select CIRCT and its loader environment as described in the
[FlashSim compiler prerequisite](OWNER_FULL_FACTORY_REPRODUCTION.md#flashsim-compiler-prerequisite).
Use the following RTL emission and FlashSim profiles for the capability probe,
then link the model into the ARTI QEMU build.

```sh
sbt -J-Xmx7G -J-XX:ActiveProcessorCount=2 \
  "runMain opengpu.elaboration.EmitGpuTop $RTL --frag-core --vert-core --width 64 --height 64 --compute-units 2 --cu-lanes 16 --cu-warps 8 --memory-axi-data-bytes 32"
PYTHONPATH="$FLASHSIM_DIR" FLASHSIM_PREFLATTEN_WIRES=1 FLASHSIM_GC_POLICY=defer \
  FLASHSIM_COMMIT_PARTS=8 python3 -B -m flashsim arti-model \
  "$RTL/GpuHostSystemAxi.sv" -o "$MODEL" --frontend circt --assertions
```

Install the matching OpenGPU DRI libraries and probe in the guest and leave the
Mesa overrides unset:

```sh
OPENGPU_GL_COMPUTE_CAPS_ONLY=1 LD_LIBRARY_PATH=/root LIBGL_DRIVERS_PATH=/root \
  /root/opengpu_gl_framebuffer_blit.bin
```
