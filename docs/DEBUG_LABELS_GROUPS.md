# Bounded debug object labels and groups

Mesa owns [public object lifetimes](#public-object-lifetimes). The RTL
store below has independent capacity and reset tests. Public API checks
do not establish a connection to the RTL message envelope.

`DebugLabelStore` retains eight object labels and an eight-deep group stack.

## Contract

- A label is keyed by a 4-bit object type and 32-bit object id and carries a
  byte length (0..31) plus eight payload words. Writing an existing key
  replaces its text without changing the count; a new key takes the first free
  slot. A write when the table is full is dropped and sets the sticky overflow
  flag.
- Removing a key clears its slot. Queries return the stored label or a
  not-found result tagged with the caller's tag. The query samples the
  table before same-cycle writes and holds that snapshot until consumed
  or cancelled by clear.
- The group stack stores complete labels. Push appends when the stack has
  room and drops with the same overflow flag when full; pop removes the
  current group and is ignored at depth zero. `groupValid` and `group` expose
  the current label; `groupDepth` exposes the depth.
- An explicit clear empties the table, stack and overflow flag so a reused
  context starts clean. Reset initializes the table to empty.

## Directed evidence

`DebugLabelStoreSpec` passes five cases:

- eight labels with exact payload round-trips, in-place replacement, removal
  and re-addition, and count/full tracking;
- a ninth new key dropped with the overflow flag set, then a clear restoring
  an empty table and admitting a fresh label;
- eight pushed groups with current-label tracking at every depth, a ninth
  push dropped, pop-to-empty and push after clear;
- held query results under backpressure;
- a simultaneous replacement followed by removal, insertion after a miss,
  and cancellation of an outstanding response on clear.

```sh
sbt 'testOnly opengpu.graphics.DebugLabelStoreSpec'
```

## Public object lifetimes

The [Mesa preflight](DEBUG_MESSAGE_LOG.md#public-debug-log) labelled a
buffer, read its full and truncated names, cleared the label, and checked
`GL_INVALID_VALUE` after deleting the buffer. The
[cancelled patch](CONTEXT_ROBUSTNESS.md#reset-delivery-from-a-cancelled-patch)
retained the program label across a synchronous driver error. The callback
observed the application group on both sides of that error. These API
checks use Mesa's object namespace. The bounded RTL label store and
message envelope are checked separately.

### Shared objects and context-local groups

The default GLES 3.2 resource preflight used two contexts in one share
group. A 255-byte buffer label round-tripped. Explicit and implicit
256-byte labels raised GL_INVALID_VALUE and retained the previous text.
The same explicit limit preserved a sync object's label. Mesa 22.3.6's
[object label patch](../scripts/patches/mesa-22.3.6-object-label.patch)
validates and allocates the replacement before releasing the prior label.
Allocation failure was not injected.

Both objects retained a four-byte label set by the peer after that
context was destroyed. The attached shader's label remained readable
after deletion was requested. Detaching it from the last program ended
its lifetime. Queries for that shader and a deleted sync object returned
GL_INVALID_VALUE. The peer stack reached its reported limit of 64.
An extra push returned GL_STACK_OVERFLOW at depth 64 and a pop at the
base returned GL_STACK_UNDERFLOW at depth 1. The owner's depth stayed
at 2 until its own pop.

Use the [combined resource model](MOBILE_GPU_RESOURCE_LIMITS.md#default-gles-version-and-storage-reporting).

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" \
  --resource-bounds --timeout 10800 --public-gles32-resource-bounds-preflight
```
