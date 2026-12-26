# Physical timing results and whole-host qualification

## Two-CU GSS7/GJP6 SRAM footprint and power model

The joint resource-bounds host has two CUs, eight warps per CU and 16 lanes.
The counts below come from traversing the complete emitted RTL hierarchy.
The pinned ASAP7 SRAM library (`9f5af093`) derives Liberty area from
LEF dimensions. The totals include replicas and unused rows. They exclude
logic, routing and placement margins. Mapped retention requires the ODB check.

| SRAM | Instances | LEF size (µm) | Capacity (KiB) | Area (mm²) |
|---|---:|---:|---:|---:|
| 256×32 | 872 | 9.612 × 43.20 | 872 | 0.36209 |
| 256×64 | 606 | 9.612 × 77.76 | 1,212 | 0.45294 |
| Total | 1,478 | | 2,084 | 0.81503 |

Packing eight warps per 256-row page reduces the vector register files from
528 to 128 wide macros (0.39464 to 0.09567 mm²). They hold 32 KiB of logical
registers in 256 KiB and account for 11.7% of the current SRAM area.
Packing alone saved 0.29897 mm² of macros (27.3% of the former 1.09407 mm²).
[Tessellation patch storage](#tessellation-patch-storage) subsequently
added 48 narrow macros to replace storage implemented in standard cells.
Each of four operand copies has two banks. A read uses the bank holding the
latest value and a concurrent write goes to the other bank. Only launched
reads select SRAMs. A 16-bit v0 shadow per warp supplies the predicate.
The shared shader payload store uses 512 narrow macros (0.21260 mm²).

The [experimental 256×64 1R1W register file](../sram/vrf_1r1w/README.md)
targets one macro per pair of 1RW banks. The single-clock GDS including
four banks, data registers, capture, address and pulse logic measures
36.450 × 39.420 µm (1,436.859 µm²). Relative to the 1,494.858 µm² LEF
area of the pair this saves 3.88%, or 0.00371 mm² across 64 instances.
The comparison excludes external routing, halos and changes to the
manager. Two isolated placements passed signal routing and power-grid
connectivity in OpenROAD. The [single-CU floorplan](../sram/vrf_1r1w/README.md#manager-placement-and-supply-access)
checks the native manager separately. The host implementation and
results here use the paired banks.

On the previous design, the [loaded input fixture](../sram/vrf_1r1w/README.md#clock-slew-and-the-complementary-write-bus)
exposed late write data at SS with 48 ps clock ramps. Moving one fin
from the complement PMOS to the NMOS reduced the worst low from
152.2 to 94.0 mV against a 126 mV limit. The footprint stayed fixed.
With 32 ps setup and 16 ps hold both end columns passed at TT, SS and
FF for 6, 12, 24 and 48 ps ramps. At SS with 60 ps ramps, 16 ps hold
failed and 32 ps passed. The fixture uses ideal, correlated inputs.

The [retuned 1R1W wordlines](../sram/vrf_1r1w/README.md#wordline-timing-and-read-margin)
open from tap 46. Each of four write pulse gates uses a 24-fin LVT
output stage. With uniform columns, 5.793 pF of lumped metal and
a 6 ps clock ramp at FF, the three previously failing pulses pass
at a 0.25 ps maximum step. The first read opens at 190.62 ps
against a 190 ps lower limit. At 0.125 ps the first write closes
at 650.21 ps against a 650 ps lower limit. That run covers a single
write. These margins do not establish a clock rating.

The SS column model uses distributed RC trunks for one bit and
estimated loads for the other 63. With 48 ps ramps, the retuned
wordlines exposed a weak read of row 255 in column 0. Increasing
the precharge and sense PMOS from six and nine fins to eight and
twelve raises the +550 ps sample from 458.4 to 512.1 mV against
a 504 mV minimum. The worst discharged bitline reaches 123.9 mV
against a 126 mV maximum. Both end columns passed 863 checks each
at a 2 ps maximum step. The last write to release in column 63
closes at 814.01 ps against an 815 ps limit.

At TT, 0.7 V and 25 °C, [uniform data](../sram/vrf_1r1w/README.md#switching-with-lumped-metal-capacitance)
and lumped metal give 0.645 pJ per cycle on average over 14 cycles
and 1.147 pJ in the busiest concurrent access. The 0.69% increase
in mean energy compares two 1R1W designs. This model omits wire
resistance, coupling and external pin drivers.

With CLK low, [uniform standby estimates](../sram/vrf_1r1w/README.md#standby-with-identical-columns)
per macro are 1.059–1.084 µW at TT, 6.498–6.719 µW at SS
(0.63 V, 100 °C) and 1.600–1.625 µW at FF (0.77 V, 0 °C).
The TT increase over the previous 1R1W design is 1.17 µW across
64 macros. Comparing the 1R1W design with the incumbent pair still
requires matched power models and workloads.

At 0.7 V and 25 °C, the OpenROAD diagnostic holds address and data quiet,
leaves outputs unloaded and clocks both macros. At 1 GHz each reports
4.291 mW deselected, 4.291 mW reading and 0.320 mW writing. At 500 MHz
all three results halve. Both Liberty clock tables distinguish only the write
state and declare zero leakage. These values cannot establish workload
power, leakage or the benefit of disabling unselected reads.

### Vector register manager mapping

One CU's `VectorRegisterManager` was extracted from each two-CU host.
All mappings used hierarchy-preserving Yosys and OpenROAD synthesis STA at ASAP7
TC/SLVT with a 1,000 ps clock and 250 ps I/O delays. OpenDB macro counts
and constraint coverage passed. The area includes macros and standard cells.

| Mapping | 256×64 | Area (µm²) | Core setup (ps) | I/O setup (ps) |
|---|---:|---:|---:|---:|
| Per warp (`20ac00131`) | 264 | 202,300.93 | +429.915 | +206.950 |
| Packed | 64 | 50,695.05 | +208.037 | +203.215 |
| Packed with experimental early grant | 64 | 50,640.42 | +307.907 | +254.720 |

Packing saves 74.9% of the original area with less core setup margin.
On the same 64 paired banks the [early grant](../sram/vrf_1r1w/README.md#early-read-grant)
cuts another 54.63 µm² and adds 99.87 ps of core setup margin. Both
critical paths start at cancellation inputs. The core path ends at a
bank and the I/O path at request ready. The production grant remains
unchanged. These block results exclude placement and routing and leave
whole-host timing open.

In an [experimental 1R1W substitution](../sram/vrf_1r1w/README.md#register-manager-comparison),
the same manager with 32 native macros links at 47,489.96 µm², a further
6.32% reduction including the removed bank selection logic. Both storage
models passed 824 manager cycles in FlashSim. This comparison has no
characterized 1R1W timing or power model. The paired macro LEF also
exposes five unconnected `sdel` inputs absent from its RTL and Liberty.

The native manager fits a 166.32 × 349.92 µm block boundary with
83.19% core occupancy. All 768 M5 macro supply stripes have full-width
connections to M6. Placement and grid connectivity passed. OpenROAD
routed 14,789 nets with 4,704 SRAM signal pins and zero final router
violations. The clock has 2,530 terminals without a clock tree.
Timing, IR drop and physical signoff remain open. A comparison after
routing needs a qualified paired layout. Its LEF marks VSS as a power
pin while Liberty declares it as ground.

The [routed read outputs](../sram/vrf_1r1w/README.md#routed-output-loads)
show why a uniform 2 fF load can miss a slow read. At TT, 585 of the
2,048 loads exceed 2 fF with automatic placement. Placing each receiving
gate beside its macro cuts the maximum from 13.536 to 0.871 fF. At SS the
same heavily loaded bit reaches the gate at +655.5 ps instead of +831.3 ps.
The manager's total wire capacitance falls only 0.17% under a quiet-neighbor
assumption. The placement also increases the number of [read enables](../sram/vrf_1r1w/README.md#read-enables-and-standard-cell-limits)
above the 320 ps transition limit at SS from 48 to 70.

Adding 487 buffers and resizing 59 cells raises total cell area by
0.13% within the same boundary. The worst SS enable transition falls
to 142.3 ps. At SS, TT and FF the modeled standard-cell pins meet
slew and capacitance limits. Yosys proved equivalent logic at the block,
flip-flop and macro pins. OpenROAD routed all 15,276 nets without final
router violations. The maximum TT DOUT load is 0.877 fF. DOUT wire
capacitance falls 87.7% from automatic placement while the whole
manager's wire sum rises 0.39%. OpenRCX reported loops on 12 DIN
nets. A second layout with 1,020 buffers avoids those warnings at a
3.02% increase in the wire sum. Both omit macro input capacitances,
SRAM timing arcs and a clock tree. Power savings remain unverified.

With [estimated input loads](../sram/vrf_1r1w/README.md#input-load-estimates)
the 32 clock inputs alone total 3.10 pF at TT with 12 ps ramps. The
buffered layout still passes standard-cell slew and capacitance checks
at all three corners. At SS the slowest write enable transitions in
122.1 ps at the buffer output and 342.6 ps at the SRAM pin. Of 2,624
nonclock inputs, 1,748 exceed the slower load sample's 38.4 ps slew.
Applying rounded SS group maxima together failed 57 of 2,296 input-stage
voltage checks, 56 in address predecode and one in the request gate.

[Local input drivers](../sram/vrf_1r1w/README.md#input-drivers-and-capture)
cut the worst SS write-enable transition to 29.5 ps. At fixed input
midpoints the rounded slews passed all 2,296 checks at each corner.
All 18,007 nets routed without final router violations. Cell area rose 0.45% and TT
standard-cell power rose 7.4–10.1% at two uniform switching rates.
All 32 read enables still have a latest arrival past 1 ns at every
corner. The SS maximum grew from 1,813 to 1,912 ps. The latter depends
on a writeback destination with no effect on settled read enables.
The writeback valid path still reaches 1,728 ps and the internal
request warp register path reaches 1,573 ps. These are
unconstrained arrival estimates. The load-only Liberty view supplies
no setup, hold, clock-to-output or power data.

The [four-quadrant control tree](../sram/vrf_1r1w/README.md#control-tree-placement)
reduces the latest RE arrival from 1,912 to 1,258 ps at SS and from
1,563 to 985 ps at TT. The SS critical path starts at the request warp
register. All 32 RE pins remain late there. At TT the remaining 15 ps
excludes setup and clock uncertainty. The manager occupies 47,767 µm²
of cells including macros, up 4 µm² from the individual-driver layout.
Standard-cell power changes by less than 0.5% at the same two activity
settings. All 18,004 nets routed without final router violations.
Applying the latest RE pin's separate rise and fall times to the
[input-stage circuit](../sram/vrf_1r1w/README.md#input-stage-stress-tests)
passed 2,296 voltage checks at each of TT and FF. At SS four RE
captures and two request-gate checks failed. The stress test uses
independent arrival maxima and leaves the other pin timings fixed.
Restoring RE to 62 ps before the sampling edge cleared all six failures.

With [parallel hazard decoding and a new placement](../sram/vrf_1r1w/README.md#early-read-grant)
the latest RE arrives at 897 ps at SS, 657 ps at TT and 558 ps at FF.
The 17,781 routed nets have zero final router violations. All 2,624
nonclock macro inputs arrive before 1 ns at all three corners. Replaying
the latest RE pin with the new group slews passes all 2,296 input-stage
voltage checks per corner, including the six prior SS failures.
At SS the worst setup slack on constrained logic is +11.7 ps at
request ready. There are no SRAM timing arcs or clock tree.
The manager occupies 47,749 µm² of cells. Wire length increases by 13.9%.
Estimated TT standard-cell power rises by 2.6–3.6% at the two activity settings.
The estimate excludes the macros. The two-CU host still uses paired
1RW banks and the original scoreboard.

At SS with an assumed 18 ps receiver slew the tightest
[setup requirement after the receiver input](../sram/vrf_1r1w/README.md#timing-from-the-receiver-to-the-issue-register)
places its midpoint by +873.6 ps on port 1, slice 7, bit 63.
That bit and the largest output load on port 0, slice 5, bit 62
each passed 901 column checks. Their receivers reached 20% or 80%
at +656.3 and +658.2 ps at the latest. These column samples use a
reference 6 ps before the clock midpoint.

[Replaying measured receiver transitions](../sram/vrf_1r1w/README.md#sampled-read-paths-to-the-issue-register)
at SS, TT and FF checks the two paths to their issue registers. At
1 ns the 48 transitions have minimum setup slack of +232.9 ps at SS
on port 1 and minimum hold slack of +571.0 ps at FF on port 0.
The largest DOUT load has 65.0 ps more setup margin at SS than the
other sampled bit. This covers two of 2,048 outputs with an ideal
clock. The SS request-ready path still has only +11.7 ps of setup
slack. The complete manager with SRAM timing arcs remains unqualified.

To repeat, point `DUT` at a joint resource-bounds model, `R` at a fresh
scratch directory under `.artifacts/` and `CHIPAGENT_DIR` at ChipAgent.
For the historical model substitute `VectorRegisterBank.sv` for the two
packed-only files and set the expected count to 264.

```sh
export CHIPAGENT_OPENROAD_IMAGE=opengpgpu/yosys-physical:ebf2d34fabe1
mkdir -p "$R/manager"
cp "$DUT/rtl"/VectorRegister{Manager,Scoreboard,File}.sv "$R/manager/"
cp "$DUT/rtl"/{VectorOperandStore,L2SramArray_32}.sv "$R/manager/"
"$CHIPAGENT_DIR/.venv/bin/python" -B scripts/qualify_ppa.py "$R/manager" VectorRegisterManager \
  --clock clock --io-delay .25 --period-ps 1000 --synthesis-engine yosys --yosys-preserve-hierarchy \
  --expected-sram-macro srambank_64x4x64_6t122=64 --output "$R/mapped"
```

In the packed block the latest SRAM address arrived at 742.552 ps,
leaving 257.448 ps to the active edge. The existing bank required
49.411 ps of setup there. The worst path launched from a bank used
125.176 ps for clock to output, arrived at 177.758 ps and had 817.320 ps
of slack. These values set a reference for the [1R1W experiment](../sram/vrf_1r1w/README.md).
Changing the banks would also change the surrounding muxes and pin loads.

To inspect these paths, replay the packed block's synthesis STA command
with a scratch copy of `flow/synthesis_sta.tcl` and append the following
after the Liberty, database and constraint reads.

```tcl
set m [get_cells -hierarchical -filter {ref_name == srambank_64x4x64_6t122} *]
report_checks -path_delay max -to [get_pins -of_objects $m -filter {name =~ ADDRESS*}] -digits 3
report_checks -path_delay max -from $m -fields {slew capacitance} -digits 3
```

The selectors retain their state on warm reset just like the data. A
four-state simulator must give them concrete cold values. An X in a never
written row could otherwise propagate to another warp's first write. Check
all-zero, all-one and random cold states on the packed model with Icarus.

```sh
for seed in '-DRANDOM=0' '-DRANDOM=-1' '-DRANDOM=$random'; do
  iverilog -g2012 -DRANDOMIZE_REG_INIT -DRANDOMIZE_DELAY=0 "$seed" \
    -s vector_operand_store_tb -o "$R/cold.vvp" timing/tests/vector_operand_store_tb.sv \
    "$R/manager"/{VectorOperandStore,L2SramArray_32}.sv "$DUT/rtl/NativeFourEngineSramModels.sv"
  vvp "$R/cold.vvp"
done
```

### Tessellation patch storage

The isoline, triangle and quad clients each have two 2,048 × 32 planes.
A clear writes one word in each active plane per cycle. A regular access
uses one plane and cannot overlap a clear. Eight 256 × 32 single-port
banks per plane therefore keep the full capacity and the existing reply
latency. Six tessellation levels remain in registers. The physical host
adds 48 macros (0.01993 mm²) and removes six memories mapped to logic.

One `TessellationPatchStore` from each host was synthesized with the same
ASAP7 TC/SLVT libraries, 1,000 ps clock and 250 ps port delays. Both
OpenDB links passed macro and constraint checks. Area includes the control
logic, all storage and bank selection.

| Mapping | 256×32 banks | OpenDB area (µm²) | Core setup (ps) | I/O setup (ps) |
|---|---:|---:|---:|---:|
| Logic (`03cf4ee4b`) | 0 | 87,928.97 | +127.279 | +481.918 |
| Banked 1RW | 16 | 7,075.60 | +187.873 | +481.855 |

Yosys sequential cell area fell from 38,314.49 to 89.23 µm². Total linked
area fell 91.95% per store. Three isolated copies would save 0.24256 mm².
Whole-host savings and timing require a new mapping. These numbers exclude
placement, routing and hold checks.

Run the following in each clean checkout with the [local tool paths](LOCAL_QUALIFICATION_ENVIRONMENT.md)
and a fresh scratch directory. Select the exact bank wrapper from the
emission since its numeric suffix depends on the other memories.

```bash
export CHIPAGENT_OPENROAD_IMAGE=opengpgpu/yosys-physical:ebf2d34fabe1
PY="$CHIPAGENT_DIR/.venv/bin/python"
mkdir -p "$PWD/.artifacts"
R=$(mktemp -d "$PWD/.artifacts/patch-store.XXXXXXXX")
"$PY" -B scripts/qualify_joint_host_ppa.py --emit "$R/host" --firtool "$FIRTOOL" --check-inputs
rtl="$R/host/rtl"
mkdir "$R/block"
cp "$rtl/TessellationPatchStore.sv" "$R/block/"
banks=()
if grep -q 'mem_2048x32' "$rtl/TessellationPatchStore.sv"; then
  cp "$rtl/mem_2048x32.sv" "$R/block/"
else
  bank=$(grep -Eo '^[[:space:]]+L2SramArray(_[0-9]+)?[[:space:]]+' "$rtl/TileAttachmentSram.sv" | awk '{print $1}' | sort -u)
  cp "$rtl/TileAttachmentSram.sv" "$rtl/$bank.sv" "$R/block/"
  banks=(--expected-sram-macro srambank_64x4x32_6t122=16)
fi
"$PY" -B scripts/qualify_ppa.py "$R/block" TessellationPatchStore --stage synthesis \
  --synthesis-engine yosys --yosys-preserve-hierarchy --clock clock --io-delay .25 \
  --period-ps 1000 --docker-cpus 1 --docker-memory-gib 5 --coverage-memory-gib 4 \
  --timeout 3600 "${banks[@]}" --output "$R/mapped"
```

On the banked revision run the store and ownership checks with FlashSim.
They cover both memory implementations, stalls, boundary words, level
accesses, invalid selectors and reinitialization after a layout change.
The two-CU test runs TCS writes and TES reads through the physical isoline
banks, including cancellation while a read result is stalled.

```sh
sbt -batch -Dopengpu.simBackend=flashsim -Dopengpu.flashsimPython=python3.13 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.tessellation.Tessellation*PatchStoreSpec opengpu.graphics.tessellation.Tessellation*PatchContext*Spec opengpu.graphics.tessellation.TessellationControlWarpSchedulerSpec opengpu.system.TessellationDynamicPatchElaborationSpec opengpu.system.TessellationDynamicPatchSystemSpec'
python3 -B -m pytest -q -p no:cacheprovider scripts/test_qualify_joint_host_ppa.py scripts/test_report_ppa_sram_inventory.py
```

### Shared L2 response directory

The dual-CU host has 16,466 requester IDs. Each L2 bank can issue four load
miss IDs, eight store IDs, one blocking ID and two uncached read IDs. A bank
retains its local ID until the corresponding response reaches that bank.
Both the request queue and the response queue hold transactions that already
own a route. Four banks therefore need at most 60 routes. The directory
continues to allocate the lowest free ID and checks the full incoming ID
before indexing a row. The slice retains the original requester ID.

| State | Before | Compact |
|---|---:|---:|
| Bank number | 16,466 × 2 | 60 × 2 |
| Local ID | 16,466 × 15 | 60 × 4 |
| Live bitmap | 16,466 | 60 |
| Total bits | 296,388 | 420 |

The two tables use asynchronous reads and map to logic. They do not
contribute to the 1,478 physical SRAM macros above. With the two table
modules alone, Yosys reported 279,922 and 360 enabled register bits
respectively after memory mapping and full optimization. The 2:1 read muxes
select 279,905 and 354 bits respectively. These counts exclude the
bitmap, arbitration and the rest of the cache. They establish neither
standard-cell area nor timing.

The 89 focused L2 and AXI tests passed. They cover held requests,
reordered responses across four banks, reuse of the lowest free ID,
both uncached reads with all eight store slots occupied and rejection of
a high response ID whose low bits match a live route.

Use the joint resource-bounds RTL at `80408fad5` for `BEFORE` and the
updated RTL for `AFTER`. Set `PINNED_YOSYS_IMAGE` to the hierarchy image.
Run the table comparison in Bash with absolute paths to both RTL directories.

```sh
for table in "$BEFORE"/lower{Owner_16466x2,OriginalId_16466x15}.sv \
             "$AFTER"/lower{Owner_60x2,OriginalId_60x4}.sv; do
  name=$(basename "$table" .sv)
  docker run --rm --pull=never --network none --cpus 1 --memory 3g --memory-swap 3g \
    -v "$table:/table.sv:ro" --entrypoint /OpenROAD-flow-scripts/tools/install/yosys/bin/yosys \
    "$PINNED_YOSYS_IMAGE" -p "read_verilog -sv /table.sv; hierarchy -check -top $name; \
      synth -noabc -run :fine; memory_map; opt -full; check -assert; stat -width"
done
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simJobs=3 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.core.memory.SharedL2CacheSpec opengpu.core.memory.L2*Spec opengpu.system.ComputeMemoryAxiMasterSpec'
```

### AXI write acknowledgements

The AXI master takes its write ID count from the attached L2 directory.
The two-CU host uses two 60-bit maps for pending and completed writes,
down from two 16,466-bit maps. This removes 32,812 bits of register
state. The bridge checks the full ID at admission and on B responses
before using a six-bit index. Port IDs remain 15 bits wide. Read tags,
request credits and the default standalone write ID range are unchanged.

All 62 AXI master and shared L2 tests passed. The master issued all 60
write IDs before any acknowledgements, retired them in reverse order
and reused ID 59. The negative tests rejected write ID 60 and BID 16,443
while ID 59 was live. The two B IDs share the same low six bits.

The complete master includes two request queues, a response arbiter
and a response queue. Both emissions used identical child definitions
and the same master and host interfaces. At ASAP7 TC/SLVT
with a 1,000 ps clock and 250 ps I/O delays, the revised master mapped
to 5,032.287 µm², including 1,905.898 µm² of sequential cells. Setup
slack was +356.210 ps for the core group and +251.047 ps for virtual
I/O. Mapping and constraint coverage passed. The original master timed
out in ABC under the same 2,700 s limit. The register count alone gives
no measured area reduction. Whole-host area and timing remain open.

Use the joint resource-bounds RTL at `0c6f4882b` for `BEFORE` and the
revised emission for `AFTER`. Set `CHIPAGENT_DIR` to the matching
checkout. Run in Bash from the repository root.

```bash
sbt -batch -Dopengpu.productQualification=0 -Dopengpu.simJobs=2 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.system.ComputeMemoryAxiMasterSpec opengpu.core.memory.SharedL2CacheSpec'
export CHIPAGENT_OPENROAD_IMAGE=opengpgpu/yosys-physical:ebf2d34fabe1
mkdir -p .artifacts
for rtl in "$AFTER" "$BEFORE"; do
  d=$(mktemp -d "$PWD/.artifacts/axi.XXXXXXXX")
  mkdir "$d/rtl"
  cp "$rtl"/{ComputeMemoryAxiMaster,Queue2_ComputeMemoryRequest_82,Queue2_ComputeMemoryResponse_19}.sv \
     "$rtl"/{RRArbiter2_ComputeMemoryResponse_35,ram_2x626,ram_2x528}.sv "$d/rtl/"
  "$CHIPAGENT_DIR/.venv/bin/python" -B scripts/qualify_ppa.py "$d/rtl" ComputeMemoryAxiMaster \
    --clock clock --period-ps 1000 --io-delay .25 --synthesis-engine yosys --yosys-preserve-hierarchy \
    --docker-cpus 1 --docker-memory-gib 4 --coverage-memory-gib 3 --timeout 2700 --output "$d/mapped"
done
```

### Texture image and sampler binding

A checked miss retires the old image key before replacing the first mip
level. A completed reply exposes only the slots in its level mask. The
composed unit holds the child replies in its output registers until the
consumer accepts them. For either absolute or relative level selection,
these two modules together declare 19,542 register bits in emitted RTL,
down from 38,994. The count excludes children and precedes mapping.

The address unit uses a rounded-up reciprocal for each four-bit block
dimension and derives the remainder from the quotient. Four guard bits
bound the quotient error below 1/16 before truncation. For all nonzero
four-bit divisors this is smaller than the distance to the next integer.
Coordinate checks still compare all 32 bits. The buffer byte address
keeps the full index product.

The absolute-level `TextureImageSamplerBindingUnit` mapped at ASAP7
TC/SLVT with a 1,000 ps period and 250 ps I/O delays. Each run passed
the separate constraint coverage check and failed setup. The last core
path runs from the captured 4×4 flag to the row byte count. These are
synthesis results for one component. They exclude placement, routing
and integration with the rest of the host.

| RTL | Area (µm²) | Sequential (µm²) | Core slack (ps) | I/O slack (ps) |
|---|---:|---:|---:|---:|
| Original | 29,745.56 | 13,440.72 | −6,350.25 | +444.17 |
| Shared mip storage and replies | 19,279.99 | 7,768.52 | −6,334.85 | +431.08 |
| With reciprocal division | 19,085.92 | 7,768.52 | −309.44 | +429.56 |

Run the following in each clean revision with ChipAgent `638d8e9`. Use
the commits that add the two binding emitters, share the mip storage
and replace division, in that order. A setup failure skips automatic
coverage, so check the saved inputs independently.

```bash
export CHIPAGENT_OPENROAD_IMAGE=opengpgpu/yosys-physical:ebf2d34fabe1
mkdir -p .artifacts
d=$(mktemp -d "$PWD/.artifacts/binding.XXXXXXXX")
py="$CHIPAGENT_DIR/.venv/bin/python"
sbt -batch "runMain opengpu.elaboration.EmitPpaRtl mobile-texture-binding $d/rtl" \
  "runMain opengpu.elaboration.EmitPpaRtl mobile-texture-binding-relative $d/relative"
"$py" -B scripts/qualify_ppa.py "$d/rtl" TextureImageSamplerBindingUnit \
  --clock clock --period-ps 1000 --io-delay .25 --synthesis-engine yosys \
  --yosys-preserve-hierarchy --docker-cpus 1 --docker-memory-gib 4 \
  --coverage-memory-gib 3 --timeout 3000 --output "$d/mapped" || test "$?" = 2
PYTHONPATH=scripts "$py" -B - "$d/mapped" <<'PY'
import json, sys
from pathlib import Path
from qualify_ppa import synthesis_constraint_proof
p = Path(sys.argv[1])
result = json.loads((p / 'result.json').read_text())
check = synthesis_constraint_proof(result, p, 300, 3, {}, {})
assert check['passed'] and check['inputs_unchanged']
PY
```

FlashSim passed 21 address, 15 image binding and 15 sampler binding
tests, including a separate relative-level check. Set `FLASHSIM_DIR`
to a checkout with CIRCT arithmetic right shift sign fill. This run
used local FlashSim revision `2a8f329`. An unsigned shift decodes
signed byte 0xd0 as 208 instead of −48 and fails both binding and
swizzle checks on the original and revised GPU.

```bash
sbt -batch -Dopengpu.simBackend=flashsim -Dopengpu.flashsimPython=python3.13 \
  -Dopengpu.simJobs=2 -Dopengpu.productQualification=0 \
  'set Test / parallelExecution := false' \
  'testOnly opengpu.graphics.TextureImageAddressUnitSpec opengpu.graphics.TextureImageBindingUnitSpec opengpu.graphics.TextureImageSamplerBindingUnitSpec'
```

### Clipped triangle fan coverage

The pipelined raster stage starts coverage when a 2×2 quad enters
interpolation. One nine-stage pipeline evaluates one directed edge per
cycle. It retains signed 65-bit coordinate differences and combines
13-bit digits in a 132-bit carry-save reduction. The first spoke and
two more edges per triangle take five issue cycles for a two-triangle
fan and fifteen for a full seven-triangle fan. A reserved result slot per
outstanding quad keeps masks in order across stalls and cancellation.

FlashSim checked 5,520 lane masks against independent integer equations
and exercised a full eight-entry queue, wraparound and sparse fans.
Reset during a held result flushed all eight reservations, including
unfinished edges. The next group of requests used fresh masks.
In the raster stage, ten quads on an 8×8 frame took 1,007 cycles both
with coverage enabled and with coverage bypassed, including the same
output stalls and drain. This comparison covers one workload. A producer
faster than the edge pipeline can still stall.

The eight-context `ClipFanCoverage` block passed mapping and constraint
coverage at 1 ns with ASAP7 TC/SLVT, 25% I/O delays and no SRAM. The
hierarchical mapping uses 8,005.85 µm² including both queues.

| Period (ps) | Core setup slack (ps) | I/O setup slack (ps) |
|---:|---:|---:|
| 1,000 | +365.059 | +596.193 |
| 634 | −0.941 | +321.693 |
| 635 | +0.059 | +322.443 |

The earlier fixture registered both sides of a parallel combinational
fan. The interfaces and cycle counts differ. The new block result
leaves setup through the full raster stage and the host to be measured.

#### Earlier parallel fan at `0a0dbf2a2`

The seven triangles in a clipped fan share eight spokes. Each of the
15 distinct edges used two signed 65 × 65 products at the first
sample and exact half-pixel increments across the quad. A constant bias
applies the top-left rule before the sign tests. Reversing a nonzero
edge complements the result. A zero-length edge rejects both directions.
This reduces 198 products in the original canonical coverage logic to
30 without adding a cycle or reducing coordinate precision. On the
original implementation at `5d6956345`, even an isolated mapping of
`Fp32PrimitiveRasterStage` exhausted 14 GiB.

FlashSim checked 5,520 lane masks against independent integer edge
equations, including signed 64-bit limits, winding, edge ties, repeated
points and partial fans. The raster stage also passed the four-sample
internal-edge test. The registered timing fixture uses the joint resource
profile with 1,231 input and 16 output bits. It contains no SRAM.

| Mapping at `0a0dbf2a2` | Linked area (µm²) | Core setup at 1 ns (ps) | I/O setup at 1 ns (ps) | Failing / passing period (ps) |
|---|---:|---:|---:|---:|
| Hierarchy preserved | 71,863.11 | −3,574.358 | +716.920 | 4,574 / 4,575 |
| Three partitions | 71,759.25 | −3,572.198 | +716.920 | 4,572 / 4,573 |

Both runs used the same ASAP7 TC/SLVT libraries and identical initial
constraints. Each period trial kept its own linked database and scaled
the I/O delays to 25% of the clock. The split mapping passed at 4,573 ps
with +0.802 ps core and +3,396.670 ps I/O slack. The edge cell mixes
differ. These block measurements leave whole-host setup, placement,
routing and product throughput open.

#### Reproducing the fan checks

Use the [local toolchain](LOCAL_QUALIFICATION_ENVIRONMENT.md) and a clean
checkout with the pipelined RTL of `3c1a9e0bd` and its reset tests,
or `0a0dbf2a2` for the earlier design. Run these tests and emit the
corresponding design in each checkout.

```bash
mkdir -p .artifacts
R=$(mktemp -d "$PWD/.artifacts/clip.XXXXXXXX")
py="$CHIPAGENT_DIR/.venv/bin/python"
sbt -batch -J-Xmx8g -Dopengpu.simBackend=flashsim -Dopengpu.flashsimPython=python3.13 \
  -Dopengpu.simJobs=4 -Dopengpu.flashsimShards=16 -Dopengpu.simCache=off \
  'testOnly opengpu.graphics.ClipFanCoverageSpec' \
  'testOnly opengpu.graphics.Fp32PrimitiveRasterStageSpec -- -z "internal edge of a clipped fan"' \
  "Test / runMain opengpu.graphics.EmitClipFanCoverage $R/rtl"
```

For the pipelined unit run

```bash
"$py" -B scripts/qualify_ppa.py "$R/rtl" ClipFanCoverage \
  --stage synthesis --synthesis-engine yosys --yosys-preserve-hierarchy --clock clock \
  --io-delay .25 --period-ps 1000 --docker-cpus 1 --docker-memory-gib 4 \
  --coverage-memory-gib 4 --timeout 3600 --output "$R/mapping"
```

For the earlier parallel unit run the following instead. Its first
synthesis misses 1 ns setup and returns 2. Check the mapping result
before using the canonical checkpoint.

```bash
"$py" -B scripts/qualify_ppa.py "$R/rtl" ClipFanCoverageTiming \
  --stage synthesis --synthesis-engine yosys --yosys-preserve-hierarchy --clock clock \
  --io-delay .25 --period-ps 1000 --docker-cpus 1 --docker-memory-gib 5 \
  --coverage-memory-gib 4 --timeout 3600 --output "$R/mapping" || test "$?" = 2
inputs=("$R/mapping" "$R/rtl" --source-worktree "$PWD" --chipagent-dir "$CHIPAGENT_DIR")
"$py" -B scripts/map_yosys_partitions.py "${inputs[@]}" --output "$R/parts" \
  --jobs 2 --memory-gib 4 --timeout 1800
"$py" -B scripts/link_yosys_partitions.py "${inputs[@]}" --mapping "$R/parts" \
  --output "$R/linked" --cpus 2 --memory-gib 5 --timeout 1200 --search-limit-ps 5000
cmp "$R/mapping/flow/orfs-work/results/base/1_synth.sdc" "$R/linked/results/base/1_synth.sdc"
```

For either unit, check the adjacent periods of the unsplit run with
its original OpenDB and the same period measurement routine.

```bash
PYTHONPATH="scripts:$CHIPAGENT_DIR" "$py" -B - "$R/mapping" <<'PY'
import json, sys
from pathlib import Path
import recheck_joint_host_period as replay
from link_yosys_partitions import checked_area
run = Path(sys.argv[1])
manifest = json.loads((run / 'manifest.json').read_text())
top = manifest['inputs']['module_name']
image = manifest['tool_image_id']
periods, memory = {'ClipFanCoverage': ((1000, 634, 635), 4),
                   'ClipFanCoverageTiming': ((4574, 4575), 5)}[top]
work = run / 'flow/orfs-work'
odb = work / 'results/base/1_synth.odb'
sdc = odb.with_suffix('.sdc').read_text()
sta = (run / 'flow/synthesis_sta.tcl').read_text()
sta += '\nputs "OPENGPU_DESIGN_AREA_UM2 [expr {[rsz::design_area] * 1.0e12}]"\n'
for ps in periods:
    trial = replay.period_sdc(sdc, 1000, ps, top=top, clock='clock')
    report = replay.measure(odb, work / 'designs/asap7' / top, image, sta, trial, ps,
                            1200, memory, top=top, clock='clock', macros={})
    print(ps, checked_area(report, {}), replay.ppa.synthesis_setup_gate(report))
PY
```

### Whole-host checks

The packed 1RW host passed the distinct-block [public five-stage draw](MOBILE_GPU_RESOURCE_LIMITS.md#public-five-stage-resource-draws)
in 520,196 service cycles, matching the original count. The compact
L2 directory at `e7ce07acb` preserved the result and cycle count. With two CUs,
60 uniform blocks and 80 textures, all 256 samples across four 4×4
multisampled attachments matched. The guard and context cleanup checks
passed. This is a functional check and establishes no clock frequency.

```sh
python3 -B scripts/qualify_compute_checked_gather.py --dut "$DUT" --resource-bounds \
  --timeout 14400 --public-gles32-joint-capacity-draw
```

For a fresh two-CU mapping, start from a clean checkout with the pinned
SRAM submodule. Use the [local toolchain](LOCAL_QUALIFICATION_ENVIRONMENT.md)
and three unused paths under `.artifacts/`. The preflight and synthesis
each emit the assertion-enabled resource host with sbt and firtool.
Neither requires a simulation build. The gate checks the physical
file list, pinned simulation models, SRAM hierarchy and top-level
delay ports. It rejects a changed checkout, tool or RTL tree.

The host at `e4454e63f` with the revised L2 table passed this input
check. It supplies 1,140 physical RTL files plus one behavioral SRAM
file. The source hierarchy still instantiates 824 narrow and 606 wide
macros. The delay interface still contains 463 input and 5,715 output
bits. These counts cover the source side of the mapping comparison.

```sh
export CHIPAGENT_DIR="$PWD/../chipagent"
FIRTOOL="$HOME/Library/Caches/org.chipsalliance.llvm-firtool/1.158.0/bin/firtool"
DUT="$PWD/.artifacts/joint-source"
PPA_RUN="$PWD/.artifacts/joint-mapping"
"$CHIPAGENT_DIR/.venv/bin/python" -B scripts/qualify_joint_host_ppa.py \
  --emit .artifacts/joint-preflight --firtool "$FIRTOOL" --check-inputs
docker run --rm --pull=never --network none \
  -v "$PWD/depends/asap7_sram_0p0/generated:/sram:ro" \
  -v "$PWD/scripts/probe_joint_sram_power.tcl:/probe.tcl:ro" \
  opengpgpu/yosys-physical:ebf2d34fabe1 openroad -exit -no_init -no_splash /probe.tcl
"$CHIPAGENT_DIR/.venv/bin/python" -B scripts/qualify_joint_host_ppa.py \
  --emit "$DUT" --firtool "$FIRTOOL" --period-ps 1000 --output "$PPA_RUN"
```

The older executor-backed check remains available with `--dut "$DUT"`
in place of the emission options. Only a finished mapping with checked
macro counts and linked timing can establish a synthesis budget.

### Two-CU joint host synthesis limit

At source `343873b17`, the 1,000 ps joint GSS7/GJP6 synthesis reached
Yosys technology mapping and exhausted the 26 GiB container limit after
11 h 2 min. Docker reported an out-of-memory kill. The run produced no
whole-host mapped area, setup slack or clock result. It used the packed
1RW implementation and the default six-CPU limit.

The original canonical checkpoint passed the source, tool, constraint
and hierarchy checks. The 1,138 emitted files include one simulation
file defining both SRAM models. The 1,137 reachable definitions include
four input-only assertion monitors with no hardware under synthesis.
The 204 library definitions include the two SRAM cells, instantiated
824 and 606 times respectively for 32 and 64 bits. The split check
retained the full `L2MshrTable` and the libraries. No specific block
has been established as the cause of the memory failure.

The standalone [L2 miss table fixture](L2_MSHR_ELABORATION.md) exercises
32,850 transaction IDs per entry. Its mapping reports
130,123.79 µm², +49.981 ps in the core group and +35.320 ps in the
output group with a 1,000 ps period and 25% I/O delays. These are
synthesis estimates for the newer hierarchy. The earlier whole-host
checkpoint predates this RTL.

After the synthesis command above, use the same clean source checkout
and ChipAgent revision and run the following from the updated tools
checkout. Set `SOURCE` to the original worktree and `SCRATCH` to an
unused directory under `.artifacts/`.

```sh
"$CHIPAGENT_DIR/.venv/bin/python" -B scripts/verify_yosys_checkpoint.py \
  "$PPA_RUN" "$DUT/rtl" --source-worktree "$SOURCE" --chipagent-dir "$CHIPAGENT_DIR" \
  --output "$SCRATCH/provenance.json"
python3 -B scripts/split_yosys_rtlil.py "$DUT/rtl" \
  "$PPA_RUN/flow/orfs-work/results/base/1_1_yosys_canonicalize.rtlil" \
  GpuHostSystemAxi "$SCRATCH/l2" --module L2MshrTable
```

### Mapping individual modules

`--all` reads the emitted hierarchy and indexes the canonical checkpoint
once. It creates one input per reachable hardware definition, including
the direct children and Liberty cells for that definition. The four
input-only assertion monitors remain in their parents' inputs. They have
no synthesized implementation. The shared inventory records the complete
source and file list, while the per-module inputs record the expected
direct instances and the children to treat as external during mapping.
The tool rechecks every slice, the checkpoint and the original files
before writing any manifests.

When Yosys removes a simulation-only instance, supply the original
directory with `check_yosys_partition.py --rtl "$DUT/rtl"`. The checker
requires the pinned source digest, an assertion guarded out of synthesis
and an empty canonical module with matching input ports. It reports
omissions separately. Without this input every child must be present.

With the revised L2 RTL from `e4454e63f`, the 1,000 ps canonical checkpoint
passed the source, clock, image, hierarchy and SRAM collateral checks.
The 1,140 reachable definitions produced 1,136 hardware partitions and
four monitors. The checkpoint includes 204 Liberty definitions. Its
expanded hierarchy contains 824 narrow and 606 wide SRAMs. The largest
partition input, `SharedL2Cache`, was about 79 MiB. This is an input-size
measurement. Full mapping, linkage and timing are still required.

The two arithmetic fixtures reproduced the original linked setup and
passed equivalence. The unused-output case removed 70 instances during
linking. Missing children, missing constraints and a changed arithmetic
constant were rejected.

On the joint host's packed `VectorOperandStore`, the unsplit two-level
baseline reported 12,296.15 µm² including 11,958.87 µm² of SRAM. It used
the 1,000 ps clock and 25% I/O delays. Mapping the store and its
`L2SramArray_32` child separately and linking both definitions reproduced
the +401.787 ps core and +600.544 ps virtual I/O setup slacks. OpenDB
retained all 16 wide 1RW macros across the two child instances. An
eight-macro expectation failed. This control checks structure, physical
macro counts and linked setup. It does not prove vector-store equivalence
or whole-host timing.

With `--check-batch`, the batch driver reproduced the unsplit OpenDB
and SDC files byte for byte on all three controls. Each control then
applied a deliberately short 100 ps period to the same database and
scaled both clocks and all external delays. The search measured failing
and passing periods of 155 and 156 ps on both arithmetic fixtures and
464 and 465 ps on the vector store. These are setup checks on isolated
fixtures with ideal clocks. They exclude placement, routing and hold.

Use a fresh scratch directory. The three controls run independently of
the full checkpoint in a clean tools checkout with the pinned SRAM submodule.

```sh
python3 -B scripts/split_yosys_rtlil.py "$DUT/rtl" \
  "$PPA_RUN/flow/orfs-work/results/base/1_1_yosys_canonicalize.rtlil" \
  GpuHostSystemAxi "$SCRATCH/slices" --all
py="$CHIPAGENT_DIR/.venv/bin/python"
export CHIPAGENT_OPENROAD_IMAGE=opengpgpu/yosys-physical:ebf2d34fabe1
"$py" -B scripts/test_split_yosys_integration.py --check-batch --output "$SCRATCH/arith"
"$py" -B scripts/test_split_yosys_integration.py --check-batch --output "$SCRATCH/dead" \
  --rtl timing/tests/partition_dead_output --expect-dead-logic
"$py" -B scripts/test_split_yosys_integration.py --check-batch --output "$SCRATCH/vrf" \
  --vrf-rtl "$DUT/rtl"
```

For a mapped module, set `MODULE` to the module name and `MAPPED` to
its Yosys Verilog file.

```sh
part="$SCRATCH/slices/$MODULE"
python3 -B scripts/check_yosys_partition.py "$part/partition.rtlil" \
  "$part/manifest.json" "$MAPPED" --rtl "$DUT/rtl" --output "$part/checked.json"
```

### Batch mapping and linked setup

For a checkpoint alone, the source emission command above used
`--docker-cpus 3 --docker-memory-gib 16 --timeout 1200`. The monolithic
run can time out after canonicalization and return a nonzero status.
The batch driver requires its own complete verification of the saved
RTLIL, successful first-stage log, hierarchy, libraries and source.

In the tools checkout, use Bash and keep the original clean `SOURCE`
checkout, `DUT` and `PPA_RUN` available. Each worker runs the pinned ORFS Yosys
recipe with separate CPU, memory and time limits. Direct child designs
are external during their parent's synthesis. Every hardware definition
must have one implementation in the assembled Verilog. The driver checks
port order, types and ranges, child instances, connected ports and the Yosys
check report. It rechecks every completed module on `--resume`. Use this
option only on an incomplete run with unchanged inputs. Reduce `--jobs`
when increasing the memory limit per worker. At `5d6956345` the
1,136-partition host exceeded 4 GiB in both `BankedShaderPayloadStore`
and `Fp32PrimitiveRasterStage`. The latter also reached the 9 GiB
limit during technology mapping. A full link remains unverified.

```bash
inputs=("$PPA_RUN" "$DUT/rtl" --source-worktree "$SOURCE" --chipagent-dir "$CHIPAGENT_DIR")
"$py" -B scripts/map_yosys_partitions.py "${inputs[@]}" --output "$SCRATCH/parts" \
  --jobs 5 --memory-gib 4 --timeout 14400
# Optional after a resource limit. Omit this command if assembly succeeded.
"$py" -B scripts/map_yosys_partitions.py "${inputs[@]}" --output "$SCRATCH/parts" \
  --resume --jobs 1 --memory-gib 26 --timeout 14400
# Run only after assembly succeeds.
"$py" -B scripts/link_yosys_partitions.py "${inputs[@]}" --mapping "$SCRATCH/parts" \
  --output "$SCRATCH/linked" --cpus 6 --memory-gib 26 --timeout 10800 --search-limit-ps 20000
```

OpenROAD links the assembled design with the original clock, SDC and
SRAM views. The area includes retained SRAM and standard cells after
unused logic removal. Every nonclock I/O bit needs a 25% delay. Both
setup groups must pass with full endpoint coverage and the exact number
of physical instances of each SRAM master. If setup fails, the optional
period search reloads the same database in a fresh process for each
trial. A passing result supplies a synthesis clock and a 60 Hz cycle
budget. Whole-host RTL equivalence, physical closure and rendered frame
rates remain separate checks.

#### Direct ABC mapping for selected definitions

Use `--abc-direct MODULE` to run ABC's `&nf` library mapping, buffering
and gate sizing without the initial `&dch` choice search or the five
resynthesis rounds. This changes the logic optimization strategy for
the named definition and all of its instances. Its children retain
their own settings. The worker mounts the short script read-only over
the speed script in its private container. It keeps the pinned image,
RTLIL, Yosys passes, libraries, slew and load constraints, and clock
target. The default command always uses the original ORFS script.

After an interrupted run, select only previously unfinished definitions
for a change of strategy. The driver checks the script text in each
completed partition's receipt and rejects a changed recipe. Repeat
the selection for assembly, area reporting and linking. A subtree
report validates the selected definitions within that subtree.

```bash
direct=(--abc-direct SharedL2Slice --abc-direct SharedL2Slice_1
        --abc-direct SharedL2Slice_2 --abc-direct SharedL2Slice_3)
"$py" -B scripts/map_yosys_partitions.py "${inputs[@]}" "${direct[@]}" \
  --output "$SCRATCH/parts" --resume --jobs 2 --memory-gib 6 --timeout 14400
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" "${direct[@]}" \
  --mapping "$SCRATCH/parts" --jobs 1
"$py" -B scripts/link_yosys_partitions.py "${inputs[@]}" "${direct[@]}" \
  --mapping "$SCRATCH/parts" --output "$SCRATCH/direct-link" \
  --cpus 6 --memory-gib 26 --timeout 10800 --search-limit-ps 20000
```

The two-module `timing/tests/partition_probe` control used
`--abc-direct Leaf` with the standard top-level recipe. Its pre-link
and linked areas both round to 27.03132 µm². At 1,000 ps the core and
I/O setup slacks were +625.893 and +716.920 ps. Omitting the selection
on either the inventory or the link failed. This control checks the
mixed mapping flow. The area and timing of a different strategy need
their own measurements.

To repeat this control with a fresh scratch directory, generate the
checkpoint from the same clean checkout used for verification.

```bash
fixture="$SOURCE/timing/tests/partition_probe"
(cd "$SOURCE" && "$py" -B scripts/qualify_ppa.py "$fixture" HierarchyProbe \
  --synthesis-engine yosys --yosys-preserve-hierarchy --clock clock \
  --period-ps 1000 --io-delay .25 --timeout 180 --docker-cpus 1 \
  --docker-memory-gib 3 --coverage-memory-gib 2 --output "$SCRATCH/base")
probe=("$SCRATCH/base" "$fixture" --source-worktree "$SOURCE" --chipagent-dir "$CHIPAGENT_DIR"
       --abc-direct Leaf --memory-gib 3 --timeout 200)
"$py" -B scripts/map_yosys_partitions.py "${probe[@]}" --output "$SCRATCH/probe" --jobs 1
"$py" -B scripts/report_yosys_area.py "${probe[@]}" --mapping "$SCRATCH/probe"
"$py" -B scripts/link_yosys_partitions.py "${probe[@]}" --mapping "$SCRATCH/probe" \
  --output "$SCRATCH/probe-link" --cpus 1
```

### Pre-link area by module

`report_yosys_area.py` reads completed partitions without starting synthesis
or publishing an assembly. The default root requires the entire verified
host. Each explicit root requires all of its hardware descendants. A missing
receipt, changed netlist, unknown master or unsupported statement fails the
report. The tool counts instances while checking each mapped module,
multiplies by hierarchy reuse and sums integer square nanometres from the
pinned SLVT and SRAM LEFs. By default only the LEF reader runs inside
the memory-limited container. The default count never flattens the design.

For the two-CU `GpuHostSystemAxi` at `0a0dbf2a2`, all four
`SharedL2Slice` definitions exceeded 14,400 seconds each on the
original ABC speed script. With a 43,200 s limit all four finished.
The original mapping and a control with direct ABC on just these four
definitions each passed interface and inventory checks on all 1,138
regenerated partitions. Both assembled with the same 1,134 other
definitions, 1,000 ps target and 25% I/O delays.

| Pre-link hierarchy | Original instances | Original (mm²) | Direct L2 instances | Direct L2 (mm²) |
|---|---:|---:|---:|---:|
| SLVT standard cells | 184,851,636 | 22.46047 | 185,333,485 | 22.50228 |
| 256 × 32 and 256 × 64 SRAMs | 824 + 606 | 0.79510 | 824 + 606 | 0.79510 |
| Whole host | 184,853,066 | 23.25557 | 185,334,915 | 23.29738 |

Both assemblies reached `link_design GpuHostSystemAxi` in separate
six-CPU OpenROAD runs. Each container hit its 26 GiB memory limit
before unused logic removal and creation of `1_synth.odb`. Neither
run established the retained area or SRAM counts, setup slack,
frequency or frame budget.

The production paired SRAMs and other host memories account for 3.42%
of the original pre-link sum. The four L2 slice subtrees including
144 SRAMs occupy 0.53303 mm² with the original recipe and 0.57483 mm²
with direct ABC. The original recipe saves 481,849 standard cells.
Across the host, cells directly inside `FloatFMA` contribute 1.07781 mm²,
`CSA3to2` contributes 0.90112 mm² and `Fp32PreparedQuadInterpolator`
contributes 0.81530 mm². These direct contributions exclude each
definition's children. This sum includes logic that linking may remove
and says nothing about clock closure or power. Use the
[per-definition commands](#direct-abc-mapping-for-selected-definitions)
above. Append `--module GpuHostSystemAxi --module SharedL2Slice
--module SharedL2Slice_1 --module SharedL2Slice_2 --module SharedL2Slice_3`
to the report command to obtain the individual slice totals too.
For the original recipe use a separate scratch directory, omit
`"${direct[@]}"` on every command, and pass `--timeout 43200` to
the [batch mapper](#batch-mapping-and-linked-setup) when resuming
the four timed-out slices.

#### Estimating retained cells

The optional `--estimate-live` pass traces drivers from primary outputs
and every master whose OpenDB type differs from `CORE`, including SRAM
and tie cells. It follows all inputs of each retained cell, including
sequential feedback. The C++ reader stores each definition once and
marks live bits and cells separately for each instance. A live output
can therefore retain different inputs in two uses of the same module.
This uses the checked, assignment-free Yosys writer format, the pinned
master directions and the original constraints without additional
preservation directives. The pass rejects unsupported connectivity.

The [batch controls](#mapping-individual-modules) compare the traversal
with OpenROAD after `eliminate_dead_logic`. All three agreed on removal
counts, retained counts, SRAM inventory and area in integer nm².

| Control | Removed | Retained | Retained area (µm²) |
|---|---:|---:|---:|
| Arithmetic | 0 | 152 | 22.48236 |
| Unused child output | 70 | 162 | 23.15304 |
| Packed vector store with 16 SRAMs | 0 | 3,046 | 12,296.14506 |

On the original two-CU mapping the traversal retained all 824 narrow
and 606 wide SRAMs. It removed 11.48% of the host's instances from
the estimate. The worker peaked at 5.14 GiB including file cache.
This peak excludes mapping, verification and OpenROAD linking.

| Original root | Removed | Retained | Estimated retained area (mm²) |
|---|---:|---:|---:|
| `GpuHostSystemAxi` | 21,227,679 | 163,625,387 | 20.68864 |
| `SharedL2Cache` | 924 | 3,794,240 | 0.54289 |
| `SharedL2Slice` | 43 | 925,673 | 0.13318 |
| `Fp32PreparedQuadInterpolator` | 227,988 | 1,240,767 | 0.16650 |

For a direct comparison, combine the traversal with a
[structural link](#bounded-structural-links) large enough for the
entire root. After recording the pre-pruning peak, the link runs
`eliminate_dead_logic` and compares removal counts and every retained
master count. Roots with cuts have different observable outputs, so
the tool skips this comparison for them and for individual cut models.
The joint host has no such flat comparison.

The uncut links agreed on all retained master counts for
`SharedL2Cache` (74 types), `Fp32PreparedQuadInterpolator` (66)
and `VectorRegisterManager` (55). In this separate comparison the
original L2 peaked at 10.34 GiB before removal and 10.71 GiB through
the final count. Worker peaks include file cache and can vary by run.

Use the original mapping at `0a0dbf2a2` and the same verified `inputs`
as in [batch mapping](#batch-mapping-and-linked-setup). The container
limit applies to the compiler and traversal. Input verification and
individual partition checks run separately.

```bash
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" --mapping "$SCRATCH/parts" \
  --jobs 4 --memory-gib 9 --timeout 900 --estimate-live \
  --module GpuHostSystemAxi --module SharedL2Cache --module SharedL2Slice \
  --module VectorRegisterManager --module L2WaiterSet --module Fp32PreparedQuadInterpolator
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" --mapping "$SCRATCH/parts" \
  --jobs 3 --memory-gib 17 --timeout 720 --estimate-live --link-cell-limit 5000000 \
  --module SharedL2Cache --module Fp32PreparedQuadInterpolator --module VectorRegisterManager
```

The estimate counts each root independently with its outputs observable.
Do not add overlapping roots. The traversal builds no linked database
or timing graph. It supplies neither constraint coverage nor a clock.

#### L2 mapping time and whole-host memory

The original four L2 slice subtrees contain 3,710,995 instances
including SRAMs, or 2.01% of the host. During each slice's own ABC
run the child modules are black boxes. Directly in each slice,
16,466 of 20,293 mapped flip-flops stored `responseWaiters`. A dynamic
membership test, lowest-ID encoder, one-hot clear and empty test
operated on that vector. Tags and data use SRAMs.

With one or two dedicated uncached readers, the
[regular response path](../src/main/scala/opengpu/core/memory/SharedL2Cache.scala)
only returns a hit. It now uses the registered transaction ID. Configurations
without a dedicated reader retain blocking merges, duplicate rejection
and lowest-ID retirement. The four independent miss entries retain their
full waiter sets. The emitted miss engine, table, waiter set and both
block definitions were byte-identical across the two host emissions.

The table measures one `SharedL2Slice` definition from each two-CU host
at 1,000 ps, with one CPU and a 6 GiB limit per worker. The original
host used `0a0dbf2a2`. Direct ABC holds the recipe constant for the
before/after comparison. Elapsed time and memory exclude host RTL
generation, checkpoint verification and partition preparation. The
cgroup peak includes the worker's file cache and subprocesses.

| RTL and ABC recipe | Local cells | DFFs | Yosys process (MiB) | Container (MiB) | Worker (s) |
|---|---:|---:|---:|---:|---:|
| Original, direct | 352,311 | 20,293 | 2,842.2 | 3,099.2 | 416.45 |
| Dedicated readers, direct | 53,419 | 3,327 | 302.6 | 399.8 | 81.80 |
| Dedicated readers, original speed script | 36,806 | 3,327 | 310.7 | 374.0 | 146.18 |

The direct worker's peak fell 87.1%. The counts exclude child
implementations. The new canonical checkpoint retained all 824 narrow
and 606 wide SRAM instances. The 330-second host run stopped after
canonicalization. These worker measurements establish no whole-host
memory limit, linked area or clock.

Set `inputs` to the verified checkpoint and its clean source for each
revision as above. Run the current mapper with `--probe` to validate
and discard a fresh worker. Omit `--abc-direct SharedL2Slice` for the
speed script. FlashSim `cf224b5` passed 100 focused checks across the
17 suites below, including 82-bit tails and simultaneous retirement.

```bash
"$py" -B scripts/map_yosys_partitions.py "${inputs[@]}" --probe SharedL2Slice \
  --abc-direct SharedL2Slice --memory-gib 6 --timeout 1000
sbt -batch -Dopengpu.simBackend=flashsim -Dopengpu.simJobs=2 \
  'testOnly opengpu.core.memory.L2*Spec opengpu.core.memory.SharedL2CacheSpec opengpu.system.ComputeMemoryAxiMasterSpec'
```

The 26 GiB limit applies to linking the expanded hierarchy. Two
disjoint top-level children account for 88.9% of pre-link instances.
Instance share does not measure a tool's memory usage.

| Original subtree | Instances including SRAM | SRAM count | SRAM (mm²) | Total (mm²) |
|---|---:|---:|---:|---:|
| `TessellationJointThreeDomainGeometryJobImage` | 98,226,324 | 306 | 0.19682 | 12.18443 |
| `MemoryNativeBinnedGraphicsPipeline` | 66,118,001 | 166 | 0.11344 | 8.08221 |
| Four `SharedL2Slice` subtrees combined | 3,710,995 | 144 | 0.10231 | 0.53303 |

Add `--module TessellationJointThreeDomainGeometryJobImage --module
MemoryNativeBinnedGraphicsPipeline` to the original area report above.
For direct flip-flop counts in the original Yosys netlists, run the
following before cleaning the partitions.

```bash
for part in SharedL2Slice{,_1,_2,_3}; do
  file="$SCRATCH/parts/parts/$part/mapped.v"
  grep -c '^  DFF' "$file"
  grep -c '^  DFF[^ ]* \\responseWaiters\[' "$file"
done
```

#### Individual mapped blocks

At source `0a0dbf2a2`, the first five rows also matched independent OpenROAD
links of the same mapped modules before unused logic removal. Both cell
counts and both area sums agreed exactly. The last two rows use the
hierarchy count alone.

| Root, one instance | Standard cells | SRAMs | Logic (µm²) | SRAM (µm²) | Total (µm²) |
|---|---:|---:|---:|---:|---:|
| `VectorRegisterManager` | 24,703 | 64 | 3,055.46 | 47,835.46 | 50,890.92 |
| `L2SramArray_32` | 20 | 8 | 1.90 | 5,979.43 | 5,981.33 |
| `FloatFMA` | 18,650 | 0 | 2,147.47 | 0 | 2,147.47 |
| `TextureImageAddressUnit` | 45,293 | 0 | 4,785.54 | 0 | 4,785.54 |
| `L2WaiterSet` | 138,056 | 0 | 16,278.92 | 0 | 16,278.92 |
| `Fp32PreparedQuadInterpolator` | 1,468,755 | 0 | 193,755.24 | 0 | 193,755.24 |
| `SharedShaderTaskRouter_20` | 1,359,162 | 0 | 166,959.62 | 0 | 166,959.62 |

Roots overlap. For example, the manager already includes eight copies of
`L2SramArray_32`. It uses the production paired banks and a different mapping
boundary from the [manager comparison](../sram/vrf_1r1w/README.md#register-manager-comparison).
These estimates exclude placement, wiring, timing and any pruning across
module boundaries. The linked host remains the P36 acceptance check.

Reuse `inputs` and the partition directory above. Omit every `--module`
option for the whole host. Each entry in `largest_direct_contributions`
counts only the cells owned directly by that definition across all its
instances within the root.

```bash
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" --mapping "$SCRATCH/parts" \
  --jobs 1 --memory-gib 2 --timeout 2700 \
  --module VectorRegisterManager --module L2SramArray_32 --module FloatFMA \
  --module TextureImageAddressUnit --module L2WaiterSet \
  --module Fp32PreparedQuadInterpolator --module SharedShaderTaskRouter_20
```

### Bounded structural links

Use `--link-cell-limit` on the pre-link area command to run one
OpenROAD process per requested root. Each process loads the mapped
definitions that fit. The tool cuts direct children in decreasing
order of expanded cell count, accounting for reuse. Every occurrence
of a cut definition uses the same temporary LEF and Liberty port model,
including occurrences below retained siblings. The tool rejects a
limit smaller than the root's own cells.

The check compares master counts and every root and boundary pin name
and direction with the verified mapping. `real_instances` counts
standard cells and physical SRAMs in that process. `boundary_instances`
lists the separate port models. Their dummy dimensions never enter
the area sum. The cgroup peak includes file cache. All processes use
one CPU and discard their temporary netlist, models and database.
The [paired SRAM view discrepancies](#vector-register-manager-mapping)
still apply. The LEFs declare five unconnected `sdel` inputs per macro
and reference an unknown `coreSite`. These checks use master dimensions
and the connected signal pins. They do not verify macro placement.

Use `--link-descendants N` to repeat the check below every boundary
with up to N concurrent link processes. Each distinct cut module becomes
a root once. The tool propagates instance counts through the cuts and
requires the resulting definition counts to match the uncut hierarchy.
It also checks the expanded cell count against the real instances in
the successful links. Each root and each matching cut model must
independently match the original port bits.

On the two-module [control](#direct-abc-mapping-for-selected-definitions),
a 30-cell limit linked 16 gates and two `Leaf` models with 66 boundary
bits. A 2,000-cell limit linked all 200 gates. Both links preserved all
49 root bits. With `--link-cell-limit 120 --link-descendants 2`, the
two processes loaded 16 and 92 gates. The child occurs twice, giving
the same 200 gates. Append each option to the control's area command.

For the original two-CU mapping, reuse the verified inputs from
[batch mapping](#batch-mapping-and-linked-setup).

```bash
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" --mapping "$SCRATCH/parts" \
  --jobs 4 --memory-gib 8 --timeout 720 --link-cell-limit 1500000 \
  --module GpuHostSystemAxi --module TessellationJointThreeDomainGeometryJobImage \
  --module MemoryNativeBinnedGraphicsPipeline --module SharedL2Slice
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" --mapping "$SCRATCH/parts" \
  --jobs 2 --memory-gib 12 --timeout 720 --link-cell-limit 5000000 --module SharedL2Cache
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" --mapping "$SCRATCH/parts" \
  --jobs 4 --memory-gib 8 --timeout 720 --link-cell-limit 1500000 \
  --link-descendants 2 --module GpuHostSystemAxi
```

The original speed mapping at `0a0dbf2a2` gave the following independent
links. The first three rows check only the logic above the cuts. The
binned pipeline is a wrapper around one layered pipeline. Its zero
real cells exclude the entire child. The two L2 roots overlap.

| Root | Real instances | Cut instances | Root bits | Cut bits | Peak (GiB) |
|---|---:|---:|---:|---:|---:|
| `GpuHostSystemAxi` | 705,319 | 5 | 6,179 | 267,674 | 2.83 |
| `TessellationJointThreeDomainGeometryJobImage` | 673,416 | 8 | 60,862 | 683,035 | 4.04 |
| `MemoryNativeBinnedGraphicsPipeline` | 0 | 1 | 45,223 | 45,223 | 0.38 |
| `SharedL2Slice` | 925,716 | 0 | 3,283 | 0 | 2.63 |
| `SharedL2Cache` | 3,795,164 | 0 | 3,212 | 0 | 10.29 |

The recursive host check used 140 separate links and covered all
1,138 mapped definitions. The processes loaded 68,115,539 real
instances in total. Expanding the verified boundary counts recovered
184,853,066 instances, including the 1,430 SRAMs. The highest single
worker peak was 4.72 GiB for `TessellationSystemIsolineJointGeometryVertexImage`.
Two workers could run concurrently. This figure excludes other workers
and the host-side verification process.

#### Whole L2 before and after the response change

With the [dedicated-reader change](#l2-mapping-time-and-whole-host-memory)
in [#1538](https://github.com/OpenGPGPU/OpenGPU/pull/1538), both complete
four-bank links used the original speed script, 1,000 ps period, 12 GiB
link limit and no cuts. Both included the directory, queues, 33 hardware
definitions, 3,212 root bits, 16 narrow and 128 wide SRAMs. The peak
covers the OpenROAD process through the structural checks. The areas
are the sums of LEF master dimensions before unused logic removal.

| Two-CU L2 | Standard cells | Logic (mm²) | SRAM (mm²) | Total (mm²) | Peak (GiB) |
|---|---:|---:|---:|---:|---:|
| Original `0a0dbf2a2` | 3,795,020 | 0.44067 | 0.10231 | 0.54298 | 10.29 |
| Dedicated readers `b90d44395` | 2,975,738 | 0.35015 | 0.10231 | 0.45247 | 8.26 |

The new source used the identical tree at PR head `d0c3502c2`.
The mapping saved 819,282 cells and 16.7% of the L2 area sum. The
link peak fell by 19.7%. The independent miss entries still use four
waiter sets per bank. Each set contains 64 full 256-bit blocks and
an 82-bit tail. Across 16 sets the 1,024 full blocks alone contribute
0.25157 mm², including priority and update logic. This cost is present
in both rows and excluded from the single-definition ABC measurements.

To repeat just the L2 comparison, generate the two-CU checkpoint at each
revision and use a fresh scratch directory for each. `--subtree` maps
each reachable hardware definition once with the original ABC script.
It leaves a partial mapping that the area command can verify. To finish
the host later, omit `--subtree` and add `--resume` with the same inputs
and module recipes. Only a full run can publish an assembled netlist.

```bash
"$py" -B scripts/map_yosys_partitions.py "${inputs[@]}" --output "$SCRATCH/l2-parts" \
  --subtree SharedL2Cache --jobs 4 --memory-gib 6 --timeout 1200
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" --mapping "$SCRATCH/l2-parts" \
  --module SharedL2Cache --jobs 2 --memory-gib 12 --timeout 720 --link-cell-limit 5000000
```

Allow `--timeout 43200` for the original mapping as described above.

The structural commands above stop before unused logic removal. The
optional [retained cell comparison](#estimating-retained-cells) runs
that extra step only on uncut roots. Neither checks constraint coverage
or setup. Port models have no timing arcs. A successful bounded link
cannot establish a clock, final area or a frame budget.

### Setup across mapped module boundaries

`report_yosys_area.py --setup-cell-limit N` runs OpenROAD on batches
of endpoints at one root of the verified mapping. It follows live
logic through module boundaries to the actual primary inputs, launch
flops and SRAM outputs. Each driven net keeps its other receiver pins
as loads, including their separate rise and fall capacitances. These
loads count against the limit. A single cone over the limit fails the run.
Reused modules have separate connections and loads for each occurrence.

This probe uses the pinned TC/SLVT libraries, direct ideal rising-edge
clock, zero wire delay and a virtual clock with input and output
delays of 25% of the period. Each batch constrains every nonclock root
input. Each live sequential instance and each primary output belongs
to one batch. An endpoint without a max path must have a constant
value in OpenSTA. OpenDB must find each owned SRAM
as a physical block of the expected type. The five LEF-only `sdel`
pins on each SRAM remain unconnected. Subtree probes use their own
ports and local `clock` input.

A batch can contain extra copies of sequential cells as launch points
or pin loads. The probe predicts which data pins on those copies are
disconnected and requires OpenSTA's unconstrained endpoint list to
match exactly. No owner pin is exempt. The other clock, delay and loop
checks apply to the entire batch.

For area, each sequential instance belongs to its capture batch.
Each combinational cell counts once when it drives a traced net.
Unused non-CORE tie cells retained by OpenROAD also need space in
the last batch. The linker looks up each owner in OpenDB and checks
its master. The type counts and integer area from the linked masters
must match the live traversal. The field `linked_area_um2` reports the
sum over unique owners. The total number of cells loaded across jobs
includes repeated loads and launch cells.

`--compare-setup` separately links the complete root, removes unused
logic and requires the same set of timed endpoints, agreement on the
sign of each slack and at most 0.01 ps absolute error per endpoint.
The probe separates launch clocks. A period change of Δ changes
slack by Δ for core-to-core paths, 0.75Δ for one I/O boundary and
0.5Δ for two. The largest required period across these classes,
rounded up to whole ps, suggests a trial. For subtrees, run
`--setup-period-ps` at that period and one ps below it.

For a complete top the reader also compares the assembled netlist to
the exact stream of checked partitions and verifies every I/O name
and direction against the emitted RTL. Use `--confirm-setup` to repeat
setup in fresh processes at the proposed period and the adjacent
shorter period. The first measurement is reused if it matches a trial.
Both groups must pass, the shorter period must fail, and the retained
masters, area, timed endpoints and constants must agree across runs.
The joint host also requires its pinned tool image, clock and both
SRAM counts. Only this top receives a synthesis cycle budget at 60 Hz.

The [three batch controls](#mapping-individual-modules) reproduced the
uncut database's setup boundary. They compared every timed endpoint at
1,000 ps and at the adjacent failing and passing periods. The
two-worker confirmation measured 155 and 156 ps on both arithmetic
tests and 464 and 465 ps on the packed vector store. The linked
counts and areas matched the [uncut controls](#estimating-retained-cells).

On the joint host at `03cf4ee4b`, `VectorRegisterManager` includes 64
paired 1RW macros and 3,525 flops. At 1,000 ps, request ready has
+192.428 ps slack and the worst SRAM address has +195.910 ps. The
address path starts at an input and loses 0.75 ps per ps of period
reduction. Request ready crosses both I/O boundaries and loses 0.5 ps.
The address path limits the passing period. The full 33-definition
`SharedL2Cache` includes 16 narrow and 128 wide SRAMs. The limiting
register is in the sharer directory. Of 364,178 candidate pins, OpenSTA
confirmed 352 constants. The area check at 915 ps included 14 retained
ties with no live receivers. Four batches loaded 5,168,160 instances
in total. The link and uncut reference agreed on all 73 master counts,
2,974,963 retained instances and 452,374.3161 µm² after removing
919 unused instances.

The uncut links agreed on every timed endpoint and violation decision
at 1,000 ps and both adjacent trials. Maximum absolute error was below
0.0002 ps. The table shows the worst slack per capture group.

| Root | Timed pins | Trial (ps) | Core (ps) | Virtual I/O (ps) | Violations |
|---|---:|---:|---:|---:|---:|
| `VectorRegisterManager` | 10,394 | 738 | −0.590 | +61.428 | 216 |
| `VectorRegisterManager` | 10,394 | 739 | +0.160 | +61.928 | 0 |
| `SharedL2Cache` | 363,826 | 914 | −0.038 | +30.487 | 2 |
| `SharedL2Cache` | 363,826 | 915 | +0.962 | +31.237 | 0 |

At 915 ps the four L2 batches took about 288 s with one OpenROAD
process at a time and 187 s with two. They peaked at 6.06 and 12.08
GiB respectively. These are single observations during host mapping.
They cover graph construction, batch generation, linking and setup
inside one shared container. They exclude host verification and the
independent uncut reference, which used about 14.2 GiB. The
[earlier L2 links](#whole-l2-before-and-after-the-response-change)
measured structure only.

Use the [batch inputs](#batch-mapping-and-linked-setup) for the same
source, with a new output directory. After a completed whole-host
mapping, skip the two mapping commands and point `parts` at that
mapping. Add `--setup-workers 2` to the L2 command to repeat the
concurrent run. Each worker peak includes its page cache.

```bash
parts="$SCRATCH/setup-parts"
"$py" -B scripts/map_yosys_partitions.py "${inputs[@]}" --output "$parts" \
  --subtree VectorRegisterManager --jobs 4 --memory-gib 5 --timeout 1500
"$py" -B scripts/map_yosys_partitions.py "${inputs[@]}" --output "$parts" \
  --resume --subtree SharedL2Cache --jobs 4 --memory-gib 5 --timeout 1800
setup=("${inputs[@]}" --mapping "$parts" --jobs 3 --timeout 2100 --compare-setup)
for period in 1000 738 739; do
  limit=14000
  if [ "$period" = 739 ]; then limit=10000; fi
  "$py" -B scripts/report_yosys_area.py "${setup[@]}" --module VectorRegisterManager \
    --memory-gib 6 --setup-cell-limit "$limit" --setup-period-ps "$period"
done
for period in 1000 914 915; do
  "$py" -B scripts/report_yosys_area.py "${setup[@]}" --module SharedL2Cache \
    --memory-gib 18 --setup-cell-limit 1500000 --setup-period-ps "$period"
done
```

For a complete host, run the following after full assembly. Adjust
the cell limit to fit each complete endpoint cone and the shared
memory budget to accommodate both concurrent links. The timeout
applies separately to each trial. Omit the optional uncut reference
when a single flat database exceeds available memory.

```bash
"$py" -B scripts/report_yosys_area.py "${inputs[@]}" --mapping "$parts" \
  --jobs 4 --timeout 43200 --memory-gib 26 --setup-workers 2 \
  --setup-cell-limit 2500000 --confirm-setup
```

The measured controls exclude hold checks, clock trees and routing.
Whole-host setup, retained area and the corresponding frame budget
remain unverified.

### Recheck a completed mapping at another period

Keep the original host, checkout and mapping available. For a source
build, supply `--firtool` to regenerate the RTL in a temporary directory.
The complete file tree must match the saved host byte for byte, and the
mapping must come from the same clean revision. Omit `--firtool` only for
the older executor-backed check. A missed setup constraint can leave a usable database.
An incomplete synthesis or missing linked report cannot be replayed.
Choose one trial period or supply an upper limit for an automatic search.

```sh
"$CHIPAGENT_DIR/.venv/bin/python" -B scripts/recheck_joint_host_period.py \
  --dut "$DUT" --firtool "$FIRTOOL" --run "$PPA_RUN" --period-ps 1200
"$CHIPAGENT_DIR/.venv/bin/python" -B scripts/recheck_joint_host_period.py \
  --dut "$DUT" --firtool "$FIRTOOL" --run "$PPA_RUN" --search-up-to-ps 4000
```

The command checks the merged RTL, tool image, original timing inputs,
SRAM libraries and the ORFS checksums for the canonical RTLIL, mapped
netlist, database and SDC. It first reproduces the original setup paths.
A fresh OpenROAD run reads the same database at each trial with both
clocks at the trial period and all port delays at one quarter of that
period. Every run requires constraint readback, clean `check_setup` and the expected
872 narrow and 606 wide SRAM blocks. A cycle budget is printed only when
both core and virtual I/O setup pass. The original run is left intact.
The trial period gives a synthesis operating point on a fixed mapping.
Placement, routing, hold timing and frame rate remain separate checks.

The search keeps a passing original period. If setup fails, the upper
limit must pass. The search then narrows that interval until two measured
periods one ps apart fail and pass respectively. It uses the worst slack
across both groups to suggest each trial and switches to bisection when
interpolation makes little progress. The timeout applies to each OpenROAD run.

The joint RTL declares 463 nonclock input bits and 5,715 output bits.
Every delay must match a bit name and direction. For example, a literal
1,001 ps clock reads back as 1,000.9999 ps in the pinned OpenROAD build.
The checker reproduces the single-precision conversions through seconds
and four-decimal SDC output for each write. Reading back a saved ORFS
constraint involves a second write. Literal trial constraints remain exact.

In the three-SRAM fixture, moving from 1,000 to 1,200 ps changed core
setup slack from +702.901 to +852.902 ps and I/O slack from +625.381 to
+775.381 ps. The search from 100 to 1,001 ps measured −0.119 ps I/O
slack at 166 ps and +0.631 ps at 167 ps. Core setup passed at both
periods. The product inventory check rejected the small fixture.
These measurements only validate the replay.

Run the integration test with pytest available in the ChipAgent environment.

```sh
mkdir -p .artifacts
period_tmp=$(mktemp -d "$PWD/.artifacts/period.XXXXXXXX")
OPENGPU_PERIOD_INTEGRATION=1 "$CHIPAGENT_DIR/.venv/bin/python" -B -m pytest \
  -q -p no:cacheprovider --basetemp="$period_tmp/cases" \
  scripts/test_qualify_joint_host_ppa.py scripts/test_recheck_joint_host_period.py
rm -r -- "$period_tmp"
```

## Historical block results

The following local ASAP7 TC/SLVT post-route runs used the
`chipagent/openroad:arm64` image, RTL from source `5a192dc7`, Yosys synthesis
and global route with I/O included on 2026-11-10. They qualify those blocks at
that source; they do not qualify the current complete host.

| Block | Verdict | Setup slack | Hold slack | Fmax |
|---|---|---:|---:|---:|
| `TriangleRasterizer` (`raster-quad`) | PASS | +91.98 ps | +28.82 ps | 1227.44 MHz |
| `ScalarBackend` (`scalar-backend`) | PASS | +0.56 ps | +22.12 ps | 1212.75 MHz |

Both passed their post-route gates: setup/hold violations, DRC, antenna,
placement, flow errors and synthesis mapping were clean. `SharedL2Slice` and
`VectorBackend` did not complete route within the two-hour budget and remain
unqualified. Ended run outputs have been removed.

## Whole-host result

The frozen two-CU 640×480 v1 graphics-capacity host failed its 14,400-second
hierarchy-preserving Yosys synthesis attempt while still in the 4.3 optimization
stage. The container had two CPU cores, 12 GiB of memory and no additional
swap. There was no completed QoR, constraint-coverage or clock result. The
requested 1 ns period and 25% I/O delay are constraints, not measured timing.
The configured 1,800-second/10 GiB coverage check was not reached. This failure
does not identify a particular RTL block as its cause.

The integrated v2 host at source `487aacd4b` (PR #772) passed the official
complete product preparation with a fixed 10 GiB JVM heap: all six 640×480
fixtures and the complete connected RTL were emitted and rechecked. This is a
new v2 emission, not a relabeled v1 model. It retains two 16-lane/eight-warp CUs,
sixteen transactions per CU, four engines, the full native API capacities and
all 72 discovery words. Ordinary native geometry draws, native advanced blend
and patch shader images remain explicitly unavailable. Preparation establishes
neither simulation execution nor synthesis, physical timing or FPS.

Whole-host physical timing remains open. Chisel definition reuse reduces
construction work while retaining physical instances; its IR savings do not
establish area or timing improvement.

## Reproduction and acceptance

Use a clean matching source checkout with the pinned SRAM collateral
initialized, ChipAgent's Python environment and an explicit `CHIPAGENT_DIR`
pointing to its independent primary checkout. Keep all GPU run directories
inside this repository and remove them when their active use ends.

```sh
OPENGPU_QUALIFY_JAVA_HEAP=10G JDK_JAVA_OPTIONS=-XX:ActiveProcessorCount=2 \
  python3 scripts/qualify_native_product_compiled.py --product --alignment-v2 \
  --stage prepare --scene-jobs 3 --output "$RUN"
python3 scripts/qualify_ppa.py "$RUN/rtl" GpuHostSystemAxi \
  --expected-sram-macro srambank_64x4x32_6t122=752 \
  --expected-sram-macro srambank_64x4x64_6t122=1232 \
  --stage synthesis --synthesis-engine yosys --yosys-preserve-hierarchy \
  --clock io_s_axi_aclk --period-ps 1000 --io-delay 0.25 --timeout 14400 \
  --coverage-timeout 1800 --coverage-memory-gib 10 --output "$PPA_RUN"
```

The second command describes the synthesis check to run on the matching v2
RTL; no successful v2 synthesis result is claimed. Apply explicit container
CPU/memory limits before that run. Preserve every DUT operator and real SRAM
macro, and check the resulting linked whole-design netlist. Mapping success
must include resolved operators and drivers, the expected physical SRAM
instances and all clock/I/O endpoints; block timing and abstracted DUT modules
cannot establish the host clock. Post-route acceptance additionally requires
global setup/hold, placement, routing, DRC and antenna gates to pass.

For 60 FPS, each complete independently verified product frame must fit
`floor(qualified_host_clock_hz / 60)` service cycles at that matching physical
clock. A requested 1 GHz clock gives a planning budget of 16,666,666 cycles,
but a requested clock, partial frame or simulator wall-time measurement cannot
establish this requirement.

The per-master expectations above come from the complete source-instance
traversal of the fixed v2 emission. Recheck them after a source change with
`python3 scripts/report_ppa_sram_inventory.py "$RUN/rtl" GpuHostSystemAxi`.
The source report does not prove mapped retention: synthesis checks the actual
saved ODB in the same OpenROAD invocation as `check_setup`, and route checks
the actual final ODB. Missing, retyped, nonphysical or unexpected macro masters
fail, including equal-total type substitutions. The tiny two-type/multiple-
instance OpenDB oracle passes both count gates; it establishes no product
physical timing. Reproduce it explicitly with:

```sh
python3 scripts/verify_ppa_sram_macros.py \
  --image chipagent/openroad:arm64 --sram-root /path/to/pinned/generated
```

## Protected-owner whole-host flow

The 96-word `two-cu-vga60-owner-v1` host with the shared tessellation bank has
an exact source-hierarchy contract of 752 `srambank_64x4x32_6t122` and 992
`srambank_64x4x64_6t122` instances. The source inventory is not mapped retention
or timing. Use the new owner-specific entry point against its actual prepared
source checkout; do not apply the earlier 72-word counts or borrow its clock:

The complete frozen 96-word shared-bank host reached the 14,400-second limit
in pre-mapping Yosys OPT with two CPUs and 12 GiB: no mapped netlist, clock or
STA result was produced. Source and tool checks completed, and no physical
qualification passed; the command below reproduces this diagnostic budget.

```sh
CHIPAGENT_DIR=/path/to/chipagent PYTHONDONTWRITEBYTECODE=1 \
  /path/to/chipagent/.venv/bin/python -B scripts/qualify_native_owner_ppa.py \
  --owner-root "$OWNER_ROOT" --prepared "$OWNER_PREPARED" \
  --stage synthesis --period-ps 1000 --timeout 14400 \
  --docker-cpus 2 --docker-memory-gib 12 \
  --coverage-timeout 1800 --coverage-memory-gib 10 \
  --output .artifacts/native-owner-synthesis
```

The wrapper invokes the frozen owner's original preparation checker before and
after the flow, binding all 96 discovery words, complete Scala/build/SRAM
inputs, assertions and RTL. It separately binds the current physical scripts,
ChipAgent Python sources, timing configuration and original SRAM LIB/LEF files.
Mutation or flow failure removes any success gate. The owner checkout supplies
the physical SRAM collateral explicitly; a different checkout's source is not
used to relabel the DUT. ChipAgent must include [PR #2](https://github.com/OpenGPGPU/chipagent/pull/2)
(main `638d8e9f`).

Both main flow and synthesis STA containers receive their CPU and memory limits
at creation, with memory-swap equal to memory. Coverage checks use one CPU and
their separate declared memory limit. A real one-CPU/one-GiB cgroup check confirms
zero additional swap. These limits are diagnostic budgets, not measured host
requirements or a guarantee of completion.

After successful synthesis diagnosis, a separately budgeted `--stage route`
run uses full timing closure without the synthesis-only hierarchy option.
Acceptance still requires clean global setup/hold, placement, DRC, antenna and
flow metrics, resolved mapping, and all expected physical macros. The final
check loads the actual `6_final.odb` with its actual `6_final.sdc` and pinned
TC/SLVT timing libraries, then runs `check_setup`; missing constraints,
unclocked registers, unconstrained endpoints or changed inputs fail closed.
The tiny OpenDB oracle passes both macro gates and final constraint coverage;
actual missing-clock and missing-I/O-delay variants are rejected. It does not
synthesize or route the whole host. Whole-host clock and 60 FPS remain open.

Reproduce the CPU guards and the one-CPU/one-GiB OpenDB check with:

```sh
python -m pytest -q -p no:cacheprovider \
  scripts/test_qualify_ppa.py scripts/test_qualify_native_owner_ppa.py
python -B scripts/verify_ppa_sram_macros.py \
  --image chipagent/openroad:arm64 --sram-root "$OWNER_ROOT/depends/asap7_sram_0p0/generated"
```
