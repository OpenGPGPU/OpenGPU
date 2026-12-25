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
  gate. Stages 13 and 28 have five fins per transistor, stages 34, 44
  and 53 have four, and the others have three.
  Taps 13 and 53 set the bitline window. Taps
  44 and 28 start and end the wordline pulse. Capture opens from the
  gated falling edge and closes from tap 34. The bitcells retain their
  SRAM threshold and the remaining peripheral logic uses RVT.

### Layout and area budget

The generator reads the pinned OpenROAD 6T122 write cell, extends it for
the two three-fin read transistors and reflects the result in both axes.
It adds well and substrate contacts, supply straps and end strips.
The default block exposes the 192 bitlines on M2. With `--columns`,
each read bitline terminates in a six-fin precharge PMOS and a sense
inverter on the left. Three three-fin PMOS fingers in the inverter drive
the shared sense track. One two-fin NMOS pulls it low on precharge.
Sharing the remaining two PMOS fingers for precharge keeps the column
width unchanged. The right edge drives each differential pair with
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
opposite clock phases. The slave latch output uses five fins per
transistor. The complement inverter uses a four-fin PMOS and a six-fin
NMOS. Both outputs drive the four banks. Control power feeds the registers through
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
2,534 physical channels with 8,150 fins. The full layout has 149,734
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
two parallel fingers and each write NAND transistor uses two. Final row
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
4 fF per bitline before wire modeling, 14/26 fF per read/write wordline,
26/72 fF on the read/write selects and 2 fF at the output. The omitted
columns retain their original read-select budget even with smaller
precharge gates. The simulated column uses the new transistor sizes.
The default test uses a 1 ns clock, 50% duty cycle, 12 ps input edges, data stable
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

### Input timing

An isolated input test exercises all 12 changes of one two-bit row
predecoder. Both inputs settle 168 ps before the start of the rising
clock edge and return to their previous values starting 50 ps after
that edge starts. All four active-low registered terms matched at
+150 and +850 ps for TT, SS and FF. The same two waveforms drive the
clock gate's read and write enables. Its first stage drives the first
LVT inverter and the capture gate with the other input held low.
The first stage maintained its expected level from +45 to +490 ps and
returned high by +850 ps for 120 checks per corner including the
address checks. The inverted clock load represents the 94 other input
flops.

The extended test adds both enable flops, one data flop, its complement
inverter and the four pairs of write NAND loads with write select low.
It keeps 78 fF on CLKB for the 91 omitted flops. Column 0 adds 30 loads
from M3–M5, including 58.141 fF on CLKB and 4.803/4.847 fF on the two
write buses. The same pair of ideal waveforms drives the row predecoder
and the enables. DIN follows the low address bit. The test checks the
worst level of all eight registered or buffered outputs throughout
+150 to +850 ps and retains the two gate checks per transition.

With the original 48-fin clock inverter, three-fin data output and
four-fin complement inverter, 36 of the 120 SS checks failed at 168 ps
setup and 50 ps hold. The selected predecode term could change after
the falling edge, and data took too
long to settle. The wider clock inverter fits in the existing control
row. The five-fin data drivers fit in the original bit pitch.
The symmetric five-fin circuit passed the same 120 checks at all three corners.

With the default 12 ps ramps the sweep varies one interval at a time
on a 2 ps grid. Setup is the
time from the end of the 12 ps input transition to the start of the
clock rise. Hold runs from the same clock start to the start of the
reverse transition. A sweep stops on a simulation error. Only complete
transients with out-of-range voltages count as failing samples.

| Corner | Setup fail / pass at 50 ps hold | Hold fail / pass at 168 ps setup |
|---|---:|---:|
| TT | 12 / 14 ps | 2 / 4 ps |
| SS | 20 / 22 ps | 4 / 6 ps |
| FF | 6 / 8 ps | 2 / 4 ps |

Column 0 used a 2 ps transient step for TT and SS. The FF sweep used
1 ps because 4 ps setup did not converge at the coarser step. With
both intervals tightened together to 32 ps setup and 16 ps hold,
columns 0 and 63 passed all 720 checks across TT, SS and FF at a
1 ps step. The table brackets sampled transitions for this fixture.
The measurements do not establish independent pin limits, arbitrary
input skew, metastability margin or Liberty constraints. The checks use one
row pair, correlated input transitions and an ideal clock source.

### Clock slew and the complementary write bus

`--clock-slew-ps` sets the duration of each full linear CLK ramp.
The rising and falling 50% crossings stay 500 ps apart. The reference for
all existing sample times, setup and hold stays 6 ps before the rising
midpoint, where the original 12 ps ramp starts. Data ramps stay at 12 ps.
At the longest supported ramp of 60 ps the next edge starts at +976 ps,
after the +975 ps precharge sample.

At SS with 32 ps setup, 16 ps hold and a 48 ps clock ramp, the
five-fin PMOS and five-fin NMOS left DINB above its 126 mV low limit
on five transitions at each end of the array. Changing the split to
four and six fins keeps ten fins per inverter, the same contacts and
the same macro outline. The top row needs another 27 nm of NSELECT
above the driver, inside that outline.

| SS column | Original DINB low max (mV) | Revised low max (mV) | Revised high min (mV) |
|---|---:|---:|---:|
| 0 | 152.2 | 93.95 | 541.19 |
| 63 | 151.6 | 93.50 | 541.84 |

The high level must reach at least 504 mV. The smallest observed margins
are 32.05 mV low and 37.19 mV high. These levels cover +150 to +850 ps
in the loaded input fixture with the write selects low. At 32 ps setup
and 16 ps hold both columns passed 120 checks each for 6, 12, 24 and
48 ps ramps at TT, SS and FF (2,880 checks).

At 60 ps CLK slew and the same 32 ps setup, a 16 ps hold failed
16 of 120 checks per SS column, including the read and write enables.
At 32 ps hold both SS columns passed. In this case DINB reached at
most 97.31 mV low and at least 537.67 mV high. These are sampled
operating points with correlated inputs.

### Inverted clock driver

The isolated comparison keeps a fixed 142.140 fF on each output,
including a 58.140 fF metal budget and 84 fF for 98 input flops.
It measures the second 1 ns cycle with 12 ps edges and a 0.25 ps step. Delays are
measured between the 50% crossings of CLK and CLKB. Energy covers only
the inverter supply. Input charge integrates the ideal CLK source over
the rising half-cycle and excludes the rest of the clock tree.

| Corner | Fins per device | CLKB fall (ps) | CLKB rise (ps) | Supply (fJ/cycle) | Input charge (fC) |
|---|---:|---:|---:|---:|---:|
| TT | 48 | 34.67 | 41.00 | 71.130 | 3.713 |
| TT | 128 | 15.49 | 17.98 | 73.298 | 9.902 |
| SS | 48 | 51.82 | 65.46 | 57.504 | 2.912 |
| SS | 128 | 22.27 | 27.46 | 59.185 | 7.765 |
| FF | 48 | 24.91 | 27.79 | 86.317 | 4.897 |
| FF | 128 | 11.52 | 12.72 | 89.116 | 13.061 |

The TT driver spends 3.05% more supply energy and needs 2.67 times the
input charge at 12 ps. Lengthening the ramp to 48 ps delays both
CLKB crossings by about 9 ps. The isolated TT driver then uses
72.670 fJ per cycle and draws 9.902 fC on the rising input. An integrated
clock tree still needs evaluation. The column simulation already
includes the inverter supply energy.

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

`--macro-gds` additionally traces M3–M5 in the single-clock GDS. It
subtracts the shared metal already counted in the four banks and maps
the physical column onto the single-column transient. This adds 265
lumped loads per slice, including 58.882 fF on CLK, 58.141 fF on CLKB
and 18.582 fF on the wordline pulse control. The existing estimates
for omitted clock and latch loads remain in the circuit. Ideal external
sources still exclude their drive energy from the supply measurements.

The [previous design and its unloaded and bank-only results](https://github.com/OpenGPGPU/OpenGPU/blob/314b5babd2fe732dfbbd771698bdf3f8fa0b4f25/sram/vrf_1r1w/README.md#interconnect-sensitivity)
use an RVT delay line and a two-fin sense inverter. With the M3–M5
buses, SS column 0 missed the +550 ps discharge limit (409.6 mV versus
126 mV), the +600 ps capture minimum (343 mV versus 504 mV) and the
+975 ps precharge check. The new layout advances wordline activation
and capture and moves two PMOS fingers from precharge to sense.

### Full-depth read and write tests

With the revised DINB driver alone, both SS columns passed at 24 ps
but failed ten capture checks each at 48 ps. The lowest CAP at +600 ps
fell from 539.2 to 501.2 mV, below the 504 mV minimum. To speed up CAP,
the later SAMPLE signal now drives the series NMOS nearest the NAND
output. The CAPB inverter uses 18 fins per transistor instead of 24.
The wider drivers at taps 13 and 28 advance wordline release.

This change left too little time for the first FF read at column 63
with a 12 ps clock ramp. On the symmetric bank driver the first read
wordline fell at +648.96 ps and +648.39 ps with 0.5 and 0.25 ps steps,
respectively. Both missed the +650 ps lower limit. Reducing only
the pull-down to 24 fins delayed release but the read wordline rose
at +188.06 ps with a 0.25 ps step, before the +190 ps limit.
Each read bank now uses ten active fingers with three PMOS fins and
two NMOS fins each. The M2 output track retains the twelve-finger
gate's pin position. The write driver and macro boundary are unchanged.

Times use the same reference as the input tests, 6 ps before the rising
CLK midpoint. The full-depth tests keep the default 168 ps input setup.
Both TT columns and SS column 0 used a zero guess at the read-stack
midpoint. FF column 0 used a high CLKB guess. SS and FF column 63
used no DC guesses. The guesses apply only during the initial solve.
Any simulator warning invalidates a run, even if ngspice exits successfully.

Each row takes the worst value of each measurement over columns 0 and 63.
Output time is the latest first crossing of 80% on a rise or 20% on a fall.
The two margins are the minimum intervals from wordline deassertion and
read latch closure to release of the associated bitlines.

All 12 combinations passed 863 checks each at a 2 ps maximum step.
Times and ramp durations in the table are in ps.

| Corner | CLK ramp | Latest wordline | Latest output | Wordline margin | Capture margin | Wordline falls |
|---|---:|---:|---:|---:|---:|---:|
| TT | 12 | 274.9 | 608.4 | 65.8 | 98.7 | 701.0–717.2 |
| TT | 48 | 280.4 | 616.6 | 65.7 | 98.6 | 708.9–725.1 |
| SS | 12 | 386.3 | 663.5 | 90.2 | 142.4 | 787.7–804.1 |
| SS | 48 | 393.7 | 672.3 | 90.3 | 142.4 | 796.4–812.8 |
| FF | 12 | 215.8 | 578.2 | 52.3 | 74.9 | 655.4–671.1 |
| FF | 48 | 219.4 | 584.7 | 52.4 | 75.0 | 661.6–677.3 |

Across both SS columns and ramps, the discharged read bitline reached
at most 74.5 mV and the high sense output at least 570.6 mV at +550 ps.
The minimum CAP voltage at +600 ps was 521.1 mV, above the 504 mV limit.
The precharged bitline reached at least 613.5 mV at +975 ps.
The 650–815 ps wordline fall window has little margin. The earliest
FF fall clears the lower limit by 5.4 ps and the latest SS fall clears
the upper limit by 2.2 ps at the tabulated step.

At a 1 ps maximum step, both end columns passed all 863 checks again
at SS with 48 ps ramps and FF with 12 ps ramps. Across those columns
wordlines fell at +793.5 to +809.9 ps for SS and +652.7 to +668.4 ps
for FF. The earliest FF rise was +194.1 ps at column 63.

For FF with 12 ps ramps, `--wordline-cycles N` keeps the full circuit
and original stimulus and checks both wordline edges on every active
port during the first N cycles. The shortened runs do not check
subsequent accesses, stored data or energy.

| Column | Cycles | Step (ps) | Earliest rise (ps) | Earliest fall (ps) |
|---|---:|---:|---:|---:|
| 0 | 6 | 0.5 | 193.06 | 651.10 |
| 0 | 6 | 0.25 | 192.22 | 650.53 |
| 63 | 7 | 0.5 | 191.78 | 654.14 |
| 63 | 7 | 0.25 | 190.93 | 653.57 |

All 96 crossings passed the original windows, 190 ≤ rise < 530 ps
and 650 ≤ fall < 815 ps. The first column 63 read at a 0.25 ps step
ran from +191.37 to +653.86 ps. The seventh cycle had an earlier
read. The earliest fall was a write at column 0 in the sixth cycle.
Its 0.53 ps clearance is smaller than the change between the two
steps. These samples cannot establish timing margin.

Energy is rail voltage times integrated current for 1 ns starting
50 ps before each edge. The column rail supplies 256 cells, their bitline
circuits and the output latch. The control rail includes the pulse generator,
row logic and one data register. Peak energy covers the seven concurrent
operations. The second idle cycle holds all input signals except CLK steady.

| Corner | CLK ramp (ps) | Peak column (fJ) | Peak controls (fJ) | Second idle controls (fJ) |
|---|---:|---:|---:|---:|
| TT | 12 | 8.260 | 454.411 | 66.248 |
| TT | 48 | 8.257 | 454.681 | 66.207 |
| SS | 12 | 6.000 | 351.322 | 55.858 |
| SS | 48 | 5.941 | 351.499 | 55.756 |
| FF | 12 | 10.820 | 595.904 | 81.607 |
| FF | 48 | 10.794 | 600.099 | 82.307 |

At TT column 0 with a 12 ps ramp, compared with the
[previous write and capture circuits](https://github.com/OpenGPGPU/OpenGPU/blob/ff91be36da8bb7a2bd4e8d1cf23c2ee6294e96c7/sram/vrf_1r1w/README.md#interconnect-sensitivity),
the latest output moved from +605.4 to +608.4 ps. Peak control energy
fell 0.482% from 456.609 to 454.407 fJ. Second idle control energy rose
from 66.246 to 66.248 fJ. These values exclude the cost of driving CLK.

These are sensitivity models. They omit resistance in local branches,
vias and shared buses, coupling, wiring inside control gates and supply
drop. Full-width switching, extracted timing and energy, independent
slew and load sweeps, variation, retention, macro leakage and workload power remain
unqualified. The 1 ns stimulus does not establish a clock rating.

### Idle power of the changed circuits

The isolated pulse generator test holds both enables and CLK low and
CLKB high. Alternating high and low voltage guesses initialize the
DC solve. After the solver releases them, the test checks all 53 stages
and all three pulse outputs for each circuit. The supply feeds the clock
gate, delay line and pulse gates. The reference uses the previous RVT chain with taps
46 and 32 for the wordline and 5 and 36 for capture.

The column test connects 64 cells to the actual precharge, sense and
write devices. It holds both selects, DIN and all wordlines low and
DINB high. The supply also powers the cells and DINB. The reference
uses an eight-fin precharge and a two-fin sense inverter. Separate DC
solves for columns and pulse generators avoid disturbing the storage
state during convergence. The solver releases the initial bitline and
cell voltage guesses before checking all three bitlines, the sense
output and both nodes of every cell.

| Corner | Generator (nW) old → new | Column Q=0 (nW) old → new | Column Q=1 (nW) old → new | Increase for 64 macros (µW) |
|---|---:|---:|---:|---:|
| TT | 2.7715 → 17.4502 | 3.2101 → 3.2883 | 3.2944 → 3.3726 | 2.22 |
| SS | 43.3538 → 199.2885 | 9.9273 → 11.6587 | 10.6687 → 12.4002 | 38.35 |
| FF | 1.8688 → 8.9857 | 5.6904 → 5.7165 | 5.7759 → 5.8020 | 0.88 |

The estimate adds one pulse generator change and 256 times the larger
column change per macro. It compares two revisions of the 1R1W circuit
under static bias. The following driver tests, other circuitry, running
clocks and the incumbent 1RW pair are outside this estimate.

The read test powers the four bank pulse gates and the shared CAP and
CAPB gates together. It holds REQ, SAMPLE, FIRE and the four bank
selects low and verifies all six outputs. The reference uses the
original CAP input order, a 24-fin CAPB inverter and symmetric 48-fin
bank drivers. These are unloaded static measurements per macro.

| Corner | Reference (nW) | Revised (nW) |
|---|---:|---:|
| TT | 3.5324 | 2.6146 |
| SS | 60.7730 | 42.4280 |
| FF | 2.2153 | 1.8119 |

The DINB test isolates the write complement inverter. It ties the input
to ground or to the measured supply, checks the opposite output level
and includes the high input clamp current. The two states move in
opposite directions. Workload power depends on data occupancy and switching.

| Corner | D=0, 5/5 → 4/6 fins (nW) | D=1, 5/5 → 4/6 fins (nW) |
|---|---:|---:|
| TT | 0.0547 → 0.0653 | 0.0581 → 0.0473 |
| SS | 0.4054 → 0.4859 | 1.2390 → 0.9920 |
| FF | 0.0597 → 0.0713 | 0.0215 → 0.0183 |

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
# Limit OpenMP even on installations whose spinit sets more threads.
export OMP_THREAD_LIMIT=1
probe=(python3 -B "$M/probe.py" --models "$R" --osdi "$R/osdilibs")
"${probe[@]}" --corner TT --inventory
for corner in TT SS FF; do
  "${probe[@]}" --corner "$corner" --standby
  "${probe[@]}" --corner "$corner" --idle-power phases
  "${probe[@]}" --corner "$corner" --idle-power column
  "${probe[@]}" --corner "$corner" --idle-power dinb
  "${probe[@]}" --corner "$corner" --idle-power read
  "${probe[@]}" --corner "$corner" --address
  for slew in 6 12 24 48; do
    "${probe[@]}" --corner "$corner" --clock-power --step-ps 0.25 --clock-slew-ps "$slew"
  done
done
```

The interconnect tests also use the gdstk environment and the verified
GDS from the layout tests. The optional `--guess-read-stack` adds a
zero-volt DC solver guess at each read-stack midpoint. `--guess-clkb`
starts CLKB at the supply voltage for the DC solve while CLK is low.
Neither hint forces a transient voltage or changes the stored bits.

```bash
docker run --rm --network none --entrypoint cat opengpgpu/yosys-physical:ebf2d34fabe1 \
  /OpenROAD-flow-scripts/flow/platforms/asap7/setRC.tcl > "$R/setRC.tcl"
"$R/env/bin/python" -B "$M/check_tile.py" --decoded --output "$R/rows64.gds"
"$R/env/bin/python" -B "$M/route_loads.py" --bank-gds "$R/rows64.gds" \
  --macro-gds "$R/vrf.gds" --layer-rc "$R/setRC.tcl"
rcprobe=("$R/env/bin/python" -B "$M/probe.py" --models "$R" --osdi "$R/osdilibs" --layer-rc "$R/setRC.tcl")
for corner in TT SS FF; do
  step=2
  if test "$corner" = FF; then step=1; fi
  "${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner "$corner" --column 0 --input-sweep --step-ps "$step"
  for bit in 0 63; do
    opts=(--corner "$corner" --column "$bit")
    for slew in 6 12 24 48; do
      "${rcprobe[@]}" --macro-gds "$R/vrf.gds" "${opts[@]}" --input-window 32 16 --step-ps 1 --clock-slew-ps "$slew"
    done
    case "$corner$bit" in
      SS63|FF63) ;;
      FF0) opts+=(--guess-clkb) ;;
      *) opts+=(--guess-read-stack) ;;
    esac
    for slew in 12 48; do
      "${rcprobe[@]}" --macro-gds "$R/vrf.gds" "${opts[@]}" --clock-slew-ps "$slew"
    done
  done
done
for bit in 0 63; do
  ss=()
  ff=()
  if test "$bit" = 0; then ss=(--guess-read-stack); ff=(--guess-clkb); fi
  "${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner SS --column "$bit" --clock-slew-ps 48 --step-ps 1 "${ss[@]}"
  "${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner FF --column "$bit" --clock-slew-ps 12 --step-ps 1 "${ff[@]}"
done
for step in 0.5 0.25; do
  "${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner FF --column 63 --clock-slew-ps 12 \
    --step-ps "$step" --wordline-cycles 7 --timeout 8100
  "${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner FF --column 0 --clock-slew-ps 12 \
    --step-ps "$step" --wordline-cycles 6 --guess-clkb --timeout 8100
done
```

For the 60 ps boundary use both `--column 0` and `--column 63` in
the input command with `--corner SS --clock-slew-ps 60 --step-ps 1`.
Expect a voltage failure with `--input-window 32 16` and a pass with
`--input-window 32 32`. To reproduce the original DINB failure, use
the parent of the write driver change with the same clock option.
To reproduce the SS capture failure, use the parent of the capture
change and the full-depth command with 24 and 48 ps ramps. For the
early FF read release, use the symmetric 48/48-fin driver with the
capture changes and `--guess-read-stack`. In the column 63 deck with a
12 ps ramp keep only the `m1_rdn` measurement, stop at 2000 ps and
subtract the 1200 ps reference from the crossing time. For the early
rise use the 48/24-fin driver immediately before the ten-finger change
with `--wordline-cycles 2` and no DC guesses. Regenerate the matching
GDS for each comparison.

Remove the scratch directory once reproduction is complete. Integration
requires integration-level pin access and power checks, extracted timing
and energy, characterized Liberty views, and a new two-CU synthesis and
functional comparison before the paired 1RW implementation can be replaced.
