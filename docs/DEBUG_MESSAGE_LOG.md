# Bounded debug message log

The RTL log and the [public Mesa debug log](#public-debug-log) are
tested separately. The RTL cases cover bounded storage, group keys and filtering.
The public cases cover API callbacks, driver errors and scoped filters.

`DebugMessageLog` is a fixed-depth circular store of debug output records.

## Contract

- A record carries a 32-bit id, 4-bit source, 4-bit type, 3-bit severity, a
  5-bit byte length (0..31) and eight 32-bit payload words. The log does not
  interpret the enum values.
- Insertion is always accepted. While the log is full the new record is
  dropped and the sticky overflow flag is set. Reads return records in
  insertion order. The overflow flag clears only once the log has emptied or
  an explicit reset occurs.
- The default depth is eight records; the depth must be a power of two. A
  reset clears the store, the count, the overflow flag and both pointers so a
  reused context starts empty.
- `count`, `full` and `overflow` are published continuously. `out` is valid
  whenever at least one record is present and holds its payload under
  backpressure.
- A compound filter retains a record only when its severity, source and type
  each have an enabled bit in the three mask inputs. Filtered records are
  dropped silently: they neither occupy the log nor set the overflow flag,
  even when the log is full. The optional sixteen-slot ID list applies
  independently. Both enabled filters must pass before a record can set
  overflow or consume a slot.

## Directed evidence

`DebugMessageLogSpec` passes five cases:

- five records with distinct metadata and payloads read back in order;
- filling the log, dropping a ninth record, holding the oldest result under
  backpressure, preserving order for the retained records and clearing the
  overflow only after the log empties;
- reset clearing count, overflow and fullness and admitting fresh records;
- the compound severity/source/type filter, silent filtered drops when full,
  and overflow only when an accepted record cannot be stored;
- two nested groups popped while the log was full, reserved ID zero,
  filtered drops, sticky overflow, ring wrap, group reset and reuse. The
  timestamp and group key stayed paired with each retained payload.

```sh
sbt 'testOnly opengpu.graphics.DebugMessageLogSpec opengpu.graphics.DebugMessageEnvelopeUnitSpec opengpu.graphics.DebugMessageIdFilterUnitSpec opengpu.graphics.DebugLabelStoreSpec'
```

## Transport envelope

`DebugMessageEnvelopeUnit` attaches the current 64-bit timestamp and the
current debug-group label key to each record. A record without a valid group,
or with object type zero, carries a cleared label so consumers cannot attribute
it to a stale object. The envelope holds the first timestamp and key while
the producer holds a stalled message, even if the clock advances or the
group changes. The log samples the pre-edge top of its own group stack
and stores the envelope together in one slot. The output key identifies
the group at insertion and does not snapshot its label text. Explicit
reset clears the queue and label store together. The four suites above
passed 12 tests. Host MMIO and Mesa delivery remain outside these tests.

One directed case
covers timestamp/label attachment, cleared labels, zero object type and held
records (`DEBUG_ENVELOPE`).

## Unified command fault history

The unified AXI host records failed completion handshakes in an eight-entry
device-wide RTL log. A stalled completion produces no duplicate. Successes
and completions discarded during command reset produce no entry. A full log
drops the incoming failure and keeps overflow set until empty. The log never
blocks command retirement, changes the IRQ or pops the normal completion.
The command reset clears all records. The 64-bit host clock counter continues
through a command reset and starts at zero on hardware reset.

Read the unified COMPLETION_POP register at 0x130 without writing it.
A return value of 0x640 identifies the bank. Check the mapped aperture
covers 0x65f before checking the magic. Use one serialized device owner.
The records have no process identity and must not be forwarded to an
application by matching a reused command ID alone.

| Offset | Meaning |
| --- | --- |
| 0x640 | GDF1 magic 0x47444601 |
| 0x644 | Count in bits 3:0, full in bit 4, sticky overflow in bit 5 |
| 0x648 | Oldest failure in the normal completion encoding, including opcode bit 3 at bit 16 |
| 0x64c, 0x650 | Low and high words of the completed byte count |
| 0x654, 0x658 | Low and high words of the acceptance cycle |
| 0x65c | Full-word write of 1 consumes the oldest fault. Reads return zero |

The five record words read zero when empty. Other writes return SLVERR.
The device stores the packed completion as the message ID and the byte
count as its eight-byte payload. This bank uses no group keys or filters.
The [Linux reader](#linux-fault-history-reader) consumes the log for host
diagnostics. Mesa receives the independent fence error.

All 27 tests in the three suites passed. The register and host cases
checked backpressure, overflow, independent pops, reset and illegal AXI
writes. The single-CU 16×16 system cases checked image atomic failures
on image, descriptor and page-table reads, access denials and a failed
write response after an accepted write. The recorded completion and
byte count matched the live values. The full record survived retirement
and a successful retry. Accepted writes need not roll back.

```sh
sbt -J-Xmx12G -Dopengpu.simJobs=4 'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.GpuCommandMmioSpec opengpu.system.GpuHostAxiSpec opengpu.system.GpuHostImageAtomicCommandSpec'
```

## Linux fault history reader

At firmware handoff the driver checks unified-command support, aperture,
discovery and magic, then empties any boot records. IRQ and poll share
the fence lock. While a failed completion is held, Linux accepts a
timestamp only from a single clean record matching the full completion
and both byte-count words. The diagnostic POP must leave an empty
queue. The command ID and opcode must also match the pending owner,
and the status must indicate failure. Linux stores the cycle and a
valid bit in the private fault snapshot and prints both in the error
log. A timestamp of zero is valid. The DRM fault structure is unchanged.

Ambiguous history is discarded before releasing the held slot. A bad
count or a queue that cannot be emptied disables further reads. Neither
case changes fence status. Tests exercised the production drain with
concurrent mock IRQ and poll callers, short apertures, unsupported banks,
boot overflow, mismatches, a stuck queue, a foreign completion and tag
reuse by a different owner. Linux ASan/UBSan host checks passed, and
the ARM64 guest module built against Linux 7.2.0. These tests used
mock registers. A running guest reading GDF1 from RTL remains unverified.

```sh
export OPENGPU_TEST_SANITIZERS=1
python3 -B scripts/test_unified_completion_race.py
python3 -B scripts/test_compute_host.py --image-float-stage
python3 -B scripts/test_native_mmio_capture.py
python3 -B scripts/test_visibility_query_completion.py
bash scripts/build_arti_guest_driver.sh "$OUT"
```

## Live Linux reads of the RTL fault log

On the dual-CU GSS7/GJP6 model, GLES 3.1 and 3.2 each ran the
[same-context retry](#same-context-compute-recovery) with a physical
read error on the first R32UI line. Before each dispatch the Linux
fixture probed three GDF1 registers. The production IRQ handler read
status and IRQ, acknowledged the interrupt, restored IRQ enable, read
the unified status, completion and byte count, and popped the command.
On failure it also read six diagnostic words, popped the diagnostic
record and checked for an empty log before popping the command.
Diagnostic POP preserved the command and the post-acknowledgement IRQ.

All 20 accesses on failure and 12 on retry went to the same live AXI
host. The controller checked raw responses against the held receipt
and the Linux snapshot. The simulator compared the ordinary retirement
trace with the executed operations without repeating the writes.
The retry left the log empty.

Both runs recorded acceptance at device cycle 1,720. Service intervals
were 1,589 cycles for failure and 3,398 for retry, including the extra
diagnostic checks. The device counter starts before the measured
dispatch interval. The GLES 3.1 regression without diagnostic access
passed in 1,564 and 3,396 cycles. This exercises Linux driver code
with a modeled kernel boundary. The fixture invokes the IRQ
handler after observing the held receipt. Interrupt delivery in a booted
Linux guest remains unverified.

```sh
# Use the pinned tools from LOCAL_QUALIFICATION_ENVIRONMENT.md.
python3 -B scripts/prepare_joint_geometry_verilator.py --resource-bounds \
  --output "$DUT" --firtool "$FIRTOOL" --jobs 8 --build-memory-mib 32768
python3 -B scripts/test_compute_indirect_owner.py
for version in 31 32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-image-gdf-recovery" || exit
done
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-compute-image-recovery
```

## Compute fault details in Mesa

`DRM_IOCTL_OPENGPU_COMPUTE_FAULT` reads the latest device fault without
consuming it. Pass a live context ID and zero all other fields. Linux
resolves the private VM cookie under the file lock and checks the IRQ
snapshot under the fence lock. Only a matching direct or indirect kernel completion
with EIO, a valid GDF1 timestamp and no mismatch flags returns a command
ID, raw status and 64-bit device cycle. Zero is a valid cycle. A missing
or superseded record or a different owner returns ENOENT. The ioctl
does not expose the cookie, change the global fault ABI or consume reset
notifications. It provides no per-context history queue.

Gallium queries once on EIO with a retained failed fence, before
attempting private context teardown. Missing diagnostics and legacy
ENOTTY preserve the original error. The existing Mesa message ID,
program name and label remain filterable as before. Both GLES versions
delivered command status 1 and device cycle 1,720 for the image read
failure through both synchronous callbacks and the queued log. A short
read and overflow preserved the queued text across program relabeling
and a successful retry. The queued runs used the same 1,589 and 3,398
service cycles. GLES 3.1 root and GLES 3.2 leaf walk failures delivered
cycles 993 and 1,004 respectively. The general RTL debug message FIFO
and label store remain independent of Mesa.

Use the resource model above. The Linux host tests cover ownership
across files with equal context IDs, invalid snapshots, high timestamp
bits and legacy fallback.

```sh
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_compute_host.py --image-float-stage
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_gallium_compute.py
for version in 31 32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-image-gdf-log-recovery" || exit
done
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles32-compute-image-log-recovery
```

## Indirect count read diagnostics

GLES 3.1 and 3.2 each issued `glDispatchComputeIndirect(4092)` with
three counts crossing a page boundary. The physical read error covered
only the two cache lines containing the private count snapshot. Both
dual-CU runs returned opcode 14 and status 13. The Linux handler
read the live GDF1 record and popped it separately from the command.
The synchronous Mesa callback matched the held command ID, status,
device cycle 6,508, EIO and original program label. Each run took
6,378 service cycles, issued no physical writes and preserved all
memory through retirement. The normal GLES 3.1 control took 17,135
cycles. The kernel boundary is modeled.

Both versions also retried on the same GL context and dual-CU device
without resetting the model or replacing RAM. After the 6,378-cycle
failure the driver published the single SSBO range and released the
failed private context. A fresh private dispatch retained the original
count, texture and output allocations, identical shader code and the
same uniform binding. The original fence still reported EIO. The new
fence succeeded without another diagnostic or physical fault. Both
retries took 17,124 service cycles and passed the independent memory
check, public readback of all 16 words, IRQ retirement and final cleanup.
This case uses one workgroup and CPU-initialized counts.
Both versions also passed the three public reset polls described
under [same-context compute recovery](#same-context-compute-recovery).

```sh
python3 -B scripts/test_compute_indirect_owner.py
for version in 31 32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-bounded-indirect-fault" || exit
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-bounded-indirect-recovery" || exit
done
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gles31-compute-bounded-indirect
```

## Sv32 page walk read failures

On the same dual-CU model and GLES image workload, the controller
walks the captured PC using the submitted SATP. It verifies the owner,
both PTEs and the code address, then selects the 64-byte AXI line
containing either the root or leaf entry. Each table must have a
distinct allocation outside the shader and original GLES storage.
Other translations can share that line. The test identifies the
physical table level but cannot attribute each request to a specific
translation client.

GLES 3.1 and 3.2 each produced the following results. Both reads that
failed in each run matched the selected line. The failed dispatch
issued no physical writes. The Linux driver drained GDF1 and the
completion over live AXI and returned EIO. The same GL context
retried with the original program and bindings after private mapping
cleanup. Both image results and the SSBO matched the expected bytes.

| Faulted line | Device acceptance cycle | Failure service cycles | Retry service cycles |
| --- | ---: | ---: | ---: |
| Root PTE | 993 | 863 | 3,398 |
| Leaf PTE | 1,004 | 872 | 3,398 |

Use the resource model built above and the same modeled kernel boundary.

```sh
python3 -B scripts/test_compute_indirect_owner.py
for version in 31 32; do
  for level in root leaf; do
    python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
      "--public-gles${version}-compute-image-${level}-recovery" || exit
  done
done
```

## Public debug log

The default Mesa GLES preflight checked synchronous callbacks, filtering
one ID inside a nested group, restoration on pop and driver errors with
output enabled and disabled. Inserting two messages beyond the queried
capacity preserved all earlier IDs in order. A short read left the oldest
message queued. After draining the log, a new message was accepted.
Reproduce with the [floating-point depth profile](SAMPLE_RATE_SHADING.md#public-opengl-floating-point-depth-attachments).

```sh
"$OUT/producer/native-gl-vertex" --debug-object-preflight "$OUT/float-depth.bin"
```

In the [shared-context preflight](DEBUG_LABELS_GROUPS.md#shared-objects-and-context-local-groups),
the owner disabled marker 73 inside a group. The peer received that ID
through its own callback. After destroying the peer, the owner still
filtered the marker until it popped its group. The next insertion reached
only the owner's callback.

The [cancelled patch](CONTEXT_ROBUSTNESS.md#reset-delivery-from-a-cancelled-patch)
checks the order of group push, driver error and group pop. Mesa manages
this API log. The RTL envelope has a separate transport test and carries
at most 31 payload bytes per record.

## Compute driver errors

Gallium reports failed compute launches and memory barriers to the
context debug callback after the private compute cleanup attempt. Each
reporting site has its own Mesa message ID. The driver restores the
operation's errno after the callback.

For inline OpenGPU launch rejections, the pinned
[Mesa debug callback](../scripts/patches/mesa-22.3.6-compute-diagnostic.patch)
recognizes the Gallium launch format and reads the referenced compute
program on the current GL thread. It appends the numeric name and any
nonempty label before delivery. It leaves other messages and callbacks
without a current matching GL context unchanged. This relies on the
specific driver format and synchronous reporting at launch. It does
not associate delayed GPU messages with programs.

Both GLES versions preserved the literal label `image %s [atomic]` on
the first rejection. Clearing the label left just the numeric program
name on the third. Replacing the label after the fourth rejection left
the queued text unchanged. The [live Linux IRQ](#live-linux-reads-of-the-rtl-fault-log)
and [queued error](#queued-device-error-across-retry) cases also checked
the program on device EIO. The latter read the original label after
renaming the program and completing a healthy retry.

The public GLES 3.1 and 3.2 replays each dispatched the same image atomic
program five times. For the first four launches the test bridge replaced
the first image width with zero in a copy of the ioctl request. The
Linux validator returned EINVAL each time. Each rejected private context
was destroyed before reporting the error. No rejected dispatch produced
a completion fence or a GL API error.

The first and third failures delivered synchronous API errors of medium
severity. The second was filtered by the first message's ID within a
debug group. After callback removal the fourth queued one message with
the same ID. A read one byte short left it queued. An exact read drained
it. The unmodified fifth submission completed on the two-CU model with
the original GLES context, program and bindings. Both runs passed image,
SSBO, guard and cleanup checks in 3,615 service cycles each. These are
host-side submission errors followed by a device replay. Hardware reset
delivery is checked [separately](CONTEXT_ROBUSTNESS.md#reset-delivery-from-a-cancelled-patch).

Use the [combined compute model](COMPUTE_RESOURCES.md#public-compute-image-atomics).

```sh
for version in 31 32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-image-debug" || exit
done
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --resource-bounds --public-gles32-reset-draw
```

## Device compute image read failure

On the shared dual-CU resource model, GLES 3.1 and 3.2 each submitted
two workgroups of four invocations. The AXI agent injected read errors
only on the first 64-byte line of the original 8×1 R32UI image. The
controller checked the GIU1 mapping and initial texels before arming
the fault. The held kernel completion matched the submitted command
ID with execution failure and zero processed bytes. The injected read
count was positive and matched all physical read errors through IRQ
retirement. No physical writes occurred. The controller compared every
byte of the original memory image, including the second R32F image and
result SSBO.

The Linux host fixture drained the completion and signaled the failed
fence with EIO. Gallium reported one synchronous API error of medium
severity to the current GLES callback. Both runs took 1,564 service
cycles and passed observed job and VM cleanup. The fixture rejects
publication after failure with EBUSY. These runs do not establish
successful publication, same-context recovery or hardware debug-log
transport. The callback reports the fence error through Gallium.

```sh
for version in 31 32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-image-read-fault" || exit
done
python3 -B scripts/test_compute_owner_protocol.py
python3 -B scripts/test_compute_image_source.py
python3 -B scripts/test_compute_owner_oracle.py
```

## Same-context compute recovery

GLES 3.1 and 3.2 each repeated the two-workgroup dispatch above after
the failed fence. In this mode the fixture released the failed job,
completed three 64-byte invalidations for the images and SSBO, and
retired the private context. The retry used the same running dual-CU
model and retained RAM. It kept the GLES context, current program,
image units and SSBO binding. The controller compared shader bytes
and the ordered GEM handles, physical addresses and extents.

Each version took 1,564 service cycles for the failure and 3,396 for
the retry. The first fence retained its error, the new fence succeeded
and the callback fired once across both submissions. Checks covered
the R32UI add, R32F exchange, guard bytes, Mesa SSBO readback and final
cleanup.

Both versions requested lose-context-on-reset and checked the notification
strategy in eight recovery cases each. These covered image reads with
synchronous and queued diagnostics, each with and without GDF1, instruction
fetch, Sv32 root and leaf reads, and indirect counts. The core GLES 3.2
and KHR GLES 3.1 reset queries returned GL_NO_ERROR before submission,
after the failed private context retired and after retry. Each of the
48 calls issued one reset ioctl on the original primary Linux fixture
context. The failed fence retained EIO throughout the successful retry.
The [watchdog cases](CONTEXT_ROBUSTNESS.md#live-compute-watchdog) check
actual reset notification separately.

The instruction-fetch variant uses the same application and changes
only the AXI fault range. The controller translates the captured entry
PC, checks that the executable is separate from the original GEMs and
targets its first 64 bytes. Both versions failed in 862 service cycles
with no physical writes and unchanged RAM. Both passed the same fence,
callback and cleanup checks and retried successfully in 3,396 cycles.
These cases cover the two selected read faults. They do not establish
reuse of the private context or RTL debug-message transport.

```sh
python3 -B scripts/test_compute_indirect_owner.py
for version in 31 32; do
  for mode in image image-log image-gdf image-gdf-log image-fetch image-root image-leaf bounded-indirect; do
    python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
      --timeout 1200 "--public-gles${version}-compute-${mode}-recovery" || exit
  done
done
```

## Queued device error across retry

With the callback detached, GLES 3.1 and 3.2 each filled all but one
Mesa log slot with numbered application markers. The R32UI read fault
above filled the last slot. A further marker was dropped. All older
markers came back in order, and a read one byte short left the error
queued. After a successful retry on the same context, an exact-size
read returned the medium-severity API error with the EIO text, followed
by the new marker. Both the queue count and next length returned to
zero. No error callback fired. Each run took 1,564 service cycles for
failure and 3,396 for retry. This checks Mesa log retention across
private context retirement and does not exercise the RTL debug FIFO.

```sh
for version in 31 32; do
  python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
    "--public-gles${version}-compute-image-log-recovery" || exit
done
```

## Message-ID filter list

`DebugMessageIdFilterUnit` holds up to sixteen 32-bit message IDs. When its
enable is low every record passes; when high, only an enabled list entry equal
to the record ID passes. Dropped records are consumed without waiting for the
downstream ready, so a filtered stream never stalls on a log that is not
accepting. ID zero is reserved and never matches, even if marked valid.
One directed case covers pass-all, list matching, silent drops, downstream
backpressure and the reserved-zero/empty-list cases (`DEBUG_ID_FILTER`).

