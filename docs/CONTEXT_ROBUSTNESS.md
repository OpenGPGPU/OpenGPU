# Context robust-access and reset status

The context component publishes the flag and reset-notification contract.
The Linux transport also tracks ownership through fault retirement.
[Protected submissions](NATIVE_PROTECTED_SUBMISSION.md#resource-isolation-and-recovery-coverage)
exercise resource isolation and recovery on the two-CU models.

`GraphicsContextRobustness` owns the context-level state behind
`glGetGraphicsResetStatus` and `GL_CONTEXT_FLAG_ROBUST_ACCESS_BIT`.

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

## Remaining work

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
can be selected on an empty private snapshot and cover aligned word loads
in VS, FS, GS, TCS and TES. The [Gallium draw control](NATIVE_UNIFORM_DISCOVERY.md#gallium-graphics-uniform-bounds)
selects this policy per context and checks support at submission.
[Fragment storage and counters](SHADER_IMAGE_EXECUTION.md#fragment-buffer-tasks)
use version 2 tables for aligned out-of-range words. A bounded task and
a strict task ran concurrently on two CUs. [Private Gallium submissions](SHADER_IMAGE_EXECUTION.md#gallium-fragment-buffer-submission)
select this independently of uniform and compute bounds.
[Vertex input](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-vertex-attributes)
checks each component against its original view. The independent
[compute](COMPUTE_RESOURCES.md#bounded-compute-texel-fetches) and
[graphics](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-graphics-texel-fetches)
controls select bounded texel fetches on private texture roots. A logical
miss returns zero after swizzle. Invalid bindings and physical faults
retain their error behavior.

The protected bounds and reset tests do not guarantee zero reads and
discarded writes for all out-of-range shader accesses. Public reset
delivery from each fault source and product qualification remain open.

## Host status mapping

`driver/opengpu_context_robustness.h` maps the latched internal status
(0..3) to `GL_NO_ERROR`, `GL_GUILTY_CONTEXT_RESET`,
`GL_INNOCENT_CONTEXT_RESET` or `GL_UNKNOWN_CONTEXT_RESET`, and maps the
published robust-access flag to `GL_CONTEXT_FLAG_ROBUST_ACCESS_BIT`. Unknown
internal values map to the unknown-reset status. The kernel-free C test runs
in `scripts/test_driver.py` (`context_robustness: PASS`).

## Linux reset transport and context ownership

The Linux unified-command watchdog and abort paths signal the failed fences,
request a safe reset, and wait for the reset drain before releasing reachable
resources. The sample-stage CPU transport preflight passed 208 typed-image
cancellation cases and checked 19 invalid or missing reset-BUSY replies. Those
invalid replies retain the original job, GEM and page tables.

```sh
python3 -B scripts/test_compute_host.py --sample-stage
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
before requesting reset. Administrative abort marks both unknown. Run
the CPU fixture with `python3 -B scripts/test_unified_completion_race.py`.

Gallium enables its device reset status callback when the hardware advertises
safe unified reset and the Linux driver confirms context reset queries. The
pinned Mesa desktop OpenGL preflight pairs each Mesa context with a Linux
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
the CPU. These checks leave shader resource-level robust access open.

Use the pinned Mesa producer and profile from the
[public language preflight](SAMPLE_RATE_SHADING.md#public-shading-language-version-checks).

```sh
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/joint-samples.bin"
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

The screen supports reset queries independently of robust buffer
access. Missing bounds capabilities cause pipe creation to fail with
`EOPNOTSUPP`. The pinned
state tracker rejects the corresponding flag with
`ST_CONTEXT_ERROR_BAD_FLAG`. The ordinary GLES 3.2 context exposes
`GL_KHR_robustness`, leaves the robust-access bit clear, reports false
for `GL_CONTEXT_ROBUST_ACCESS_KHR` and omits
`GL_KHR_robust_buffer_access_behavior`. These Linux ASan/UBSan checks
use modeled reset events. The positive case overlays six successful bounds
queries on the discovery profile. Mesa forwards the robust request to the
driver independently of the stronger buffer behavior extension. GLES 3.2
then reports both the robust context bit and a true robust-access boolean,
without exposing the extra extension. Desktop GL checks the pipe policy
and notification strategy because the default desktop profile does not
accept the context flags query. Device execution remains a separate gate.
Use a [shared two-CU model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
for capability discovery and run the overlay test in the pinned Linux
environment with a fresh output directory.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-robust-api-preflight
python3 -B scripts/test_mesa_uniform_index_patch.py --mesa "$OPENGPU_MESA_DIR" \
  --out .artifacts/mesa-patch-test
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

```sh
for mode in reset timeout geometry; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles32-$mode-draw" || exit
done
python3 -B scripts/test_native_sample_owner_oracle.py
python3 -B scripts/test_native_joint_geometry_live_oracle.py
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_native_mmio_capture.py
python3 -B scripts/test_unified_completion_race.py
```

## Gallium robust context admission

A direct `PIPE_CONTEXT_ROBUST_BUFFER_ACCESS` request enables compute buffer
and texel fetch bounds, graphics uniform and texel fetch bounds, vertex
attribute bounds and fragment buffer bounds before allocating the device
context. Private setters cannot disable those policies. Ordinary contexts
retain independent defaults.

The Mesa 22.3.6 Linux ASan/UBSan fixture passed with each of the six
capabilities withheld in turn, then with all present. It checked all six
downgrade attempts, graphics and fragment flags and isolation from an
ordinary context. A 4×4 draw with storage and an atomic counter reached
the Linux submit fixture with all four graphics flags and no per-draw
override. Removing each graphics capability in turn rejected submission
without changing the sequence number. After restoration the queued job
retained the bounded vertex and texel policies, the 43-byte vertex view
and the 12-byte counter view through context destruction. The strict
control retained the full 48-byte vertex view.

A second test submitted an ESSL compute shader with
textures, storage, an image, a uniform block and a counter. Direct and
indirect launches carried both compute flags and marked texture roots
without private overrides. Losing buffer support on a reused compute
context or fetch support on recreation stopped submission before resource
binding. Restoring support allowed the indirect retry. These CPU tests
use modeled capability replies. Full device replay with a public robust context
remains open.

```sh
python3 -B scripts/test_gallium_graphics_uniforms.py --sanitize \
  --build "$(mktemp -d)/graphics" --native-kernel-root "$PWD"
python3 -B scripts/test_gallium_texture_namespace.py --checked-texture-arrays --sanitize \
  --build "$(mktemp -d)/textures"
```

### GLES context creation from discovery

The resource bounds preflight reads the two compute controls through
Linux GET_PARAM and the four graphics controls from the joint profile.
It creates ordinary, robust and ordinary contexts on one screen and
checks both GLES 3.2 queries and the graphics submission flags each time.
The stronger buffer behavior extension must remain absent.

Linux ASan/UBSan passed with CPU-constructed bounds profiles. Replacing
either side with the previous fragment buffer profile independently
prevented robust context creation. This checks API admission only. To
repeat with model discovery, build the [resource bounds model](LOCAL_QUALIFICATION_ENVIRONMENT.md)
and run the following with its output directory as `DUT`.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-resource-bounds-preflight
```

### Robust fragment storage draw

The GLES 3.2 case binds 16 bytes of a reflected 32-byte output block.
Four fragments atomically add 599 to the first word. Counter tickets
0 through 2 select in-range stores of the prior sums. Ticket 3 selects
the first word outside the binding, which must retain 0xa5a5a5a5.
The GPU check compares original pages, private descriptor limits, pixels,
counter results and Mesa readback independently of fragment order.

With CPU-constructed discovery, Linux ASan/UBSan submission passed for
both this 2×2 draw and the original GLES 3.1 full binding. The CPU oracle
tested all permutations of sums and tickets, rejecting a changed guard.
These results do not establish RTL execution. Use the resource bounds
model for the preflight and live draw respectively.

```sh
PYTHONPATH=scripts python3 -B -m unittest test_native_sample_owner.SampleProtocolTests
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-robust-fragment-buffers-preflight
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-robust-fragment-buffers
```
