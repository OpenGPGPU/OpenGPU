# Native compute storage commands

`GpuHostSystemAxi(storageAvailable=true)` connects task-owned storage words to
unified direct and indirect compute commands. It requires 16 transaction IDs per
CU and protected VM state. The default profile leaves the transport disabled;
this flag does not advertise GLES support.

Host ABI version 2 exposes GCR1 bit 5 for this transport. Software must check
that bit before reading the optional GSM1 block. When the bit is absent the
block is unmapped. The kernel-free discovery helper checks the MMIO aperture
and magic before reporting support.

| Address | Register | Contract |
|---|---|---|
| `0x420` | CONTROL | Bit 0 enables storage; bits 9:8 select the table version. |
| `0x424` | TABLE_BASE | GPU address of the GSB1 table. |
| `0x428` | TABLE_LIMIT_LO | Low 32 bits of the exclusive limit. |
| `0x42c` | TABLE_LIMIT_HI | Bit 0 is limit bit 32. |
| `0x430` | CONTEXT | Publication context. |
| `0x434` | PASS | Publication pass. |
| `0x438` | GENERATION | Publication generation. |
| `0x43c` | MAGIC | Read-only `0x47534d01`. |

Strobes merge staged values; reserved-bit, read-only and misaligned writes fail
without changing the staged record. SUBMIT captures the record for each direct
or indirect compute command. Software retains the table, backing allocations,
VM and coherence ownership until the software completion is popped. Reset
clears staged storage permission and drains accepted traffic; earlier stores
are not rolled back. Graphics commands cannot enable this compute resource.

## Shader storage bounds

GSM1 captures the two-bit table version with the command. Both supported
versions use identical 64-byte GSB1 descriptors. Version 1 (`CONTROL=0x101`)
traps on an out-of-view word. Version 2 (`CONTROL=0x201`) returns zero for an
aligned out-of-view load or atomic and discards stores and atomic updates.
The invalid lane issues no data request. Other active lanes continue in order.
Offsets are checked as received from the shader, including carry out of the
32-bit address space.

Descriptor, identity, binding, permission and alignment errors still fail.
Translation failures, device errors and cancellation retain their original
status. The version change applies to shader storage words and storage
atomics only. The Linux encoder continues to select version 1. The existing
GSM1 discovery word alone cannot establish version 2 support on older devices.
This qualification uses explicit MMIO with matching RTL. Public robust
contexts, compiler index arithmetic and other resources require separate
acceptance.

The two-CU AXI test executes the same four-lane kernel twice against
four-byte views. It attempts to write and read the next word and exports
the loaded value through a second binding. Version 1 failed with no
writes. Version 2 produced twelve valid zero exports in three workgroups.
No read reached the first allocation, and every byte of the four 4 KiB
allocations matched the expected final state. The test overwrote the
staged control after submit to check command ownership.

The service checks include the final aligned word in a 128 MiB view ending
at 4 GiB, a one-past access, large offsets, mixed valid and invalid lanes,
all ten storage atomic operations, descriptor faults and translated access.
Reproduce the 23 focused cases with the [local toolchain](LOCAL_QUALIFICATION_ENVIRONMENT.md).

```sh
sbt -batch -J-Xmx5G -J-XX:ActiveProcessorCount=3 \
  -Dopengpu.productQualification=0 -Dopengpu.simJobs=1 \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit \
  'Test / testOnly opengpu.core.memory.StorageResourceAccessSpec opengpu.core.memory.CheckedStorageAtomicSpec opengpu.core.memory.StorageDescriptorReaderSpec opengpu.core.memory.CheckedStorageWordAccessSpec' \
  'Test / testOnly opengpu.core.memory.StorageVectorCuServiceSpec opengpu.core.memory.StorageAtomicVectorCuServiceSpec opengpu.graphics.StorageCommandAbiSpec opengpu.graphics.GpuCommandMmioStorageSpec' \
  'Test / testOnly opengpu.system.GpuHostStorageCommandSpec'
```

## Discovery and publication

`opengpu_storage_command.h` checks discovery and encodes the staging words;
`opengpu_storage_descriptor.h` encodes one checked 64-byte GSB1 record. The
caller still owns publication and ordering. This transport is not a Linux/API
implementation, a general storage-atomic implementation or a cross-domain
coherence contract. Full resource coexistence, physical qualification and H7
acceptance remain open.

The Linux driver discovers GSM1 only when GCR1 advertises it, rejects a malformed
advertised block, and stages or clears the storage publication under the unified
submit lock before each command. The scheduler can now retain a kernel-owned
GSB1 table, map it in a distinct per-job VM window and invalidate it before submission; retirement unmaps and
frees it. Host fixtures cover Bare and VM roots, malformed ranges, mapping
failure, invalidation failure and retirement. The compute storage ioctl builds
those records from bounded resource bindings and submits them with dependency
fences; see [compute storage submission](COMPUTE_STORAGE_SUBMISSION.md).
Host tests exercise the real submit function with mocked MMIO, including invalid
publication rejection and clearing the enable bit before a subsequent command.
The AArch64 Linux module also builds against the configured kernel tree.

A compact two-CU AXI fixture exercised independent direct and indirect
publications, four bindings per task, 96 acknowledged initial stores and
32 KiB of guarded backing. It checked delayed acknowledgements, VM protection
through software completion POP, malformed-table rejection, reset drain and
subsequent command reuse. The storage/image MMIO and host fixture run completed
seven cases with no failures or skips; it did not render a frame.

```sh
python3 scripts/test_driver.py
python3 scripts/test_compute_texture_submit.py
sbt -J-Xmx2G -Dopengpu.simJobs=1 -Dopengpu.productQualification=0 \
  -Dopengpu.simHierarchy=GpuComputeUnit,Fp32PrimitiveRasterEngine,Rgba8BlendFmaEngine \
  -Dopengpu.simLowMem=1 -Dopengpu.simLowMemOpt=1 \
  -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.GpuCommandMmioStorageSpec opengpu.graphics.GpuCommandMmioImageSpec opengpu.system.GpuHostStorageCommandSpec'
```
