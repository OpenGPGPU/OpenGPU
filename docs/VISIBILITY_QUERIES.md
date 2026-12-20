# Visibility query hardware

The component, late-pixel integration and native typed/binned AXI
transport are qualified on their recorded sources. The [public query and
sync replay](#public-query-and-fence-ordering) uses the original Mesa and
Linux paths. Composed timing and product qualification remain open.

The component record
retains eight checks and one default emission on873 frozen inputs.
[NativeVisibilityQueryEngine](../src/main/scala/opengpu/graphics/host/NativeVisibilityQueryEngine.scala)
adds a bounded control engine around GPU-memory result records. No existing
texture production input changes.

## Semantic basis

GLES3.0 occlusion queries return whether any sample survives the depth test.
The conservative target may also return false positives, so the exact test
serves both targets. Begin resets the result, end closes the tracked command
interval, and availability follows completion. Query-object allocation, API
validation and driver integration are separate from this internal interface.
See sections2.14,4.1.6 and6.1.7 of the
[Khronos GLES3.0.6 specification](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf).

## Internal ownership contract

Begin and end wait for the caller's complete rendering barrier. The caller
must not dispatch following draws before the begin reply. Samples carry
context and VM-root identity, status and the late passing-sample count; the
query uses successful visibility independently of color exports. The caller
also supplies attributed job faults, including failures before any quad.

The default engine holds eight active context/root pairs and observes two
independent sample producers. Completed records live in GPU memory, so unread
results do not occupy these slots. A ninth simultaneous context receives an
explicit capacity error. Context admission/spill policy remains with the
enclosing scheduler. Only one64-byte memory transaction is live, using tag0.
A translated/coherent enclosing client must use the captured `memorySatp` and
retain the record allocation through acknowledgement.

Each command supplies action,64-byte-aligned address,33-bit allocation limit,
context,cookie,target kind and a reply tag. Actions are begin,end,poll,result.
Begin snapshots a zero/unavailable record; end snapshots visibility/fault
state, writes the complete record, and releases the active slot after the
write acknowledgement. Poll/result reject active objects immediately and
never block the command stream waiting for a future end command. Cookie and
root checks reject stale record reuse.

The Boolean GQO1 record uses these fields.

| Record word | Meaning |
| --- | --- |
| 0 | GQO1 magic `0x47514f01` |
| 1 | Record bytes:64 |
| 2 | Context |
| 3 | Reuse cookie |
| 4 | Available bit0,conservative bit1,status bits4:2 |
| 5 | Boolean result0/1 |
| 6 | VM root |
| 7–15 | Reserved zero |

Reply status is0 success,1 bounds/encoding,2 record identity,3 memory/renderer
fault,4 reset cancellation,5 active/target mismatch,6 active-context capacity.
Faulted records carry a false value. Poll may report their availability; result
returns the stored error. Ordinary and conservative targets may reuse a
completed record after a fresh begin.

Reset blocks new commands and drains every owned request/response. Held memory
offers and public replies remain stable. Active context state clears only
after rendering and memory ownership drain. The reset event invalidates
unfinished objects; the caller must discard or reinitialize their cookies.
Existing primary faults precede cancellation. This interface does not promise
CPU cache coherence. The optional native host transport below extends this
internal contract explicitly.

## Evidence and remaining integration

Six control checks cover empty/true results,render and memory barriers,held
requests,root snapshots,identity and encoding,bounds at4GiB,context capacity,
fault precedence and recovery. The default-capacity check fills all eight
contexts and observes both producers in one cycle,then reads all isolated
results after active slots have been released.

The real `TypedTilePixelBackend` integration passes four scopes with results
false,false,true,true. Seven tested samples yield three passing samples and
zero color writes. Depth-rejected,discarded,helper and masked samples do not
produce visibility; surviving MSAA samples and disabled depth tests do.
Public quad replies and query records are checked through backpressure.

The separate native host milestone below now supplies ordered transport,
discovery,typed/binned sample/fault hooks,translated records and whole-host
reset/VM evidence. Composed synthesis remains open. The separate
standalone synthesis passes1000ps with core+277.509ps,I/O+423.249ps,zero
skipped instances,11241 mapped cells and library area1489.798980. Metadata
is synthesized without SRAM macros. This is a component screen only. Q01
and H6 are open.

## Optional native host transport

Linux's unified completion decoder recognizes the GQV1 status namespace and
the two-bit visibility/availability payload in the completion data window.
Ordinary DMA completions retain exact byte-count validation. The actual
completion-drain fixture covers all four query opcodes, valid and malformed
payloads, plus the existing concurrent IRQ/poll and abort cases; the separate
status fixture checks each GQV1 error mapping. Reproduce with
`python3 scripts/test_visibility_query_completion.py` and
`python3 scripts/test_unified_completion_race.py`.

`visibilityQueries=true` enables the complete query path on a native typed or
native binned host. Other profiles do not expose query discovery. GQV1 has
eight read-only words at `0x240..0x25f`. It reports magic `0x47515601`, word
count 8, packed opcodes `0x0b0a0908`, GQO1 magic, record size 64 bytes, eight
active contexts, the completion format and feature mask 63. Feature bit 5
exposes counted queries. `EmitNativeVisibilityQueryAbi --check` verifies the
generated artifacts. [ABI manifest](abi/native-visibility-query-v1.json) ·
[C header](../driver/opengpu_visibility_query_abi.h)

Unified commands8/9/10/11 are begin/end/poll/result. `SOURCE` is the record
virtual address; `DESTINATION` and `PATTERN[0]` are the33-bit allocation limit.
`PATTERN[1]` selects the conservative target and `PATTERN[2]` selects counting.
The counted target requires a clear conservative bit. `BYTES` must be 64.
`WIDTH` carries the opaque query context and `HEIGHT` carries the reuse
cookie. Higher pattern bits and dependency/event flags are rejected before
memory access. Draw commands carry the opaque query context. The host
captures the context and root at draw admission for passing-sample events and
pre-quad job faults.

The counted target publishes a 64-byte GQO2 record with magic `0x47514f02`.
The layout matches GQO1 through the flags word. Words 5 and 6 contain the
low and high halves of the unsigned count, word 7 contains the VM root, and
words 8–15 are zero. Each matching successful late sample event contributes
its passing-sample count. Simultaneous producers add to the same scope and
the result saturates at 64 bits. Unavailable and faulted records carry a
zero count. GQO1 remains available for ordinary and conservative predicates
on the same engine.

### Linux render-node queries

Set the device-tree boolean `opengpu,gqv1` on devices whose bitstream maps
the GQV1 aperture. Linux checks the complete record and the unified reset
and protected VM capabilities before enabling it. The driver feature query
reports predicate support and reports counted support when bit 5 is present.
Hosts with either generation of GQV1 can use the same ioctl version.

`DRM_IOCTL_OPENGPU_VISIBILITY_QUERY` creates context-local query names for
Boolean, conservative Boolean and counted occlusion. Begin and end wait
for earlier jobs in the render context, and end waits for the GPU record
to retire. Draws must carry the same context identity through the native
transport. The kernel validates the record identity, SATP, format and
reserved words before making the result available. A context shares one
private uncached result page across its queries and keeps completed values
in the query objects. Context retirement ends an active scope and revokes
the GPU mapping before freeing its backing.

The Linux CPU fixture covers the real render-node handler, VM mapping,
command staging and completion retirement with a controlled MMIO peer.
Two contexts exercised counted and conservative queries concurrently.
The checks cover a count exceeding 32 bits, interrupted ordering, failed
publication, stale cookie rejection, reuse, and teardown with an active
scope. The ARM64 driver module built against a configured kernel tree.

```sh
python3 -B scripts/test_compute_feature_query.py
python3 -B scripts/test_compute_host.py --sample-stage
OPENGPU_TEST_SANITIZERS=1 python3 -B scripts/test_compute_host.py  # Linux ASan and UBSan
make -C "$KDIR" M="$PWD/driver" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- modules
```

### Query object ownership

Gallium restricts each visibility and primitives-written query to its
creating context. A second context on the same screen cannot begin or
end the scope, read its cached result, install it as a render condition,
or unlink it. Deletion checks list membership before accessing the
query ID or issuing a DRM request.

The Linux ASan/UBSan preflights reproduced a foreign read and a foreign
begin before the fix. With the checks in place, the owner retained a
saturated 64-bit result across the failed operations. The transform
feedback test retained two committed primitives, then exercised a failed
draw, a fresh scope and an empty scope. These tests use modeled completion.

Use the joint sample profile below and separate build directories.

```sh
python3 -B scripts/test_native_five.py --public-gl-vertex-producer --sanitize --build "$OUT/producer"
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/joint-samples.bin"
python3 -B scripts/test_native_five.py --joint-geometry-producer \
  --geometry-feedback --geometry-pixel-mask --sanitize --build "$OUT/feedback"
mkdir -p "$OUT/draw-session"
"$OUT/feedback/native-five-geometry" "$OUT/feedback/sources" --cpu-preflight \
  "$OUT/draw-session" --feedback-draw
```

### Public occlusion query preflight

Gallium enables occlusion on the checked GSS6 transport when DRM reports
both predicate and counted support. A query-scoped ordinary draw uses the
native sample submission with the render context identity. Joint PATCHES
keep their existing submission and context identity. Gallium ends and
collects a segment when Mesa pauses queries for internal rendering, starts
a fresh segment on resume, and combines results with saturating 64-bit
addition or Boolean OR.

The default Mesa compatibility context exposed `ARB_occlusion_query` and
`ARB_occlusion_query2` with modeled DRM discovery. Linux ASan/UBSan preflight
submitted original 1× and 4× draws, skipped accumulation for a draw during
a pause, and checked query reuse, Boolean results and saturation with a
controlled result peer. A failed end released the query and the next scope
completed. Reuse the public producer and joint sample profile from the
[sample shading setup](SAMPLE_RATE_SHADING.md#public-shading-language-version-checks).

```sh
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/joint-samples.bin"
```

The same preflight covers public `NV_conditional_render`. Gallium uses the
completed occlusion result for all four modes. It discards conditioned
draws, clears, framebuffer blits and compute launches for a false
predicate. Linux ASan/UBSan checks verify suppression of native draw and
resolve submissions, color and depth/stencil clears, and single-sample
blits. A separate samples-passed query verifies draw suppression and
admission in each mode. The color, depth and stencil readbacks also match.
The multisample check verifies admission of the original resolve command.
Query retirement and GPU draw completion use the CPU peer in these checks.

The Linux MMIO fixture's counted BEGIN and END register sequence replayed
on the assertion-enabled dual-CU GSS6/GJP6 model at `b2413f8b5`. The DUT
retired both commands, wrote the exact empty GQO2 record, and preserved
the rest of the result page. The Linux MMU fixture allocates the private
result page and exports its uncached mapping and page tables for replay.
The [public replay](#public-query-and-fence-ordering) covers a nonempty
scope around the original draw.

```sh
python3 -B scripts/test_native_mmio_capture.py --visibility-model "$DUT/verilator/model"
```

### Public query and fence ordering

The two-CU GSS6/GJP6 model replayed the pinned Mesa desktop OpenGL
producer at 1×, 2× and 4×. Each 4×4 draw selected one layer of a
two-layer attachmentless framebuffer. The original Linux query commands
and the protected draw used the same Sv32 root. The result page and
`glGetQueryObjectuiv` agreed on 16, 32 and 64 passing samples. The
controller verified the original vertex data, GNY2 completion and
acknowledged owner and context teardown.

A shared GL sync retained the original draw fence after the issuing
context was destroyed. The peer waited, observed the signalled state,
released the last reference to the syncobj and deleted the GL sync.
The server wait is synchronous. A signalled fence establishes ordering.
Paths requiring successful execution also check the completion status.

The Linux CPU preflight separately held an original submit pending.
Zero and finite client waits timed out. A new query could not begin
ahead of the draw. An interrupted server wait retried and a successful
wait allowed the dependent map. An I/O error on a different context
invalidated its paused primitive query and prevented a new scope and
dependent map. The [query ownership tests](#query-object-ownership)
also cover foreign handles. The injected wait failures use the host
fixture. [Reset and paired fence tests](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#same-vm-driver-fences)
cover in-flight geometry and compute. The [context reset tests](CONTEXT_ROBUSTNESS.md#linux-reset-transport-and-context-ownership)
cover fault attribution.

Build the [shared model](LOCAL_QUALIFICATION_ENVIRONMENT.md#shared-gss6gjp6-verilator-model)
and the [standalone producer](SAMPLE_RATE_SHADING.md#public-shading-language-version-checks).
Run the host tests in the pinned Linux environment.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --timeout 10800 \
  --public-gl-visibility-sync
"$OUT/producer/native-gl-vertex" --visibility-preflight "$OUT/joint-samples.bin"
"$OUT/producer/native-gl-vertex" --attachmentless-preflight "$OUT/joint-samples.bin"
for suite in fence_wait context_fence_wait compute_reservation_wait unified_completion_race visibility_query_completion; do
  python3 -B "scripts/test_$suite.py" || exit 1
done
```

### Attachmentless Mesa draws

Gallium reports attachmentless framebuffers when the protected sample host
can plan an empty frame at the advertised extent. The driver answers the
`PIPE_FORMAT_NONE` render-target sample queries for that extent. Default
Mesa 22.3.6 OpenGL reported 2048×2048, 256 layers and four samples. Its
ASan/UBSan preflight submitted 4×4 draws with 1, 2 and 256 layers at 1×,
2× and 4× and rejected 257 layers. The combined extent, layers and sample
limit were also checked with frame metadata.

An earlier Mesa 22.3.6 public GL producer completed draws without framebuffer
attachments at 1×, 2× and 4× using a fragment shader with no color exports.
The protected submission carried the requested sample mode and a zero color
export mask, with no image or resolve resource. The CPU peer returned the
expected samples-passed count for each draw. The fixture supplies the
attachmentless capability locally.

The pinned Mesa OpenGL 2.1 context also passed the host preflight with 1,
2 and 256 layers at each sample count. The Gallium submission preserved the
layer count and omitted all image and resolve resources. Mesa rejected a
257-layer request. This test used the fixture's capability and CPU peer.
In the same source checkout, the [single-layer patch preflight](PROTECTED_TESSELLATION_JOINT_GEOMETRY.md#single-layer-attachmentless-patches)
passed at 1×, 2× and 4× through the private Mesa and DRM transport.
The Linux DRM submit fixture preserved the 256-layer frame in its private
snapshot, with a zero image address, and rejected 257 layers before assigning
a fence. Reproduce DRM admission with
`python3 -B scripts/test_native_layered_submit.py`.
The layered tile RTL replay passed a 256-layer, 4× frame with no
attachments. The original ordinary and geometry-sideband records each
launched once on their selected layer, all layers retired, and no memory
request touched the guarded image allocations. Full-host Mesa replay of
the two-layer draw returned 16, 32 and 64 samples at 1×, 2× and 4× and
checked the GNY2 record and observed cleanup. The 1× replay used the
source-qualified executable built from `84b1bf937`. The 2× and 4×
diagnostic replays linked the updated visibility driver against the same
Verilator model archive. The standard 2× and 4× repeats passed on the
source-qualified GSS6/GJP6 executor built from `00317c8fd`, with the pinned
Mesa producer integrated on `e9a154128`. The protected draw and device
query records agreed with Mesa's 32 and 64 samples. The controller also
checked GNY2 retirement and observed cleanup. The same qualified executor
and Mesa producer replayed the 256-layer 4× ordinary draw. The device
returned exactly 64 visible samples, and the controller verified GNY2
retirement and observed Linux resource cleanup. The draw selected one
raster layer in the 256-layer framebuffer.

```sh
sbt -batch -J-Xmx4g -J-XX:ActiveProcessorCount=4 -Dopengpu.productQualification=0 \
  'Test / testOnly opengpu.graphics.LayeredTypedReplayTileImagePipelineSpec -- -z "256-layer attachmentless"'
```

A separate four-CU native binned AXI simulation retired 1×, 2× and 4×
attachmentless frames. The GPU's 64-bit counts matched the independent
triangle coverage reference for two draws per frame. The fixture checked
all query record words and observed no access to the attachment memory
range.

The original Mesa 22.3.6 4×4, 1× draw also passed complete query replay on
the assertion-enabled dual-CU GSS6/GJP6 RTL at `b2413f8b5`, with the
visibility executor relinked against that model. The device counted 16
samples under the same Linux VM as the original draw. The original
programs, vertices, attachmentless frame, GNY2, and DMA guards matched.
Mesa returned 16 from `glGetQueryObjectuiv` after 22,199 draw service cycles
and acknowledged owner and context cleanup. The Mesa fixture supplied the
attachmentless capability locally.
[Current default GLES discovery](GALLIUM_COMPUTE.md#default-gles-uniform-blocks-with-compute-discovery)

The standard controller also passed on the source-qualified GSS6/GJP6
executor built from `84b1bf937` with `--joint-sample-inputs`. It confirmed
the original Mesa draw counted 16 samples, returned the GNY2 completion
and completed observed Linux owner and context cleanup.

Build the public producer as above and use the modeled `float-depth.bin`
profile from the [public depth setup](SAMPLE_RATE_SHADING.md#public-opengl-floating-point-depth-attachments).

```sh
"$OUT/producer/native-gl-vertex" --attachmentless-preflight "$OUT/float-depth.bin"
sbt -batch -Dopengpu.productQualification=0 \
  'Test / testOnly opengpu.graphics.NativeVisibilityQueryBinnedHostAxiSpec -- -z "publish native visibility without framebuffer attachments"'
```

For the live device replay, build the public GL producer and the compatible
shared executor. Set `BRIDGE` to the Docker argv JSON that starts
`native-gl-vertex --attachmentless-live {ipc}/profile.bin {ipc}`. Use the
same container name in the controller and bridge.

Set `DUT` to a fresh directory, `FIRTOOL` to the pinned firtool executable,
and `SRAM_SOURCE` to the checked-out SRAM submodule. Build and replay with:

```sh
python3 -B scripts/prepare_joint_geometry_verilator.py --joint-sample-inputs \
  --output "$DUT" --firtool "$FIRTOOL" --sram-source "$SRAM_SOURCE" --jobs 4
python3 -B scripts/native_sample_owner_controller.py --public-gl-attachmentless \
  --executor "$DUT/verilator/model/native_product_driver" \
  --executor-qualification "$DUT/verilator/executor.json" --joint-verilator-rtl "$DUT/rtl" \
  --bridge-command "$BRIDGE" --bridge-container-name "$BRIDGE_NAME" --timeout 10800
```

### Completion and VM ownership

The fourth opcode bit occupies completion bit16. Existing ID bits0..7, low
opcode bits8..10, status bits11..14 and success bit15 remain unchanged.
Completion data bit0 is value and bit1 is availability; other data bits and
native detail words are zero. A pending query fences following dispatch until
its owned reply enters the shared completion queue. Begin/end independently
wait for renderer and memory drain.

Query memory has one data ID and one walker in the existing native namespace:
typed38/39; binned native transaction count+6/+7. AXI widths and the texture
data/walker budgets are unchanged. A dedicated Sv32 client pins the engine's
captured root through its public reply and applies the allocation's PTE cache
policy. Root changes and deferred/scoped flushes cause a full idle flush of
this client. Cached records participate in GPU coherence; CPU-visible records
need an uncached mapping or the existing explicit cache-publication contract.
VM writes and reset completion include query ownership and memory drain.

The frozen886-input host checkpoint
passes35 fresh checks:seven transport/MMIO/fabric tests,21 existing command
checks,one extended-opcode rejection check,and six actual AXI tests. Both
payload modes complete26 native frames (22 healthy,four expected faults),
138 query commands and six empty scopes. Ten reset cuts cover six accepted
record stores before B and four actual vertex/fragment data reads. Aborted
queries and queued DMA are discarded; exact healthy query/image reuse passes.
All four extended query opcodes and reserved12..15 are rejected by the generic
router without aliasing old engines. Existing ID/status/success fields and
held results are preserved.

Generated headers also pass their emitter comparison and a C11 layout/decoder
check over131072 combinations. Three fresh typed,binned and full-product RTL
emissions pass. Runtime uses reduced four-CU/four-lane/two-warp profiles; the
full-capacity product result is structural emission. One test-only append
adds extended-opcode rejection while all production/AXI-fixture inputs remain
exact. The earlier eight component/pixel checks and standalone synthesis apply
only to their recorded exact dependencies. Across these scopes43 distinct
checks pass. No API conformance,full-capacity runtime,frame-rate or whole-host
timing claim follows from this milestone.

## Counted query validation

The component checks verified the sum of simultaneous sample producers,
Boolean scopes running alongside counted scopes, high-half result handling
and zero counts on faults. The real 4× pixel-backend fixture published a
count of five passing samples with color writes disabled. The test exercised
depth rejection, shader discard, helper lanes and sample masks. The focused
AXI discovery check observed the counted feature beside texture operations
and the other query blocks. The translated typed host completed nine frames
and 41 query commands, including consecutive reuse and an empty counted
scope. The binned test completed two shared-texture frames at 1× and 4× and
13 query commands, including a record-store reset cut. These device tests
used reduced four-CU fixtures.

```sh
sbt -batch -Dopengpu.productQualification=0 \
  'Test / testOnly opengpu.graphics.NativeVisibilityQueryEngineSpec opengpu.graphics.NativeVisibilityQueryPixelSpec' \
  'Test / testOnly opengpu.system.NativeTextureOperationCapabilitiesAxiSpec -- -z "native=true external=true lanes=16 warps=8 queries=true limits=true"' \
  'Test / testOnly opengpu.graphics.NativeVisibilityQueryTypedHostAxiSpec -- -z "execute captured floating samples through native AXI frames and translated descriptor ownership local=true"' \
  'Test / testOnly opengpu.graphics.NativeVisibilityQueryBinnedHostAxiSpec -- -z "sample shared RGBA8 in both native binned stages and observe coherent DMA publication across two image engines local=true"'
python3 -B scripts/test_visibility_query_completion.py
python3 -B scripts/test_native_sample_graphics.py
```
