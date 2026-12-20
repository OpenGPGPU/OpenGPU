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
