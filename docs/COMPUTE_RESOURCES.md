# Compute resource discovery

The [GLES 3.1 resource map](GLES31_RESOURCE_LIMITS.md) separates required API
limits from the implemented GCR1 quantities and records the open compute and
aggregate binding contracts.

GCR1 is a read-only sixteen-word record at MMIO0x360–0x39f. The actual
`GpuHostSystemAxi` supplies its executing compute configuration, physical CU
count and memory-AXI width. This also fixes GCI1's local workgroup limit when a
legacy graphics configuration differs from the compute pool. A standalone
`GpuHostAxi` keeps GCR1 unmapped unless an explicit compute profile is supplied.
Legacy shader capability words and feature bits retain their existing meaning.
The complete host defaults to device ABI v2, which guarantees GCR1 discovery.
See [bounded compute atomic admission](COMPUTE_WORD_ATOMIC_ADMISSION.md) for
word-atomic discovery and ABI-v1 fallback, and [compute image submission](COMPUTE_IMAGE_SUBMISSION.md)
for image-atomic admission and its separate driver feature query. The GCR1
image-atomic bit reports hardware support, not API conformance.

The standard host emitter enables storage, image and texture commands with
`--compute-resources`. Add `--compute-uniforms` for task-owned uniform blocks
and defaults, `--atomic-counters` for counters, and `--image-atomics` and
`--storage-atomics` for the two resource atomic paths. Either resource atomic
option requires `--compute-resources`. Uniforms can be enabled independently;
they reserve sixteen transaction IDs per CU, as do the other retained resource
services. These options preserve the existing default configuration.

Emit all seven optional services on the default four 16-lane/eight-warp CUs,
with native SRAM and a 256-bit memory AXI bus:

```sh
git submodule update --init depends/asap7_sram_0p0
sbt -J-Xmx3G -J-XX:ActiveProcessorCount=2 -J-XX:+ExitOnOutOfMemoryError \
  'runMain opengpu.elaboration.EmitGpuTop .artifacts/compute-resources-rtl --width 16 --height 16 --memory-axi-data-bytes 32 --sram-black-boxes --compute-resources --compute-uniforms --atomic-counters --image-atomics --storage-atomics'
```

The 16x16 graphics metadata does not reduce compute capacities or render a
frame. RTL emission and discovery do not establish simultaneous execution,
Linux uniform/indirect admission, compiler/API integration or physical timing.
Those H7 gates remain separate from selecting the hardware services.

Local validation passed all six `MobileGpuConfigSpec` checks and emitted three
native-SRAM, four-CU profiles: uniform-only, all seven services and the existing
storage/image/texture/counter selection. Their emitted GCR1 flags were `0x4f`,
`0x7ff` and `0x1bf`, respectively; all retained 16 lanes, eight warps, 128 local
items, 16 KiB shared memory and sixteen transaction IDs per CU. Reproduce the
pure checks with `sbt 'testOnly opengpu.config.MobileGpuConfigSpec'`; use the
command above with each profile's flags to reproduce RTL emission.

| Offset | Field | Meaning |
|---|---|---|
| 0x360 | MAGIC | 0x47435201 |
| 0x364 | WORDS | 16 |
| 0x368 | FLAGS | Checked local product, uint32 grid axes, one resident workgroup per CU, word atomics including CAS, optional resource commands, image and storage atomics, and opt-in buffer bounds (bit 25) |
| 0x36c | COMPUTE_UNITS | Physical shared compute CU count |
| 0x370 | LANES | Shader lanes per warp |
| 0x374 | WARPS | Resident warp slots per CU |
| 0x378 | LOCAL_ITEMS | Maximum local work-items per workgroup: lanes × warps |
| 0x37c | LOCAL_AXIS | Minimum of LOCAL_ITEMS and65535 |
| 0x380 | GRID_AXIS | 0xffffffff workgroups per axis |
| 0x384 | SHARED_BYTES | Shared-memory bytes per CU |
| 0x388 | SHARED_BANKS | Shared-memory banks per CU |
| 0x38c | SIMT_STACK_ENTRIES | Physical entries per warp; each divergent branch needs two |
| 0x390 | SHARED_BASE | Shader shared-memory base address |
| 0x394 | AXI_DATA_BYTES | Actual memory-AXI beat width in bytes |
| 0x398 | L2_DATA_BYTES | Shared L2 data capacity, excluding metadata |
| 0x39c | L2_BANKS | Shared L2 bank count |

GCR1 flag bit 21 reports opt-in R32F image exchange and requires image-atomic
bit 9. The driver exposes it separately as feature bit 43, with image transport
and unified commands also required. It does not imply other floating-point
atomic operations or API conformance. The base sample profile leaves it
clear. The image-float and joint geometry sample profiles enable it, as
required by the [OpenGPU GLES profile](MOBILE_GPU_RESOURCE_LIMITS.md#gles-32-capability-checks).

The generated [header](../driver/opengpu_compute_resource_abi.h) and
[ABI JSON](abi/compute-resource-v1.json) distinguish the constructor profile
(one CU, eight-byte AXI) from the four-CU/32-byte mobile candidate. Both use the
configured shader and cache quantities; these are architectural capacities,
not measured rates or API conformance claims. Physical CUs are shared with
graphics. The [grid distributor](COMPUTE_GRID_DISTRIBUTION.md) can use multiple
available CUs for one compute grid while keeping each workgroup on one CU.

Launch admission retains exact48-bit local-size multiplication and complete
unsigned32-bit grid axes. Zero local axes, over-capacity products, zero grids,
misaligned shader PCs and kernarg addresses reject before CU dispatch. Indirect
zero-count commands retain their separate successful no-work contract. Query
writes with any byte strobe fail without reaching legacy or unified registers;
held FIXED/INCR reads, reset and VM/quota protection retain their old ownership.

## Compute buffer bounds

GCR1 bit 25 advertises a common policy for [storage words and atomics](COMPUTE_STORAGE_COMMANDS.md#shader-storage-bounds),
[atomic counters](COMPUTE_ATOMIC_COUNTER_SUBMISSION.md#shader-counter-bounds)
and [uniform blocks](COMPUTE_UNIFORM_COMMANDS.md#shader-block-bounds).
`--compute-buffer-bounds` requires all three publishers. Atomic operations
still require their own support. Existing profiles keep the bit clear.

On Linux, call `opengpu_compute_buffer_bounds_supported(fd)` before setting
`OPENGPU_COMPUTE_BUFFER_BOUNDS` in `drm_opengpu_compute.flags`. The query
accepts only an exact 1 from `OPENGPU_PARAM_COMPUTE_BUFFER_BOUNDS`.
The driver requires bit 25, all three transport bits, all three validated register
blocks, unified commands and protected VM state. A launch must include at
least one covered resource. Only the selected launch changes the active
GSM1 and GAM1 control words to `0x201` and GUM1 to `0x501`. Unselected
launches retain `0x101`. Contexts and graphics draws do not inherit the flag.
This policy checks offsets delivered to the hardware. It does not cover
overflow in shader arithmetic before those offsets are formed or establish
public robust context support.

The Linux fixtures checked all 512 discovery combinations. An unsupported
request returned before waiting on its input fence. Two queued direct
requests kept independent control words, waits and signals. The indirect
case preserved the original count snapshot and checked all three control
words together. These checks use the driver with simulated kernel services
and MMIO responses. The RTL tests linked above drive the hardware separately.
The two-CU AXI uniform test read the bounds and publisher bits from GCR1.
The 16×16 emission below produced FLAGS `0x020067ff` with four lanes and
two warps per CU. It checks discovery without rendering a frame.

```sh
for suite in compute_local_limits compute_feature_query compute_texture_submit compute_texture_ioctl_flow compute_uniform_flow; do
  python3 -B "scripts/test_$suite.py" || exit 1
done
sbt 'runMain opengpu.elaboration.EmitComputeResourceAbi --check' \
  'runMain opengpu.elaboration.EmitComputeUniformCommandAbi --check' \
  'testOnly opengpu.system.NativeAlignmentHostProfileSpec' \
  'runMain opengpu.elaboration.EmitGpuTop .artifacts/bounds-rtl --width 16 --height 16 --compute-units 2 --cu-lanes 4 --cu-warps 2 --memory-axi-data-bytes 32 --compute-resources --compute-uniforms --atomic-counters --image-atomics --storage-atomics --compute-buffer-bounds'
```

### Gallium compute buffer bounds

The private Gallium entry point `opengpu_pipe_set_compute_buffer_bounds(pipe, 1)`
opts a single context into the Linux policy above. New contexts default to
strict checks. A zero argument restores them without a capability query.
The winsys checks for an exact positive reply on enable and again when
creating a replacement compute context. Losing support prevents submission.
Direct and indirect commands select the flag after stale bindings have
been removed. Texture and image bindings alone leave it clear.
For an aligned, nonempty counter range, bounded mode publishes the
actual word count even if the shader declares more counters. Strict
mode still rejects a short range. The [fragment control](SHADER_IMAGE_EXECUTION.md#gallium-fragment-buffer-submission)
is independent. Neither control enables a public robust context.

For uniform blocks a bounded launch also accepts a nonempty, word-aligned
view shorter than the compiler's static endpoint. Slot zero still requires
complete defaults. A direct ESSL 3.10 dispatch used the final four bytes
of a 16 KiB buffer at binding 35. Its X component reached 128 invocations
and Y, Z and W read zero. An indirect dispatch shortened a 16-byte block
to four bytes at offset 16. The original ioctl and private GUM1 binding
both kept that length. A nonzero W in the backing allocation disappeared
from the result while X remained visible. Returning to strict mode
rejected both short bindings. See the corresponding [graphics checks](NATIVE_UNIFORM_DISCOVERY.md#short-uniform-blocks).

Five original GLSL programs produced 21 accepted indirect submissions
through Mesa, Gallium and the Linux ioctl handlers. Tests checked the
launch flags, queued jobs, storage, counter and uniform control words,
count snapshots and recovery after a failed ioctl. A failed capability
recheck caused no resource ioctl. Retrying on a supported context preserved
the policy. A separate image producer wrote the same two words before
and after removing the last SSBO. The second dispatch used strict controls.

Six additional launches covered read, increment and decrement with a
constant or dynamic index. Word seven fell just beyond a seven-word
view. The dynamic case used indices 0–3 with two bound words. The
source ioctl, private descriptor and GAM1 control retained the original
range and version 2 after the context returned to strict mode.
The CPU decoder checked 96 result words, the complete 8 KiB counter
allocation and four output guards. Missing and misaligned views still
failed before the resource ioctl.

These Linux ASan/UBSan checks use simulated kernel services, MMIO and a
CPU instruction oracle. They exercise driver selection and resource
publication. The individual RTL suites above check shader results.
With the [pinned Mesa build](LOCAL_QUALIFICATION_ENVIRONMENT.md) and
the [Linux environment](COMPUTE_INDIRECT_SUBMISSION.md), run

```sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_gallium_shared_own_stripe.py
for suite in compute_uniforms compute_indirect image_ordering buffer_flow atomic_counter; do
  python3 -B "scripts/test_gallium_$suite.py" --sanitize --build ".artifacts/bounds-$suite" || exit 1
done
```

## Bounded compute texel fetches

The [combined model](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-graphics-texel-fetches)
accepts a GLES 3.1 dispatch from a [robust context](CONTEXT_ROBUSTNESS.md#combined-resource-contexts).
The strict offset and bounded fetch cases passed two-CU Verilator replay
in 16,311 and 16,564 service cycles respectively. Both checked original
output, guards, retirement and cleanup. The bounded case
uses a 65,536-texel RGB32UI view with nonzero texels immediately outside
each end. The device returned red values 11, 37, 0 and 0 for
coordinates 0, 65535, -1 and 65536. The replay also verified the protected
GXR2 policy, size, gather results and surrounding memory. GSM1 control
was `0x201` for the robust dispatch and `0x101` for the strict dispatch.

The same robust dispatch bound four bytes at offset 256 of a std140
`uvec4` seeded with 13, 29, 41 and 53. The Linux uniform ioctl retained
the source offset and length. The captured GUM1 control was `0x501`
and the private GUB1 record ended at byte four. Adding X and W to the
two gather components produced 40 and 43 in every lane, confirming that
X contributed 13 and W contributed zero. The host fixture accepts the
checked texture flag on this command without adding writable ranges.

The robust GLES 3.1 `glDispatchComputeIndirect` case used the same shader
and four-byte block. It placed counts (1, 1, 1) at byte 4092 of an 8192-byte
buffer. The v2 ioctl captured the original guarded bytes and both read-only
pages of the private count window. Opcode 14 and the shader kernarg used
the same snapshot. Only the 64-byte output range was writable. Two-CU
replay took 17,135 service cycles and verified the same results through
SSBO readback, surrounding bytes, IRQ retirement and context cleanup.
This case covers a CPU-initialized count buffer and one workgroup.

The counter variant added one writable word at offset 16. GAM1 control
`0x201` selected bounded access. Each lane incremented the counter at
index `lane & 1`. Even lanes received 3 and 4 in either order. Odd lanes
received zero. The public buffer readback and independent memory check
both observed 5 in the bound word and 19 in its excluded neighbor.
The same two-CU model retired the dispatch in 18,182 service cycles.

The direct storage variant bound 52 bytes of a 64-byte SSBO. The first
three vectors allowed a Y load, a Z atomic add and X, Y and W stores.
In the fourth vector only X remained in range. Its result included zero
from both the Y load and the atomic return. Y, Z and W retained their
guard values in device memory and API readback. The two-CU replay passed
output, retirement and cleanup checks in 16,393 service cycles.

```sh
python3 -B scripts/test_compute_owner_oracle.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles31-compute-bounded-preflight
python3 -B scripts/qualify_compute_checked_gather.py --resource-bounds --dut "$DUT" --public-gles31-compute-offset --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles31-compute-bounded --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles31-compute-bounded-indirect --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles31-compute-bounded-counter --timeout 10800
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles31-compute-bounded-storage --timeout 10800
python3 -B scripts/test_compute_indirect_capture.py
```

GCR1 bit 26 advertises bounded integer fetches from captured shader operands.
`EmitGpuTop --compute-texel-fetch-bounds` requires `--compute-resources`.
Existing profiles keep bit 26 clear. Linux query
`OPENGPU_PARAM_COMPUTE_TEXEL_FETCH_BOUNDS` (17) requires the bit, texture
command support and transport, unified commands and protected VM state.
The private Gallium setter `opengpu_pipe_set_compute_texel_fetch_bounds`
accepts an exact 1 from this query and rechecks support for texture launches.

Launch flag `OPENGPU_COMPUTE_TEXEL_FETCH_BOUNDS` (bit 3) requires a texture
table and a VM-enabled context. Linux sets bit 7 of both words 0 and 2 in
the private GXR root. The two valid pairs are `0x47585281/0x81` and
`0x47585282/0x81`. GXB records, API-unit maps, command versions, events and
the independent buffer policy keep their existing meanings. A partial marker
fails root validation. Sampling and size queries can share these roots.
Legacy coordinate packets reject the marked dialect.

A bounded fetch returns zero after swizzle when signed coordinates plus
offsets, layers, faces, relative LOD or sample indices fall outside the
admitted view. No texel data read is issued for that lane. An invalid LOD
still requires successful base-level admission and sampler compatibility.
Invalid offsets, unused operands, malformed metadata, cancellation and
memory errors remain faults. In particular, the high bits of a sample
index survive operand capture as an overflow flag until the policy is
known. A strict fetch with an oversized sample can read metadata before
failing. It cannot wrap to a low sample.

The fragment, compute and tessellation evaluation tests checked mixed
lanes, constant-one swizzles, integer and floating results, recovery and
held completions. Two CUs with Sv32, four lanes and two warps per CU
ran successive strict and bounded scalar and vector kernels, checking
writes, traps and physical reads. The AXI host read the discovery bit
and exercised direct and indirect legacy commands. The Linux and Mesa
22.3.6 tests checked the original ESSL 3.20 direct and indirect submissions,
capability loss, retry and restoration of strict roots with modeled kernel
services. [Graphics submissions](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-graphics-texel-fetches)
use a separate capability and flag.

Run the following in the [local qualification environments](LOCAL_QUALIFICATION_ENVIRONMENT.md).

```sh
sbt 'runMain opengpu.elaboration.EmitComputeResourceAbi --check' \
  'testOnly opengpu.system.NativeAlignmentHostProfileSpec opengpu.system.ComputeResourceCapabilitiesAxiSpec' \
  'testOnly opengpu.graphics.GpuHostComputeTextureCommandSpec' \
  'testOnly opengpu.graphics.SixStageTextureSpec -- -z "execute checked compute sampler selection"' \
  'testOnly opengpu.graphics.TextureSampleExecuteUnitSpec -- -z "bound captured texel fetches" -z "apply checked signed integer offsets" -z "fetch explicit multisample" -z "add the captured image base level" -z "drain captured integer" -z "sample, fetch and query a compute-stage" -z "fetch and query all buffer formats"'
CC='gcc -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie'
export CC
for suite in local_limits feature_query texture_ioctl_flow uniform_flow texture_submit texture_job_records texture_prepare; do
  python3 -B "scripts/test_compute_$suite.py" || exit 1
done
unset CC
python3 -B scripts/test_gallium_texture_namespace.py --checked-texture-arrays --sanitize \
  --build .artifacts/bounded-textures
```

### Public compute image atomics

GLES 3.1 with `GL_OES_shader_image_atomic` and GLES 3.2
with core ESSL 3.20 each dispatched two groups of four invocations on the
dual-CU resource model. Each invocation addressed a distinct texel of two
8×1 images. It incremented an R32UI word and passed its old bits to
`imageAtomicExchange` on R32F. The endpoints exchanged opposite signs
of zero. Both runs took 3,463 service cycles including the dispatch's
memory traffic.

In the contention variant all eight invocations addressed texel (3, 0).
Invocation i added `1u << i` and exchanged its returned word into the
float image. The integer value went from 0x3f800003 to 0x3f800102.
The oracle required a legal order for all eight integer results and
another for the eight exchanges, using the actual integer result of each
invocation as its exchange operand. Both orders had to reproduce the
final words. The mapped SSBO check followed both chains independently.
Each version took 3,574 service cycles. The test does not assume a
particular workgroup placement or measure simultaneous CU occupancy.

The [physical read failure](DEBUG_MESSAGE_LOG.md#device-compute-image-read-failure)
on the first image returned a failed fence and left both images unchanged.
A separate [same-context retry](DEBUG_MESSAGE_LOG.md#same-context-compute-recovery)
completed both image operations and SSBO readback on the original allocations.

The [robust variant](CONTEXT_ROBUSTNESS.md#robust-compute-image-boundaries)
covered both ends of the row in 3,568 service cycles per version.
The two-row variant crossed both Y boundaries at level 0 and at mip 2
of a four-level 2D image in 3,397 cycles per case and version. Each 16-byte row had a separate writable range at pitch 64.
Array and volume bounds took 3,523 cycles each and cube face bounds
took 3,541 cycles on each API version. These also used two groups of four.

At mip 1 of three levels the array, cube and volume cases took 3,523 cycles
with layered bindings and 3,340 with a single plane bound as an image2D.
Each version preserved the other mip levels and all unselected bytes.

The host checked both image descriptors and mappings, the writable ranges
and the original uploads. The independent memory check compared all final
rows, all 16 SSBO words and every surrounding byte. After retirement the
public API mapped the SSBO and checked both old values per invocation.
Both contexts completed cleanup.

```sh
python3 -B scripts/test_compute_owner_oracle.py
python3 -B scripts/test_compute_atomic_order.py
for version in 31 32; do
  for mode in atomics contention bounds bounds-y bounds-y-mip2 bounds-array bounds-3d bounds-cube \
      bounds-cube-mip bounds-cube-mip-plane \
      bounds-array-mip bounds-3d-mip bounds-array-mip-plane bounds-3d-mip-plane; do
    python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
      "--public-gles${version}-compute-image-${mode}" || exit
  done
done
```

## Public GLES full workgroups

The GSS7/GJP6 dual-CU configuration reported 128 local invocations
and 128 per axis. GLES 3.1 with the image atomic extension and GLES 3.2
with core image atomics each dispatched one workgroup per case. The
linked local size, Linux submission and MMIO dimensions matched the
requested shape. The shader flattened the three local coordinates in
X-major order, incremented one R32UI texel and exchanged the previous
word into R32F. All 128 texels in each image and all 256 SSBO return
words matched the independent byte checks. Mesa also mapped the SSBO
and checked every pair. Guards, retirement and cleanup passed.

| Local size | GLES 3.1 service cycles | GLES 3.2 service cycles |
| --- | ---: | ---: |
| 128 × 1 × 1 | 32,422 | 32,422 |
| 1 × 128 × 1 | 32,641 | 32,641 |
| 1 × 1 × 128 | 32,641 | 32,641 |
| 4 × 4 × 8 | 33,439 | 33,439 |

Each workgroup stays on one CU. These intervals do not measure scaling.
The original GLES 3.1 two-group control passed in 3,463 service cycles.

The separate resource preflight checked both ESSL versions at native
limits and with the minimum compute profile (128, 128, 64). Each linked
the three single-axis maxima and 4 × 4 × 8, and rejected each axis one
above its limit and the combined 3 × 43 × 1 case. These admission checks
do not dispatch the reduced profile.

```sh
python3 -B scripts/test_compute_owner_oracle.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-resource-bounds-preflight
for version in 31 32; do
  for axis in x y z xyz; do
    python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
      "--public-gles${version}-compute-image-group-${axis}" || exit
  done
done
```

## Public GLES shared memory and image atomics

GLES 3.1 with the image atomic extension and core GLES 3.2 both
reported 16,384 bytes of compute shared storage. A 128 × 1 × 1
workgroup filled all 4,096 uints in 32 stripes. After a shared memory
fence and a workgroup barrier, invocation `i` summed the 32 words of
invocation `i ^ 16` in the adjacent warp. A second barrier preceded
the image operations. The submitted code contained 32 shared stores,
32 shared loads and two workgroup barriers.

The pinned [Mesa conversion](../scripts/patches/mesa-22.3.6-shared-binding.patch)
uses the declared shared MEMORY slot for accesses. Gallium retains the
4-byte shared and 8-byte SSBO offsets when Mesa computes them together
in a vector shift. Shared stripe accesses still require a 4-byte scale.

Each version passed in 39,304 service cycles on the dual-CU GSS7/GJP6
model. The independent check added each expected peer sum to its
original R32UI word modulo 2³². It checked the R32F exchanges, all 256
SSBO old-value words, guards, retirement and cleanup. The GLES 3.1
control without shared storage passed in 3,463 cycles. This exercises
one workgroup with converged barriers and affine addresses. It does
not establish general shared pointer or divergent barrier support.

```sh
python3 -B scripts/test_compute_owner_oracle.py
# In the pinned Linux container with Mesa and DRM headers
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_gallium_shared_own_stripe.py
# On the host using the resource model
for version in 31 32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
      "--public-gles${version}-compute-image-group-shared" || exit
done
```

## Three-dimensional shared workgroups

GLES 3.1 and 3.2 each dispatched one 4 × 4 × 8 workgroup using the
same 16 KiB peer exchange. The shader indexed shared storage with
`gl_LocalInvocationIndex`. After the second barrier it added
`x + 256*y + 65536*z` from `gl_LocalInvocationID` to the peer sum.
This makes swapping X and Y observable even when every linear slot
is still written exactly once. Both runs passed in 40,384 service
cycles on the dual-CU model. The 128 × 1 × 1 controls passed in
39,304 cycles. The host oracle rejected transposed coordinates.

Gallium now checks the product of the fixed dimensions before using
it for shared bounds and initialization. For power-of-two dimensions
it tracks disjoint bits of the local index through shifts and addition.
Only a complete aligned index identifies a full stripe. Coordinates
used separately as data remain available even when Mesa combines
them with address calculations in one vector instruction. Linux
sanitizer checks exercised overlapping source and destination registers,
incomplete and overlapping bit ranges, and invalid local products.
The 4 × 3 × 8 case uses a Z stride of 12. Gallium combines adjacent
mixed-radix digits only when they have matching scale and reconstructs
each coordinate with integer division and remainder. The shader writes
32 stripes of 96 words (12 KiB), then reads each stripe at index
`id ^ 16` after a converged barrier. Each GLES version passed in 31,624
service cycles, including both images, 192 SSBO words and guards.
The native validator permits this exchange for complete pairs of
16-lane warps up to 128 invocations. Direct tests rejected groups of
16, 48, 80 and 112. Partial warps, arbitrary index permutations and
divergent barriers remain outside this qualification.

```sh
python3 -B scripts/test_compute_owner_oracle.py
# In the pinned Linux environment
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_gallium_shared_own_stripe.py
python3 -B scripts/test_gallium_compute_shared.py --build .artifacts/shared-cpu --sanitize
# On the host using the resource model
for version in 31 32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-image-group-shared-xyz" || exit
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-image-group-shared-mixed" || exit
done
```

## Linux direct-compute workgroups

The driver previously rejected local products above 32 even when GCR1 reported
128. Direct-compute ioctl preparation and the hardware submission entry point
now use the same checked local-product and per-axis limits. ABI v2 reads GCR1's
lane, warp, local-item and axis fields, rejects inconsistent records, and caps
the driver limit at 255 because of its shader validator. The default 16-lane,
eight-warp profile admits 128; a four-lane, two-warp profile admits eight.
ABI v1 preserves the former 32-item submission guard without assuming that it
describes the hardware's actual capacity.

`OPENGPU_PARAM_COMPUTE_LOCAL_ITEMS` and `OPENGPU_PARAM_COMPUTE_LOCAL_AXIS`
report the effective driver limits when GCR1 is known and unified compute is
available. They return zero when unavailable or unknown. Older drivers may
reject the queries; software must not treat that as a discovered hardware
capacity. The `opengpu_compute_local_limits` userspace helper returns both
values together. These are direct-compute limits, not an API conformance claim.

Host tests run the production ioctl and hardware-submit checks with mocked DRM
and MMIO services. They accept 128-item one- and three-dimensional shapes,
reject 129 and short kernarg bounds, check a smaller profile, malformed records
and legacy behavior, and exercise the public query. The previous ioctl fails
the 128-item regression. A separate local test runs the same validator-approved
program on a frozen 16-lane/eight-warp CU model from `7617dcf4`: 128×1×1,
8×4×4 and 33×1×1 workgroups write each local ID to its own word, with inactive
lanes and adjacent guards unchanged. An incorrect-output control fails as
expected. The CU RTL matches the later main emission used for comparison.
A Linux/ARTI guest using an existing GCR1-enabled QEMU model also reported
128 items and passed these three shapes through the real DRM ioctl, checking
every output and guard and rejecting axis 129. The guest model was not freshly
bound to the current RTL; this is not full-resource or current-hardware H7
qualification.

```sh
python3 scripts/test_driver.py
python3 scripts/test_compute_feature_query.py
# Optional: use an already built 16-lane/eight-warp product model.
python3 scripts/test_compute_workgroup_cu.py --model-dir .artifacts/native-compiled-product \
  --output .artifacts/compute-workgroup-cu
# Optional Linux guest with an existing GCR1-enabled ARTI/QEMU model.
ARTI_DIR=/path/to/arti ARTI_WORK=/path/to/arti-work QEMU=/path/to/qemu-system-aarch64 \
  ARTI_SMOKE_WIDTH=16 ARTI_SMOKE_HEIGHT=16 scripts/run_arti_small_smoke.sh compute-workgroup
```

The initial actual-host mismatch was128 advertised local items against8
implemented items for a4-lane/two-warp compute profile with legacy16-lane/eight-
warp graphics. Its failing baseline is retained. Fresh composed host discovery,
AXI/admission, ABI, native execution/reset and synthesis results must accompany
main promotion. Complete permissions, scratch, branch execution, coherence,
product budgets and the full H0–H8 target remain open.

## Main integration

The 50-check compute-grid qualification integrates GCR1 with actual default four-CU workgroup distribution, coenabled capability records, indirect/Sv32/AXI/reset execution and native shader fault/interruption recovery. Three ABI checks, strict C validation and three complete grid component synthesis screens pass. The larger control/host clock, general storage/image/barrier contracts and all remaining H0-H8 requirements remain open.
