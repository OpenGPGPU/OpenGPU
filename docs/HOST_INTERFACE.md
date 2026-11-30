# Host interface

The product top is `GpuHostSystemAxi`: one AXI4 control slave, one AXI4 memory
master, one IRQ and one clock/reset domain. CPU and GPU have separate L2
caches. Shared DRAM ownership uses driver cache maintenance and fences;
GPU-internal invalidation is not CPU cache snooping.

## Submission and completion

All renders use `GPU_UCMD_OP_RENDER` (6). Software writes the descriptor VA to
`UCMD_SOURCE`, stages the ID/byte count, then writes `UCMD_SUBMIT`. The immutable
16-word descriptor is fetched through the translated command client. Its
command, colour/depth and texture addresses resolve under the selected VM.
`UCMD_BYTES` is completion accounting, not a variable descriptor length.

`GpuHostAxi` dispatches render locally and other commands to `GpuSystem`.
Their results share an arbitrated completion slot and IRQ.
`IRQ.PENDING` reflects the latched completion event and a live unified
completion slot. W1C acknowledges the latched event. A live result keeps the
completion cause asserted until POP or safe reset, including when it replaces
the previous result at POP. `IRQ.ENABLE` masks the output pin.

Driver scheduler jobs retain GEM references and reservation/syncobj fences
until completion.
Render dependency ordering is provided by the driver scheduler; hardware
wait/signal events are implemented by the system router for compute/DMA.
The render demultiplexer does not implement those event fields.

Render status is opcode-specific: 0 success, 1 memory fault, 2 invalid sample
mode. The entire descriptor sample word must be within the build's supported
mode range. Reserved bits, mode 3 and modes above capacity complete with error
without launching the renderer. Descriptor faults stop the fetch; execution
faults drain the active render before error completion. Failed rendering may
leave partial output. Clearing STATUS.ERROR does not erase the owning job's
fault, and the next accepted job starts clean.

Reset blocks new bridge submissions, discards queued bridge commands and
waits for graphics descriptor fetch, launch, execution, pending completion,
system engines and shared-L2 transactions. Empty L2 alone is insufficient.
Old completions are discarded during reset; RESET_BUSY clears only after
retirement. A hung client leaves reset draining; the driver reports bounded
recovery failure rather than claiming that memory has stopped.

Register offsets 0x64–0x84 are unmapped/reserved. Execution shadow registers
remain readable/writable for compatibility but do not configure unified
renders. Dedicated legacy DMA registers remain supported.

## Registers

The C definitions in `driver/gpu_abi.h` and Scala definitions are compared by
`GpuAbiLayoutSpec`. The mapped end of an integrated build is 0x15c.

| Offset | Name | Access | Meaning |
|---|---|---|---|
| 0x00 | ID | RO | `device_id << 16 \| version` |
| 0x04 | CONTROL | W1P | legacy START bit is inert; does not launch rendering |
| 0x08 | STATUS | RO/W1C | BUSY, DONE, ERROR and DMA-engine busy bits |
| 0x0C | IRQ | RW/W1C | bit 0 ENABLE; bit 1 COMPLETION PENDING; bit 2 VBLANK PENDING |
| 0x10 | CMD_BASE | RW | command-buffer byte address |
| 0x14 | CMD_COUNT | RW | draw-record count |
| 0x18 | COLOR_BASE | RW | colour-buffer byte address |
| 0x1C | DEPTH_BASE | RW | depth-buffer byte address |
| 0x20 | STRIDE | RW | framebuffer stride in bytes |
| 0x24 | DEPTH_TEST_ENABLE | RW | depth-test enable |
| 0x28 | DEPTH_FUNC | RW | 0 LESS, 1 LEQUAL, 2 GREATER, 3 GEQUAL, 4 EQUAL, 5 NOTEQUAL, 6 ALWAYS, 7 NEVER |
| 0x2C | DEPTH_WRITE_ENABLE | RW | depth-write enable |
| 0x30 | CULL_MODE | RW | none, back or front |
| 0x34 | TEX_BASE | RW | texture-chain byte address |
| 0x38 | TEX_WIDTH | RW | base width |
| 0x3C | TEX_HEIGHT | RW | base height |
| 0x40 | TEX_CONFIG | RW | clamp, maximum mip and enable |
| 0x44 | SCANOUT_BASE | RW | display framebuffer address |
| 0x48 | SCANOUT_STRIDE | RW | display pitch |
| 0x4C | SCANOUT_WIDTH | RW | active width |
| 0x50 | SCANOUT_HEIGHT | RW | active height |
| 0x54 | SCANOUT_FORMAT | RW | 0 = RGBA8888 |
| 0x58 | SCANOUT_CONTROL | RW | bit 0 ENABLE; bit 1 VBLANK_IRQ_EN |
| 0x5C | SCANOUT_STATUS | RO | bit 0 ACTIVE |
| 0x60 | CAPABILITIES | RO | fragment/vertex cores, DMA engines, unified commands, MSAA, batch capacity, safe reset, HW vblank |
| 0x64 | SCANOUT_PERIOD | RW | AXI clocks between vblank IRQs (0 disables) |
| 0x88 | CLEAR_BASE | RW | 64-byte-aligned fill destination |
| 0x8C | CLEAR_BYTES | RW | fill size, multiple of 64 |
| 0x90 | CLEAR_PATTERN | RW | 32-bit fill pattern |
| 0x94 | CLEAR_START | W1P | start fill |
| 0x98 | BLIT_SRC_BASE | RW | 64-byte-aligned copy source |
| 0x9C | BLIT_DST_BASE | RW | 64-byte-aligned copy destination |
| 0xA0 | BLIT_BYTES | RW | copy size, multiple of 64 |
| 0xA4 | BLIT_START | W1P | start non-overlapping copy |
| 0xA8 | STRIDED_SRC_BASE | RW | 64-byte-aligned 2D-copy source |
| 0xAC | STRIDED_DST_BASE | RW | 64-byte-aligned 2D-copy destination |
| 0xB0 | STRIDED_WIDTH | RW | bytes copied per row, multiple of 64 |
| 0xB4 | STRIDED_HEIGHT | RW | row count |
| 0xB8 | STRIDED_SRC_STRIDE | RW | source row stride, aligned and at least width |
| 0xBC | STRIDED_DST_STRIDE | RW | destination row stride, aligned and at least width |
| 0xC0 | STRIDED_START | W1P | start non-overlapping 2D copy |
| 0xC4 | UCMD_ID | RW | unified command ID, low 8 bits |
| 0xC8 | UCMD_OPCODE | RW | kernel, copy, fill, strided-copy, resolve, invalidate or render |
| 0xCC | UCMD_KERNEL_PC | RW | compute kernel entry PC |
| 0xD0 | UCMD_KERNARG | RW | compute kernarg byte address |
| 0xD4-0xDC | UCMD_GRID_X/Y/Z | RW | compute grid dimensions |
| 0xE0-0xE8 | UCMD_LOCAL_X/Y/Z | RW | compute workgroup dimensions |
| 0xEC | UCMD_FLAGS | RW | wait-DMA, wait-event and signal-event enables |
| 0xF0 | UCMD_DMA_DEPENDENCY | RW | DMA source `[1:0]` and descriptor ID `[15:8]` |
| 0xF4 | UCMD_SOURCE | RW | copy source address or render descriptor VA |
| 0xF8 | UCMD_DESTINATION | RW | copy/fill destination byte address |
| 0xFC | UCMD_BYTES | RW | linear copy/fill byte count |
| 0x100 | UCMD_PATTERN | RW | fill pattern; for resolve, physical source base for the pre-resolve L2 invalidate when SOURCE is a private VA (0 = invalidate SOURCE) |
| 0x104 | UCMD_WIDTH | RW | strided-copy width in bytes |
| 0x108 | UCMD_HEIGHT | RW | strided-copy row count |
| 0x10C | UCMD_SOURCE_STRIDE | RW | strided-copy source stride |
| 0x110 | UCMD_DEST_STRIDE | RW | strided-copy destination stride |
| 0x114 | UCMD_WAIT_EVENT | RW | event ID `[7:0]` and generation `[15:8]` |
| 0x118 | UCMD_SIGNAL_EVENT | RW | event ID `[7:0]` and generation `[15:8]` |
| 0x11C | UCMD_SUBMIT | W1P | snapshot and enqueue when bit 0 is written |
| 0x120 | UCMD_STATUS | RO/W1C | ready, completion-valid and submit-overflow; bit 2 clears overflow; bits 3 RESET_BUSY and 4 RESET_REJECTED; bit 4 clears RESET_REJECTED |
| 0x124 | UCMD_COMPLETION | RO | ID `[7:0]`, opcode `[10:8]`, status `[14:11]`, success `[15]` |
| 0x128-0x12C | UCMD_COMPLETION_BYTES | RO | processed byte count, low then high word |
| 0x130 | UCMD_COMPLETION_POP | W1P | consume completion when bit 0 is written |
| 0x134 | MSAA_CONFIG | RW | bits 1:0 sample mode (0 = 1x, 1 = 2x, 2 = 4x), legacy shadow; render mode comes from descriptor word 9 |
| 0x138 | UCMD_RESET | W1P | request a safe unified-command reset when bit 0 is written |
| 0x13C | STENCIL_CONFIG | RW | enable bit 0; func 6:4; fail op 9:7; depth-fail op 12:10; depth-pass op 15:13 |
| 0x140 | STENCIL_REF_MASKS | RW | reference 7:0, read mask 15:8, write mask 23:16 |
| 0x144 | BLEND_CONFIG | RW | present bit 0, source factor 7:4, destination factor 11:8, equation 14:12 |
| 0x148 | UCMD_SAMPLE_MODE | RW | bits 1:0 sample mode staged for a unified `GPU_UCMD_OP_RESOLVE` |
| 0x14C | UCMD_VECTOR_SATP | RW | Sv32 `satp` for the vector/data MMU: bit 31 enable, ASID `[30:22]`, root PPN `[19:0]` |
| 0x150 | UCMD_INSTRUCTION_SATP | RW | Sv32 `satp` for the instruction MMU (same layout as VECTOR_SATP) |
| 0x154 | UCMD_TLB_FLUSH | W1P | bit 0 full flush; bit 1 ASID-scoped flush (ASID `[11:3]`); bit 2 VPN-scoped flush (VPN `[31:12]`); no bit set is a no-op |
| 0x158 | SHADER_CONFIG | RO | shader lanes `[7:0]`, resident warps `[15:8]`, fragment kernarg banks `[23:16]`, graphics execution CUs `[31:24]` |

`CAPABILITIES[23]` advertises the shader-resource description on programmable
unified builds. The CU count describes executors available to graphics: one
on the dedicated path, or the shared pool's CU count. It does not describe
the number of separate compute CUs on the older dedicated architecture.
Software must query the four fields independently; fragment batch capacity
alone does not identify lane width or the number of staging banks.

The Linux driver validates that the nonzero lane/warp product matches the
advertised batch capacity and that at least two fragment banks are provided
in complete pairs. `OPENGPU_PARAM_SHADER_CONFIG` returns the packed word,
or zero when older hardware lacks the capability. The userspace helper only
queries that new parameter when the capability is present, preserving older
driver/hardware operation. Fragment allocation, bank-span validation and
uniform replication use the advertised bank count; vertex banks retain the
existing two-bank contract. A parallel fragment layout with more than two
banks requires a nonzero bank stride. Stock shader lane width and array
offsets still require a coordinated ABI migration.

## Translation and ownership

`CAPABILITIES[29]` (`GPU_CAP_PROTECTED_VM_STATE`) advertises hardware enforcement
of the shared VM boundary. `GpuHostSystemAxi` enables it. Writes to either SATP
or `UCMD_TLB_FLUSH` return AXI `SLVERR` and leave the VM state unchanged while
commands are staged or executing, memory or cache invalidations are pending,
reset is active, or a completion awaits software `POP`. Retire results and drain
work before retrying. An error on any beat is retained through the burst's
write response. This boundary also covers descriptor fetches and legacy host
DMA engines. Context switching remains serialized across the shared CUs;
CPU-cache maintenance and dependency publication remain software obligations.

`satp` changes require quiescence. Distinct ASIDs preserve CU and graphics TLB
entries on a plain VM switch. Both the CU TLBs and the graphics word clients
implement the same scoped invalidation: a full flush, an ASID-scoped or a
VPN-scoped shootdown, so a scoped flush does not evict unrelated warm entries.
ASID reuse and private mapping changes take ASID-scoped shootdowns. UCMD status
bit 5 reports that VM register writes are blocked by a live owner, queued
command, pending completion or reset. The driver waits for this bit to clear
before changing SATP or flushing translations and before staging a new job.
Older images read this reserved bit as zero and cannot provide this hardware
readiness guarantee. The directed MMIO and driver wait tests can be run with:

```sh
sbt 'testOnly opengpu.graphics.GpuCommandMmioSpec'
sbt 'testOnly opengpu.system.GpuHostAxiOwnershipSpec -- -z "report VM readiness over AXI"'
python3 scripts/test_vm_idle.py
python3 scripts/test_compute_texture_submit.py
```

Context roots start empty and contain only explicit mappings. The ASID-0 identity
leaves are read/write, non-executable and non-global, so their cached entries
cannot match a context ASID. Compute, fragment and vertex code
use private executable windows. The shared graphics shader core consumes
UCMD_INSTRUCTION_SATP and UCMD_TLB_FLUSH; Bare mode still fetches physical
instructions. Shader instruction faults fail render completion with a memory
fault after draining. Shader kernarg, vertex-buffer staging and scalar/vector
data accesses translate under VECTOR_SATP alongside the graphics word clients
(Bare mode keeps physical addressing). Resolve engine traffic translates under
VECTOR_SATP through the private DMA VA window when the context VM is enabled;
UCMD_PATTERN carries the physical source base for the pre-resolve L2
invalidate. Line-invalidate commands also use physical addresses (the L2
host-invalidate port ignores satp) but keep the submitting context's VM active
rather than restoring ASID-0. Fill/blit/strided DMA translate under
VECTOR_SATP.

Command line fills remain uncached; an optional job-local line buffer may
retain immutable command bytes until that job drains. Texture/framebuffer clients use the
PTE cache policy. CPU writes still require the appropriate CPU cache/DMA
synchronization; uncached GPU mappings only bypass GPU caches.

## Shared-memory layouts

#### Draw record

Each draw record contains 40 little-endian words. The inline-triangle form is:

| Words | Content |
|---|---|
| 0-11 | three clip-space positions `(x,y,z,w)`, signed Q16.16 |
| 12-20 | three RGB colours |
| 21-23 | three signed fixed-point depths |
| 24 | fragment shader entry PC |
| 25 | fragment kernarg address |
| 26-31 | three UV pairs, unsigned Q16.16 |
| 32 | per-draw depth, cull, texture, mip and blend state |
| 33 | signed LOD bias 4:0, nearest filter 5, pixel center 6, V-wrap flip 7, minimum mip clamp 11:8 |
| 34 | optional 64-byte-aligned fragment kernarg bank stride |
| 35 | RTL blend config: present bit 0, source factor 7:4, destination factor 11:8, equation 14:12 |
| 36 | RTL stencil func 2:0, fail op 5:3, depth-fail op 8:6, depth-pass op 11:9 |
| 37 | RTL stencil reference 7:0, read mask 15:8, write mask 23:16 |
| 38-39 | reserved, zero |

On vertex-core hardware the record instead carries vertex-buffer base/count/
stride/format, vertex shader and kernarg fields in words 0-6, fragment shader
and kernarg fields in words 24-25, and the common state in words 32-34.
Both record forms decode words 35–37. Word 32 bit 17 enables stencil when
per-draw state is selected. Linux defines words 35–37 in
`struct drm_opengpu_draw` / `struct drm_opengpu_vertex_draw`
(`blend_config`, `stencil_config`, `stencil_ref`), validates their layout and
value ranges (blend factors 0–10, equations 0–4, func/op fields 0–7), and
rejects stencil words without the stencil-enable bit; words 38–39 stay
reserved-zero.

With `GPU_CAP_FRAGMENT_INPUT_USAGE` (bit 27), raw word 32 bits 24:19
carry an omission mask for fragment input SoA slices 0–5: x, y, input depth,
input colour, u and v. Zero requests full staging. The coalesced staging path
can omit the selected inputs; this input mask leaves output initialization and
uniforms unchanged. Metadata follows the draw context and is snapshotted per batch.
The legacy word staging path conservatively writes all inputs.

`GPU_CAP_FRAGMENT_OUTPUT_USAGE` (bit 28) also permits raw word 32 bits 28:25
to describe shader accesses to depth/control output slices 7/8. The low two
hint bits promise no stores, so readback can use the captured raster depth and
the ABI's default emit/override control. The high two bits promise neither
loads nor stores and permit omitting initialization when the matching low bit
is set. Any possible partial or conditional store keeps initialization and
readback for that output. The legacy word path retains full traffic.

Linux rejects these bits in user command records. To permit omission, a caller
must query `OPENGPU_DRIVER_FEATURE_TRANSIENT_FRAGMENT_STAGING` and the hardware
capability, then set `OPENGPU_SUBMIT_TRANSIENT_FRAGMENT_STAGING`. This declares
the first nine fragment SoA slices to be transient scratch, whose contents the
caller must not observe outside the draw or reuse as input to a later job.
Uniforms at slice 9 onward retain their usual contract. The driver rejects
overlap between the scratch DMA span and other draw resources, validates the
immutable shader snapshot, and derives input/output hints from all possible
reads and stores. Fixed-function depth-test and depth-write state retain their
usual behavior.
Analysis uses runtime launch capacity and does not identify stock binaries.
Without the flag, staging retains its CPU-visible behavior.

The fixed vertex format is eight words: Q16.16 position, RGBA8888 colour, depth and
Q16.16 UV. Resource addresses are relocated from validated bindings rather
than trusted from userspace command data. Vertex format 0 retains the explicit
depth field. Format 1 instead computes default-range D24 from the vertex
shader's clipped Z/W; its input depth field is ignored. Linux accepts format 1
only when `OPENGPU_DRIVER_FEATURE_CLIP_DEPTH` is advertised by a private
legacy vertex-renderer host with ABI v3 or later. Other hosts retain ABI v2 and
format 0.

Word 33 bit 5 selects nearest filtering rather than the default bilinear
filter. Linux accepts the bit only when
`OPENGPU_DRIVER_FEATURE_SAMPLER_NEAREST` is advertised by a private legacy
vertex-renderer host with ABI v4 or later. Older hosts reject the bit. The
Gallium path uses base-level sampling and requires matching minification
and magnification filters.

Word 33 bit 6 selects half-integer pixel centers for coverage and
interpolation. Without the bit, legacy records retain integer pixel anchors.
Linux accepts the bit only when `OPENGPU_DRIVER_FEATURE_PIXEL_CENTER` is
advertised by a private legacy vertex-renderer host with ABI v5 or later.
The bit is valid for untextured draws too. Gallium requires this capability
and requests it for every draw; older hosts reject those Gallium draws.

Word 33 bit 7 inverts the V wrap mode relative to the U mode selected by
word 32 bit 11. When clear, both axes retain the same mode as on older hosts.
Linux accepts the bit only when `OPENGPU_DRIVER_FEATURE_SAMPLER_AXIS_WRAP` is
advertised by a private legacy vertex-renderer host with ABI v6 or later.
This selects independent repeat or clamp-to-edge modes; it does not add mirror
or border addressing.

On private legacy vertex hosts advertising `OPENGPU_DRIVER_FEATURE_BIASED_CLAMP`
(ABI v10 or later), word 33 bits 12 and 13 opt into biased U and V clamped
coordinates respectively. A selected vertex coordinate is a signed Q16.16
value plus 2^31. After perspective interpolation the renderer removes the bias
and clamps negative values to zero before placing the coordinate in fragment
input slice 4 or 5. Linux accepts these bits only for vertex records with an
enabled texture and clamp-to-edge on the corresponding axis. Fixed triangle
records and older hosts reject them. This is a covered-fragment, base-level
sampling contract, not general signed varyings or derivative semantics.

ABI v11 private legacy vertex hosts may advertise
`OPENGPU_DRIVER_FEATURE_MIRRORED_REPEAT`. Word 33 bits 14 and 15 select
mirrored U and V respectively; each selected signed Q16.16 vertex coordinate is
biased by 2^31, an even number of periods. After interpolation the renderer
reflects the two-period phase into [0,1] and uses clamp addressing for edge
taps. Linux requires an enabled texture and clamp addressing on the selected
backend axis, rejects a biased-clamp bit on that same axis, and rejects these
bits on fixed records or older hosts. The mode covers the legacy base-level
sampler, not general signed varyings or derivative semantics.

#### Shader vector rounding

Validated compute, vertex and fragment shaders may use `csrwi vxrm, mode`
(`csrrwi x0, 0x00a, mode`) with immediate modes 0=RNU, 1=RNE, 2=RDN and
3=ROD. Every launched warp starts at RNU, including reuse of a hardware warp
by a later job. The write is ordered before the next instruction from that
warp. Other CSR forms remain unsupported and are rejected by the shader
validator; unvalidated execution reports an illegal-instruction trap. The
fixed-point vector rounding operations consume the selected per-warp mode.

#### Fragment kernarg

With `stride = 4 * warps * lanes`, fragment data uses structure-of-arrays:

| Slice | Content |
|---|---|
| 0 | x input |
| 1 | y input |
| 2 | depth input |
| 3 | packed colour input |
| 4 | perspective-correct u input |
| 5 | perspective-correct v input |
| 6 | packed colour output |
| 7 | depth output |
| 8 | output-valid/discard output |
| 9+ | uniforms |

The fragment profile is coupled to validated sample mode: mode 0 selects
`GPU_FRAGMENT_ABI_LEGACY` (0), modes 1/2 select
`GPU_FRAGMENT_ABI_MULTISAMPLE` (1). There is no independent selector. ABI 0
emits for any nonzero 32-bit slice-8 word and uses slice 7 as shader depth.
ABI 1 requires bits 31:2 to be zero, bit 0 to emit, and bit 1 to override
raster sample depths with the shader depth. A reserved-bit violation discards
the pixel without failing the job; helpers never emit under either profile.
`GPU_FRAGMENT_CONTROL_*` defines the ABI-1 masks in `driver/gpu_abi.h`.
The selector is snapshotted per batch, so overlapping draws keep their own
interpretation. Programmable MSAA is advertised on fragment-core builds through
`CAPABILITIES[7]`, so Linux's fragment path uses ABI 0 at mode 0 and ABI 1 for
the validated nonzero modes.

Two identical banks may be supplied with a validated aligned bank stride so
raster staging can overlap SIMT execution without aliasing scratch data.

#### Buffers and textures

- Colour is RGBA8888 (`0xRRGGBBAA`); depth is D24S8 in a 32-bit word
  (depth bits 23:0, stencil bits 31:24).
- `stride` is in bytes: a 1x pixel address is `base + y * stride + x * 4`.
  MSAA uses `base + y * stride + ((x << sampleMode) + sampleIndex) * 4`.
- Depth comparison and writes use bits 23:0; a plain depth write preserves the
  stored stencil byte. Stencil testing precedes depth testing. The driver
  clears every private depth plane to `0x00ffffff` (stencil 0, far depth).
- Mip levels are tightly packed from `TEX_BASE`, largest to smallest, without
  row padding. The driver validates the full advertised chain.

### Unified render descriptor

The `gpu_job_record` C name is retained for the 16-word layout; it no longer
implies a job ring. Unified command ID owns completion identification.

| Words | Content |
|---|---|
| 0 | bits 15:0 job id, bits 31:16 command record count |
| 1 | command buffer base |
| 2 | colour buffer base |
| 3 | depth buffer base |
| 4 | framebuffer stride (bytes, physically padded for the sample mode) |
| 5 | bit 0 depth test, bits 6:4 depth func, bit 7 depth write, bits 9:8 cull mode, bit 17 stencil test |
| 6 | texture base |
| 7 | bits 13:0 texture width, bits 29:16 texture height |
| 8 | TEX_CONFIG (bit 0 clamp, bits 5:2 max mip level, bit 8 enable) |
| 9 | bits 1:0 sample mode (0 = 1x, 1 = 2x, 2 = 4x), bits 31:2 reserved |
| 10 | RTL stencil func 2:0, fail op 5:3, depth-fail op 8:6, depth-pass op 11:9 |
| 11 | RTL stencil reference 7:0, read mask 15:8, write mask 23:16 |
| 12 | RTL blend config, same layout as draw word 35 |
| 13 | color format in bits 2:0, texture format in bits 6:4 |
| 14-15 | render width and height; zero selects the snapshotted viewport |

### Persistent tile descriptor profile

`GpuHostSystemAxi(persistentAttachments = true)` exposes
`GPU_CAP_PERSISTENT_TILE_JOBS` (bit 30). Submit opcode 7 with `SOURCE` pointing
to a 64-byte-aligned, immutable `gpu_tile_job_record`. `DESTINATION` contains
the low 32 bits of its exclusive allocation limit; `PATTERN.bit0` contains
limit bit 32, and the other pattern bits are zero. `BYTES` must be 256.
DMA/event dependency flags are zero. The default host retains its existing
opcode-6 descriptor format. The persistent profile clears `GPU_CAP_UNIFIED_RENDER`
and rejects opcode 6; current DRM submission still uses the default profile.

The record is exactly 64 little-endian words. Its explicit C layout and every
field offset are checked by `opengpu_tile_job_abi_test.c`. Word 0 is magic/version
`0x47545001` (draw-only stream) or `0x47545002` (typed stream), word 1 is 64,
and words 2–4 hold context/pass/generation. All
reserved bits and words 37–63 are zero. Header fields, limits, formats and draw
defaults are snapshotted before any command record can be fetched.

| Words | Persistent descriptor content |
|---|---|
| 5–8 | command base, 16-bit count, exclusive limit low/high |
| 9–10 | nonzero viewport width/height within the elaborated maximum |
| 11 | origin X in bits 15:0, Y in bits 31:16 |
| 12 | tile log2 [2:0], width [12:8], height [20:16], sample mode [25:24], color format [30:28], resolve [31] |
| 13–18 | color base, limit low/high, row pitch, load/store ops, packed clear |
| 19–24 | depth base, limit low/high, row pitch, load/store ops, packed clear |
| 25–28 | resolve base, limit low/high and row pitch |
| 29 | draw state: depth test [0], function [6:4], write [7], cull [9:8], source-over blend [16], stencil test [17] |
| 30–32 | stencil ops, stencil masks/reference, blend config using the legacy encodings |
| 33–36 | texture base, size, sampler config, format |

Limit high words contain only bit 0, permitting an exact 4 GiB end. Attachment
ops encode load/clear/discard as 0/1/2 in bits 1:0 and store in bit 2. Sampler
config encodes clamp [0], max mip [5:2], enable [8], min mip [15:12] and signed
five-bit LOD bias [20:16]. View/load/store/resolve admission retains the checked
tile contract. Texture and shader bindings retain the existing limited ABI;
general bounded resources remain part of the hardware-alignment work.
Clear words are already packed in the attachment's memory format. For example,
canonical color `0x10203040` has packed clear word `0x40302010` in an RGBA byte
view; the store does not encode the supplied clear word again.

`GPU_CAP_TYPED_TILE_COMMANDS` (bit 31) advertises version-2 streams. Version 1
keeps its existing forty-word/160-byte inline draw records. Version 2 uses
`gpu_tile_command_record_v2`: a type word followed by forty payload words,
41 words/164 bytes total. The command count includes every draw and clear;
admission checks the full `count * 164` range, including an exact 4 GiB end.
The type word is exactly 0 for draw or 1 for clear. A draw payload is the
complete existing inline draw record, including words 38–39 for scissors.

The clear payload is `gpu_tile_clear_payload`: word 0 packs tile-local min X,
min Y, max X and max Y into five bits per byte; words 1–4 contain color mask,
depth/stencil mask, packed color value and packed depth/stencil value. All
remaining payload words and rectangle-byte high bits are zero. Rectangles are
half-open and must fit the admitted tile. Empty rectangles and zero masks are
no-ops. Masks preserve unselected bits and apply to every active sample.
Unsupported types/reserved encodings or an invalid rectangle fail with status
1; a clear's attachment-load fault retains status 3.

Draws and clears share one ordered FIFO. A clear waits for older geometry and
OM work to drain before it is offered to the attachment owner, and younger
draws wait for clear completion. Compatible operations retain their tile data;
only the final pass end exports attachments. Cancellation discards unaccepted
tokens while preserving offered/issued memory reads and accepted clear-owner
drain. Version 2 does not change the attachment descriptor layout or legacy
desktop command format. These fixed-size typed records are a bring-up ABI;
compact primitive/state references remain part of the hardware-alignment work.

Descriptor fetch uses four independently tagged 64-byte uncached reads through
the existing translated DMA line client, reserving its four IDs before shader
staging begins. All four reads may be outstanding and responses may return in
any order. The reader checks the complete 33-bit descriptor range before its
first request. A fault or cancellation stops new offers, preserves any stalled
offer and drains every issued response before releasing ownership. It never
launches a partially fetched job. Faults stop command prefetch and retire one
result after all owners drain.

The resident tile intersects each draw's scissor for coverage and raster scan
bounds. Quad scan bounds round outward to retain complete 2x2 helper groups;
only covered lanes inside the scissor may update samples. Empty or inverted
draw scissors drain without pixel output or downstream readiness.

Completion keeps the unified command ID, which software reserves until `POP`.
Statuses are 0 success, 1 invalid descriptor, 2 cancelled, 3 attachment fault,
4 execution fault, 5 descriptor/command fault and 6 texture fault. Completion
bytes count accepted command-record words and exclude descriptor lines. The core
and reader validate context/pass/generation internally; the unified slot uses
the command ID to identify the caller's immutable record. Reset drains and
discards the cancelled stream's result through the existing reset protocol.

An attachment STORE or resolve AXI write-response error reports status 3.
Completion waits for every accepted external transfer to drain. Earlier
accepted writes may already have changed attachment contents; an error does
not roll them back. Reset also drains accepted transfers before discarding the
old result, and the global VM-state guard remains held through that drain.

This profile serializes tile jobs with unified DMA/resolve/invalidate commands
in queue order. A following transfer waits for tile result publication; a new
tile waits for older memory-engine completion. Unrelated compute remains
dispatchable. Legacy host-register DMA also waits for tile ownership to retire.
CPU cache maintenance and explicit synchronization of shader side effects remain
caller obligations. `--buffer-command-reads` enables a 64-byte command line
buffer within the immutable job. Reuse is revoked at idle/job boundaries,
reset entry, SATP changes and TLB flushes; invalidation also prevents an old
pending fill from being reused, while its accepted word reply still drains.
Texture buffering and framebuffer write coalescing remain rejected because
their logical response/fault ownership needs an extended contract.

Buffered command fault status is registered with the offered word and remains
stable through reply backpressure and invalidation. The persistent controller
consumes it on the word-response handshake; the earlier lower-line fault pulse
does not identify that later handshake. The legacy aggregate line-fault event
is preserved. Completion bytes still count logical four-byte reads, including
cache hits, rather than physical line fills.

For the supported texture path, attachment export invalidates a matching
resident L2 line when its write is accepted. A dependent tile starts after the
producer's exported writes have been acknowledged and its result published.
Texture reads can then refill that physical line with the rendered data. Shader
tap reuse is limited to one instruction; changing a texture format reuses raw
L2 bytes with fresh decoding. This GPU publication boundary does not provide
CPU cache coherence or synchronize unrelated shader side effects.

For a matching small shared-CU bring-up emission:

```sh
sbt -J-Xmx8G 'runMain opengpu.elaboration.EmitGpuTop generated/tile-host --persistent-tile-jobs --buffer-command-reads --frag-core --shared-graphics --parallel-graphics --cu-lanes 4 --cu-warps 2 --compute-units 2 --width 16 --height 16 --memory-axi-data-bytes 32'
```

`--tile-store-credits` selects transfer capacity from the common mobile proposal.
`--sram-black-boxes` selects the characterized SRAM path for physical emission.
The profile currently owns one 8x8/16x16 tile, one RGBA8 and one D24S8 attachment,
and the existing inline-triangle records. Multiple tile engines, broader resource
descriptors, compact primitive/bin references and driver adoption remain pending.

## Linux and display

The platform owns DRM allocation/registration. Execution owns contexts and
job preparation; the common scheduler owns dependency publication and
retirement. KMS owns connector/pipe state and programs scanout from GEM
framebuffers after their write fences. Display starts disabled and does not
borrow the execution self-test buffer. `opengpu,render-only` omits KMS setup
while retaining GEM, render and syncobj services.

Under ARTI/QEMU the chosen display model is guest-memory scanout: the
embedded device watches `SCANOUT_BASE` / `STRIDE` / `CONTROL` / `WIDTH` /
`HEIGHT` and refreshes the QEMU console from guest RAM (`source:
guest-memory` in `gpu_integration.yaml`). Hardware vblank is a scanout-gated
period counter on the shared IRQ (`GPU_CAP_HW_VBLANK`). ARTI identifies its
transaction-driven clock with the secondary `arti,rtl` device-tree compatible;
the driver uses the DRM soft timer there because the model does not advance
millions of RTL cycles per wall-clock refresh. Continuously clocked devices use
the hardware IRQ when the capability is present.

The standalone DRM smoke defaults to a 5-second page-flip event deadline.
The ARTI runner supplies `ARTI_GPU_FLIP_WAIT_MS` (default 30,000 ms) through
`OPENGPU_TEST_FLIP_TIMEOUT_MS`, because slow emulated MMIO also delays the
commit worker. This changes only the finite wall-clock wait: event contents,
sequence, minimum pacing intervals and framebuffer results remain checked.
It does not change a GPU-cycle budget or establish rendering FPS.

Host validation: `python3 scripts/test_driver.py`. Linux integration:
`bash scripts/run_arti_gpu.sh` (Verilator with eight simulation threads by
default; `GPU_SIM=flashsim` for FlashSim). Visual scanout:
`bash scripts/run_arti_display.sh` captures the first rendered DRM modeset
after the initial console scanout and checks its green sample pixel. Status:
[GRAPHICS_ROADMAP.md](GRAPHICS_ROADMAP.md).
