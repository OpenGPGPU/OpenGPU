# Production native texture rate

## Two-CU GSS6 and GJP6 endpoint

The isoline tessellation control endpoint and the one physical RGBA8 pool
in the dual-CU host sustained **one bilinear result per clock**. The test
issued 128 vector instructions across eight warps of 16 lanes. An independent
FP32 filter checked all 2,048 results from four distinct RGBA8 taps and all
four component selectors. The central 1,984 requests and their corresponding
replies each occupied consecutive clocks. Every reply followed its request
by 93 clocks in tag order. The measured phase including startup and drain
took 2,149 clocks, with zero further descriptor, data or page-walk reads.

The wrapper connects the checked TCS endpoint to pool slot 5 and leaves the
other 13 clients idle. Preparation and replay verify the original host route
for all 62 signals, including the intermediate isoline instances, and
reconstruct all 997 wrapper ports and their connections. The endpoint and
pool reach 114 and 106 definitions respectively, with 183 distinct definitions
in total. Simulation reads these files in place from the assertion-enabled
host emission and uses the pinned eight 32-bit and six 64-bit SRAMs.
The test drives the endpoint instruction interface. It excludes CU instruction
issue, full application replay and frame timing. See the
[characteristic rates](NATIVE_TEXTURE_CHARACTERISTIC_RATES.md#two-cu-checked-endpoint)
and [Sv32 ownership cases](NATIVE_TEXTURE_CHARACTERISTIC_RATES.md#two-cu-translated-service)
for the behavior under other loads.

Use the [shared two-CU build](SAMPLE_RATE_SHADING.md#sample-inputs-during-a-joint-geometry-draw)
with sample transport, joint sample inputs and advanced blend. Set `DUT`
to the build directory containing `rtl` and `verilator`. Keep the production
sources and model frozen through the run. The reports directory must be fresh.

```sh
python3 -B scripts/prepare_native_host_texture_rate.py joint "$DUT" .artifacts/host-texture
python3 -B scripts/prepare_native_host_texture_rate.py check-joint .artifacts/host-texture/manifest.json
sbt -J-Xmx4G -J-XX:ActiveProcessorCount=3 -Dopengpu.productQualification=0 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.nativeHostTextureModel="$PWD/.artifacts/host-texture" \
  'Test / runMain opengpu.graphics.QualifyNativeHostTextureRate --reports .artifacts/joint-reports'
```

Use `--sram-source` during preparation if the pinned SRAM checkout is
outside this worktree. The checker rejects a changed connection even if
the wrapper digest in the local manifest was recomputed.

## Four-CU extension

The earlier `QualifyNativeHostTextureRate` run passed one hardware case
using unchanged SV copied from the emitted four-engine host.
The vertex and fragment endpoint closures contain 101 definitions each; the
shared pool contains 104, including sixteen pinned 32-bit SRAMs and twelve
pinned 64-bit SRAMs. Their union is 178 SV files. Endpoint uniform lookup remains enabled in RTL;
all five pool clients and the 128-row shared windows remain configured.

Two native endpoints target opposite CU pairs. The other three pool clients
remain inactive through their public inputs. Each active endpoint issues 32
sixteen-lane vector sampling instructions across eight warp contexts after
warming its own four-color RGBA8 image. An independent FP32 filter oracle
checks all 1,024 returned lane words, covering all four component selectors.

| Measured property | Result |
|---|---|
| Native vector results / four-tap samples | 64 / 1,024 |
| Simultaneous steady acceptance and replies | Two samples every clock for 448 clocks, 896 samples |
| Group request-to-reply latency | 93 clocks on both clients |
| Warm descriptor, texel and page-walk reads | Zero |
| Ordering and drain | Private request/reply tag order, all vector commits and pending memory replies drained |
| Measured phase including startup/drain | 613 clocks |

The test wrapper only wires existing production ports and observes existing
handshake/tag wires. It does not add DUT observation ports, replace internal
logic or project away counters. Source, emitted RTL, wrapper and vendor SRAM
hashes are checked before simulation. Keep the source and prepared model frozen
until the run finishes; regenerate the emission after production/build changes.

This is an endpoint/service rate gate. CU cores and whole-frame instruction
issue are outside this harness. The selected workload does not consume uniform
blocks. Cold/translated traffic, other sampling patterns, render-to-texture and
actual CU binding programs have separate qualifications. The complete component synthesis screens now pass 1,000 ps including I/O;
see [H4 acceptance](MOBILE_GPU_MILESTONE_ACCEPTANCE.md#h4-acceptance-2026-10-30)
for the combined exit evidence. A whole-host clock and six actual two-CU 640×480 workloads
at 60 FPS remain product requirements. This endpoint result alone establishes
neither frame rate nor the full alignment goal.

Run explicitly outside PR/nightly lanes, from the repository root:

```sh
git submodule update --init depends/asap7_sram_0p0
python3 scripts/prepare_native_host_texture_rate.py emit .artifacts/native-rate-emission
python3 scripts/prepare_native_host_texture_rate.py prepare \
  .artifacts/native-rate-emission/emission.json .artifacts/native-rate-model
sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 -Dopengpu.productQualification=0 \
  -Dopengpu.simJobs=1 -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.nativeHostTextureModel="$PWD/.artifacts/native-rate-model" \
  'Test / runMain opengpu.graphics.QualifyNativeHostTextureRate --reports .artifacts/native-rate-reports'
```

Use fresh output directories. Host emission requests a 10 GiB JVM heap; the
functional run requests 5 GiB plus native build headroom. Admit each separately
against other live jobs. Both use the development extent, without the product
qualification flag. The entry point requires exactly one completed case and
rejects failed, skipped, missing or incomplete results. Raw RTL, manifests,
logs and reports stay in `.artifacts/` and are not committed.
