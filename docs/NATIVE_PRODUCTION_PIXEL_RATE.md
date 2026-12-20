# Production native pixel rate

`QualifyNativeProductionPixelRate` passes two explicit local hardware cases
against the unchanged emitted H3 pixel backend. Its complete reachable closure
contains 130 SV definitions and sixteen pinned vendor SRAM models. The test
retains all 314 production ports including ordered dither, the eight word ports,
64 quad metadata rows, 128 packet contexts and 32 KiB of canonical attachment
data. Metadata arrays, queues and arithmetic registers are additional storage.
The wrapper connects the original public ports.

## Resident rates and overlapping samples

Each RGBA8 and D24S8 stream processes 64 warm-up quads followed by 128
measured quads. Three passing streams exercise source-alpha blending,
unblended replacement with a less-or-equal depth test, and source-alpha
blending with ordered dither after discard. Two additional streams reject
the samples at depth or stencil and apply the selected stencil operation.
All five streams have the same completion spacing. The rejection cases
measure tested samples and perform zero color writes.

The independent reference compares the per-quad rejection and update
counts, depth and stencil traffic, pass totals and every modified 64-bit
word, including its dirty state. Clear and discard issued zero external
refill requests. All 128 measured completions have the following spacing.

| Samples per pixel | Hot sample updates | Total hot clocks | Complete-quad interval | Sustained sample updates/clock |
|---|---:|---:|---:|---:|
| 1x | 512 | 187 | 1 | 4 |
| 2x | 1,024 | 315 | 2 | 4 |
| 4x | 2,048 | 571 | 4 | 4 |

Total clocks include startup and drain. A separate sequence of 32 quads
repeatedly blends into the same four pixels, varies both source color and
depth, and increments stencil on every pass. The sequential reference
matched the final values at all three sample counts.

| Samples per pixel | Overlapping sample updates | Clocks |
|---|---:|---:|
| 1x | 128 | 1,704 |
| 2x | 256 | 1,705 |
| 4x | 512 | 1,707 |

The second hardware case stalls public output until
admission stops at 68 quads, holds the oldest result through cancellation,
drains ordered results and exact pass totals, then checks early EOF and healthy
4x reuse. The [early depth comparison](CONSERVATIVE_EARLY_DEPTH.md)
checks the rendered results through the actual CU and raster pipeline.

## Attachment locality

The two-CU `TypedTileImagePipelineSpec` fixture uses four lanes and two warps
per CU, a 4×4 viewport and the native eight-port pixel store. Two rasterized
draws share an RGBA8 and D24S8 tile. The second draw blends and overrides
depth. Pitched backing allocations contain a sentinel distinct from the
expected initial values. The driver observes physical attachment requests
before the post-pass cache probes and checks the transfer counters separately.

| Samples per pixel | Old reads | Writes before pass end | Final writes, clear and store plus resolve | Final writes, discard and resolve only |
|---|---:|---:|---:|---:|
| 1x | 0 | 0 | 18 | 10 |
| 2x | 0 | 0 | 22 | 10 |
| 4x | 0 | 0 | 24 | 10 |

The counts are accepted physical line requests for this layout. The reference
checks every source, resolved and guard byte and the acknowledged write masks.
A separate 4x load on a fresh allocation produces nonzero reads on both
observers. The reduced CU fixture measures locality only. Whole-host
instruction scheduling, external bandwidth, clock and frame rate require
separate qualifications.

## Reproduction

Run deliberately outside PR/nightly lanes, from the repository root:

```sh
git submodule update --init depends/asap7_sram_0p0
python3 scripts/prepare_native_pixel_rate.py emit .artifacts/native-pixel-emission
python3 scripts/prepare_native_pixel_rate.py prepare \
  .artifacts/native-pixel-emission/emission.json .artifacts/native-pixel-model
sbt -J-Xmx4G -J-XX:ActiveProcessorCount=2 -Dopengpu.productQualification=0 \
  -Dopengpu.simJobs=1 -Dopengpu.simHierarchy=Rgba8BlendFmaEngine \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.nativePixelRateModel="$PWD/.artifacts/native-pixel-model" \
  'Test / runMain opengpu.graphics.QualifyNativeProductionPixelRate --emit-wrapper .artifacts/pixel-wrapper' \
  'Test / runMain opengpu.graphics.QualifyNativeProductionPixelRate --reports .artifacts/native-pixel-reports'
python3 scripts/prepare_native_pixel_rate.py check-wrapper .artifacts/native-pixel-model \
  .artifacts/pixel-wrapper/NativeProductionPixelHarness.sv
sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 -Dopengpu.productQualification=0 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
  'Test / testOnly opengpu.graphics.TypedTileImagePipelineSpec -- -z "keep native RGBA8"'
```

Use fresh output directories and freeze production/build sources, the SRAM pin
and prepared inputs until execution ends. Preparation and execution verify the
source inventory, hashes and complete copied RTL. The result gate requires both
cases with no failures, skips or missing results. Admit emission and simulation
separately; the latter needs native build headroom beyond its 4 GiB JVM heap.
Remove the temporary model, logs and reports when validation ends.
