# Native uniform word-load discovery

GUC1 is a read-only sixteen-word record at `0x3a0` through `0x3dc`.
Native typed and binned hosts expose it when both shader stages implement the
[checked uniform binding path](NATIVE_UNIFORM_BINDINGS.md). Generic and legacy
profiles reject this range with AXI SLVERR, including writes with zero strobes.
Existing GTC1/GNC2/GTO1 words and feature masks are unchanged. GUC1 describes
native word loads and resource bounds; it does not declare GLES/API conformance,
compiler lowering, throughput, coherence outside the stated ownership contract,
or an enclosing GPU clock.

| Words | Meaning / value |
| --- | --- |
| 0–3 | Magic `0x47554301`, sixteen words, ABI version 1, features `0x7f` or `0xff` |
| 4 | Stage mask 3: vertex bit 0, fragment bit 1 |
| 5–7 | Twelve blocks per stage, twenty-four bindings, 16,384 bytes per block |
| 8–9 | Default vertex/fragment components: 1,024 / 1,024 |
| 10–11 | Block base alignment 256 bytes; GUR1 record size 64 bytes |
| 12–14 | Scalar `0x0e00000b`, vector `0x1c00002b`, unmasked vector `0x1e00002b` |
| 15 | Default logical block 31 |

Feature bits 0–6 describe scalar loads, vector loads, equal-active-lane
coalescing within one instruction, private-prefix bounds checks, read-only
views, cancellation drain, and native draw/state roots. Bit 7 enables the
[optional graphics bounds policy](#optional-graphics-uniform-bounds). These bits do not describe
a persistent uniform cache or coalescing across warps. Stage-mask bits differ
from the existing root stage IDs 0 (vertex) and 1 (fragment).

The generated [C header](../driver/opengpu_uniform_abi.h) names every word and
feature. Existing uniform record fields, sizes and instruction constants retain
their bytes. Software must check magic, word count and version before using
the reported interface, and pin roots, table, data and VM context through task
retirement. An available provider does not make an absent draw root valid.
Discovery remains readable while the current VM owner is busy.

The fragment limit now permits a 4,096-byte default view. Smaller views,
including the previous 3,584-byte limit, remain valid and retain their own
bounds. The [expanded-capacity qualification](UNIFORM_BUFFER_RESOURCES.md#expanded-fragment-default-capacity)
covers the loader, scalar/vector execution and current AXI discovery. The
earlier native-renderer and synthesis results below retain their original
896-component fragment scope.

Eight directed AXI checks pass across enabled compact/default providers,
native profiles without the service, generic/legacy profiles and existing
compute discovery. They use literal expected words and cover held reads,
INCR/FIXED bursts, all write strobes, aliases, unsupported sizes/bursts,
address overflow and both neighboring record boundaries. The C header compiles
with the typed, binned and fragment-state ABI headers; generated ABI checks and
CI suite-selection checks pass.

Four additional production-host checks pass at four lanes, two warps and two
shared CUs: twenty-four completed typed frames, twelve typed reset cuts, and
six binned frames across local/global payload modes. Typed frames retain
GPU-produced root/view/data publication and exact images, remap both stages'
uniform data under another ASID and restore it, and drain accepted root/view/data
reads on reset before healthy reuse. Binned frames carry GND1 vertex and cached
GFS1 fragment roots through both tile engines, using scalar vertex and vector fragment loads from bindings
0 and 23 at the final block word. Both paths reject denied Sv32 data pages
without physical reads, retain VM ownership through held completion and recover
for the following healthy frame. Separate [shared-stage interface checks](NATIVE_UNIFORM_CONCURRENT_CAPACITY.md)
cover concurrent translated publication at 128 threads per stage.
[Typed renderer capacity checks](NATIVE_UNIFORM_RENDERER_CAPACITY.md) add both
full-interface payload profiles and sixty-four-component shader consumption at
two and four CUs, including mobile/default caches; complete product and
full-capacity binned runtime remain required.

The complete default `GpuHostAxi` control profile, with co-enabled native/query,
indirect-compute and compute-resource records, passes 1000 ps TC/SLVT synthesis:
core/I/O slack +71.387/+170.257 ps, 68,103 cells and library area 9,131.42.
This uses 25% I/O, standard ABC, no retiming/false paths, zero skipped operators
and no SRAM. Its active Module clock port is `clock`; `s_axi_aclk` is a shell
input on this standalone component. Whole shader/render engines are external
to this control profile and retain their own timing gates.

```sh
sbt 'runMain opengpu.elaboration.EmitNativeUniformAbi --check' \
  'testOnly opengpu.system.NativeUniformCapabilitiesAxiSpec opengpu.system.ComputeResourceCapabilitiesAxiSpec'
sbt 'runMain opengpu.elaboration.EmitNativeUniformHost .artifacts/uniform-host-control'
sbt -J-Xmx6G -Dopengpu.simJobs=4 'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.NativeTypedGraphicsHostAxiSpec -- -z "native uniform table ownership"' \
  'testOnly opengpu.graphics.NativeBinnedGraphicsHostAxiSpec -- -z "native uniform roots"'
CHIPAGENT_DIR=../chipagent ../chipagent/.venv/bin/python scripts/qualify_ppa.py \
  .artifacts/uniform-host-control GpuHostAxi --stage synthesis --clock clock \
  $(python3 scripts/report_ppa_sram_inventory.py .artifacts/uniform-host-control GpuHostAxi) \
  --period-ps 1000 --io-delay 0.25 --output .artifacts/uniform-host-control-synthesis
```

Driver/compiler API integration, complete product and full-capacity binned runtime,
concurrent reset/remapping, general context/cache coherence, resource/rate/product budgets
and the remaining H0–H8 gates remain required. The compact typed remapping/reset
checks do not establish those broader requirements.

## Optional graphics uniform bounds

A host built with `graphicsUniformBoundsAvailable` sets GUC1 feature bit 7.
The default remains `0x7f`. The extended record is `0xff` with the other
15 words unchanged. Linux accepts these two encodings on native, geometry
and sample transports. A native sample client checks the derived option
against the original readback before using the runtime.

`OPENGPU_PARAM_GRAPHICS_UNIFORM_BOUNDS` (13) returns one only with an
enabled MMU, descriptor preflight and validated native sources advertising
the bit. Set `OPENGPU_GRAPHICS_UNIFORM_BOUNDS` (bit 0) in a native binned,
protected tessellation or joint submission's flags. Geometry uses its
embedded joint flags. The kernel rejects an unknown flag with `EINVAL`
and a known but unavailable option with `EOPNOTSUPP`. Each submission
chooses its own [private root encoding](UNIFORM_BUFFER_RESOURCES.md#graphics-uniform-block-bounds).
It does not alter the next submission, compute commands or public context
capabilities.

Six AXI cases checked immutable discovery, including the extended record.
The Linux fixtures covered 512 GUC1 feature combinations, all 16 query
prerequisite combinations and two queued draws with opposite policies.
Both vertex and fragment roots retained the original policy after changes
to the caller's request. Protected tessellation, joint and geometry
submissions also passed. The C fixtures use modeled kernel primitives.
The RTL checks of the loads and of the host discovery record ran separately.

```sh
sbt -J-Xmx4G -Dopengpu.simJobs=3 'set Test / parallelExecution := false' \
  'runMain opengpu.elaboration.EmitNativeUniformAbi --check' \
  'testOnly opengpu.system.NativeUniformCapabilitiesAxiSpec'
# Linux, from the repository root
set -e
export OPENGPU_TEST_SANITIZERS=1 UBSAN_OPTIONS=halt_on_error=1
out=$(mktemp -d)
trap 'rm -f "$out/probe" && rmdir "$out"' EXIT
for probe in native_sources_discovery native_geometry_transport_discovery native_sample_transport
do
  cc -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-omit-frame-pointer -Idriver "driver/tests/opengpu_${probe}_test.c" -o "$out/probe"
  "$out/probe"
done
python3 -B scripts/test_compute_feature_query.py
python3 -B scripts/test_native_submit.py
python3 -B scripts/test_protected_tessellation_submit.py
python3 -B scripts/test_native_sample_graphics.py
python3 -B scripts/test_native_sample_graphics_source.py
```

## Gallium graphics uniform bounds

The private `opengpu_pipe_set_graphics_uniform_bounds(pipe, 1)` control
applies to subsequent draws on that context. Enabling it requires the
64-bit Linux capability reply to equal one. Each binned, layered sample or
joint geometry submission rechecks support before passing
`OPENGPU_GRAPHICS_UNIFORM_BOUNDS`. Loss of support returns
`EOPNOTSUPP` without issuing the draw. Disabling the policy works even
after loss of support. New contexts start strict. This control leaves
public robust context creation and compute policy unchanged.

The original Mesa uniform fixture passed with two queued draws, 24 blocks
and 1024 default components per stage. The test read both the VS and FS
root headers through the Linux model's Sv32 mappings, checked strict
reuse, and exercised lost capabilities and an ioctl failure followed by
retry. The layered fixtures kept the original VS and FS (294 and 286
words) and covered two contexts. They used a synthetic extended
capability at the submission boundary. Joint geometry captured the
requested flag at an injected ioctl failure and passed strict Linux
preflight across the three tessellation domains. The latter checks cover
CPU submission and policy isolation. Shader execution is covered separately
by the [graphics load tests](UNIFORM_BUFFER_RESOURCES.md#graphics-uniform-block-bounds).

Run in the Linux Mesa environment with a fresh output directory.

```sh
set -e
out=$(mktemp -d)
python3 -B scripts/test_gallium_graphics_uniforms.py --sanitize \
  --build "$out/ordinary" --native-kernel-root "$PWD"
for record in SAMPLE_WORDS SAMPLE_INTERPOLATION_WORDS
do
  PYTHONPATH=scripts python3 -B -c 'import sys; from pathlib import Path; import owner_resource_contract as records; from test_gallium_sample_graphics_bridge import profile; Path(sys.argv[2]).write_bytes(profile(getattr(records, sys.argv[1])))' \
    "$record" "$out/$record.ognp"
  python3 -B scripts/test_gallium_sample_graphics_uniforms.py --sanitize \
    --build "$out/$record" --native-kernel-root "$PWD" --cpu-capture-only \
    --profile-wire "$out/$record.ognp"
done
python3 -B scripts/test_native_five.py --joint-geometry-producer --sanitize --build "$out/joint"
mkdir -p "$out/session"
"$out/joint/native-five-geometry" "$out/joint/sources" --cpu-preflight "$out/session"
```

The [live controller rejection tests](NATIVE_SAMPLE_GRAPHICS_LIVE_FAILURE.md)
also passed with the original Mesa producer and a synthetic CPU peer.

### Short uniform blocks

With graphics uniform bounds enabled, Gallium can capture a short,
nonempty UBO in each graphics stage. A capture preserves the original
GEM handle, byte offset and byte count. The planner still checks the
compiler endpoint, block capacity, alignment, allocation and ownership.
Default uniforms always have to cover the static endpoint. The strict
planner rejects short blocks. The submission controls above determine
the policy for each draw.

Mesa 22.3.6 and Linux ASan/UBSan tests checked a final four-byte fragment
view at binding 35, a layered vertex view of 16,380 bytes, a TCS view of
four bytes and the four-stage joint path. A five-stage program used five
distinct offsets with lengths 4, 8, 12, 16 and 20 bytes on one GEM.
The previous capture retained its original views. Strict retry, failed
capture and final release preserved the expected reference counts.
These CPU checks cover source preparation. Separate two-CU device
replays verified short [fragment](CONTEXT_ROBUSTNESS.md#robust-fragment-storage-draw)
and [compute](COMPUTE_RESOURCES.md#bounded-compute-texel-fetches)
blocks through robust GLES contexts. The
[short indirect compute launch](COMPUTE_RESOURCES.md#gallium-compute-buffer-bounds)
still needs device verification.

The combined two-CU GJP6 model retired an original Gallium triangle
PATCHES draw in 98,708 service cycles. With the private bounds controls
enabled, bindings 11, 23, 35, 47 and 71 each exposed 16,380 bytes of a
16,384-byte block in VS, TCS, TES, GS and FS respectively. The final
word remained nonzero in the backing GEM. Each protected record kept
the shorter logical range and the complete last cache line. The other
55 blocks and all five default ranges retained their full lengths.

All four multisampled color attachments matched the result for five
zero reads. The oracle tests distinguish all 32 combinations of visible
and excluded final words and reject a restored full length at any stage.
Only the triangle domain was replayed. Set `DUT` to the
[combined model](NATIVE_DESCRIPTOR_PREFLIGHT.md#bounded-graphics-texel-fetches).

```sh
python3 -B scripts/test_native_joint_geometry_live_oracle.py
python3 -B scripts/qualify_native_joint_geometry_live.py --verilator --resource-bounds \
  --bounded-draw --short-uniforms --ordinary-buffer-textures triangle \
  --executor-build "$DUT/verilator" --dut-dir "$DUT/rtl" --timeout 14400
```

In the same Mesa environment, run the ordinary and sample commands above
and the following tests. Extract both reference emitters in the checkout
before mounting it into the Linux environment.

```sh
set -e
mkdir -p .artifacts
out=$(mktemp -d .artifacts/short-uniforms.XXXXXXXX)
git show bcdbdfd70:userspace/gallium/opengpu_native_uniform_emit.c > "$out/opengpu_native_uniform_emit.c"
git show c6eddf7d5:userspace/gallium/opengpu_native_tess_uniform_emit.c > "$out/opengpu_native_tess_uniform_emit.c"
python3 -B scripts/test_native_graphics_v2.py --sanitize --negative-controls \
  --legacy-source "$out/opengpu_native_uniform_emit.c" --build "$out/layered"
python3 -B scripts/test_tessellation_uniform_frontend.py --sanitize --build "$out/tess"
python3 -B scripts/test_native_joint.py --sanitize --negative-controls \
  --legacy-source "$out/opengpu_native_uniform_emit.c" \
  --tess-baseline-source "$out/opengpu_native_tess_uniform_emit.c" --build "$out/joint"
python3 -B scripts/test_native_five.py --sanitize --negative-controls --build "$out/five"
```
