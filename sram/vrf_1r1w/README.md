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
2,462 physical channels with 8,002 fins. The full layout has 149,662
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

The [earlier bank drivers](https://github.com/OpenGPGPU/OpenGPU/blob/3cff3978817f10e7e51c21b1568575324724775a/sram/vrf_1r1w/README.md#full-depth-read-and-write-tests)
used 30 PMOS and 20 NMOS fins per read bank and 48 of each per write
bank. With 12 ps clock edges at FF and a 0.25 ps maximum step, the
earliest rise and fall were 190.93 and 650.53 ps. Shortening the clock
edges to 6 ps exposed two early read assertions at column 63 and four
early write releases at column 0. The earliest crossings were 189.74
and 649.20 ps. The windows remain 190 ≤ rise < 530 ps and
650 ≤ fall < 815 ps.

Each read bank now uses five parallel fingers with five PMOS and four
NMOS fins per finger. Each write bank uses eight four-fin fingers for
both devices. The new gates retain the M2 output positions and the
original twelve-finger footprint. The macro LEF is unchanged.

Times use the same reference as the input tests, 6 ps before the rising
CLK midpoint. The full-depth tests keep the default 168 ps input setup.
Any simulator warning invalidates a run. Guesses apply only to the
initial DC solve. The transient checks use full-depth cells for the
selected bit and lumped loads for the remaining 63 bits.

Both TT columns and SS column 0 used a zero guess at the read-stack
midpoint. FF column 0 used a high CLKB guess. SS and FF column 63
used no DC guesses. Each of the 16 full runs passed 863 checks.

Each row combines the extremes from columns 0 and 63. All values
after the corner are in ps. Output time is the latest first crossing
of 80% on a rise or 20% on a fall. The two margins are the minimum
intervals from wordline release and latch closure to bitline release.

| Corner | CLK ramp | Max step | Wordline rises | Wordline falls | Latest output | Wordline margin | Capture margin |
|---|---:|---:|---:|---:|---:|---:|---:|
| TT | 12 | 2 | 259.6–277.6 | 702.4–718.5 | 608.4 | 66.5 | 98.7 |
| TT | 48 | 2 | 265.0–283.0 | 710.3–726.4 | 616.6 | 66.5 | 98.6 |
| SS | 12 | 2 | 370.3–390.4 | 789.4–805.8 | 663.5 | 91.4 | 142.4 |
| SS | 48 | 2 | 377.6–397.8 | 798.2–814.5 | 672.3 | 91.5 | 142.4 |
| FF | 12 | 2 | 200.1–217.6 | 656.4–672.1 | 578.2 | 52.9 | 74.9 |
| FF | 48 | 2 | 203.7–221.1 | 662.6–678.3 | 584.7 | 52.9 | 75.0 |
| SS | 48 | 1 | 373.2–393.5 | 795.3–811.6 | 672.1 | 88.8 | 140.4 |
| FF | 6 | 1 | 195.0–212.4 | 652.2–667.9 | 576.3 | 50.9 | 73.4 |

Across the SS runs the discharged read bitline reached at most 83.5 mV
and the high sense output at least 541.0 mV at +550 ps. Minimum CAP at
+600 ps was 521.1 mV against the 504 mV limit. Precharge at +975 ps
reached at least 613.5 mV. With 48 ps ramps the latest wordline fall
was +814.52 ps at a 2 ps step, only 0.48 ps inside the window.

With 6 ps ramps and a 0.25 ps maximum step at FF,
`--wordline-cycles N` checks both edges on each active port during
the first N cycles of the same stimulus. All 48 crossings passed.
These shortened runs omit subsequent operations, data and energy.

| Column | Cycles | Active pulses | Earliest rise (ps) | Earliest fall (ps) |
|---|---:|---:|---:|---:|
| 0 | 6 | 11 | 192.75 | 650.17 |
| 63 | 7 | 13 | 191.81 | 651.65 |

The earliest write release has just 0.17 ps of clearance. At SS the
latest fall shifts from 814.52 to 811.60 ps when the step changes from
2 to 1 ps. This 2.92 ps shift exceeds the smaller clearance in either
corner. The tests do not establish a timing margin.

Energy is supply voltage times integrated current for 1 ns starting
50 ps before each edge. The column rail supplies 256 cells, their bitline
circuits and the output latch. The control rail includes the pulse generator,
row logic and one data register. Peak energy covers the seven concurrent
operations. The second idle cycle holds all inputs except CLK steady.
The table uses the 2 ps step and the larger energy from the two columns.

| Corner | CLK ramp (ps) | Peak column (fJ) | Peak controls (fJ) | Second idle controls (fJ) |
|---|---:|---:|---:|---:|
| TT | 12 | 8.254 | 453.022 | 66.248 |
| TT | 48 | 8.250 | 453.284 | 66.206 |
| SS | 12 | 6.000 | 350.288 | 55.838 |
| SS | 48 | 5.949 | 350.466 | 55.735 |
| FF | 12 | 10.816 | 593.870 | 81.606 |
| FF | 48 | 10.808 | 598.154 | 82.306 |

At TT with 12 ps ramps the latest output stayed at +608.4 ps.
Relative to the previous bank drivers, peak control energy fell
from 454.411 to 453.022 fJ (0.31%). Second idle control energy
stayed at 66.248 fJ. The energy excludes the cost of driving CLK.

These are sensitivity models. They omit resistance in local branches,
vias and shared buses, coupling, wiring inside control gates and supply
drop. Arbitrary data, extracted timing and energy, independent
slew and load sweeps, variation, retention and workload power remain
unqualified. The 1 ns stimulus does not establish a clock rating.

### Full-width standby power

The 142,432-transistor schematic holds CLK, both enables, DIN and both
addresses low. All 16,384 cells and the output latches hold the indicated
value. A temporary voltage guess enables behavioral currents between
each storage node and its intended rail during initialization. When
ngspice releases the guess, a resistor returns the control node to zero.
At SS and FF, extra guesses initialize the internal nodes of the
decoder and pulse logic, including the series devices in disabled wordline
gates. These guesses are also released before the measurements.
The checker requires exactly zero control voltage, so all initialization
currents vanish at the measured operating point.

The probe checks 34,639 voltages against the 20% rail tolerance, including
both nodes of every bitcell, all wordlines, bitlines, sense outputs and
data outputs. Missing measurements, warnings or invalid supply currents
fail the run. Power is in µW. The last column multiplies the two measured
totals by the proposed 64 instances. It covers only the two uniform data
patterns.

| Corner | V | °C | Core Q=0 | Control Q=0 | Total Q=0 | Core Q=1 | Control Q=1 | Total Q=1 | 64 macros |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| TT | 0.70 | 25 | 0.8528 | 0.1883 | 1.0411 | 0.8771 | 0.1883 | 1.0654 | 66.63–68.19 |
| SS | 0.63 | 100 | 3.1163 | 3.0710 | 6.1874 | 3.3375 | 3.0710 | 6.4086 | 395.99–410.15 |
| FF | 0.77 | 0 | 1.4726 | 0.1207 | 1.5933 | 1.4970 | 0.1207 | 1.6177 | 101.97–103.53 |

The DC test excludes clock activity, external pin drivers, local variation
and supply drop. The incumbent 1RW Liberty files declare zero leakage.
A comparison needs equivalent transistor models and bias conditions.

### Switching with uniform data

With ideal wiring, identical columns see identical inputs, addresses
and stored values at every row. `uniform.py` represents the 64 columns
by one column with an ngspice device multiplier of 64. It scales the
bitcells, bitline circuits, data flops, complement drivers, output
latches and 2 fF output loads. The clock, row decode, pulse and capture
drivers appear once. Their loads come from the actual transistor gates.
This model omits the lumped loads for the 63 absent columns, wire RC,
numerical shunts and external pin drivers. It assumes identical devices.

For a direct check the first three operations drive two columns, once
explicitly and once with multiplier two. The comparison includes 557
voltages, 26 crossings and six integrated rail currents on the shared
circuit and representative column. At each of TT, SS and FF, all
589 readings matched at ngspice print precision.
The two-column load is too small for macro timing qualification.
At TT both versions expose the same read pulses at 188.05–650.31 ps and
187.71–649.71 ps, outside the macro window. Five pulses were early
at FF and none were outside the window at SS. Across the six static
cases the largest difference between the estimated and fully expanded
total power was 1 pW at the reported precision.

The transient uses 12 ps clock ramps, a 2 ps maximum step and the
same 14 operations as the loaded column. Energy in fJ sums both rails
within each 1 ns interval. The peak covers simultaneous reads and
writes. The mean includes all 14 cycles. The second idle cycle keeps
CLK running. Only runs passing all 863 checks contribute energy results.

| Corner | Wordline rise (ps) | Wordline fall (ps) | Peak (fJ) | Mean (fJ) | Second idle (fJ) |
|---|---:|---:|---:|---:|---:|
| TT | 193.29–198.43 | 654.37–661.08 | 702.395 | 387.804 | 15.111 |
| SS | 261.87–269.70 | 710.50–718.23 | 521.654 | 288.026 | 16.812 |
| FF | 156.52–160.90 | 624.42–631.29 | — | — | — |

At FF all 19 active wordline pulses asserted before 190 ps and
released before 650 ps. The checker rejects this run. The loaded
single-column model passes at the same corner and clock slew. The two
models differ in both interconnect and the loads on shared drivers.
The disagreement calls for extracted timing over a range of loads.

This experiment measures an idealized data pattern. It cannot establish
post-layout energy, a workload average, a clock rating or power savings
over the paired 1RW implementation.

### Switching with lumped metal capacitance

The same uniform data test can include the capacitance of the verified
GDS while keeping all wire resistance at zero. The four banks each
contribute 348 routes. The 730 upper-level wire loads exclude metal
already counted in those banks. The model includes 24 internal gate
nodes, such as the inverter input of each bank pulse driver.

The deck sums the capacitances of private bitlines and data buses
across all 64 bits. It counts each shared wire once per physical
occurrence. All 813 resulting loads sum to 5,793.423 fF, including
58.882 fF on CLK and 58.141 fF on CLKB. The electrical loads of all 64
columns still come from the transistor model. The output load remains
2 fF per bit. The test excludes external pin driver energy.

At a 12 ps clock ramp and 2 ps maximum step, all three 14-cycle
transients passed all 863 checks. Times in ps span 19 active pulses.
Energy in fJ uses the same two rails and cycle definitions as the
ideal-wire test.

| Corner | Wordline rise (ps) | Wordline fall (ps) | Peak (fJ) | Mean (fJ) | Second idle (fJ) |
|---|---:|---:|---:|---:|---:|
| TT | 247.00–251.90 | 696.00–702.54 | 1,134.992 | 640.110 | 46.228 |
| SS | 346.87–356.38 | 775.49–783.14 | 851.766 | 492.641 | 41.870 |
| FF | 193.12–196.50 | 653.20–659.78 | 1,501.689 | 856.861 | 59.044 |

The 2 ps step hides early edges at FF. A shorter run keeps the same
stimulus, load and fixed clock midpoints. It measures the write in the
first cycle and the read and write in the second cycle. Each range in
the table is an assertion and release time in ps for one wordline.
The limits remain 190 ≤ rise < 530 ps and 650 ≤ fall < 815 ps.

| CLK ramp (ps) | Max step (ps) | Cycle 1 write | Cycle 2 read | Cycle 2 write | Failed pulses |
|---:|---:|---:|---:|---:|---:|
| 12 | 2 | 196.22–655.10 | 194.25–659.45 | 196.36–655.40 | 0/3 |
| 6 | 2 | 195.02–653.81 | 193.08–658.07 | 195.22–654.03 | 0/3 |
| 12 | 0.5 | 190.33–650.89 | 188.00–655.16 | 190.47–651.08 | 1/3 |
| 6 | 0.5 | 189.15–649.54 | 186.81–653.81 | 189.28–649.74 | 3/3 |
| 6 | 0.25 | 188.35–649.00 | 185.95–653.26 | 188.48–649.19 | 3/3 |

At a fixed 12 ps ramp, reducing the step from 2 to 0.5 ps advances the
read assertion by 6.25 ps. At a fixed 0.5 ps step, reducing the ramp
from 12 to 6 ps advances it by another 1.19 ps. The 0.25 ps step
reproduces all three failures. The earliest read assertion precedes the
lower limit by 4.05 ps and the earliest write release by 1.00 ps.
The short runs cover only the three pulses. The FF energy row describes the 2 ps run
and cannot establish energy at a qualified operating point.

The summed private capacitances give each equivalent column the mean
metal load. This approximation loses the differences between physical
bit positions. It omits distributed resistance, coupling, via parasitics,
device variation and supply drop. A clock rating and power comparison
still require extraction and characterization.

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
CAPB gates together. The write test isolates the four write pulse gates.
Both hold all inputs low and check the DC output levels. Both references
use symmetric 48-fin bank drivers. The read reference also uses the
original CAP input order and a 24-fin CAPB inverter. These are unloaded
static measurements of just those gates, in nW per macro.

| Corner | Reference read + capture | Read + capture | Reference write | Write |
|---|---:|---:|---:|---:|
| TT | 3.5324 | 2.3903 | 2.7869 | 2.0436 |
| SS | 60.7730 | 37.4797 | 50.3441 | 34.4841 |
| FF | 2.2153 | 1.7366 | 1.6304 | 1.3548 |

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
  for bit in 0 1; do
    "${probe[@]}" --corner "$corner" --macro-standby "$bit" --timeout 7000
  done
  "${probe[@]}" --corner "$corner" --idle-power phases
  "${probe[@]}" --corner "$corner" --idle-power column
  "${probe[@]}" --corner "$corner" --idle-power dinb
  "${probe[@]}" --corner "$corner" --idle-power read
  "${probe[@]}" --corner "$corner" --idle-power write
  "${probe[@]}" --corner "$corner" --address
  for slew in 6 12 24 48; do
    "${probe[@]}" --corner "$corner" --clock-power --step-ps 0.25 --clock-slew-ps "$slew"
  done
done

uniform=(python3 -B "$M/uniform.py" --models "$R" --osdi "$R/osdilibs" --timeout 7000)
for corner in TT SS FF; do
  for bit in 0 1; do
    "${uniform[@]}" --corner "$corner" --standby "$bit"
  done
  "${uniform[@]}" --corner "$corner" --compare-pair
done
for corner in TT SS; do
  "${uniform[@]}" --corner "$corner"
done
```

To reproduce the early wordlines with ideal wires, run the following
check separately. It exits with a timing error for all 19 active pulses.

```bash
"${uniform[@]}" --corner FF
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
metal=("$R/env/bin/python" -B "$M/uniform.py" --models "$R" --osdi "$R/osdilibs"
       --macro-gds "$R/vrf.gds" --layer-rc "$R/setRC.tcl" --timeout 7000)
for corner in TT SS FF; do
  "${metal[@]}" --corner "$corner"
done
"${metal[@]}" --corner FF --clock-slew-ps 6 --step-ps 2 --wordline-cycles 2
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
      "${rcprobe[@]}" --macro-gds "$R/vrf.gds" "${opts[@]}" --clock-slew-ps "$slew" --timeout 9100
    done
  done
done
for bit in 0 63; do
  ss=()
  ff=()
  if test "$bit" = 0; then ss=(--guess-read-stack); ff=(--guess-clkb); fi
  "${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner SS --column "$bit" --clock-slew-ps 48 --step-ps 1 --timeout 9100 "${ss[@]}"
  "${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner FF --column "$bit" --clock-slew-ps 6 --step-ps 1 --timeout 9100 "${ff[@]}"
done
"${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner FF --column 63 --clock-slew-ps 6 \
  --step-ps 0.25 --wordline-cycles 7 --timeout 9100
"${rcprobe[@]}" --macro-gds "$R/vrf.gds" --corner FF --column 0 --clock-slew-ps 6 \
  --step-ps 0.25 --wordline-cycles 6 --guess-clkb --timeout 9100
```

Run each of these short FF checks separately to reproduce the timing
failures with lumped metal loads. Each reports all three pulses and
returns a nonzero status when an edge misses the window.

```bash
"${metal[@]}" --corner FF --clock-slew-ps 12 --step-ps 0.5 --wordline-cycles 2
"${metal[@]}" --corner FF --clock-slew-ps 6 --step-ps 0.5 --wordline-cycles 2
"${metal[@]}" --corner FF --clock-slew-ps 6 --step-ps 0.25 --wordline-cycles 2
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
GDS for each comparison. To reproduce the 6 ps violations, run the
two short FF commands with the earlier bank drivers linked above.

Remove the scratch directory once reproduction is complete. Integration
requires integration-level pin access and power checks, extracted timing
and energy, characterized Liberty views, and a new two-CU synthesis and
functional comparison before the paired 1RW implementation can be replaced.
