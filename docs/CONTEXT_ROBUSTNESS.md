# Context robust-access and reset status

The context component publishes the flag and reset-notification contract.
The Linux transport also tracks ownership through fault retirement.
[Protected submissions](NATIVE_PROTECTED_SUBMISSION.md#resource-isolation-and-recovery-coverage)
exercise resource isolation and recovery on the two-CU models.

The standalone `GraphicsContextRobustness` component models reset status
and the robust-access bit. The public path uses the Linux context ioctl
for reset status and Gallium capability checks for robust access.

## P31 API acceptance

P31 checks the public calls through Mesa 22.3.6, Gallium and the original
Linux driver functions. It builds on [P12 resource coexistence](P12_RESOURCE_COEXISTENCE.md),
[P29 isolation and recovery](NATIVE_PROTECTED_SUBMISSION.md#resource-isolation-and-recovery-coverage)
and [P30 query and fence ordering](VISIBILITY_QUERIES.md#public-query-and-fence-ordering).

| Public behavior | Checks and reproduction |
| --- | --- |
| Messages and callbacks | [Group pop restores ID filters](DEBUG_MESSAGE_LOG.md#public-debug-log). The FIFO retains order through overflow and short reads and accepts new entries after draining. [A queued EIO](DEBUG_MESSAGE_LOG.md#queued-device-error-across-retry) survives retry. |
| Object diagnostics | [Deleted objects](DEBUG_LABELS_GROUPS.md#public-object-lifetimes) and [shared labels, deferred shader deletion and group limits](DEBUG_LABELS_GROUPS.md#shared-objects-and-context-local-groups) cover lifetime and context isolation. [Patch errors](#patch-program-diagnostics) retain the original program label in the queue and avoid false attribution on split pipelines. |
| Driver origin | [Live GDF1 reads](DEBUG_MESSAGE_LOG.md#live-linux-reads-of-the-rtl-fault-log) and [labelled Mesa delivery](DEBUG_MESSAGE_LOG.md#compute-fault-details-in-mesa) check the command, status and device cycle against the submitting file and VM. Mesa owns the public log and labels. The [standalone RTL log](DEBUG_MESSAGE_LOG.md#transport-envelope) has separate tests. |
| Bounded reads | Desktop GL and GLES check [client and PBO pixel spans](#clipped-pixel-pack-destinations) of 44, 52 and 76 bytes and [uniform reads](#gles-bounded-getters-and-reset-polling) of 16 and 24 bytes. A one-byte shortfall preserves the destination. Exact reads preserve padding and guards. |
| Robust access | [Context creation](#combined-resource-contexts) requires all six bounds controls and rejects downgrades. [Buffer and texel checks](#resource-access-policies), [fragment storage](#robust-fragment-storage-draw), [fragment images](#robust-fragment-image-boundaries) and [compute images](#robust-compute-image-boundaries) check the original resource views. |
| Reset and recovery | [Reset producers and owners](#reset-producers-and-owners) distinguish a lost context from a recoverable completion. [GLES and desktop polls](#gles-bounded-getters-and-reset-polling) check first cause, consumption, loss and no-notification behavior. |

Set `DUT` to the [shared model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
output built with `--resource-bounds`. The five API preflights passed in
separate processes with one sanitized Mesa producer and one combined
GSS7/GJP6 discovery. The linked device replays separately check RTL
execution and reset drain.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 1800 \
  --public-gles32-diagnostics-preflight
```

## Contract

- The context-flag word publishes bit 2 (`0x4`) when robust access is
  configured; otherwise it is zero.
- With `NO_RESET_NOTIFICATION` (strategy 0) a fault never latches a reset
  cause or marks the context lost.
- With `LOSE_CONTEXT_ON_RESET` (strategy 1) the first fault latches a cause
  and marks the context lost. A fault whose `known` bit is clear reports
  `UNKNOWN_CONTEXT_RESET`; otherwise a fault that is marked guilty or carries
  the local context id reports `GUILTY_CONTEXT_RESET`, and any other context
  reports `INNOCENT_CONTEXT_RESET`. Later faults do not replace the first
  cause.
- A status query is always valid. Accepting it returns the latched cause and
  clears the cause to `NO_ERROR`; the lost flag stays asserted until an
  explicit restore, which clears the cause, the latch and the lost flag.
- Reserved strategy values latch nothing. Query results are held under
  backpressure.

Status values are 0 `NO_ERROR`, 1 `GUILTY_CONTEXT_RESET`, 2
`INNOCENT_CONTEXT_RESET` and 3 `UNKNOWN_CONTEXT_RESET`. A fault that arrives
in the same cycle as an accepted query wins over the clear.

## Directed evidence

`GraphicsContextRobustnessSpec` passes two cases:

- both notification strategies, local/remote/unknown guilt, first-cause
  stickiness, query clearing, restore, reserved strategy values and the
  robust-access flag;
- held status and lost state under query backpressure, with the cause cleared
  only after acceptance.

```sh
sbt 'testOnly opengpu.graphics.GraphicsContextRobustnessSpec'
```

## Resource access policies

The opt-in [GSM1 storage table version 2](COMPUTE_STORAGE_COMMANDS.md#shader-storage-bounds)
checks aligned compute shader storage words and storage atomics.
[GAM1 version 2](COMPUTE_ATOMIC_COUNTER_SUBMISSION.md#shader-counter-bounds)
independently checks counter indices and view bounds.
[GUM1 bit 10](COMPUTE_UNIFORM_COMMANDS.md#shader-block-bounds) controls
compute uniform block reads. [Linux direct and indirect compute](COMPUTE_RESOURCES.md#compute-buffer-bounds)
default to strict bounds and select the policy per launch on supported hosts.
The [private Gallium control](COMPUTE_RESOURCES.md#gallium-compute-buffer-bounds)
applies that policy to a context's subsequent compute submissions, including
after replacement of its internal compute context.
[Graphics uniform block bounds](UNIFORM_BUFFER_RESOURCES.md#graphics-uniform-block-bounds)
with [per-submission control](NATIVE_UNIFORM_DISCOVERY.md#optional-graphics-uniform-bounds)
can be selected on an empty private snapshot and cover aligned word loads
in VS, FS, GS, TCS and TES. The [Gallium draw control](NATIVE_UNIFORM_DISCOVERY.md#gallium-graphics-uniform-bounds)
selects this policy per context and checks support at submission.
[Fragment storage and counters](SHADER_IMAGE_EXECUTION.md#fragment-buffer-tasks)
use version 2 tables for aligned out-of-range words. A bounded task and
a strict task ran concurrently on two CUs. [Private Gallium submissions](SHADER_IMAGE_EXECUTION.md#gallium-fragment-buffer-submission)
select this independently of uniform and compute bounds.
[Public fragment images](SHADER_IMAGE_EXECUTION.md#public-gles-fragment-images)
check coordinates against the bound view independently of buffer policy.
[Vertex input](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-vertex-attributes)
checks each component against its original view. The independent
[compute](COMPUTE_RESOURCES.md#bounded-compute-texel-fetches) and
[graphics](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-graphics-texel-fetches)
controls select bounded texel fetches on private texture roots. A logical
miss returns zero after swizzle. Invalid bindings and physical faults
retain their error behavior. [Short uniform blocks](NATIVE_UNIFORM_DISCOVERY.md#short-uniform-blocks)
keep their exact source ranges across the six shader stages in bounded
mode. Defaults, missing bindings and invalid source windows remain strict.

The combined profile omits `GL_KHR_robust_buffer_access_behavior`. These
results do not guarantee zero reads and discarded writes for every undefined
access. API acceptance covers the listed paths on the pinned stack. Full
conformance and product qualification are separate.

## Reset producers and owners

The unified driver publishes reset causes from two functions in
[`opengpu_hw.c`](../driver/opengpu_hw.c). Both call
`opengpu_hw_notify_context_reset_locked` before signalling the failed fences.
The first cause stays with each VM until the calling file consumes it
through [the context ioctl](#linux-reset-transport-and-context-ownership).

| Producer or completion | Public outcome and coverage |
| --- | --- |
| `opengpu_timeout_work` | A known owner receives guilty and peers receive innocent. [Compute image responses](#live-compute-watchdog), [entry and page-table reads](#watchdog-during-compute-entry-fetch) and [graphics submissions](#concurrent-peer-reset-polling) exercise this path. |
| `opengpu_hw_abort` | [Scheduler expiry](#scheduler-timeout-and-recoverable-vertex-fault) passes `-ETIMEDOUT` and uses the same owner rule. [Administrative cancellation](#reset-delivery-from-a-cancelled-patch) and resets without an attributable VM yield unknown. |
| Recoverable completion | [Compute retries](DEBUG_MESSAGE_LOG.md#same-context-compute-recovery), [pre-raster fetches](#pre-raster-instruction-fetch-errors) and [fragment fetches](#fragment-instruction-fetch-error) retain the original EIO and permit reuse. Public polls return `GL_NO_ERROR`. |

The recoverable path also covers [joint UBO reads](#in-range-joint-uniform-read-error),
[per-stage selectors](#per-stage-selector-read-errors) and
[short fragment blocks](#short-fragment-uniform-block-read-error).
[Paired commands](#paired-command-reset-drain) retain the submitting VM
across either retirement order. Gallium reconciles the primary and
[private compute VM](#private-compute-reset-attribution) before retiring
the private ID. [Direct](#shared-context-reset-delivery) and
[GLThread](#glthread-reset-delivery) calls exercise shared contexts.
[Concurrent polling](#concurrent-peer-reset-polling)
consumes the peer's cause independently while the issuer is still waiting.
The Linux fixture models timer expiry and workqueue dispatch.

## Host status mapping

`driver/opengpu_context_robustness.h` maps the latched internal status
(0..3) to `GL_NO_ERROR`, `GL_GUILTY_CONTEXT_RESET`,
`GL_INNOCENT_CONTEXT_RESET` or `GL_UNKNOWN_CONTEXT_RESET`, and maps the
published robust-access flag to `GL_CONTEXT_FLAG_ROBUST_ACCESS_BIT`. Unknown
internal values map to the unknown-reset status. The kernel-free C test runs
in `scripts/test_driver.py` (`context_robustness: PASS`).

## Private compute reset attribution

A Gallium context can submit through separate graphics and compute VMs.
When the primary reports an innocent reset, Gallium checks whether its
private compute VM was guilty. A private unknown reply, malformed status
or ioctl failure yields unknown. A private VM with no notification leaves
the primary innocent result intact. The VMs retain distinct fault owner cookies.
For reset notification contexts, Gallium caches the first pending cause
before a new compute VM submits and after draining a retiring VM, while its
ID is still live. The next status query consumes that cause once.

Run `OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_gallium_compute.py`
on Linux to compile and link the compute fixture with ASan and UBSan.
Both sanitized and ordinary runs passed. The callback test models live
compute, shader unbind and delayed completion after a failed wait.
It checks separate EINTR retries on both VMs, a primary EIO that preserves
the private notification, private EIO, invalid status (EPROTO), and mixed
innocent and unknown replies. The mixed replies are injected independently
in the ioctl fixture. They were not observed in a hardware watchdog run.

## Live compute watchdog

On the dual-CU GSS7/GJP6 Verilator model, GLES 3.1 and 3.2 each dispatched
two four-invocation groups. The AXI agent withheld either the R or B response
for the original R32UI image line. The Linux fixture modeled expiry of the
armed timer and ran the production timeout worker. The executor replayed
its reset write, checked BUSY with the original IRQ state, replayed IRQ
enable and verified that a second submit was rejected during drain.

All four cases took 1,695 service cycles each. After releasing the response,
the two admitted atomic adds incremented texels 0 and 4 exactly once.
Every other byte, including the float image and SSBO, remained unchanged.
The executor checked 32 quiet cycles and replayed IRQ retirement without
a kernel completion. Both fences carried `-ETIMEDOUT`. The userspace wait
reported EIO through the synchronous debug callback. Gallium combined the
primary and private Linux reset notifications. The public reset query
returned guilty once and then no error. A version query returned
`GL_CONTEXT_LOST` and preserved its destination. The GLES 3.2 physical
read failure control kept all bytes unchanged and took 1,564 service cycles.

Reproduce with an assertion-enabled model built using
`prepare_joint_geometry_verilator.py --resource-bounds` and the tool paths
in [Local qualification environment](LOCAL_QUALIFICATION_ENVIRONMENT.md).
These runs cover the selected image line and simulated timer expiry.
They do not measure wall-clock watchdog latency.

```sh
for version in 31 32; do
  for case in watchdog write-watchdog; do
    python3 -B scripts/qualify_compute_checked_gather.py --resource-bounds \
      --dut "$DUT" --timeout 10800 "--public-gles${version}-compute-image-${case}" || exit
  done
done
python3 -B scripts/qualify_compute_checked_gather.py --resource-bounds \
  --dut "$DUT" --timeout 10800 --public-gles32-compute-image-read-fault
```

### Watchdog during compute entry fetch

On the same dual-CU model, GLES 3.1 and 3.2 each retired in 1,376
service cycles when the AXI agent held the read response for the first
64 bytes of the compute executable. The captured entry PC translated
to the selected RX address and the executable excluded every writable
range. Both runs checked the Linux watchdog reset, BUSY state, drain,
IRQ retirement, a single guilty notification and context loss. Every
physical allocation matched its initial bytes after drain, including
the two texels incremented in the later image-response cases above.
Two additional holds selected the 64-byte lines containing the Sv32
root and leaf entries for the captured PC. Both API versions retired
in 1,374 cycles for the root and 1,376 for the leaf, with the same
reset attribution, context loss and unchanged memory. The checker
verified both tables against the active address space and excluded
code and writable ranges. A shared table line can serve other requests,
so the hold identifies a physical line without identifying the requester.
The fixture simulates timer expiry and checks final memory contents.

```sh
for version in 31 32; do
  for target in root leaf fetch; do
    python3 -B scripts/qualify_compute_checked_gather.py --resource-bounds \
      --dut "$DUT" --timeout 900 "--public-gles${version}-compute-image-${target}-watchdog" || exit
  done
done
python3 -B scripts/test_compute_owner_oracle.py
python3 -B scripts/test_compute_indirect_owner.py
```

## Linux reset transport and context ownership

The Linux unified-command watchdog and abort paths signal the failed fences,
request a safe reset, and wait for the reset drain before releasing reachable
resources. The sample-stage CPU transport preflight passed 208 typed-image
cancellation cases and checked 19 invalid or missing reset-BUSY replies. Those
invalid replies retain the original job, GEM and page tables.

The image-float CPU transport also passed 208 typed-image watchdog cases.
The fixture checks that the driver arms the timer before submitting the
kernel, models expiry and invokes the production `opengpu_timeout_work`.
The owner received a single guilty notification. The hardware and scheduler
fences returned `-ETIMEDOUT`. The native parser checked the reset write
before BUSY and IRQ enable after BUSY for clean and pending IRQ histories.
It rejected an abort sequence in place of the watchdog and an extra
completion pop. BUSY and retirement replies here come from a CPU peer.
See [Live compute watchdog](#live-compute-watchdog) for the separate RTL runs.

```sh
python3 -B scripts/test_compute_host.py --sample-stage
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_compute_host.py --image-float-stage --canonical-root "$PWD"
```

`DRM_IOCTL_OPENGPU_GET_FAULT` reads a device-wide diagnostic snapshot. It
carries command tags, opcode, status and reset flags. The ioctl has no
context selector, and command tags are reused. Returning a Mesa context
reset status requires the original command's context ownership to survive
through fault retirement, with reset notifications retained independently
for each affected context.

Unified submissions with a context VM now capture a driver-private owner
cookie before the doorbell. The Linux fault snapshot and reset request
retain this value after the active fence is detached. The cancellation
preflight checks the cookie against the original context during the
reset-BUSY handshake. The cookie is allocated independently of per-file
IDs, command tags and ASIDs. Commands submitted without a context VM carry
unknown ownership.

Before signalling the failed fence, Linux latches the first notification
for each registered context. A watchdog timeout attributes the reset to
the captured owner when available. An unattributed reset or administrative
abort reports unknown cause. The new `DRM_IOCTL_OPENGPU_CONTEXT_RESET`
consumes the pending notification by looking up the context in the calling
DRM file. The CPU transport preflight checked guilty, innocent and unknown
causes, first-cause retention, repeated queries, invalid IDs and fresh
contexts. Two DRM files with context ID 1 on the same GPU received distinct
guilty and innocent notifications. Consuming one notification left the
other available. The preflight also consumed the unknown cause during the
modeled Linux cancellation handshake.

The completion race fixture runs the Linux watchdog and administrative
abort with paired geometry and compute fences, including cases where
either fence completes first. The watchdog preserves the original VM
cookie and marks that context guilty and an unrelated context innocent
before requesting reset. Administrative abort marks both unknown.

The fixture also injected a failed completion on either side of the pair.
The first fence retained `-EIO` and the remaining command kept its watchdog.
Two failed completions followed by a late watchdog produced no reset.
With one command outstanding, both the watchdog and a synchronous
`opengpu_hw_abort(..., -ETIMEDOUT)` attributed the reset to the original VM.
An administrative abort instead reported unknown to both contexts. Each
fence signalled once and released one reference. These checks use mock
MMIO and inspect Linux context state before userspace polling.

### Paired command reset drain

The Linux reset request saves the outstanding command ID, opcode and VM
cookie under the fence lock. If geometry retired first, a stuck drain
reports the remaining compute command. If both are outstanding the primary
command identifies the pair. Repeating an abort while the drain is pending
restores IRQs and polling without restarting the reset or its deadline.

The host regression runs the production fault recorder, reset request,
poll and deadline callbacks with simulated MMIO and work scheduling.
Acknowledgement through either callback preserved the abort snapshot.
Holding RESET_BUSY through the deadline produced one additional fault
with `-EIO`, `RESET_TIMEOUT` and the original command identity. The device
remained wedged. A repeated callback did not re-signal either fence or
restore a consumed notification. This covers Linux state transitions only.

A two-thread regression paused a dequeued deadline callback before it
acquired the fence lock. The poller acknowledged that drain and a new VM
timed out. The old callback left the new deadline armed without reading
MMIO or changing the fault snapshot. Only the new callback checked
RESET_BUSY. A cleared bit completed recovery and a held bit recorded
the new VM's command and wedged the device. Both fences signalled once.

Run `python3 -B scripts/test_unified_completion_race.py`. For the Linux
ASan and UBSan run, set `OPENGPU_TEST_SANITIZERS=1`.

### Gallium reset delivery

Gallium enables its device reset status callback when the hardware advertises
safe unified reset and the Linux driver confirms context reset queries.
Desktop GL and GLES 3.2 preflights interrupted discovery twice with EINTR
and still obtained the callback. With the older kernel fixture, a request
for reset notification alone failed with `ST_CONTEXT_ERROR_BAD_FLAG`.
An ordinary Gallium context still opened without the callback. Run the
[combined resource preflight](#combined-resource-contexts) with
`--public-gles32-robust-api-preflight` to check both APIs.

The pinned Mesa desktop OpenGL preflight pairs each Mesa context with a Linux
fixture context and forwards the query to the production DRM ioctl. The CPU
fixture injects the reset at the Linux notification function. The original
`glGetGraphicsResetStatusARB` entry point checks a healthy context, all three
reset causes, the no-notification strategy and an older kernel that lacks
the query. The preflight also checks that querying one context leaves the
other context's pending cause available. A [device-backed abort](NATIVE_PROTECTED_SUBMISSION.md#cancellation-during-fragment-reads)
also delivered one unknown cause through the Linux context ioctl during
each of three held-read cancellations. The [GLES replay](#reset-delivery-from-a-cancelled-patch)
checks delivery to the application's original context.

```sh
"$OUT/producer/native-gl-vertex" --reset-status-preflight "$OUT/joint-samples.bin"
```

Desktop GL and GLES 3.2 also read each location of a two-element
`mat2x3` uniform array after a single upload. A 23-byte limit rejected
each read without changing the destination. At 24 bytes each location
returned its own six floats in column order without padding or changes
to either guard. Run both commands under [clipped pixel pack destinations](#clipped-pixel-pack-destinations).

Use the pinned Mesa producer and profile from the
[public language preflight](SAMPLE_RATE_SHADING.md#public-shading-language-version-checks).

## Bounded desktop OpenGL getters

The pinned Mesa default desktop OpenGL 2.1 preflight checked
`glReadnPixelsARB`, `glGetnUniformfvARB` and `glGetnUniformivARB`.
The pixel case used a 2×2 RGBA8 region with row and pixel skips and
required 52 accessible bytes. The uniform cases returned a four-component
vector as floats and as integers, requiring 16 bytes each. Each one-byte
undersize raised `GL_INVALID_OPERATION` and preserved the entire
destination. Exact-size calls returned the expected values and preserved
padding and adjacent guard bytes. The uniform getters execute in Mesa on
the CPU. See [resource access policies](#resource-access-policies) for shader checks.

Use the pinned Mesa producer and profile from the
[public language preflight](SAMPLE_RATE_SHADING.md#public-shading-language-version-checks).

```sh
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/joint-samples.bin"
```

## Clipped pixel pack destinations

Desktop GL and GLES 3.2 use the pinned
[Mesa readback patch](../scripts/patches/mesa-22.3.6-clipped-readback.patch).
Mesa checks the same clipped packing state that it passes to the state
tracker. Clipping the left and bottom edges adds a pixel and a row to
the destination skips. With default row length, the stride still uses
the requested width before clipping.

Both entry points read two visible RGBA8 pixels on each of two rows.
Scissored clears set the bottom row to blue and magenta and the top row
to cyan and white. Both client and PBO comparisons check all four colors
in order so repeated pixels and swapped rows or columns fail.
Offsets below are relative to the client pointer or PBO offset.

| Source rectangle (x, y, w, h) | Pack row length | Alignment | Initial skips (rows, pixels) | Row starts | Required bytes |
| --- | ---: | ---: | --- | --- | ---: |
| 0, 0, 2, 2 | 5 | 4 | 1, 1 | 24, 44 | 52 |
| −1, −1, 3, 3 | 5 | 4 | 1, 1 | 48, 68 | 76 |
| −1, −1, 3, 3 | 0 | 8 | 0, 0 | 20, 36 | 44 |

For each layout the client byte count and the remaining PBO storage
after offset 16 were tested independently. One byte short returned
`GL_INVALID_OPERATION` and preserved every byte. Exact fits changed
only the two visible spans. These are Linux ASan/UBSan API preflights
using resource-model discovery, without a timed RTL draw.

```sh
for api in gl-visibility gles32-robust-api; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    --resource-bounds "--public-${api}-preflight" || exit
done
```

## GLES bounded getters and reset polling

The explicit GLES 3.2 producer checked the core `glReadnPixels` entry
point with the same 51- and 52-byte destinations. Core `glGetnUniformfv`,
`glGetnUniformiv` and `glGetnUniformuiv` rejected 15 bytes and returned
the four components at 16 bytes. The unsigned case preserved the high
bit and all ones. Every short call preserved the whole destination.

The pinned Mesa state tracker used to cache a polled reset as an
asynchronous callback and report the same cause on the next poll.
The overlay now enters the lost-context dispatch on a polled reset
without queuing a second notification. Asynchronous callbacks still
queue their status. Default desktop GL and explicit GLES 3.2 both
reported guilty, innocent and unknown causes once each. A second poll
reached the Linux ioctl and returned `GL_NO_ERROR`. Query availability
and sync status then returned ready and signalled with `GL_CONTEXT_LOST`.
The no-notification context skipped the ioctl and remained usable.

The GLES 3.2 preflight also dispatches a one-invocation SSBO shader.
At the storage submit ioctl the fixture injects a Linux reset notification
and cancels the submit. With both private IDs retired before the public
poll, a private owner reports guilty, a peer owner reports innocent and
an unattributed reset reports unknown. The no-notification case leaves
both Linux causes unread. This checks dispatch and teardown without
executing the shader on RTL or triggering a hardware watchdog.

The screen supports reset queries independently of robust buffer
access. The GSS6 profile rejects a robust pipe context with `EOPNOTSUPP`. The pinned
state tracker rejects the corresponding flag with
`ST_CONTEXT_ERROR_BAD_FLAG`. The explicit GLES 3.2 context exposes
`GL_KHR_robustness`, leaves the robust-access bit clear, reports false
for `GL_CONTEXT_ROBUST_ACCESS_KHR` and omits
`GL_KHR_robust_buffer_access_behavior`. These Linux ASan/UBSan checks
use modeled reset events. Shader resource bounds remain a separate gate.
Use a [shared two-CU model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
for capability discovery and run the overlay test in the pinned Linux
environment with a fresh output directory.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-robust-api-preflight
python3 -B scripts/test_mesa_uniform_index_patch.py --mesa "$OPENGPU_MESA_DIR" \
  --out .artifacts/mesa-patch-test
```

### Shared context reset delivery

The [robust API preflight](#gles-bounded-getters-and-reset-polling)
runs desktop GL and GLES 3.2 in separate processes. In each notification
case, two contexts shared a texture and polled distinct Linux context IDs.
The first poll consumed only the caller's cause. The peer still reported
its own guilty, innocent or unknown cause, including when the first caller
was innocent. Both subsequent polls returned `GL_NO_ERROR` and the Linux
fixture had no remaining cause. GLES also passed after cancellation of
the first context's private compute submit.

Switching back to a lost context previously restored ordinary GL dispatch.
The [Mesa overlay](../scripts/patches/mesa-22.3.6-lost-dispatch.patch)
keeps the client dispatch on the lost table when GLThread is disabled.
After switching back, `glGetString(GL_VERSION)` returned null with
`GL_CONTEXT_LOST` even after the reset notification had been consumed.
The [live patch tests](#live-share-group-resets) exercise direct dispatch
on the dual-CU device model.

### GLThread reset delivery

The [robust API preflight](#gles-bounded-getters-and-reset-polling)
repeats the desktop GL and GLES 3.2 cases with GLThread enabled. Each
threaded context switches dispatch tables and submits a texture unit
change. After a flush and worker synchronization, queue counters confirm
offloaded work and a completed batch. The compute cancellation cases
also synchronize before inspecting the retired private context.

Before the [polling fix](../scripts/patches/mesa-22.3.6-glthread-reset.patch),
rebinding a lost context could restore the client cache and let
`glGetIntegerv(GL_ACTIVE_TEXTURE)` write a value. A synchronous reset
poll now preserves lost dispatch on the client. Both direct and threaded
runs returned `GL_CONTEXT_LOST` without touching the integer destination
and rejected the version string query. These preflight cases use Linux
fixture notifications. The [worker replays](#live-glthread-resets) cover
a patch in flight on the RTL model.

## Combined resource contexts

Mesa forwards robust requests to Gallium independently of the stronger
`GL_KHR_robust_buffer_access_behavior` extension, which remains absent.
Before allocating a device context, Gallium requires support for vertex
attributes, graphics uniform blocks, graphics texel fetches, fragment
buffers, compute buffers and compute texel fetches. A missing capability
returns `EOPNOTSUPP`, translated to `ST_CONTEXT_ERROR_BAD_FLAG` by the
pinned state tracker. Private setters reject downgrades with `EPERM`.

The combined GSS7/GJP6 preflight requested ES 2.0 as the minimum version
and negotiated ordinary, robust and ordinary GLES 3.2 contexts on one
screen without a version selector. Both the robust access bit and
`GL_CONTEXT_ROBUST_ACCESS_KHR` followed the request, as did the graphics
submission flags. The separate reset test checked notification strategy
and modeled causes. The GLES 3.1 boolean query requires
`GL_KHR_robustness`, so the [compute test](COMPUTE_RESOURCES.md#bounded-compute-texel-fetches)
also checks the submitted policies and captured commands directly.

Linux ASan/UBSan tests withheld each capability in turn. The 4×4 draw
retained the 43-byte vertex and 12-byte counter views. Removing a
graphics capability prevented submission. A reused compute context
rechecked buffer support before rebinding. Restoring support allowed
an indirect retry. In the pinned Mesa environment run

```sh
python3 -B scripts/test_gallium_graphics_uniforms.py --sanitize --build /tmp/graphics --native-kernel-root "$PWD"
python3 -B scripts/test_gallium_texture_namespace.py --checked-texture-arrays --sanitize --build /tmp/textures
```

Use the [combined model](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-graphics-texel-fetches).

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles32-resource-bounds-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds --public-gles31-resource-limits-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds --public-gles32-robust-api-preflight
```

### Robust compute image boundaries

Robust GLES 3.1 and 3.2 contexts dispatched eight invocations over two
8×1 images. The X coordinates were −1, 0, 1, 2, 5, 6, 7 and 8. Each
invocation added one to R32UI, exchanged the previous bits into R32F
and stored both old values to an SSBO seeded with 0xdeadbeef. At −1 and
8 both operations returned zero and neither image changed from those
accesses. The other six pairs matched the uploads. Both unused texels
in each image and all surrounding bytes stayed intact.

The submission selected compute buffer bounds for the 64-byte SSBO
(GSM1 control 0x201). Image coordinates were checked against their own
GIU1 descriptors. Both [dual-CU replays](COMPUTE_RESOURCES.md#public-compute-image-atomics)
passed the memory checks, mapped SSBO readback, retirement and cleanup.
The GLES 3.2 case also passed with automatic version negotiation in
3,568 service cycles.

On 4×2 images, each of the same two APIs dispatched at X = 1 and 2
for Y = −1, 0, 1 and 2. Both returned words were zero in each of the
four out-of-range lanes. The four valid lanes returned the uploaded
pairs and updated only their own texels. The GIU1 pitch was 64 bytes.
Only 16 bytes per row were writable, and all 48 bytes between rows
were preserved in each image. Both replays took 3,397 service cycles.

Both APIs repeated this Y boundary check at mip 2 of a four-level
16×8 texture. The 4×2 view started at byte 768, after twelve padded
rows. The invalid accesses would reach mip 1 or mip 3 if they used
unchecked row arithmetic. Each version passed in 3,397 service cycles.
The original uploads in levels 0, 1 and 3 and the selected level's
padding remained unchanged in both images.

The same two GLES versions also ran R32UI add and R32F exchange on
2×2×2 arrays and volumes. Each dispatch used X = 1, both rows and
layer or depth coordinates −1, 0, 1 and 2. The four valid invocations
updated distinct texels at byte offsets 4, 68, 132 and 196. The 128-byte
pitch was recorded as a layer pitch for arrays and a slice pitch for
volumes. Each dispatch took 3,523 service cycles.

A single cube with six 1×1 faces used a 64-byte face pitch. Indices
0 through 5 returned distinct uploaded pairs and updated the corresponding
faces. Indices −1 and 6 returned zeros. Both versions took 3,541 cycles.
All three targets preserved padding and excluded out-of-range writes.
A three-level 4×4 cube selected mip 1 at byte 1,536. Each 2×2 face
occupied two 64-byte rows. Layered access updated (1, 1) on every
face and returned zeros for faces −1 and 6 in 3,523 cycles per API.
Binding face 5 alone as image2D restricted writes to the two eight-byte
rows at offsets 640 and 704 within that mip. Y = −1 and 2 returned
zeros, and the other five faces stayed unchanged. Both versions took
3,340 cycles. Both bindings preserved all six faces of levels 0 and 2
and all row padding.

For both APIs, three-level 4×4×2 arrays and 4×4×4 volumes selected the
2×2×2 mip at byte offset 512 or 1,024 respectively. R32UI and R32F
had distinct uploads at every level. The layered Z cases repeated in
3,523 cycles. Binding only plane 1 with layered access disabled used
image2D coordinates X = 0 and 1, Y = −1, 0, 1 and 2. Each replay took
3,340 cycles. Only the two eight-byte rows at offsets 128 and 192
relative to mip 1 were writable in each image. Four invalid lanes
returned zero pairs. The other four returned the selected plane's
original words. Both adjacent mip levels, plane 0 and padding were
unchanged. These checks cover two formats and one selected mip. See the
[replay commands](COMPUTE_RESOURCES.md#public-compute-image-atomics).

### Robust fragment storage draw

A public GLES 3.2 draw on the combined two-CU Verilator model bound
16 bytes of a reflected 32-byte output SSBO. Its [43-byte vertex view](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-vertex-attributes)
ended inside the last Z component. A four-byte std140 UBO
shared a GEM and offset 256 with a 16-byte input SSBO. Its private
GUR1 and GUB1 records retained the bounded policy and four-byte extent.
X contributed 7 and W contributed zero despite the original word
`0xa5a5a5a5`. Four fragments in a 2×2 frame each atomically added
606 to the first output word. Counter tickets 0 through 2
selected in-range stores of the prior sums. Ticket 3 selected the first
word outside the binding, which retained `0xa5a5a5a5`. Original pages,
private limits, pixel values, counter, Mesa readback and cleanup passed.
The atomic counter binding exposed 28 bytes at offset 16. Counter 6
assigned the four store tickets. Each increment of counter 7 returned
zero and the original word stayed at 12. The oracle tests permute sums
and tickets independently and reject changed guard words and nonzero
out-of-range returns.

```sh
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --public-gles32-robust-fragment-buffers --timeout 10800
```

### Robust fragment image boundaries

On the combined two-CU GSS7/GJP6 model, a robust GLES 3.2 context ran
a 2×2 ESSL 3.20 draw with four RGBA32UI images. Mesa reported 192 image
units. The three read units (0, 64 and 128) share the same low six bits.
The destination used unit 191. Binding unit 192 returned GL_INVALID_VALUE.
Indexed binding queries still returned all four original texture names,
and the linked uniforms retained the requested indices. Each binding selected
the 4×4 level between independently seeded 8×8 and 2×2 levels. The
protected program contained seven loads, five stores and two dimension
queries. Each fragment read and wrote at −1 and 4 on each axis, keeping the other coordinate
in range. Combining the four missed loads with bitwise OR before adding
to the valid color made any nonzero component observable.

All four pixels matched the three valid sources with 4 added to red and
green from `imageSize(dst)` on the write-only level. Only the center 2×2
texels of unit 191 changed. The original allocations and Mesa readback
agreed across all twelve levels after the barrier and completion.

Two additional 2×2 draws used four two-layer arrays and four 3D textures
respectively. The arrays kept two layers across all mips. The volumes
had depths 4, 2 and 1. Each shader read both planes of level one, combined
loads from Z = −1 and 2 with bitwise OR, and attempted stores at those
same out-of-range coordinates. The protected program contained five loads,
three stores and three dimension queries. The returned color included
(4, 4, 2) from the write-only destination. Only its center 2×2 texels in
plane 1 changed. The missing reads returned zero and the missed writes
left the neighboring planes and mips intact. The original GEMs matched
Mesa framebuffer readback across 24 array planes and 28 volume slices.

Gallium selects a single 3D color slice by the chosen mip's plane count.
The surface callback accepted the last valid slice at depths 5, 2 and 1
and rejected the next slice, ranges spanning two slices, multisampling
and missing render-target permission.

The two-CU depth case also rendered directly into a separate 4×4×4
single-sample RGBA32UI texture. A framebuffer attached mip 1, Z = 1,
the last slice of the 2×2×2 mip. The protected color view began at byte
1,152 of the original allocation. Only the two 32-byte pixel rows at
offsets 1,152 and 1,216 changed during the draw. The physical memory
check covered row padding and allocation guards. Mesa read back all
seven slices across the three mips and matched the four computed pixels
and the six untouched slices. This checks a single selected slice,
without layered rendering or multisampling.

The robust GLES 3.2 cube draw used four layered RGBA32UI images. The
two-CU model executed six loads, four stores and two size queries per
fragment. Reads from faces 0 and 5 and the 4×4 dimensions contributed to
the output. One bitwise OR combined all three missed loads at face
indices −1, 6 and 8 before adding the result to both color and image
output. Face 8 would alias face 0 if narrowed to three bits before
validation. All three missed reads returned zero. Stores at those
indices left the allocation
unchanged outside the four center texels of face 5 at level one. The
original allocations and Mesa framebuffer readback agreed across all
72 faces counted over the three mip levels and four bindings. Cube arrays
remain outside this check.

A robust GLES 3.2 draw on the two-CU GSS7/GJP6 model paired three
RGBA32UI sources with a read/write R32UI image at binding 1. Each of four
fragments issued imageAtomicAdd at X = −1 and Y = 4 separately, then
added 3 to its own valid texel in the 4×4 mip. Each fragment also attempted
imageAtomicCompSwap at (16, 0). With a 64-byte row pitch, an unchecked
address would reach (0, 1). The comparison matched that texel's initial
0x81010400, so a stray swap would have written 13. The word stayed intact.
The bitwise OR of all three missed returns was zero. The valid add
returned the original word.
At each center texel, imageAtomicMin returned the original word plus 3
and stored 17. Then imageAtomicMax returned 17 and stored 0xf0000001.
Both comparisons cross the sign bit. A bitwise AND with 0x50ffffff,
OR with 0x0a00ff00 and XOR with 0xff00ffff then produced 0x50000001,
0x5a00ff01 and 0xa50000fe in order. An exchange returned 0xa50000fe
and stored the original texel XOR 0xdeadbeef. The shader ORed differences
between expected and actual old values into the zero miss channel. Both
the GEM and Mesa readback matched all four distinct exchange results.

The same four fragments also added 1 at (0, 0) and attempted a compare
and swap at (3, 3). The add returned each word from 0x81010000 through
0x81010003 once, in unrestricted order. The final word was 0x81010004.
Each fragment offered a distinct replacement from its binding 3 texel.
Exactly one returned the initial 0x81010f00. All three others returned
that winner's replacement, which matched the final corner word. The
484-word protected program contained four image adds, one unsigned minimum,
one unsigned maximum, one each of AND, OR, XOR and exchange, two
compare-and-swap operations and three image loads. Only the four center words and two corners could change.
The original GEM checks, Mesa readback of all twelve levels and cleanup
passed. This checks contention within one draw on a two-CU configuration.
It does not establish how the four fragments were distributed across CUs.

Two additional robust GLES 3.2 draws on the same two-CU configuration
used R32I and R32F at binding 1. Both checked the original storage and
view formats, protected addresses, guard bytes and Mesa readback of all
twelve mip levels. The 483-word signed program issued the same twelve
atomic operations as the unsigned draw. At each center texel the negative
word plus three remained negative after a minimum with 17. A maximum
with 0x50000001 returned that negative word and stored 0x50000001.
The subsequent AND, OR, XOR and exchange checked each old value,
including the XOR result 0xe50000fe. The same two corner contention
checks passed.

The 288-word R32F program issued six exchanges per fragment. Three
misses at (−1, y), (x, 4) and (16, 0) returned positive zero without
changing neighboring texels. Each center texel returned its original
bits, then returned the exact negative zero bits 0x80000000 written by
the first exchange. The four fragments offered distinct finite values
at (0, 0). Their returned words formed a single chain from the initial
word to the final stored word. The CPU test accepts all 24 orders and
rejects duplicate returns and disconnected cycles. This covers exchange
on a single-sample R32F mip, without claiming other floating-point atomics.

Fragment image programs use a single signed five-bit vector immediate
for constants from −16 through 15, keeping the draw within the existing
512-word limit. Linux ASan/UBSan tests checked the emitted coordinates
at −16 and 15 and the scalar loads at −17 and 16 on ABIs 4, 6 and 8.

The straight-line fragment storage compiler reuses a temporary component
under register pressure only when no later instruction reads its current
value before replacement. Linux ASan/UBSan tests filled v2–v21 and checked
partial writes, masked OR and cube loads. Each case allowed reuse of W
when unused and rejected reuse when a swizzle read W. A single-component
cube load still needs all three coordinates. The three-way OR draw above
passed with the same register capacity. The
[combined model](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-graphics-texel-fetches)
also passed the robust SSBO regression above.

The ASan/UBSan host fixture also passed 40 fragment TGSI image atomic
cases on unit 3. For each of ABIs 4, 6 and 8, the compiler emitted one
atomic with the expected operation for 16 integer cases and R32F exchange.
The native validator rejected each program when read, write or atomic
permission was removed. The ABI 4 compiler rejected the other 23 cases
(read-only declarations, mismatched signedness or unsupported float
operations) without publishing a partial result. The coordinates (−1, 4)
are compiler inputs only. Returned values and memory effects on the
device remain unverified for these programs.

In the pinned Linux container, set the library paths before the host run.

```sh
export LD_LIBRARY_PATH="$PWD/depends/aarch64-root/lib"
export OPENGPU_MESA_LINK_LIBS="-l:libz.so.1 $LD_LIBRARY_PATH/libexpat.so.1.6.7"
export ASAN_OPTIONS=detect_leaks=0
python3 -B scripts/test_gallium_graphics_uniforms.py --sanitize --build /tmp/graphics --native-kernel-root "$PWD"
python3 -B scripts/test_native_sample_owner.py
python3 -B scripts/test_gallium_resource_shapes.py
python3 -B scripts/test_gallium_transfers.py
for mode in layers depth cube atomics signed-atomics float-exchange; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles32-robust-image-$mode" || exit
done
for mode in images-preflight images buffers; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles32-robust-fragment-$mode" || exit
done
```

## Reset delivery from a cancelled patch

The two-CU GSS6/GJP6 replay held the first 64-byte read of a protected
geometry job during a public GLES 3.2 `glDrawArrays(GL_PATCHES)`. The
controller resolved the original Sv32 root and verified the command,
patch range, viewport and scissor. Linux cancelled the live command.
The executor held the read response through reset, then observed the
external drain and interrupt retirement. The allocation map and every
original byte matched before release. The cancelled fence returned
`-ECANCELED`.

The same Mesa context reported a synchronous driver error inside the
application's debug group. The program label survived the failed draw.
After the group closed, `glGetGraphicsResetStatus` read
`GL_UNKNOWN_CONTEXT_RESET` from the submitting context's Linux ioctl.
Its next poll returned `GL_NO_ERROR`, while an ordinary integer query
raised `GL_CONTEXT_LOST` and left its destination untouched. The
controller checked owner retirement and acknowledged context teardown.
The uncancelled control preserved its four cleared multisample targets.

On the two-CU GSS7/GJP6 model, the submitting context consumed its
unknown reset notification and polled again before the idle context
became current. The idle context still returned GL_UNKNOWN_CONTEXT_RESET
once, then GL_NO_ERROR. Both contexts raised GL_CONTEXT_LOST on ordinary
integer queries without modifying the destination. The executor checked
the idle VM's original empty page table, distinct ASID and acknowledged
invalidation. The administrative and scheduler aborts share the same
IRQ masking and completion poll sequence. The watchdog and scheduler
replays also passed on this model, with the guilty issuer polled first
for the watchdog and the innocent peer first for the scheduler.

The second fault case dispatched the original Linux
`opengpu_timeout_work` callback while the same read was held. The fixture
checked the timeout was armed before the doorbell, modeled expiry and
rejected a disarmed timeout. The worker identified the original owner,
failed its fence with `-ETIMEDOUT` and issued the reset. Its MMIO trace
contains only reset and IRQ enable. The administrative abort additionally
masks IRQs and polls the completion status first. Replaying the wrong
sequence, swapping writes or introducing a completion pop failed validation.

The issuer received `GL_GUILTY_CONTEXT_RESET` once. Its second poll
returned `GL_NO_ERROR` before the independent idle context polled
`GL_INNOCENT_CONTEXT_RESET` and then `GL_NO_ERROR`. Both contexts
rejected ordinary queries without overwriting the destination. The
executor verified the peer's original empty 4 KiB page table, separate
ASID, exclusion from all active mappings and acknowledged shootdown.

Both cases use opt-in GLES 3.2, the production Linux functions in a
host fixture and a two-CU Verilator device. Workqueue scheduling and
wall-clock expiry are modeled. The healthy control checks the cleared
multisample attachments directly in device memory.

### Patch program diagnostics

On the dual-CU GSS7/GJP6 model, a cancelled GLES 3.2 patch and a
GLThread watchdog timeout delivered the program number and literal
label `patch %s draw` in the Mesa error callback. The callback ran
between group push and pop. The GLThread case also polled the shared
peer before the worker returned.

For cancellation and scheduler timeout with the callback detached,
the driver error occupied one Mesa log slot. Relabeling the program to
`renamed` changed the object query. A one-byte-short read preserved the
queued length and count. An exact read returned the original label and
program number, then both counters returned to zero. Reset polling and
cleanup passed. These cases use one linked graphics program.

The split-program cases linked VS, TCS, TES and GS together and bound a
separate fragment program. Mesa preserves
the VS and TES successor hints for this OpenGPU pre-raster chain. Gallium
reflects the separable stages and retains the joint compiler checks.
For separately linked programs, Gallium checks explicit locations,
base types and vector widths for 32-bit float, signed and unsigned
interfaces. Matrix columns and one-dimensional array elements occupy
consecutive locations. Mesa preserves the geometry output shape so
Gallium can compare column count, array length and offset at each
location. For implicit locations, Gallium retains NIR names and requires
matching names and slots after Mesa sorts the declarations. It rejects
mixed explicit and implicit pairs and does not remap slots.
For plain structs, Gallium keeps the Mesa struct type and assigns each
member a span with its own component mask. Nested structs, array members,
component packing and mixed separable and nonseparable stages are outside
this path.

GLES 3.2 reported the expected program for each of the five pipeline
stages with GL_CURRENT_PROGRAM zero. Both administrative cancellation
and an in-range vertex read failure produced the draw error without a
program number or either label. The vertex case retained the pipeline
across EIO and successfully redrew on fresh targets without reset. The
four multisample attachments and guards passed the same checks as the
[vertex fault control](#scheduler-timeout-and-recoverable-vertex-fault).

The varying case used different GS and FS variable names at location 2.
The GS emitted a flat green unsigned vector at each vertex. The FS
swapped red and green before writing all four targets. Both submissions
used exactly the four components at slot 2. The dual-CU retry matched
the expected red samples and guards. The interface helper rejected a
missing slot, signedness mismatch and width mismatch in host checks.
The array and matrix cases passed flat `uvec2[2]` and `mat2` respectively.
Both used only the first two components of locations 2 and 3 on both
submissions. The fragment shader reversed each pair to produce the
expected red samples across four targets after the vertex fault.
Host checks rejected a `vec2[2]` versus `mat2` mismatch in both directions,
overlap and slot overflow. A seven-element array of two-column matrices
fit alongside a matrix at slots 14 and 15. This capacity case did not
run on RTL.

Mesa rejected a GLES 3.2 geometry output of type `uint[2][2]` at compile
time with the array-of-arrays diagnostic. A legal `mat2[2]` used the first
two components at locations 2 through 5 on both submissions. The FS
converted all eight distinct values to unsigned integers and applied
per-component XOR masks. The dual-CU retry passed all four targets and
guards in 47,713 service cycles after the 7,743-cycle vertex fault.
Host checks rejected a `vec2[4]` with the same slot footprint in either
direction.

The struct case passed a flat `Payload` with a highp `uvec2 rg` and
a highp `float alpha` at locations 2 and 3. A separate FS with only the
member name changed from `alpha` to `renamed` linked successfully but
failed `glValidateProgramPipeline`. Restoring the matching FS on the
same pipeline passed validation. Both submissions used exactly XY at
location 2 and X at location 3. After the vertex fault (7,743 service
cycles), the dual-CU retry (44,925 cycles) swapped the color channels
and converted alpha to unsigned, passing all four targets and guards.

In the mixed case, indexed extension enumeration returned
`GL_EXT_separate_shader_objects` exactly once. The EXT entry points
generated and bound the pipeline, installed its stages and validated it.
Core queries checked the validation status and stage bindings. Two FS
programs linked independently but failed pipeline validation. One moved
the explicit GS variable from location 1 to 3 while retaining its name.
The other made an implicit variable explicit only on the FS side.

Restoring the valid FS allowed different names at location 1. Mesa
assigned the two implicit variables to slots 0 and 2 despite opposite
declaration order. Both submissions used mask `0x113`. Four distinct
input values produced red on all four guarded targets after a 7,743-cycle
vertex fault and a 45,571-cycle retry. Mesa 22.3.6 canonicalizes separable
I/O in `gl_nir_link_varyings.c` and checks explicit locations and implicit
names in `shader_query.cpp`. This case required no driver remapping.
It does not establish support for other linkers assigning different
slots to matched implicit names.

The implicit case declared two flat `uvec2` variables in opposite orders
in GS and FS. Both submissions used only the first two components of
slots 0 and 1. The vertex fault retired in 7,743 service cycles. The
same-context retry without reset retired in 44,925 cycles and passed
the four red sample targets and guard checks. Host checks rejected a
different name at the same slot and a mixed explicit and implicit pair.

```sh
run_patch_check() {
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    --resource-bounds --timeout 1800 "$@"
}
run_patch_check --public-gles32-reset-draw &&
run_patch_check --public-gles32-timeout-draw --concurrent-reset-peer &&
run_patch_check --public-gles32-reset-draw --queued-reset-peer &&
run_patch_check --public-gles32-scheduler-timeout-draw --queued-reset-peer &&
run_patch_check --public-gles32-reset-draw --separate-fragment-program &&
run_patch_check --public-gles32-vertex-fault-draw --separate-fragment-program &&
run_patch_check --public-gles32-vertex-fault-draw --varying-fragment-program &&
run_patch_check --public-gles32-vertex-fault-draw --array-fragment-program &&
run_patch_check --public-gles32-vertex-fault-draw --matrix-fragment-program &&
run_patch_check --public-gles32-vertex-fault-draw --matrix-array-fragment-program &&
run_patch_check --public-gles32-vertex-fault-draw --struct-fragment-program &&
run_patch_check --public-gles32-vertex-fault-draw --mixed-fragment-program &&
run_patch_check --public-gles32-vertex-fault-draw --implicit-fragment-program &&
run_patch_check --public-gles32-compute-image-debug
```

### Live share group resets

All six combinations of administrative cancellation, watchdog timeout
and scheduler timeout with shared or independent contexts passed on the
two-CU GSS7/GJP6 Verilator model. Before the patch draw, the idle context
recognized the issuer's linked program through `glIsProgram` only in
shared mode. The contexts retained separate Linux IDs and address spaces.

Administrative cancellation delivered unknown to both contexts. Watchdog
expiry delivered guilty to the issuer first and innocent to the peer.
Scheduler expiry delivered innocent to the peer before the guilty issuer.
After switching back to the first caller, two more reset polls returned
`GL_NO_ERROR`. After destroying that caller, the survivor also polled
twice without a repeat. Both ordinary draw-buffer queries still raised
`GL_CONTEXT_LOST` and left the destination unchanged. All runs checked
retirement and cleanup. The Linux fixture controls cancellation and
timer expiry during a held device read. These are single-threaded GL
calls on a simulated device.

```sh
for mode in reset timeout scheduler-timeout; do
  for peer in independent shared; do
    set --
    if [ "$peer" = shared ]; then set -- --shared-reset-peer; fi
    python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
      --timeout 10800 "--public-gles32-$mode-draw" "$@" || exit
  done
done
```

### Live GLThread resets

With GLThread enabled on both GLES 3.2 contexts, the shared program passed
administrative cancellation, watchdog expiry and scheduler expiry on the
two-CU GSS7/GJP6 Verilator model. The tests leave synchronous debug output
off because Mesa disables GLThread when that option is enabled. Each run
checked the submitting context's worker identity at the joint draw ioctl,
fence wait and driver error callback. The error arrived between the debug
group push and pop. The program label survived the failed draw.

After the batch finished, both contexts reported the same causes and
poll order as the [direct replays](#live-share-group-resets). After
rebinding and peer destruction, the active texture query preserved its
destination and returned `GL_CONTEXT_LOST`. The Linux fixture initiates
the abort while a device read is held. Client reset polling follows worker
synchronization. The [concurrent variant](#concurrent-peer-reset-polling)
polls the peer before the batch returns.

```sh
for mode in reset timeout scheduler-timeout; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
    --timeout 10800 "--public-gles32-$mode-draw" --glthread-reset-peer || exit
done
```

### Concurrent peer reset polling

On the two-CU GSS7/GJP6 model, a second client thread bound the shared
idle context and obtained a healthy reset poll before patch submission.
After Linux recorded the reset, the submitting GLThread worker waited
inside the fence wait function until the peer completed two more polls.
The peer received unknown for administrative cancellation and innocent
for both watchdog and scheduler expiry. Its next poll returned no error.
Ordinary and cached integer queries reported context loss and preserved
their destinations.

At that point the issuer had made only its initial healthy poll. After
the batch returned it received unknown for cancellation or guilty for
either timeout, exactly once. Rebinding the peer on the original client
and destroying it did not revive either context. All three runs passed
retirement and cleanup. Barriers fix the polling order after the Linux
reset and before worker return. This tests public polling during an
outstanding batch, without simultaneous ioctl calls or an unsolicited
client callback.

```sh
for mode in reset timeout scheduler-timeout; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
    --timeout 900 "--public-gles32-$mode-draw" --concurrent-reset-peer || exit
done
```

### Reset during shader entry fetch

The public GLES 3.2 draw submits one triangle through five linked stages
to four 4×4, four-sample RGBA32UI targets on the two-CU GSS7/GJP6 model.
The controller translates the original executable addresses through Sv32
and compares each program with its linked bytes. The selected 64-byte
entry line must be disjoint from the other programs, the vertex buffer
and all writable ranges. The executor requires an actual held AXI response
at that line before Linux requests reset.

| Held response | Linux path | Issuer / shared peer |
| --- | --- | --- |
| Job descriptor or TCS entry | Administrative cancellation | Unknown / unknown |
| VS or FS entry | Watchdog | Guilty / innocent |
| TES or GS entry | Scheduler timeout | Guilty / innocent |

In each run the peer polled first while the issuer's GLThread worker
was waiting. Both contexts consumed their cause once. The reset retained
the VM until the withheld read drained and the executor checked interrupt
retirement and cleanup. The descriptor control preserved every allocation
byte. At shader entry, private workspace may already contain writes.
The allocation map, all four complete attachment allocations including
padding, the vertex buffer and every byte outside the kernel's writable
ranges matched the original memory.

Use the same model as the [API preflights](#p31-api-acceptance).

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
  --timeout 1800 --public-gles32-reset-draw --concurrent-reset-peer
for spec in vs:timeout tcs:reset tes:scheduler-timeout gs:scheduler-timeout fs:timeout; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
    --timeout 1800 "--public-gles32-${spec#*:}-draw" --concurrent-reset-peer \
    --hold-patch-fetch "${spec%:*}" || exit
done
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_native_sample_owner.py
```

### Scheduler timeout and recoverable vertex fault

On the two-CU combined-bounds model, the Linux DRM scheduler timeout
callback aborted a live robust GLES 3.2 patch. The idle context consumed
its innocent notification first. The issuer still received its guilty
notification once. Timer expiry was simulated.

A physical read error on the original in-range vertex buffer retired
with `-EIO`. The IRQ path preserved the decoded GNZ3 report (status 2,
stage 5) in the owner's fault snapshot. Neither the fault nor the retry
reported a reset. The same context, page table, linked programs and vertex
allocation drew successfully into fresh four-sample targets. All four
RGBA32UI attachments matched the central 2×2 scissor, including all
16 covered samples per attachment, untouched pixels and guard bytes.

Joint screens use compact NIR arrays so each control invocation writes
one indexed outer tessellation level. Mesa 22.3.6's vector lowering
otherwise replaces the whole vector on a dynamic store, overwriting
other invocations' levels. The redraw uses the original indexed shader.
These checks use opt-in GLES 3.2 and do not measure product throughput.

```sh
# Combined resource-bounds model
for mode in reset timeout scheduler-timeout vertex-fault; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
    --timeout 10800 "--public-gles32-$mode-draw" || exit
done
# Original GSS6/GJP6 control
python3 -B scripts/qualify_compute_checked_gather.py --dut "$GSS6_DUT" --timeout 10800 \
  --public-gles32-geometry-draw
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/test_unified_completion_race.py
python3 -B scripts/test_gallium_resource_shapes.py
```

The Linux host check passed with the C MMIO fixture and the C++ capture
parser both built with `-fsanitize=address,undefined -fno-omit-frame-pointer`.
It exercises the production timeout callbacks with simulated workqueue
dispatch and checks the recorded register accesses. The standalone
`native_joint_geometry_live_kernel.c` check here is syntax-only. The live
Mesa replay compiles its host bridge with both sanitizers and disables
leak detection. Neither test instruments the GPU shader code or RTL.

```sh
OPENGPU_TEST_SANITIZERS=1 ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  python3 -B scripts/test_native_mmio_capture.py --executor-root .
```

## Indexed uniform blocks across patch stages

The opt-in robust GLES 3.2 patch uses one std140 block at binding 7.
TCS, TES and GS add the selected vector's x, y and z components respectively
to the horizontal position. Both tests expect zero net translation on the
first draw and a shift of +1 on the second. They exercise different state
changes with the same linked program.

* `joint-uniforms` changes the index from 1 to 0. The sums are
  `4 + 8 - 12 = 0` and `16 + 32 - 47 = 1`.
* `joint-uniform-range` keeps index 1 and byte offset 256. The original
  buffer contains both vectors throughout. A 16-byte binding excludes the
  second vector, so each stage must read zero. Clamping to vector 0 would
  produce +4. Expanding the binding to 32 bytes exposes `4 + 8 - 11 = 1`.

The short-range submission preflight passed on the combined profile.
Public program queries reported the same three stage references for the
block, array and selector. Binding 7 exposed 16 bytes while the linked block
still reported 32 bytes, one active array of two vec4 values at offset zero
with a 16-byte stride, and selector value 1.

On two CUs the index 1 and index 0 draws retired in 48,631 and 45,183
service cycles respectively. In the separate range test, the 16-byte and
32-byte draws retired in 48,529 and 45,149 service cycles respectively.
In both tests all four attachments matched at every sample.
Within the scissor, coverage changed from columns 1 and 2 to column 2 alone
on rows 1 and 2. The original buffer, linked programs and page-table root
were unchanged. The continuation and final cleanup checks passed.

The oracle checks stage descriptors and selectors before execution and
compares every attachment sample after each draw. These cases cover the
combined resource-bounds model and do not establish default GLES 3.2 support.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --public-gles32-joint-uniform-range-preflight
for mode in joint-uniform-range joint-uniforms; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    --timeout 10800 "--public-gles32-$mode" || exit
done
```

### In-range joint uniform read error

The robust GLES 3.2 draw keeps binding 7 at offset 256 with 32 bytes
and index 1 for both submissions. The controller follows the TCS root
and the shared tessellation block descriptor, verifies the selected
vector is in range and translates the read-only line through the active
page table. Only the first submission receives a physical read error.

On two CUs the failed draw retired in 12,353 service cycles. The sync
object returned EIO. Linux retained the submitting owner and GNZ3 status 1
at stage 5. All four attachments retained their clear values. Reset
polling returned GL_NO_ERROR before the fault, after it and after the
retry. With fresh attachments in the same context, the unchanged program
and original UBO produced the shifted coverage in 45,149 service cycles.
All samples and final cleanup passed. This tests the shared tessellation
block line, without attributing a separate fault to TES or GS.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --timeout 10800 --public-gles32-ubo-fault-draw
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
```

### Per-stage selector read errors

The two-CU robust GLES 3.2 PATCHES replay kept the full 32-byte binding
and `pick = 1` from the joint UBO fault case. Each run injected one
physical read error on the first draw. The controller followed the three
default uniform descriptors through the active Sv32 page table. It checked
that the selector lines were read-only, distinct from each other and
separate from the block data. The selected line identifies the shader.
The GNZ3 report for all three cases was status 1, stage 5.

| Selector | Failed draw service cycles | Same-context retry service cycles |
|---|---:|---:|
| TCS | 12,081 | 45,149 |
| TES | 19,357 | 45,149 |
| GS | 27,891 | 45,149 |

Each failed fence returned EIO and Linux retained the submitting owner.
The four multisample targets kept their clear values. The original context
then drew the expected shifted triangle into fresh targets with the same
program and UBO. All samples matched and reset polling returned GL_NO_ERROR.
These cases isolate default uniform reads. TCS and TES still share block data.

Run with the combined resource model.

```sh
for stage in tcs tes gs; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
    --timeout 10800 "--public-gles32-$stage-selector-fault-draw" || exit
done
for suite in native_sample_owner_oracle native_joint_geometry_live_oracle native_sample_owner; do
  python3 -B "scripts/test_$suite.py" || exit
done
```

### Pre-raster instruction fetch errors

Four dual-CU robust GLES 3.2 draws injected one physical read error at
the first instruction of the selected program. Each replay compared all
five RX mappings with the linked code and excluded the other executables,
vertex allocation and writable ranges from the selected 64-byte line.
The observed physical line identifies the stage. GNZ3 alone cannot
distinguish a TCS fetch from a TES or GS fetch or a range data failure.

| Entry | GNZ3 stage | Status | Fault cycles | Retry cycles |
| --- | --- | --- | --- | --- |
| VS | 5 | 2 | 8,185 | 43,939 |
| TCS | 5 | 1 | 8,763 | 43,939 |
| TES | 5 | 1 | 15,495 | 43,939 |
| GS | 5 | 1 | 24,131 | 43,939 |

No failed draw retired a range or published patch or frame output.
Linux attributed EIO to the submitting owner. All three reset queries
per case returned GL_NO_ERROR. The original context, page tables,
vertex allocation and linked code were reused with fresh attachments.
All four 4×4 multisample targets and guards passed.

```sh
for stage in vs tcs tes gs fragment; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
    --timeout 1800 --public-gles32-"$stage"-fetch-fault-draw || exit
done
```

### Fragment instruction fetch error

The robust public GLES 3.2 PATCHES draw on two CUs used four 4×4
attachments with four samples each. The replay checked all five linked
executables against the RX mappings and injected one physical read
error at the first fragment instruction line. That line was disjoint
from the other programs and all writable ranges.

The failed draw retired in 31,815 service cycles with one completed
patch, no image stores or resolves and unchanged clear samples.
Linux retained the submitting owner and the fence returned EIO. The
same context and linked program drew into fresh attachments in 43,905
service cycles. Every sample matched, and reset queries before the
fault, after it and after retry returned GL_NO_ERROR.

GNZ3 stage 6 carries status 5 for the shader trap and status 3 for
a fragment data fault. The private replay formats `OGCAP018` and
`OGCAP011` check those cases separately. The injected physical line
identifies the instruction fetch. Status 5 alone does not identify a PC.

Build the combined model with the updated capture parser using the
[local environment](LOCAL_QUALIFICATION_ENVIRONMENT.md), then run:

```sh
python3 -B scripts/prepare_joint_geometry_verilator.py --resource-bounds \
  --output "$DUT" --firtool "$FIRTOOL" --jobs 8 --build-memory-mib 32768
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --timeout 10800 --public-gles32-fragment-fetch-fault-draw
for suite in native_sample_owner_oracle native_joint_geometry_live_oracle native_sample_owner; do
  python3 -B "scripts/test_$suite.py" || exit
done
# In the pinned Linux environment
OPENGPU_TEST_SANITIZERS=1 ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  python3 -B scripts/test_native_mmio_capture.py --executor-root .
```

### Short fragment uniform block read error

A robust GLES 3.2 PATCHES draw on two CUs bound 12 bytes at offset 256
of a buffer containing the four unsigned words (19, 61, 127, 233).
The fragment shader read the whole vector. The replay verified the
original buffer and the bounded private view on both submissions.

A physical read error on the first in-range snapshot line produced
GNZ3 stage 6, status 3 and Linux EIO after 32,318 service cycles.
All four 4×4 multisample attachments retained their clear values.
The same context, program and original buffer drew into fresh attachments
in 47,366 service cycles. All four samples of each covered pixel in each
attachment contained (19, 61, 127, 0). Reset queries before the error,
after it and after the retry returned GL_NO_ERROR. This checks one short
fragment UBO view and one recoverable data error.

Use the combined resource-bounds model built above and run

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --timeout 10800 --public-gles32-fragment-ubo-fault-draw
python3 -B scripts/test_native_sample_owner_oracle.py PublicPatchTests
```
