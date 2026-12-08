# Context robust-access and reset status

Status: standalone integrated component with directed tests on local main. It
publishes the context-flag and reset-notification state contract; per-resource
robust memory behavior, API object lifetime and physical reset timing remain
open.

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

Robust memory access behavior at each resource owner (out-of-range reads
returning zero, discarded writes, shader memory fault handling), API object
lifetime and context-destroy semantics, delivery of reset events from all
fault owners, and product/API qualification remain open.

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
other context's pending cause available. Device-backed notification and
resource-level robust access remain pending.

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
