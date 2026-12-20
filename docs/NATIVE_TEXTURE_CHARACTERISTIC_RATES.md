# Native texture characteristic rates

## Two-CU checked endpoint

One checked vertex endpoint drove the shared texture pool with 14
configured clients, one physical cluster, 128 response rows, 16 lanes
and eight warp contexts. The endpoint used a GXR2 root, GXB2 binding
and the six-stage slot map. Uniform lookup was present and idle. The
test checked every returned lane word against an independent FP32
filter, matched private tags in order, verified the four unique taps
for independent samples and reconciled all physical read charges.

The resident case sampled four distinct RGBA8 colors. After warming the
descriptor and texels, 128 vector instructions returned 2,048 samples.
Excluding 32 groups at each end, the service accepted one group per clock
for **1,984 consecutive clocks** and returned one result per clock 93
clocks later. All requests had the same latency. No descriptor, data
or page-table reads occurred in that phase.

The previous minimum of four rows per peer left only 76 rows for a
single client and introduced an 18-clock gap every 76 samples. A full
window now reserves at most 32 rows for the other clients, divided
equally and capped at four rows each. With 14 clients that leaves 102
rows for one stream and guarantees two to each peer. A saturated
window held one client's reply while all 13 peers retired both requests.
The original client reused a returned credit, and all 129 responses
retired in order per client. Smaller windows and full windows with at
most nine clients keep the original reservation.

| Profile | Samples | Native clocks | Samples per clock | Bilinear groups | Descriptor reads | Texel lines |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Resident bilinear | 2,048 | 2,149 | 0.9530 | 2,048 | 0 | 0 |
| Trilinear | 512 | 186,368 | 0.00275 | 1,024 | 1,536 | 0 |
| Miss pressure | 512 | 11,390 | 0.0450 | 512 | 0 | 1,024 |
| Same-bank taps | 512 | 2,149 | 0.2383 | 512 | 0 | 0 |
| Dependent samples | 256 | 2,232 | 0.1147 | 256 | 0 | 0 |

These rates include startup and retirement from first vector admission
through last vector commit. They use bare translation. The trilinear
case resolves two mip levels and repeatedly reads metadata. The miss
case uses a 17-clock data response delay. The dependent chain includes
15 tuple updates using the preceding red result.

## Two-CU translated service

Client 13 targeted the second CU on the same pool configuration. These
clocks span the first group offer through the last public response.
Each group used four taps. The memory fixture stalls requests every
fourth clock, with a 17-clock data delay and a four-clock page-table
delay. One isolated sample primes the resident case after cold pressure.

| Case | Groups | Clocks | PTE reads | Data lines |
| --- | ---: | ---: | ---: | ---: |
| Cold, 16 distinct pages | 16 | 488 | 128 | 32 |
| Resident Sv32 | 512 | 605 | 0 | 0 |
| Execute-only leaf | 1 | 105 | 8 | 0 |
| Leaf read fault | 1 | 106 | 8 | 0 |
| Physical texel read fault | 1 | 150 | 8 | 2 |
| New root, original virtual addresses and tags | 3 | 202 | 24 | 6 |

Every fault returned the original virtual address and zero payload.
An invalidation and TLB flush preceded the retry on new physical pages.
The checks match the page-table and texel addresses, enforce the 16
data and four walker transaction limits and require full drain.

These are endpoint and service measurements. The native test harness
does not execute CU instruction issue or the full host fabric. Whole-host
timing, CU scaling and frame rates require separate qualifications.
Use the [local toolchain](LOCAL_QUALIFICATION_ENVIRONMENT.md) and a
fresh report directory for each explicit run.

```sh
git submodule update --init depends/asap7_sram_0p0
for profile in bilinear trilinear misses bank-conflicts dependent; do
  sbt -batch -J-Xmx5G -J-XX:ActiveProcessorCount=4 \
    -Dopengpu.productQualification=0 -Dopengpu.simJobs=2 \
    -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
    -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
    -Dopengpu.textureRateCUs=2 -Dopengpu.textureRateProfile="$profile" \
    "Test / runMain opengpu.graphics.QualifyNativeTextureOtherRates --reports .artifacts/2cu-$profile" || exit
done
sbt -batch -J-Xmx5G -J-XX:ActiveProcessorCount=4 \
  -Dopengpu.productQualification=0 -Dopengpu.simJobs=2 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  'Test / testOnly opengpu.graphics.NativeRgba8TextureSharedWindowSpec -- -z "preserve every idle peer"' \
  'Test / testOnly opengpu.graphics.NativeRgba8TextureColdWindowSpec -- -z "measure two-CU translated ownership"'
```

## Proportional texture service

Grouped native binned hosts can set `cusPerTextureCluster = 1` to dedicate
one cluster to each CU. The default remains one cluster per pair, rounding
up for odd CU counts. Both placements use the same cluster count to size
the data and page-walk ID ranges. The fabric permits at most eight clusters.
With one data response held, the other CU completed its own Sv32 walk and
read. Reassigning the original client preserved its pending reply and let
its next sample hit the new cluster's resident line.

The endpoint test holds the total at 128 vector instructions of 16 lanes,
with eight warps per endpoint, 14 pool clients and 128 rows per cluster.
Both runs use the same four RGBA8 texels and weights. One endpoint per
cluster issues directly into the checked sampling path. Every vector word
matched the reference. The measured interval had zero descriptor and
texel reads after warmup.

| CUs | Clusters | Total samples | Clocks from first offer to last commit | Simultaneous steady clocks | Results per steady clock |
|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 2,048 | 2,149 | 1,984 | 1 |
| 2 | 2 | 2,048 | 1,125 | 960 | 2 |

Both runs kept a 93-clock group latency. Removing the first and last
32 samples per cluster left 960 common consecutive reply clocks in the
two-cluster run. Including startup and drain gave a **1.910×** speedup.
This measures the sampling endpoints independently of CU issue and
external memory bandwidth.

```sh
sbt 'testOnly opengpu.graphics.NativeRgba8TextureSharedPoolSpec'
for cus in 1 2; do
  sbt -batch -J-Xmx6G -J-XX:ActiveProcessorCount=3 \
    -Dopengpu.productQualification=0 -Dopengpu.simJobs=3 \
    -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
    -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
    -Dopengpu.textureRateCUs="$cus" -Dopengpu.textureRateCUsPerCluster=1 \
    -Dopengpu.textureRateProfile=bilinear \
    "Test / runMain opengpu.graphics.QualifyNativeTextureOtherRates --reports .artifacts/bsrate$cus-reports" || exit 1
done
```

## Four-CU extension

The alignment throughput gate requires separate measurements for trilinear
sampling, misses, bank conflicts and dependent samples. All four explicit local
cases pass with the existing native endpoint/pool RTL: four-CU capacity, two
physical clusters, sixteen lanes, eight resident warps and three configured
clients. Two endpoints use opposite CU pairs. Texture dimensions are at most
128x128; no frame is rendered.

Each cluster produces the same counts below. Native clocks span the first
measured vector admission through the final vector result, after setup and one
warm vector. They include pipeline overhead and dependent parameter updates.
They are hardware clocks, separate from simulator wall time.

| Case | Samples per cluster | Native clocks | Bilinear groups | Descriptor read lines | External texel read lines |
|---|---:|---:|---:|---:|---:|
| Trilinear | 512 | 186,368 | 1,024 | 1,536 | 0 |
| Miss pressure | 512 | 11,390 | 512 | 0 | 1,024 |
| Same-bank taps | 512 | 2,149 | 512 | 0 | 0 |
| Dependent samples | 256 | 2,232 | 256 | 0 | 0 |

Trilinear uses two real mip levels, two banked bilinear groups per sample and
the native FP32 mip mix. Its general owner still rereads metadata and has low
throughput. Two groups per sample is a work count, not a two-clock result rate.
It does not use the single-level streaming shortcut.

The miss case cycles a 256-line working set through each 128-line/8 KiB cache,
with 17-clock data-response delay. The four unique taps in the bank case all
select bank zero through odd-size repeat wrapping. Its central 448 groups take
1,789 clocks. The dependent case feeds the preceding actual red result into
the next coordinate and verifies changing results; each of its fifteen tuple
updates resubmits all eight parameter pairs. Its clocks include those updates.

Every vector word matches the independent image-format/FP32 filtering oracle.
Checks also require private reply order, exact physical read charges, delayed
memory/drain correctness and zero generic texel-read bypass. Bare translation
is deliberate here; translated faults, cold ownership and renderer binding/
visibility have separate qualifications.

These measurements complement the separate conflict-free resident-data II1
gate. They characterize native endpoints, without a CU dependency scoreboard,
full renderer or product frame. No whole-host clock, product FPS, routed timing or
power result follows from them. The [H4 acceptance record](MOBILE_GPU_MILESTONE_ACCEPTANCE.md#h4-acceptance-2026-10-30)
combines these measurements with current complete component timing. The H6
product and enclosing physical requirements remain open.

Run each profile in a fresh JVM, outside PR/nightly lanes:

```sh
git submodule update --init depends/asap7_sram_0p0
for profile in trilinear misses bank-conflicts dependent; do
  sbt -J-Xmx5G -J-XX:ActiveProcessorCount=2 \
    -Dopengpu.productQualification=0 -Dopengpu.simJobs=1 \
    -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
    -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
    -Dopengpu.textureRateProfile="$profile" \
    "Test / runMain opengpu.graphics.QualifyNativeTextureOtherRates --reports .artifacts/native-texture-characteristics/$profile" || exit
done
```

The entry point requires the selected actual test name/count and rejects failed,
errored or skipped XML cases. The suite is excluded from automatic discovery.
Keep raw logs, XML, source/class manifests and fixture-failure evidence local
under `.artifacts/`; this guide records final measurements and their limits.
