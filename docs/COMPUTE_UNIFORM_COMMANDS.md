# Native compute uniform commands

`GpuHostSystemAxi(computeUniformAvailable=true)` connects compute uniform
publications to unified direct and indirect commands. It requires 16 transaction
IDs per CU and protected VM state. The default profile leaves this transport
disabled; its discovery bit is not a GLES capability claim.

Host ABI version 2 exposes GCR1 bit 6 for the transport. Software checks that
bit before reading the optional GUM1 block; when absent, the block is unmapped.
The C discovery helper checks both the MMIO aperture and the magic.

| Address | Register | Contract |
|---|---|---|
| `0x440` | CONTROL | Bit 0 enables compute uniforms, bits 9:8 select the root version and bit 10 requests zero on block misses. |
| `0x444` | ROOT | GPU address of the GUR1 root record. |
| `0x448` | CONTEXT | Publication context. |
| `0x44c` | PASS | Publication pass. |
| `0x450` | GENERATION | Publication generation. |
| `0x454` | PRIVATE_BASE | Start of the task's private interval. |
| `0x458` | PRIVATE_LIMIT_LO | Low 32 bits of the exclusive private limit. |
| `0x45c` | PRIVATE_LIMIT_HI | Bit 0 is limit bit 32. |
| `0x460` | MAGIC | Read-only `0x47554d01`. |

Strobes merge staged words. Reserved-bit, read-only and misaligned writes fail
without changing the record. SUBMIT captures the complete publication for each
compute command. Software pins the root, binding records, backing data and VM
until software completion POP. Reset clears staged permission and drains
accepted traffic. Graphics tasks cannot inherit the compute publication.

`opengpu_compute_uniform_command.h` validates discovery and stages the command;
`opengpu_compute_uniform_records.h` encodes GUR1 and GUB1 records with compute
stage 2 and stage mask bit 2. These records use the graphics word offsets, with
wider stage fields. The encoders return word values; the caller serializes them
in little-endian order into GPU-visible memory and owns publication, non-overlap
with the private interval, and cross-client visibility.

[Linux direct-compute publication](COMPUTE_UNIFORM_SUBMISSION.md) now joins
this transport to immutable job snapshots, private VM mappings and reservation
fences. Its C function/module-build evidence is distinct from the
[native host execution witness](NATIVE_HOST_RESOURCE_PUBLICATION.md).
Compiler/API integration, complete Linux resource coexistence, indirect
ownership, broader cross-domain ordering and physical qualification remain
open. H7 remains open.

Local checks pass for MMIO staging and malformed writes, generated ABI and
graphics layout compatibility, C encoders, and a two-CU AXI host exercising
12 bindings, direct and indirect commands, faults, completion ownership and
reset recovery. These checks do not establish the remaining H7 requirements.

## Shader block bounds

GUM1 captures bit 10 of CONTROL on submission. With a compute version 1
root, `0x101` retains strict bounds and `0x501` returns zero for an aligned
word beyond a validated uniform block. No data read is issued for that word.
The root and binding still need to pass identity, stage, permission and
allocation checks. Default uniforms (slot 31), unaligned offsets, failed
reads and cancellation retain their errors. The two-bit root version field
keeps its original meaning. Graphics stages cannot select this policy.

The four-lane execution test checks valid loads before and after two equal
misses, the last word below 4 GiB, address carry and fault attribution.
The two-CU AXI test issues the same twelve-block kernel twice. Offset 4
on the four-byte first block traps in strict mode. With bit 10 set the host
skips that block's data, reads the other eleven and completes without
writes, even after software clears bit 10 for the next command. The ordinary
C encoder continues to emit `0x101`. Linux adds bit 10 only on a supported
[per-launch request](COMPUTE_RESOURCES.md#compute-buffer-bounds).

```sh
python3 scripts/test_driver.py
python3 scripts/test_test_selection.py
sbt 'testOnly opengpu.graphics.ShaderUniformExecuteUnitSpec opengpu.graphics.ComputeUniformCuServiceSpec opengpu.graphics.GpuCommandMmioComputeUniformSpec opengpu.graphics.ComputeUniformCommandAbiSpec opengpu.graphics.ComputeUniformRecordAbiSpec opengpu.system.TessellationUniformAbiSpec'
sbt -J-Xmx4G -Dopengpu.productQualification=0 -Dopengpu.simJobs=1 \
  -Dopengpu.simHierarchy=GpuComputeUnit -Dopengpu.simLowMem=1 \
  -Dopengpu.simLowMemOpt=1 -Dopengpu.simSeparateBuild=1 -Dopengpu.simReleaseHeap=1 \
  'testOnly opengpu.system.GpuHostComputeUniformCommandSpec'
```
