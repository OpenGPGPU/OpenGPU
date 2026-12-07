# Native resource texture operation discovery

GTO1 is a read-only 16-word capability record at MMIO `0x2c0..0x2ff`. It describes
existing native resource-backed instructions and their operand limits. GTX1
continues to describe fixed-coordinate policy and typed packet fetch;GTF1
continues to describe storage formats. The new record does not advertise the
banked sampling rate or complete GLES/API/compiler support.

A native host exposes GTX1 feature bit10 (`TEXTURE_CAP_OPERATION_DISCOVERY`)
when GTO1 is present. Software checks that bit before reading `0x2c0`,then checks
GTO1 magic,length and version. Older native hosts leave the bit clear. Legacy
and fixed binned profiles leave the optional native windows unmapped and return
AXI SLVERR. Every GTO1 write,including zero-strobe writes,returns SLVERR and
leaves all records unchanged. Unaligned accesses,address aliases and reads past
`0x2ff` are invalid. AXI FIXED/INCR bursts and held responses follow the host's
existing transfer rules.

| Word | Value | Meaning |
|---|---|---|
| 0 | `0x47544f01` | GTO1 magic |
| 1 | `16` | Record words |
| 2 | `1` | Record version |
| 3 | `0x3000007c` | Scalar function mask:bits2..6,28 and29 |
| 4 | `0x3000007c` | Vector function mask:bits2..6,28 and29 |
| 5 | `0xff` | Parameter-pair mask:all eight pairs |
| 6 | `0xf` | Packet fetch,sampling and captured fetch components0..3 |
| 7 | `0x7` | Size query components0..2 |
| 8 | `0x7` | Automatic,explicit and gradient LOD modes |
| 9 | `0x3` | Vertex and fragment resource stages |
| 10 | `32` | Binding limit per stage |
| 11 | `16` | Captured32-bit operand words per lane/warp tuple |
| 12 | `0xf` | 2D,2D array,cube and3D target mask |
| 13 | `93` | Internal typed storage-format count, as in GTF1 |
| 14 | `0xff` | Semantic feature bits below |
| 15 | `0x0007fff8` | Signed16-bit minimum offset-8 in low half,maximum+7 in high half |

Function2 is the existing GPU-packet component fetch. Function3 writes one
pair of captured operands and requires destination register zero;its `funct3`
field selects a pair0..7. Function4 samples with captured floating operands.
Function5 fetches with captured integer operands. Function28 is texture gather and returns one selected tap per issue;
function29 is the multisample captured-texel fetch. Function6 returns ordinary
integer dimensions from image metadata. Scalar encodings use custom0/funct7;
vector encodings use custom1/funct6 and retain the vector mask bit. Sample/fetch
component masks do not apply to the parameter-pair selector.

Word 14 reports relative image-base LOD for captured fetch and size queries
in bits 0 and 1, helper-quad LOD in bit 2, task-scoped operand banks in bit 3,
fault-atomic vector retirement in bit 4, metadata-only size in bit 5,
normalized fixed-point depth filtering in bit 6, and normalized FP32 color
and depth filtering in bit 7.
Offset limits apply to sampling and captured integer fetch.

Linux reports bits 6 and 7 independently after validating native preflight and
the GTX1 and GTO1 records. Gallium uses them to admit linear and mip filtering
on the shared graphics sampler. Mesa uses the FP32 capability to expose linear
filtering of 32-bit floating-point color textures.

Target/format masks do not advertise every combination. Existing format,target,
filter,shadow,resource and offset validation still applies. Projective sampling
uses existing shader division before operand capture;GTO1 adds no projective
opcode and does not imply that an optional scalar FPU is enabled. Shader lane
counts,warp counts and product capacities remain in their existing records.

The three generated native typed,binned and fragment-state C headers publish
identical field/opcode/feature definitions under their established prefixes.
No descriptor layout or opcode encoding changes. Functional MMIO,decoder,ABI
and host-control synthesis qualification are required before main integration.

The 817-input qualification
passes14 tests,nine ABI checks,two strict C compile/run checks and three RTL
emissions. Four native/fixed/legacy MMIO profiles verify the table independently
of the hardware encoder;4,096 decoder cases verify function and selector limits.
Fresh vertex/fragment texture endpoint RTL is byte-identical across all77 active
files per profile to the existing positive synthesis inputs. The changed native
host interface reached its 7200-second synthesis timeout during mapping, with
unchanged source and RTL. No mapped timing or area result is established. The
leftover owned container was stopped after the flow terminated. Main integration
continues to require completed host synthesis;the full hardware goal remains open.

The original unmerged candidate used `0x240..0x27f`. That allocation overlaps
the later GQV1/GFC1 records and is invalid on current main. The revised candidate
uses the 64-byte-aligned `0x2c0..0x2ff` window after GQP1; `0x2a0..0x2bf` stays
unmapped. Earlier tests and the timeout above describe the historical candidate
only. Fresh combined-capability AXI and synthesis checks are required.

The relocated candidate
now passes 19 fresh checks, 12 generated ABI checks and two strict C tests on
983 frozen inputs. Five discovery profiles include three native configurations
and two disabled profiles. The 16-lane/eight-warp profile enables GQV1, GFC1,
GQP1 and GTO1 together; independent literal tables remain disjoint and immutable.
One fresh default host-control RTL emission includes all four blocks. Host
synthesis and integration with newer main remain required before promotion.


### Current-main GTO1/GSL composition, 2026-10-22

The 1,022-input composition
passes24 decoder/AXI/ownership checks, thirteen generated ABI checks, two strict
C tests and a fresh default host emission. GTO1 remains at0x2c0..0x2ff; the next
word belongs to GSL1 when enabled. A new16-lane/eight-warp profile enables all
three query/feedback records, GTO1 and GSL together. Independent literal tables
check held boundary reads, every read-only write strobe, busy-VM rejection and
partial quota writes that must remain nonzero. All five prior GTO1 profiles and
new main's registered beat-address/ownership tests remain in the fresh run.

Merge resolution keeps GTO1, GSL and primitive-query exclusions from mutable
register forwarding and write acceptance. Both disabled-query holes remain
covered. The older GTO1 whole-host synthesis failed core/I/O setup; no timing
result is carried to this combination. The scalar UV/MMIO repairs, newer raster
and quad UV consumers still need complete-host composition and synthesis. This
functional merge does not close the remaining H0-H8 requirements.
