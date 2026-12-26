# L2 miss table synthesis and tests

The two-CU host has four independent miss tables, one per bank. Each
table has four entries, three coherent requesters and 64-byte lines.
The [joint host](PHYSICAL_TIMING_RESULTS.md#bounded-structural-links)
uses 16,466 transaction IDs per entry. The standalone synthesis fixture
below exercises 32,850 IDs per entry. A cached Chisel definition shares
elaboration work. Each physical instance keeps its own state.

## Waiter selection and retirement

Each entry uses 64 blocks of 256 bits in the joint host or 128 in
the larger fixture. Both have a final 82-bit block.
Each block tracks membership, selects its lowest pending ID and reports
whether the next bitmap contains any bits. A balanced tree chooses the
lowest nonempty block and combines its base with the local ID. The table
registers the nonempty predicate and holds both entry and ID under
response backpressure. Request lookup and response selection do not
read another entry's bitmap. The interface, number of cycles and
transaction capacity are unchanged.

Each decoder uses the low ten ID bits to select a bit across four
adjacent blocks. Each decoded line drives at most 33 blocks. The
upper bits select the matching group for duplicate lookup. Updates
qualify the exact destination block and reject out-of-range IDs
in the partial block.

A merge sets its bit before a concurrent retirement clears the old bit.
A newly captured same-line request keeps the entry live when the last
older waiter leaves. The directory must include late sharers before their
responses can retire. Reset clears all bits, and the table frees an
entry only when its next bitmap is empty. A fresh allocation checks
that invariant and inserts its first ID without broadcasting another
clear to every bit.

## Full-capacity results

All results in this section use the standalone 32,850-ID fixture.

With definition reuse enabled, the four-table probe elaborated one
table definition and four instances. The recursive command count fell
from 345,426 on the
[monolithic bitmap](https://github.com/OpenGPGPU/OpenGPU/blob/c28e78a26c4a258c4a30a436173e907312ab20d1/src/main/scala/opengpu/core/memory/L2MshrTable.scala)
to 4,625. Both runs used the same two-requester elaboration probe.
The synthesis emitter and the full-width RTL test use all three
requesters.

The following estimates cover one table at ASAP7 SLVT, TT, 1,000 ps,
with 25% input and output delays. Yosys preserves the module hierarchy.
Each variant maps all 131,400 waiter bits and 2,331 other flip-flops.
The first two rows use the [separate](https://github.com/OpenGPGPU/OpenGPU/blob/b5abb0d7aff48c1ab30dfb082c0453458683fe69/src/main/scala/opengpu/core/memory/L2WaiterSet.scala)
and [shared](https://github.com/OpenGPGPU/OpenGPU/blob/c17d3bffce184cbf2ba44b3ce12bd3dea7b5aa9e/src/main/scala/opengpu/core/memory/L2WaiterSet.scala)
decoders. Reproduce them by emitting and mapping from the respective commits.

| Decoder | Cell area (µm²) | Core group slack (ps) | Output group slack (ps) |
|---|---:|---:|---:|
| Separate low-ID decoder per block | 157,357.26 | −9,809.085 | −8,110.058 |
| Shared eight-bit decode | 132,550.08 | −218.210 | −73.757 |
| Shared ten-bit decode and grouped lookup | 130,123.79 | +49.981 | +35.320 |

The final mapping passed both setup groups and the independent constraint
coverage check. Its area is 17.3% lower than the first split variant.

The monolithic implementation has no comparable mapped area or timing
result. These estimates omit placement, extracted wires, clock-tree
synthesis and routing. They do not establish whole-host timing, frame
rate or formal equivalence.

## Reproduction

Run from the repository root in Bash with the pinned
[local tools](LOCAL_QUALIFICATION_ENVIRONMENT.md). Set `PYTHONPATH` to
a FlashSim checkout that truncates 64-bit extracts before inlined
comparisons. Local testing used `a1db0e3`. On the older emitter the
82-bit tail could report local ID 63 for any ID above 63.
Set `CIRCT_VERILOG` and `FLASHSIM_CIRCT_LIBRARY_PATH` to the compiler
and its library directory. The two-requester elaboration probe requires
explicit opt-in.

```bash
set -eu
mkdir -p .artifacts
d=$(mktemp -d "$PWD/.artifacts/l2.XXXXXXXX")
sbt -J-Xmx2850M -J-XX:+ExitOnOutOfMemoryError -J-XX:ActiveProcessorCount=2 \
  -Dopengpu.l2MshrDefinitionQualification=1 -Dopengpu.simJobs=1 -Dopengpu.simCache=off \
  -Dopengpu.simBackend=flashsim -Dopengpu.flashsimPython="$(command -v python3.13)" \
  'set Test / parallelExecution := false' \
  'set Test / sources := (Test / sources).value.filter(f => Set("GpuSim.scala", "GpuSimModelPortABI.scala", "FlashSimBackend.scala", "EmitL2MshrRtl.scala", "QualifyL2MshrDefinitions.scala", "L2MshrInstanceSpec.scala", "L2MshrTableSpec.scala", "L2LateSharerSpec.scala", "L2MergeResponseGuardSpec.scala", "L2SimultaneousFillSharerSpec.scala", "L2WaiterBlockSpec.scala").contains(f.getName))' \
  "Test / runMain opengpu.core.memory.EmitL2MshrRtl $d/rtl" \
  'Test / runMain opengpu.core.memory.QualifyL2MshrDefinitions' \
  'testOnly opengpu.core.memory.L2WaiterBlockSpec opengpu.core.memory.L2MshrTableSpec opengpu.core.memory.L2MshrInstanceSpec opengpu.core.memory.L2MergeResponseGuardSpec opengpu.core.memory.L2LateSharerSpec opengpu.core.memory.L2SimultaneousFillSharerSpec opengpu.core.memory.L2MissEngineSpec'
iverilog -g2012 -DSYNTHESIS -s l2_mshr_table_tb -o "$d/table.vvp" \
  timing/tests/l2_mshr_table_tb.sv "$d/rtl/"*.sv
vvp "$d/table.vvp"
```

FlashSim passed 16 cases across seven suites, including a one-bit
tail, repeated low ID bits, duplicate rejection, same-entry and independent
merges during retirement, stalled replies, fault delivery and reuse.
On both the monolithic and split RTL, Icarus checked both ends of every
range and verified 262 ordered responses. It widened the sensitivity of
constant selects in the original table's `always_*` processes.

For synthesis, set `CHIPAGENT_DIR` to the local checkout. The first two decoder
variants return exit code 2 because they miss the setup target.

```bash
export CHIPAGENT_OPENROAD_IMAGE=opengpgpu/yosys-physical:ebf2d34fabe1
py="$CHIPAGENT_DIR/.venv/bin/python"
"$py" -B scripts/qualify_ppa.py "$d/rtl" L2MshrTable --stage synthesis \
  --clock clock --period-ps 1000 --io-delay .25 --synthesis-engine yosys \
  --yosys-preserve-hierarchy --docker-cpus 1 --docker-memory-gib 5 \
  --coverage-memory-gib 6 --timeout 3600 --output "$d/mapped"
```

Remove the scratch directory when the comparison is complete.
