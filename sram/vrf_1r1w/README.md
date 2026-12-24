# OpenGPU vector register file 256 × 64 1R1W prototype

The two-CU hardware still uses [paired 1RW banks](../../docs/PHYSICAL_TIMING_RESULTS.md#two-cu-gss7gjp6-sram-footprint-and-power-model).
This experiment targets the read bandwidth of one operand copy. Each CU
needs four independent reads of 512 bits and one broadcast write. Eight
64-bit slices per copy give 64 macros across two CUs. With one physical
copy per read port, 32 KiB of logical data would occupy 128 KiB, down
from 256 KiB. The 16-bit predicate shadow stays outside the array.

## Interface and implementation

- `ra` and `wa` are independent 8-bit addresses, with warp in bits 7–5
  and register in bits 4–0. A rising edge accepts `re` and `we` independently.
  A disabled read holds the output. There is no reset or defined cold data.
  The manager excludes simultaneous accesses to the same warp. The cycle
  model rejects simultaneous access to the same row.
- Each address selects one of four 64 × 64 subarrays and one row.
  Two-bit predecode terms, enables and write data are registered. The
  8T cell has a differential write port and an isolated two-device read
  stack. Stored one discharges the precharged read bitline. A latch holds
  the result across precharge. The SPICE generator numbers each bus from
  bit zero upwards. Separate equal-voltage rails expose energy by circuit.
- The single input clock drives a tapped inverter chain. The long pulse
  enables the bitline circuits, a shorter pulse selects the wordline and
  a falling-edge pulse times the output latch. Pulse placement depends
  on device speed, fanout and clock duty cycle. A low-transparent latch
  arms the chain when either port requests access. During idle the chain
  stays quiet while the input flops continue to clock and retire enables.
- The physical macro uses 52 LVT delay inverters after the RVT clock
  gate. Stages 13, 28, 34, 44 and 53 have four fins per transistor.
  The others have three. Taps 13 and 53 set the bitline window. Taps
  44 and 28 start and end the wordline pulse. Capture opens from the
  gated falling edge and closes from tap 34. The bitcells retain their
  SRAM threshold and the remaining peripheral logic uses RVT.

### Layout and area budget

The generator reads the pinned OpenROAD 6T122 write cell, extends it for
the two three-fin read transistors and reflects the result in both axes.
It adds well and substrate contacts, supply straps and end strips.
The default block exposes the 192 bitlines on M2. With `--columns`,
each read bitline terminates in an eight-fin precharge device and a sense
inverter on the left. The right edge drives each differential pair with
`WBL = NAND(DINB, WE)` and `WBLB = NAND(DIN, WE)`. These circuits fit the
432 nm bit pitch. They expose 64 sense outputs and 128 data inputs on M2,
with shared EVAL and WE on M3. The 128 wordlines still reach the top
(read) and bottom (write) on M3.

`--decoded` adds final row decode and drive to both edges. In each
group of eight rows, the NAND4 gates use a common pulse and one term
from each of three predecoded address pairs. The M4 pins `RPRE[4p+i]`
and `WPRE[4p+i]` select value `i` of pair `p`, least significant pair
first. RPULSE and WPULSE are independent, bank-qualified inputs. Each
output inverter has four parallel fingers, with three fins per read
finger and five per write finger. Both control-rail segments must be
tied to the external control supply. Their ground connects to the
array straps.

`check_banks.py` places four copies side by side. The 33.264 × 36.396 µm
boundary holds 16,384 bits. Shared M4 tracks distribute DIN, DINB and
the 24 predecode terms. Each bank exposes its own 64 sense results,
EVAL, WE, RPULSE and WPULSE for connection to external logic. M4 straps
join the cell supplies across banks. The control supply has separate
straps above and below the array.

The checker verifies one decoded bank, requires four identical copies
in a single row at the expected pitch, and traces their connections.
It checks that each write input reaches all four banks, each sense pin
belongs to one bank and each supply strap contacts both sides of every bank.

`check_ports.py` attaches a positive-edge data register and complement
inverter per bit on the right, plus a four-input NOR, inverter and
transmission-gate latch on the left. The two register stages switch on
opposite clock phases. Control power feeds the input registers through
an isolated well. The collectors use the cell supply. The checker compares
these two strips against the generated SPICE instances and traces the
shared buses across both seams. Each strip adds 1,152 transistor channels.
The block still takes external predecode terms, bank enables, wordline
pulses, CLK, CLKB, CAP and CAPB.

`check_macro.py` completes the single-clock layout with three rows of
control gates on each end. They register both addresses and enables,
predecode the row and bank, select the bank and generate the gated
timing pulses. The read edge also holds the inverter delay line and
capture gates. Local pins connect through M3 to eight M4 tracks per
row. M5 connects the rows to each other and to the four banks.
The 54 × 270 nm placement grid includes room for the outer gate cuts.

The top cell `gpu_vrf256x64` exposes DIN on the right in M4, DOUT on the
left in M2, CLK, RE and RA on the top in M5 and WE and WA on the bottom
in M5. The M4 supply rails are `vdd!` (SPICE `vcore`), `vctrl!` and `vss!`.
Each rail also has two M5 stripes per bank. The 24 stripes cross the
array on free tracks. Each contacts every matching M4 rail, for 1,040
V4 connections in total. The checker requires each connection even
when the other stripes provide redundant paths.
The checker follows these nets and the shared bank interfaces through
the control rows. It expands the control schematic independently, matches
the terminals and total fins of parallel devices, and checks the well
contacts. It checks that the LVT mask covers exactly the delay inverters,
including their outer fins. The 1,120 logical control transistors use
2,510 physical channels with 8,182 fins. The full layout has 149,710
physical channels.

Redistributions of derived layouts must retain the applicable
[upstream notices](../../depends/asap7_sram_0p0/LICENSE).

| Quantity | Area (µm²) |
|---|---:|
| 16,384 sites at 108 × 432 nm | 764.412 |
| Four 7.236 × 27.756 µm subarray boundaries with taps | 803.370 |
| Four 8.316 × 27.756 µm boundaries including taps and column circuits | 923.276 |
| Four abutted 8.316 × 36.396 µm banks with final row decode, drive and shared buses | 1,210.677 |
| 36.450 × 36.396 µm including data registers, output collection and capture | 1,326.634 |
| 36.450 × 39.420 µm single-clock GDS including controls and boundary padding | 1,436.859 |
| Two incumbent 256 × 64 LEF macros | 1,494.858 |
| Difference per pair | 57.999 |

The drawn block saves 3.88% of the pair's area. At 64 instances this
would reduce macro area by 0.00371 mm². Pin access, power delivery,
placement halos, routing and changes to the manager logic could change
the result after placement.

On each serialized 64 × 64 GDS the checker traces the indexed pins,
128 wordlines, four supply straps, 448 horizontal tracks and supply
contacts. It compares transistor type, fin count, gate and unordered
source/drain nets with `cells.sp`. It matches 32,768 cell channels and,
with columns, 1,408 additional channels. Each precharge device uses
four parallel fingers and each write NAND transistor uses two. Final row
decode and drive add 2,048 channels for a total of 36,224. The checker
follows the M4 pins through the decode gates to all 128 wordlines and
compares the connections with the first bank of the generated schematic. The
pinned [public KLayout deck](https://github.com/laurentc2/ASAP7_for_KLayout/blob/ef77f080381cab3993428492a3dcb41044c3f518/drc/drc_ASAP7.lydrc)
reported zero markers across 258 categories on all three versions,
the four-bank layouts with and without registered data ports, and the
single-clock macro. Its default off-grid check is disabled.
These checks leave foundry DRC, LVS and
parasitic extraction open.

### Signal and supply access

`macro_lef.py` rechecks the GDS and clips the actual metal to the outer
216 nm at each edge pin. It blocks the interior through M5, except at
the M5 supply stripes. It preserves the M3 and M5 space needed to reach
the M2 outputs and M4 inputs by via.
Unlabelled metal at these edges is rounded outwards to the 1 nm LEF
grid. The GDS and LEF both have their lower-left corner at the origin.

`route_macro.tcl` places one unrotated macro on legal ASAP7 sites, with
a dedicated die pin opposite each signal on M6 or M7. The M6/M7 power
grid uses 288 nm straps at a 4.32 µm pitch per supply. At (5.400, 5.400)
and (5.184, 6.210) µm, OpenROAD found all three supply networks connected
and routed all 147 signals with zero final detailed router violations.
Aligning DIN to M4 and CLK to M5 at the second location reduced the
signal via count from 750 to 470. Other pins still issue routing-grid
warnings. Both runs omit timing, IR drop, electromigration, neighboring
cells and checks on a merged die GDS.

### Electrical test scope

ngspice expands all 64 columns to 142,432 transistors, of which 131,072
are in the bitcells. Transient simulation uses one full-depth column,
all eight row decoders and all 512 wordline drivers. The other 63 columns
are represented by lumped loads on shared controls. Extra loads include
4 fF per bitline, 14/26 fF per read/write wordline and 2 fF at the output.
The test uses a 1 ns clock, 50% duty cycle, 12 ps input edges, data stable
168 ps before the rising edge, a 2 ps transient step and 20 aF numerical
shunts. Storage starts from a specified pattern.

The 14 cycles cover seven concurrent cross-warp operations, writes, reads
and two idle cycles followed by a concurrent access and readback. The probe
checks all three phase pulses, both storage nodes of the 251 unwritten
cells, 93 inactive bank select intervals and eight output transitions.
The checker samples sense and bitline levels at +550 ps,
capture at +600 ps, output at +900 ps and precharge at +975 ps. Its
voltage tolerance is 20% of supply. At the 50% crossings, bitline enable
must lead wordline assertion by at least 50 ps and remain asserted at
least 25 ps after wordline release and read latch closure.

### Unloaded reference

The original RVT timing circuit is retained for the no-bus comparison
with `--reference-phases`. It uses wordline taps 46 and 32 and capture
taps 5 and 36. The GDS, emitted full array and default transient all
use the retimed LVT delay inverters. The probe rejects the reference
option with `--macro-gds`.

All 863 reference measurements passed per corner. Times are measured from the
start of the rising clock edge. Output time is the latest first crossing
of 80% on a rise or 20% on a fall. The two margins are the minimum
intervals from wordline deassertion and read latch closure to release
of the associated bitlines. At SS, the worst discharged read bitline
was 109.1 mV at +550 ps against a 126 mV limit.

| Corner | Latest wordline (ps) | Latest output (ps) | Wordline margin (ps) | Capture margin (ps) |
|---|---:|---:|---:|---:|
| TT | 255.2 | 609.2 | 50.9 | 71.8 |
| SS | 362.7 | 662.5 | 69.9 | 101.8 |
| FF | 198.2 | 580.4 | 40.5 | 55.8 |

An isolated input test with the new first-stage loads exercises all 12 changes of one two-bit row
predecoder. Both inputs settle 168 ps before the start of the rising
clock edge and return to their previous values starting 50 ps after
that edge starts. All four active-low registered terms matched at
+150 and +850 ps for TT, SS and FF. The same two waveforms drive the
isolated gate's read and write enables. The first stage maintained its
expected level from +45 to +490 ps and returned high by +850 ps for
120 checks per corner including the address checks. The inverted clock
load represents the 94 other input flops. This is a discrete operating
point. Setup and hold limits still need to be characterized.

The ranges below cover the seven concurrent operations. Idle entries
measure the control rail only. The first idle cycle follows a read of
row 255, with the address returning to zero. The comparison uses that
same cycle at [the ungated revision](https://github.com/OpenGPGPU/OpenGPU/commit/9248488c6eb6b4e1b029e95f3db197962a194f17)
with identical supply, loads and stimulus through that cycle. The next
idle cycle holds the pins steady. All energies are in fJ.

| Corner | Column | Controls | First idle, ungated | First idle, gated | Reduction | Second idle, gated |
|---|---:|---:|---:|---:|---:|---:|
| TT | 3.536–9.158 | 264.650–322.559 | 112.742 | 87.534 | 22.4% | 34.624 |
| SS | 2.689–7.186 | 203.711–244.704 | 85.541 | 67.611 | 21.0% | 30.241 |
| FF | 4.530–11.784 | 353.261–437.462 | 157.537 | 120.965 | 23.2% | 42.962 |

The gate adds 16 transistors. At SS, the latest output crossing moved
from 662.1 to 662.5 ps. Peak TT control energy across the original six
concurrent operations increased from 322.447 to 322.559 fJ.

Energy is supply voltage times integrated current for 1 ns starting
50 ps before each edge. The column rail supplies 256 cells, their bitline
circuits and the output latch. The control rail includes the pulse generator,
row logic and one data register. Ideal input sources, including the external
clock driver, are excluded. A 64-bit transient, extracted capacitances,
slew and load sweeps, variation, retention, macro leakage and workload power
remain unqualified. The 1 ns test does not establish a clock rating.

### Interconnect sensitivity

`--bank-gds` verifies a decoded 64 × 64 bank and measures the M2–M4
tracks on 348 named nets. It uses the pinned ASAP7 `setRC.tcl` layer
coefficients. The longest M2 bitline or M3 wordline and bank-select
segment on each net is modeled as four equal π sections. Each cell taps
the nearest section boundary. The macro drives RWL and EVAL from the
top, WWL and WE from the bottom, and the read and write bitlines from
opposite sides. Column 0 is farthest from the read drivers, and column
63 is farthest from the write drivers.

The estimated 1.292–1.358 fF of bitline metal replaces the 4 fF lumped
load. Wordline and select metal adds to the omitted-column load budgets.
The read and write wordline trunks span 878–997 Ω. Predecode and pulse
metal is lumped at each bank input.

With the RVT reference phases, all 863 checks passed at each of the six
bank operating points. The unassisted TT column 0 DC solve reported a
singular matrix during startup.
That run was rejected. The result below uses a read-stack voltage guess
for the initial solve, with the same devices, loads, stimuli and limits.
The energy column gives the maximum control-rail energy over the seven
concurrent operations.

| Corner | Column | Latest wordline (ps) | Latest output (ps) | Wordline margin (ps) | Capture margin (ps) | Peak control energy (fJ) |
|---|---:|---:|---:|---:|---:|---:|
| TT | 0 | 262.1 | 609.2 | 40.1 | 80.9 | 381.094 |
| TT | 63 | 271.5 | 609.2 | 40.5 | 68.1 | 381.090 |
| SS | 0 | 374.2 | 662.5 | 56.7 | 111.3 | 291.961 |
| SS | 63 | 383.6 | 662.5 | 55.1 | 97.9 | 291.968 |
| FF | 0 | 204.1 | 580.4 | 31.9 | 65.0 | 508.119 |
| FF | 63 | 212.4 | 580.4 | 32.8 | 52.6 | 508.105 |

`--macro-gds` additionally traces M3–M5 in the single-clock GDS. It
subtracts the shared metal already counted in the four banks and maps
the physical column onto the single-column transient. This adds 265
lumped loads per slice, including 58.882 fF on CLK, 58.140 fF on CLKB
and 18.582 fF on the wordline pulse control. The existing estimates
for omitted clock and latch loads remain in the circuit. Ideal external
sources still exclude their drive energy from the supply measurements.

With these buses the [original RVT layout](https://github.com/OpenGPGPU/OpenGPU/pull/1502)
passed TT column 0 and FF column 63, but failed SS column 0. The read
wordline rose around +469 ps. A discharging bitline still had 409.6 mV
at +550 ps against the 126 mV limit. Capture reached only 343 mV at
+600 ps against a 504 mV minimum. The read enable extended to the next
edge, missing precharge at +975 ps.

With the retimed delay line, both TT and both FF columns passed. At SS
column 0, the maximum discharged bitline voltage fell to 39.5 mV. Both
SS columns still missed the +550 ps sense check on banks 2 and 3. The
lowest high level was 238.9 mV against a minimum of 504 mV.

These are sensitivity models. They omit resistance in local branches,
vias and shared buses, coupling, wiring inside control gates and supply
drop. Neither mode replaces extraction or a full-width simulation.

### Idle pulse generator

The DC test holds both enables and CLK low and CLKB high. It checks
the levels of all 53 stages and all three pulse outputs for each circuit.
The isolated supply feeds the clock gate, delay line and pulse gates.
The bank logic, clock driver, capture buffers and array are excluded.

| Corner | Original RVT (nW) | Retimed (nW) | Increase per macro (nW) |
|---|---:|---:|---:|
| TT | 2.771 | 17.249 | 14.477 |
| SS | 43.354 | 197.067 | 153.713 |
| FF | 1.869 | 8.883 | 7.014 |

At 64 instances the increase would be about 0.93 µW at TT and 9.84 µW
at SS. This static estimate excludes switching with a running clock.

### Cell standby comparison

The DC probe compares the proposed 8T schematic with the same cell after
removing both read transistors. It holds wordlines low and bitlines high,
and sums current from VDD and both bitline supplies. Initial guesses select
the state. The solver settles both storage nodes without forcing them.

| Corner | V | °C | 6T pW per bit, Q=0 or 1 | 8T pW, Q=0 | 8T pW, Q=1 |
|---|---:|---:|---:|---:|---:|
| TT | 0.70 | 25 | 36.806 | 46.579 | 47.896 |
| SS | 0.63 | 100 | 113.080 | 125.994 | 137.579 |
| FF | 0.77 | 0 | 66.387 | 84.953 | 86.290 |

Under these biases, one 8T cell consumes 55.7–65.1% of the standby power
of two modeled 6T cells. This comparison excludes peripheral circuits,
actual standby biasing in the incumbent macro and switching energy.

### Alternative compiler

[OpenFinRAM](https://github.com/shao-chien-lu/OpenFinRAM/tree/751afff49d7f6ea6071c366732fbbe80c5f4c2e6)
targets ASAP7. Its [dual-port controller](https://github.com/shao-chien-lu/OpenFinRAM/blob/751afff49d7f6ea6071c366732fbbe80c5f4c2e6/tech/verilog_dp/sram_control.v)
can assign port A to writes and port B to reads. The optional Verilator
test drives the original eight-bit addresses through that controller.
Each configuration passed 58,113 cycles, including all 57,344 legal
cross-warp pairs, with zero-delay buffers.

| Slices | Rows per half | Column mux | Concurrent accesses selecting the same physical row |
|---:|---:|---:|---:|
| 1 | 32 | 4 | 768 |
| 4 | 8 | 4 | 0 |

With one slice, two warp bits select the column. With four slices the
three warp bits select the slice and half. Sharing a row on different
columns would need a transistor-level disturb check. The test exercises
control signals only. It measures neither data integrity nor PPA.

The pinned [command parser](https://github.com/shao-chien-lu/OpenFinRAM/blob/751afff49d7f6ea6071c366732fbbe80c5f4c2e6/src/main_config_helpers.cpp#L143-L147)
forces single-port mode for Yosys or OpenROAD. The [layout generator](https://github.com/shao-chien-lu/OpenFinRAM/blob/751afff49d7f6ea6071c366732fbbe80c5f4c2e6/src/layout_generator.cpp#L15-L58)
loads a 6T bitcell. A corresponding dual-port physical macro with
characterized timing and energy remains unverified.

## Reproduction

Run from the repository root with Bash, Python 3.10+ and the pinned
`depends/asap7_sram_0p0` submodule. Set `DUT` to the emitted two-CU
resource-bounds host. The dependency-free structural tests run in script
CI. The local Icarus comparison covers all 57,344 legal ordered row pairs
against `VectorOperandStore`, plus idle, write-only hold and readback.

```bash
set -eu
M="$PWD/sram/vrf_1r1w"
mkdir -p .artifacts
R=$(mktemp -d "$PWD/.artifacts/vrf.XXXXXXXX")
python3 -B "$M/test_vrf.py"
iverilog -g2012 -DRANDOMIZE_REG_INIT -DRANDOMIZE_DELAY=0 -s vrf_1r1w_tb \
  -o "$R/test.vvp" "$M"/{vrf256x64_model,vrf_1r1w_tb}.sv \
  "$DUT/rtl"/{VectorOperandStore,L2SramArray_32,NativeFourEngineSramModels}.sv
vvp "$R/test.vvp"
```

For the optional OpenFinRAM comparison, use Verilator 5.050. The
one-slice upstream RTL references address bit 8 in both inactive branches
of the slice selectors. Keep the two SELRANGE warnings visible for this
case. The four-slice build uses the default fatal warning policy.

```bash
fin=751afff49d7f6ea6071c366732fbbe80c5f4c2e6
for src in delay_cell.v sram_control.v; do
  curl -fsSL "https://raw.githubusercontent.com/shao-chien-lu/OpenFinRAM/$fin/tech/verilog_dp/$src" -o "$R/$src"
done
for n in 1 4; do
  opts=(-GSLICES=$n)
  if test "$n" = 1; then opts+=(-Wno-fatal); fi
  verilator --binary --timing -j 2 --top-module openfinram_decode_tb "${opts[@]}" \
    --Mdir "$R/model$n" "$M/openfinram_decode_tb.sv" "$R/delay_cell.v" "$R/sram_control.v"
  "$R/model$n/Vopenfinram_decode_tb"
done
```

The GDS tests used gdstk 1.0.3 and KLayout 0.30.1. Omit `--drc` to run
connectivity checks alone. The deck and GDS inputs are digest checked.
Use `--output "$R/core.gds"` for a temporary tapped subarray.

```bash
python3 -m venv "$R/env"
"$R/env/bin/python" -m pip install gdstk==1.0.3
"$R/env/bin/python" -B "$M/layout_tests.py"
deck=ef77f080381cab3993428492a3dcb41044c3f518
curl -fsSL "https://raw.githubusercontent.com/laurentc2/ASAP7_for_KLayout/$deck/drc/drc_ASAP7.lydrc" -o "$R/ref.lydrc"
"$R/env/bin/python" -B "$M/check_tile.py" --drc "$R/ref.lydrc"
"$R/env/bin/python" -B "$M/check_tile.py" --columns --drc "$R/ref.lydrc"
"$R/env/bin/python" -B "$M/check_tile.py" --decoded --drc "$R/ref.lydrc"
"$R/env/bin/python" -B "$M/bank_tests.py"
"$R/env/bin/python" -B "$M/check_banks.py" --drc "$R/ref.lydrc"
"$R/env/bin/python" -B "$M/port_tests.py"
"$R/env/bin/python" -B "$M/check_ports.py" --drc "$R/ref.lydrc"
"$R/env/bin/python" -B "$M/macro_tests.py"
"$R/env/bin/python" -B "$M/check_macro.py" --drc "$R/ref.lydrc" --output "$R/vrf.gds"
"$R/env/bin/python" -B "$M/macro_lef.py" "$R/vrf.gds" --output "$R/vrf.lef"
for aligned in 0 1; do
  docker run --rm --network none --cpus=2 --memory=3g --env VRF_ALIGNED=$aligned \
    -v "$R/vrf.lef:/work/vrf.lef:ro" -v "$M/route_macro.tcl:/work/route_macro.tcl:ro" \
    -w /work --entrypoint openroad opengpgpu/yosys-physical:ebf2d34fabe1 \
    -no_init -no_splash -threads 2 -exit route_macro.tcl
done
```

The electrical tests used Linux x86-64 [ngspice 44.2 with OSDI](https://ngspice.sourceforge.io/osdi.html)
and KLU, [VA-Models v2.2](https://github.com/dwarning/VA-Models/releases/tag/v2.2)
and [ASAP7 model cards](https://github.com/The-OpenROAD-Project/asap7_pdk_r1p7/tree/58d72c9d291e186a77468586ab0c43d8a21eda6a/models/hspice).
The probe checks the input digests and adapts the BSIM-CMG 107 cards to
the available Verilog-A implementation in memory. It substitutes the model
type and omits `version`, `coremod`, `capmod`, `etaqm` and `nseg`.
Results are sensitivity tests of this approximation. Keep upstream model
licenses with the inputs.

```bash
pdk=58d72c9d291e186a77468586ab0c43d8a21eda6a
for corner in TT SS FF; do
  card="7nm_${corner}_160803.pm"
  curl -fsSL "https://raw.githubusercontent.com/The-OpenROAD-Project/asap7_pdk_r1p7/$pdk/models/hspice/$card" -o "$R/$card"
done
curl -fsSL https://github.com/dwarning/VA-Models/releases/download/v2.2/VA-Models-osdilibs.tar.gz -o "$R/models.tgz"
echo "79b4f34ee931bd64cffb7f0be46c48d331988981f6f20b783f9ee75ecac42487  $R/models.tgz" | sha256sum -c -
tar -xzf "$R/models.tgz" -C "$R" osdilibs/bsimcmg.osdi
probe=(python3 -B "$M/probe.py" --models "$R" --osdi "$R/osdilibs")
"${probe[@]}" --corner TT --inventory
for corner in TT SS FF; do
  "${probe[@]}" --corner "$corner" --standby
  "${probe[@]}" --corner "$corner" --phase-standby
  "${probe[@]}" --corner "$corner" --address
  "${probe[@]}" --corner "$corner" --reference-phases
done
```

The interconnect tests also use the gdstk environment and the verified
GDS from the layout tests. The optional `--guess-read-stack` adds a
zero-volt DC solver guess at each read-stack midpoint. It changes no
storage values, transient stimuli or pass limits.

```bash
docker run --rm --network none --entrypoint cat opengpgpu/yosys-physical:ebf2d34fabe1 \
  /OpenROAD-flow-scripts/flow/platforms/asap7/setRC.tcl > "$R/setRC.tcl"
"$R/env/bin/python" -B "$M/check_tile.py" --decoded --output "$R/rows64.gds"
"$R/env/bin/python" -B "$M/route_loads.py" --bank-gds "$R/rows64.gds" \
  --macro-gds "$R/vrf.gds" --layer-rc "$R/setRC.tcl"
rcprobe=("$R/env/bin/python" -B "$M/probe.py" --models "$R" --osdi "$R/osdilibs" --layer-rc "$R/setRC.tcl")
for corner in TT SS FF; do
  for bit in 0 63; do
    opts=(--corner "$corner" --column "$bit")
    if test "$corner$bit" = TT0; then opts+=(--guess-read-stack); fi
    "${rcprobe[@]}" --bank-gds "$R/rows64.gds" --reference-phases "${opts[@]}"
    "${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner "$corner" --column "$bit" --guess-read-stack
  done
done
```

Remove the scratch directory once reproduction is complete. Integration
requires integration-level pin access and power checks, extracted timing
and energy, characterized Liberty views, and a new two-CU synthesis and
functional comparison before the paired 1RW implementation can be replaced.
