# Fixed-resource shader scaling

The parallel legacy renderer can size fragment workers independently of its
physical CU pool. `SharedCuShaderConfig.fragmentWorkerCount` and the matching
`GpuHostSystemAxi` argument select 1–16 workers. Zero preserves automatic sizing:
one worker per CU in parallel mode, or one worker in serial mode. An explicit
count requires parallel shared graphics. Native typed/binned profiles retain
their existing clients and reject this override.

The elaborator exposes `--fragment-workers N` with `--frag-core`,
`--shared-graphics` and `--parallel-graphics`. It cannot be combined with
`--binned-tile-jobs`. No software descriptor or register layout changes.

In parallel mode, each worker has two guarded fragment scratch banks and eight staging credits.
The shared staging window rounds the total to a power of two; the word-memory
namespace also reserves the existing DMA IDs. The explicit upper bound keeps
the credit count within the event counters. Task tags must represent every
worker plus the vertex client. Bank counts must fit the existing resource word.

`SHADER_CONFIG` at 0x158 reports physical executors and scratch banks separately.
Drivers must allocate the advertised bank count rather than twice the CU count.
The current driver/userspace helpers already follow that rule. Four workers
retain eight banks, 32 staging credits and 64 kernel-word IDs across 1/2/4 CUs.
Three workers use six banks; a single worker may feed a larger CU pool.

## One to two CUs with a fixed shader workload

The shared renderer used the production RTL and memory fixture from
[`06947318d`](https://github.com/OpenGPGPU/OpenGPU/commit/06947318dfb373d869039305d4956529b4dcdb05).
It ran the same 64×64 draw and 64-loop integer fragment program with
the runtime ABI, vertex stage and FPU backend enabled. Both
configurations used four workers, eight scratch banks, 128-thread batches,
64 output credits and the same 256-set, four-way L2. The 512-bit AXI model
used a two-cycle read delay and a twelve-cycle write acknowledgment delay.
The shader words, draw record and fixed settings matched. Both runs checked
all color, depth and scratch guard words and reached four active workers.

| CUs (16 lanes × 8 warps each) | Service clocks | Busy CU clocks | Idle CU clocks | Output blocked | OM stalls | Staging blocked |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 384,518 | 382,272 | 2,246 | 2,473 | 583 | 4 |
| 2 | 194,308 | 381,751 | 6,865 | 4,447 | 1,311 | 5 |

The measured speedup was **1.979×**. The dual-CU run took 2,049 clocks
more than half the single-CU time. Summing dispatcher busy bits across CUs
shows 521 fewer busy CU clocks and 4,619 more idle CU clocks. Their net
difference divided by two accounts for the gap. Output blocking and OM
stalls increased while staging stayed below six blocked clocks. These
counters can overlap. They do not assign every idle clock to a single cause.
The test uses the legacy shared renderer. Native tile and texture scaling,
external bandwidth and the product frame budget require separate measurements.

Run both configurations together. The qualifier rejects a missing case,
changed draw or incomplete image check.

```sh
sbt -J-Xmx6G -J-XX:ActiveProcessorCount=2 -Dopengpu.productQualification=0 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 -Dopengpu.simHierarchy=GpuComputeUnit \
  'Test / runMain opengpu.system.QualifyTwoCuShaderScaling --reports .artifacts/scaling-reports'
```

## Measurements and interpretation

Changing worker count with CU count also changes front-end buffering, samplers
and staging resources. Such a comparison does not establish fixed-resource CU
scaling. For a fixed comparison, retain the same shader binary, image, batch
capacity, worker count, scratch layout, OM settings, L2/cache geometry, AXI beat
width and response delays. Per-CU execution and private caches scale with CUs.
L2 load-miss slots, store credits and request-queue depth remain fixed. Per-CU
request tags and coherence metadata grow with the pool; this is not a claim of
identical non-CU logic area.

The existing arithmetic probe has an explicit qualification mode:

```sh
sbt -J-Xmx6G -Dopengpu.simJobs=4 \
  -Dopengpu.scalingFragmentWorkers=4 \
  -Dopengpu.scalingCuCounts=1,2,4 \
  -Dopengpu.scalingMinSpeedup=3.2 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.system.ArithmeticCoalescedWideAxiSharedGraphicsSpec'
```

It uses identical 64x64 images, 16 lanes/eight warps per CU, uncapped 128-thread
batch capacity, four workers/eight banks and the same 64-loop integer shader. The OM,
texture/staging clients, 512-bit memory port, L2 geometry and response delays
remain fixed. Every pixel, depth word and scratch guard is checked. Qualification
requires all three configurations to complete and compares one-CU cycles with
four-CU cycles against a target of at least 3.2x. Filtering away a configuration
cannot produce a qualification pass. The ordinary suite retains its original
automatic-worker 1/4-CU cases unless these properties are explicitly set.

The 2026-10-22 qualification passes the 3.2x target with **3.374x** scaling.
All three exact image/depth/scratch checks pass, and the invariant check confirms
the same shader, draw and non-CU resource configuration.

| Physical CUs | Cycles | Active CU-cycles | Peak active CUs / workers |
| --- | ---: | ---: | ---: |
| 1 | 382,860 | 381,166 | 1 / 4 |
| 2 | 193,556 | 381,409 | 2 / 4 |
| 4 | 113,483 | 381,435 | 4 / 4 |

The four-CU pool is active for 84.0% of its available CU-cycles. Its four workers
accumulate 43,877 idle, 5,371 write, 18 launch, 381,471 run, 1,301 read and 21,894
emit worker-cycles. Output blocking occurs for 15,295 cycles, OM stalls for
13,134 and staging blocking for 32. These overlapping counters explain retained
front-end/output overhead; they must not be added as independent stall time.
This is a measured result for this workload, not a general scaling guarantee.

This is a shader-bound legacy-renderer cycle comparison. It does not establish
native renderer concurrency, elapsed time at a qualified whole-host clock,
balanced-resource scaling, bandwidth saturation, a product frame budget or H0–H8
completion. Preserve the separate textured workload and its measured limits.

Routine ownership regressions use 16x16 images, four lanes/two warps and two
arithmetic loops. They cover four workers with 1/2/4 CUs, a three-worker/two-CU
profile, and one worker with four CUs. Run them with:

```sh
sbt -Dopengpu.simJobs=4 'set Test / parallelExecution := false' \
  'testOnly opengpu.system.FixedFragmentWorkersSpec opengpu.system.NonPowerFragmentWorkersSpec opengpu.system.UnderfilledFragmentWorkersSpec'
python3 scripts/test_analyze_shared_graphics_trace.py
```

Optional raw traces belong under `.artifacts/` through `WIDE_GRAPHICS_TRACE_DIR`.
Metadata includes the actual worker count and checked scratch layout. The
analyzer checks each interval against workers, independently of CUs, and rejects
incomplete pixel checks, inconsistent bank counts and empty/nonpositive traces.
Historical traces without the new field retain the workers-equal-CUs rule.

## Native scaling with a fixed AXI interface

Both hosts render two complementary primitives into the same four
16×16 tiles of a 32×32 frame. Each CU keeps 16 lanes and eight warps,
two tile engines and [one texture cluster](NATIVE_TEXTURE_CHARACTERISTIC_RATES.md#proportional-texture-service).
The L2, payload capacity and port count stay fixed. Only the number of
payload owners follows the engine count plus one vertex producer.
Each frame reaches full 128-thread fragment tasks on every CU at once.
The test checks all mixed-format color, D32F and resolved images,
Sv32 texture reads in each active cluster, same-address DMA publication
and retirement after the final write acknowledgement.

The external interface is 256 bits wide with a read response delay of
three clocks and a write acknowledgement delay of seven. Service clocks
run from entry into the memory service loop until interrupt delivery.
Peak R and W counts are accepted data beats in separate rolling 64-clock
windows. A full window on either channel holds 64 beats.

| Samples | CUs | Clocks | Active CU clocks | Output blocked | Data reads by cluster | R / W beats | Peak R / W |
|---|---:|---:|---:|---:|---|---|---|
| 1x | 1 | 133,785 | 67,031 | 12,904 | 7 | 767 / 2,972 | 39 / 12 |
| 1x | 2 | 77,718 | 67,286 | 10,337 | 6, 3 | 767 / 2,972 | 62 / 12 |
| 4x | 1 | 397,478 | 67,010 | 41,577 | 6 | 783 / 5,196 | 39 / 12 |
| 4x | 2 | 208,324 | 67,434 | 28,194 | 5, 4 | 794 / 5,196 | 62 / 12 |

One to two CUs gives **1.721×** at 1x and **1.908×** at 4x.
Both hosts issued 8,710 texture groups per frame and wrote exactly
51,360 enabled bytes at 1x and 122,016 at 4x. Each rejected submission
drained without a write. The two-CU host briefly used 62 of 64 read
clocks. Over either full service interval the read channel was active
for less than 1% and the write channel for less than 4%. Increasing
sample count kept active CU work within 1% but raised output blocking
and write volume. At 4x the two-CU configuration spent 13,383 fewer clocks
blocked on output. The measured counters overlap and cannot assign
every idle clock to a single cause. The small frames show bursts near
the read limit and substantial time outside shader execution.

```sh
for cus in 1 2; do
  sbt -batch -J-Xmx7G -J-Xss6M -J-XX:ActiveProcessorCount=4 \
    -Dopengpu.productQualification=0 -Dopengpu.simJobs=3 \
    -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
    -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
    -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
    -Dopengpu.nativeScalingCUs="$cus" \
    "Test / runMain opengpu.graphics.QualifyNativeCuScaling --reports .artifacts/native$cus-reports" || exit 1
done
```

### Saturation of the native read channel

A separate refill test drives the two-CU `ComputeMemoryAxiMaster`
after the L2. The 256-bit AXI data width and four in-flight read slots
stay fixed. One or two sources request the same 256 consecutive
64-byte lines in address order, using distinct tags for the two sources.
The responder accepts every address and supplies the first beat at the
specified delay or when the channel becomes free. Response acceptance
is always enabled. Every address, burst, returned tag and 512-bit line
is checked through retirement.

| Sources | Clocks per request per source | First beat delay | Total clocks | Input stalls | Clocks for 384 middle R beats |
|---:|---:|---:|---:|---:|---:|
| 1 | 4 | 3 | 1,027 | 0 | 766 |
| 2 | 4 | 3 | 517 | 0 | 384 |
| 1 | 2 | 3 | 517 | 0 | 384 |
| 2 | 2 | 3 | 517 | 250 | 384 |
| 2 | 2 | 15 | 1,159 | 882 | 854 |

Removing the first and last 32 lines gives the steady window. With a
three-clock delay, one line every two clocks saturates the read channel
at **32 bytes per clock**. Doubling demand leaves total time unchanged
and stalls the request input. With a 15-clock delay the four read slots
cannot hide the latency. The same 384 beats then average 14.39 bytes
per clock. This is a controlled refill workload. The frame measurements
above include the renderer, caches and independent read and write traffic.
Neither measurement establishes a DRAM clock or product frame rate.

```sh
sbt -Dopengpu.simJobs=1 -Dopengpu.simSeparateBuild=1 \
  'testOnly opengpu.system.ComputeMemoryAxiMasterSpec'
```

## Shared two-CU replay

The assertion-enabled GSS6/GJP6 host at [#1381](https://github.com/OpenGPGPU/OpenGPU/pull/1381)
ran original Mesa programs with two CUs, the native texture pool,
four tile engines, protected Sv32 mappings and a 256-bit AXI interface.
The endpoint tests above measure a resident stream. The full host tests
below check instruction execution, attachment contents and ownership.
Their service cycles include work beyond the texture and pixel pipelines.

- Ordinary Gallium isoline and quad PATCHES retired in 92,554 and 147,192
  service cycles. Both checked linked texture bindings, all four multisample
  color attachments, allocation guards and device cleanup. The isoline draw
  used the TCS route through pool slot 5. Quad filtering combined texel and
  floating-point border taps.
- A public GLES 3.1 indexed 4×4 draw used 32 textures and 24 uniform blocks
  across VS and FS. The oracle matched 256 RGBA8 samples and 64 D24S8
  samples, including masked samples, then checked the scissored resolve
  and readback in a 6×6 target. Separate Gallium RGBA8 and D24S8 resolves
  checked every tile and the completion record before cleanup.
- The isoline run injected a physical read fault on the original 3D mip
  selected by a fragment offset lookup. The failing draw preserved the
  attachments and retired in 89,188 service cycles. The same device
  reused the original mip on the healthy draw, which retired in 95,906
  service cycles and acknowledged cleanup.

These checks complete the functional replay for the
[texture endpoint](NATIVE_PRODUCTION_TEXTURE_RATE.md#two-cu-gss6-and-gjp6-endpoint)
and [pixel backend](NATIVE_PRODUCTION_PIXEL_RATE.md#two-cu-host-backend).
The [fixed workload](#one-to-two-cus-with-a-fixed-shader-workload) and
[proportional resources](#native-scaling-with-a-fixed-axi-interface)
measure CU scaling separately. The optional one-cluster-per-CU setting
was used only in the proportional study. The shared production host kept
the default one cluster for two CUs. No mapped host clock, DRAM rate,
six-scene frame rate or four-CU result follows from these checks.

Check out `06947318d` for the host replay. Use the
[shared GSS6/GJP6 model and pinned Mesa setup](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model).
Set `DUT` to the prepared model directory and use the same build throughout.

```sh
set -e
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-dual-stage-msaa-draw
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --gallium-resolve rgba8 --gallium-resolve d24s8
for domain in isoline quad
do
  python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
    --ordinary-border-textures "$domain" --executor-build "$DUT/verilator" \
    --dut-dir "$DUT/rtl" --timeout 10800
done
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator \
  --ordinary-volume-offset-recovery isoline --executor-build "$DUT/verilator" \
  --dut-dir "$DUT/rtl" --timeout 10800
```
