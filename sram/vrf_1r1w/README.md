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
  gate. Stage 13 uses five fins per transistor. Stages 28, 29, 34, 46
  and 53 use four each. The others use three. Taps 13 and 53 set the
  bitline window. Taps 46 and 28 start and end the wordline pulse.
  Capture opens from the gated falling edge and closes from tap 34.
  The four write pulse output inverters also use LVT. The bitcells
  retain their SRAM threshold. The remaining peripherals use RVT.

### Layout and area budget

The generator reads the pinned OpenROAD 6T122 write cell, extends it for
the two three-fin read transistors and reflects the result in both axes.
It adds well and substrate contacts, supply straps and end strips.
The default block exposes the 192 bitlines on M2. With `--columns`,
each read bitline terminates in an eight-fin precharge PMOS and a sense
inverter on the left. Three four-fin PMOS fingers drive the shared sense
track. One two-fin NMOS pulls it low on precharge. Two more four-fin
PMOS fingers precharge the read bitline within the same column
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
contacts. The LVT mask must cover exactly the 52 delay inverters and
four write pulse output inverters, including their outer fins. The
1,120 logical control transistors use 2,462 physical channels with
7,938 fins. The full layout has 149,662 physical channels.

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

### Register manager comparison

`VectorOperandStore1R1W.sv` connects eight slices by the signal names of
the generated LEF. On a copy of the two-CU host RTL at `0a0dbf2a2`,
`check_manager.py` substitutes this module at all four operand ports of
one CU. The baseline substitution preserves the emitted scoreboard,
register file including the predicate shadow, and request and response
pipeline. Both stores also run with the [early read grant](#early-read-grant).
Production continues to use paired 1RW banks.

In FlashSim, all four managers passed the same 824 cycles. A software model
checked request readiness and issue validity outside reset, and the
warp, four 512-bit operands and 16-bit predicate on all 528 valid issue
cycles, including stalls. The trace writes and reads all 256 rows, issues
back-to-back reads with concurrent cross-warp writes, overwrites stalled
operands and v0, cancels a reservation, releases a dependent read and
checks retention after a pipeline reset. It also checks cancellation in
another warp, clearing one of two hazards, and a dependency on v0 alone.
The 32 native slices retain their same-row collision checks. The model assumes a one-cycle read
and stable output on disabled reads.

For each grant, the area comparison keeps the same mapped gates above the operand
stores. Yosys replaces only the two levels implementing the paired
banks with a wire-only wrapper around eight black boxes per port.
OpenROAD links each manager with its own LEF. The totals use the summed
master dimensions of every linked instance.

| Store | Macros | Standard cells | Macro area (µm²) | Logic area (µm²) | Total (µm²) |
|---|---:|---:|---:|---:|---:|
| Paired 1RW | 64 | 24,301 | 47,835.46 | 2,859.59 | 50,695.05 |
| Experimental 1R1W | 32 | 12,181 | 45,979.49 | 1,510.47 | 47,489.96 |
| Paired 1RW, early | 64 | 23,838 | 47,835.46 | 2,804.96 | 50,640.42 |
| Experimental 1R1W, early | 32 | 11,718 | 45,979.49 | 1,455.84 | 47,435.33 |

The early grant removes 463 standard cells and 54.63 µm² under either
storage choice. Removing the bank selection logic saves another
1,349.12 µm² per CU. For the original grant, switching stores reduces
total area by 6.32%, or 0.00641 mm² for two copies of this manager.
The link checks the clock, signal connections and slice count for each
operand. All 147 signals of every native slice have connections. The
reference LEF has five additional `sdel[0:4]` inputs per macro. They have
no Verilog or Liberty ports and are unconnected here. Their physical
configuration needs separate verification. The reference LEF names an
unknown `coreSite` and declares `VSS` as `USE POWER`. Its Liberty view
declares `VSS` as `primary_ground`. OpenDB retained the POWER pin type
on all 64 slices even when a global connection attached each pin to a
GROUND net. Resolve that discrepancy before a physical comparison.

This comparison intentionally omits both SRAM Liberty views and reports
area only. It excludes placement, routing, power distribution, extracted
delay, setup and hold, and the effect of remapping with different pin
loads. It gives no frequency or energy advantage for the new macro.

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

### Manager placement and supply access

`route_manager.tcl` starts from the same mapped manager with 32 native
slices. The four operand ports occupy separate columns. Each row holds
the same pair of lanes across the four ports. The 41.04 × 43.20 µm pitch
preserves the aligned DIN and CLK contacts at all locations. The
166.32 × 349.92 µm block boundary encloses 0.05820 mm². The 32 macros
and 12,181 standard cells occupy 83.19% of its 164.16 × 347.76 µm core.
Only the native design uses this floorplan. The 6.32% reduction above
applies to the sum of cell areas before placement.

OpenROAD checked legal placement and connectivity on VDD, VSS and VCTRL.
Each supply has eight M5 stripes per macro. For every stripe the test
counts distinct M5/M6 via boxes on the same net, matching the stripe
width and contained in its vertical span. Each VDD and VSS stripe had
seven landings and each VCTRL stripe had six, for 5,120 across the 768
stripes. Removing all six vias on one VCTRL stripe in a disposable
database caused the check to reject that exact slice and stripe.

OpenROAD routed all 14,789 nets including the clock, covering 4,704
SRAM signal pins. The detailed router reported 260,754 µm of wire,
148,871 signal vias and zero final violations. The check requires a
routed design, an empty violation report and a wire on every signal
net. Some pins still drew routing-grid warnings. The clock connects
2,530 terminals directly. The nominal 1 ns constraint identifies it to
the router. This run omits a clock tree, SRAM Liberty, setup and hold closure,
IR drop, electromigration and foundry DRC and LVS on the assembled block.

### Routed output loads

OpenRCX extracts the manager interconnect after the detailed routing
checks. `manager_loads.py` reads the pinned OpenROAD SPEF format and
requires a distinct net and receiving cell for each of the 2,048 DOUT
pins. Each drives pin A of one `AND2x2_ASAP7_75t_SL`. The parser verifies
resistive connectivity and checks the sum of the local capacitors
against each net total. For a single switching output it treats
coupled neighbors as quiet, with the full coupling at the local node.

The SPEF excludes pin capacitance. Add the receiver's `capacitance` from
`asap7sc7p5t_SIMPLE_SLVT_{corner}_nldm_211120` at the far end, 0.482411 fF
at SS, 0.524236 fF at TT or 0.587184 fF at FF. With `--manager-spef`
the column test replaces the default 2 fF capacitor with this receiver
and the distributed RC network. It checks the output at both ends
on every cycle, including idle and write-only holds. Each transition
must reach the receiver's 20% or 80% threshold before +900 ps. The
10–90% transition in either direction must complete within the cycle
and meet the gate's 320 ps Liberty limit.

`VRF_RECEIVERS=auto` leaves standard-cell placement to OpenROAD.
`local` fixes each receiving gate in the row containing its M2 DOUT
contact, leaving 972 nm to the macro, including the 540 nm halo. These
two placements have identical logical netlists. The other five modes
also buffer the surrounding logic. All seven pass placement, supply
connectivity and detailed routing with no final router violations.
The global placer reverted to saved placements after divergence
warnings. Some contacts still draw routing-grid warnings.

| Mode | Standard cells | Total cell area (µm²) | Routed nets | Wire (µm) | Signal vias |
|---|---:|---:|---:|---:|---:|
| auto | 12,181 | 47,490 | 14,789 | 260,754 | 148,871 |
| local | 12,181 | 47,490 | 14,789 | 257,592 | 144,870 |
| buffered | 12,668 | 47,550 | 15,276 | 258,877 | 150,204 |
| short | 13,201 | 47,610 | 15,809 | 264,431 | 156,352 |
| driven | 15,399 | 47,763 | 18,007 | 267,442 | 168,341 |
| tree | 15,396 | 47,767 | 18,004 | 269,792 | 169,141 |
| early | 15,174 | 47,749 | 17,781 | 307,322 | 177,894 |

| Placement | DOUT wire median / p95 / max (fF) | Max with TT pin (fF) | Loads above 2 fF at SS / TT / FF |
|---|---:|---:|---:|
| auto | 0.4030 / 5.5656 / 13.0118 | 13.536 | 571 / 585 / 598 |
| local | 0.1578 / 0.2224 / 0.3470 | 0.871 | 0 / 0 / 0 |
| buffered | 0.1611 / 0.2240 / 0.3531 | 0.877 | 0 / 0 / 0 |
| short | 0.1622 / 0.2292 / 0.3712 | 0.895 | 0 / 0 / 0 |
| driven | 0.1599 / 0.2110 / 0.3139 | 0.838 | 0 / 0 / 0 |
| tree | 0.1613 / 0.2085 / 0.3071 | 0.831 | 0 / 0 / 0 |
| early | 0.1581 / 0.2010 / 0.2853 | 0.810 | 0 / 0 / 0 |

| Wire capacitance (fF) | DOUT to A | Enables to B | Gated outputs Y | Whole manager |
|---|---:|---:|---:|---:|
| auto | 2,767.14 | 794.33 | 4,995.21 | 41,415.25 |
| local | 335.71 | 907.91 | 5,348.93 | 41,346.44 |
| buffered | 341.31 | 774.38 | 5,339.97 | 41,574.92 |
| short | 343.38 | 748.65 | 5,179.73 | 42,666.32 |
| driven | 334.40 | 783.60 | 5,497.96 | 43,364.82 |
| tree | 336.51 | 766.38 | 5,167.78 | 42,148.96 |
| early | 329.74 | 722.06 | 5,272.42 | 48,595.68 |

Relative to auto, buffered cuts DOUT wire capacitance by 87.7% while
the whole-manager sum increases 0.39%. The A, B and Y columns include
only the nets touching those pins. The whole-manager sum also includes
upstream wires. Each sum counts a shared net once. Coupling contributes
to both endpoint nets. OpenRCX warned of loops on 19 DIN nets in auto
and 12 each in local and buffered. Short, driven, tree and early had no such warnings.
No DOUT net had loop warnings. The DIN estimates affect the whole-manager sums,
which cannot establish energy per access.

At SS with a 48 ps clock ramp and a 2 ps maximum step, the probe
compares the same physical output across layouts and also selects
the largest wire capacitance in each layout. Times start 6 ps before
the rising CLK midpoint. Each extracted case in this comparison passed
901 measurements, including 14 receiver samples and three thresholds per
transition. The current probe also records eight 50% crossings.
The last column sums the column rail over 14 cycles, excluding the
shared controls and the other 63 data bits.

| Load | Port / slice / bit | Latest DOUT (ps) | Latest A (ps) | Max A slew (ps) | Column (fJ) |
|---|---|---:|---:|---:|---:|
| Fixed 2 fF | bit 63 | 672.3 | — | — | 34.87 |
| auto, largest | 0 / 7 / 63 | 806.7 | 831.3 | 221.5 | 53.18 |
| local, same output | 0 / 7 / 63 | 655.4 | 655.5 | 13.5 | 32.72 |
| local, largest | 3 / 0 / 13 | 658.1 | 658.2 | 16.5 | 32.97 |
| buffered, largest | 2 / 4 / 58 | 658.9 | 659.0 | 17.4 | 33.17 |
| short, largest | 1 / 4 / 54 | 659.1 | 659.3 | 17.7 | 33.17 |
| early, largest | 0 / 5 / 62 | 658.1 | 658.2 | 16.5 | 33.06 |
| early, tightest setup at A | 1 / 7 / 63 | 656.3 | 656.3 | 14.4 | 32.83 |

The largest wire capacitance selects a stress case. It need not have
the longest delay. These are external wires only. The GDS-derived
column model below still approximates the internal loads. The tests
omit receiver setup, clock skew, other switching wires and rail noise.

### Timing from the receiver to the issue register

`manager_budget.tcl` measures how much of the 1 ns cycle the logic
after each A pin needs. After the ordinary checks it starts a path
at each receiver input with an assigned 10–90% slew. It checks that
each of the 2,048 bits terminates at the expected operand, lane and
bit of the issue register for both edges and both delay types. The
path includes the AND gate, downstream logic, extracted interconnect
and the destination register's setup or hold time. The macro and the
wire up to A are outside this path.

The latest allowable A midpoint equals a 900 ps test arrival plus setup
slack. The earliest equals a 0 ps test arrival minus hold slack.
The table gives the tightest limits relative to an ideal rising clock
edge in `early`. The last column counts rising and falling paths with
negative setup slack **if** the A midpoint occurs at 900 ps.

| Corner | Slew (ps) | Latest rise / fall (ps) | Earliest rise / fall (ps) | Late rise / fall at 900 ps |
|---|---:|---:|---:|---:|
| SS | 12 | 878.1 / 875.2 | −30.3 / −23.1 | 5 / 1 |
| SS | 18 | 877.5 / 873.6 | −31.1 / −24.8 | 5 / 2 |
| SS | 24 | 877.0 / 872.0 | −31.6 / −26.3 | 6 / 5 |
| TT | 18 | 909.7 / 901.4 | −22.5 / −17.7 | 0 / 0 |
| FF | 18 | 925.1 / 916.6 | −17.2 / −15.0 | 0 / 0 |

All five cases place the tightest setup limit on port 1, slice 7,
bit 63, feeding vs2 lane 15, bit 31. Its wire capacitance is 0.1820 fF.
The largest wire capacitance belongs to a different bit. The column
probe uses 20% or 80% crossings measured from 6 ps before the rising
clock midpoint. These differ from the 50% crossings here. Neither
an assigned slew nor a passing column sample supplies a characterized
clock-to-output arc.

### Sampled read paths to the issue register

For the `early` layout, the column transient drives the extracted wire
and the receiving gate's A-pin capacitance. The probe measures the A
midpoint at 50% VDD and the 10–90% slew of that same edge. The stimulus
clock crosses 50% exactly 6 ps after the start of each measurement window.
Subtracting those 6 ps from the A midpoint gives the arrival relative to
CLK. The original 20% and 80% data checks still apply.

The [replay](manager_budget.tcl) checks the SPEF digest, corner and
eight read transitions for that receiver. It starts timing at A, so the
DOUT route is charged once. For each
polarity it verifies the annotated arrival and slew in OpenSTA and
requires the max and min paths to reach the corresponding operand bit.
A negative setup or hold slack fails the check. The
[controls](receiver_tests.tcl) move the A midpoint by 5 ps at fixed
slew. Setup slack decreases by 5 ps and hold slack increases by 5 ps
on both edges. A separate rising edge at 880 ps with 18 ps slew fails
setup by 2.54 ps at SS.

The table uses a 1 ns ideal clock, 48 ps full CLK ramps and a 2 ps
maximum transient step. Port 1, slice 7, bit 63 feeds vs2 lane 15,
bit 31. Port 0, slice 5, bit 62 feeds vs1 lane 11, bit 30. These
select the tightest fixed-slew setup limit and the largest DOUT wire
capacitance, respectively. Each 14-cycle run checks 909 measurements.
The ranges and minimum slacks below use four rising and four falling
edges per row.

| Corner | Port / slice / bit | A midpoint (ps) | A slew (ps) | Min setup slack (ps) | Min hold slack (ps) |
|---|---|---:|---:|---:|---:|
| SS | 1 / 7 / 63 | 605.27–644.93 | 11.40–14.42 | +232.91 | +704.78 |
| TT | 1 / 7 / 63 | 573.00–597.81 | 8.17–9.75 | +312.54 | +649.93 |
| FF | 1 / 7 / 63 | 554.20–570.20 | 6.74–7.49 | +355.44 | +620.47 |
| SS | 0 / 5 / 62 | 606.10–646.00 | 12.70–16.51 | +297.93 | +636.54 |
| TT | 0 / 5 / 62 | 573.60–598.45 | 9.09–10.94 | +364.83 | +593.82 |
| FF | 0 / 5 / 62 | 554.60–570.64 | 7.30–8.33 | +400.92 | +570.97 |

At SS the latest midpoint on the larger load occurs 1.07 ps later.
That path still has 65.02 ps more minimum setup slack because it needs
less time from A to the issue register.

These samples exercise two of 2,048 outputs under one access pattern.
The input slews at the receiver replace the fixed-slew assumptions for
those events only. The test assumes quiet coupled neighbors, nominal
supply at each corner and an ideal clock. It omits clock distribution,
pin skew and process variation within a corner. The [column model](#electrical-test-scope)
and the downstream standard-cell timing use separate simulations.
Full SRAM timing arcs and manager frequency remain unqualified.

### Read enables and standard-cell limits

`manager_slew.tcl` reloads the routed database and SPEF with each SLVT
library corner. It applies 12 ps input transitions, a 1 ns ideal clock
and 250 ps I/O delays. The middle columns count violations reported by
OpenROAD on modeled pins. The last columns isolate the B inputs on the
2,048 receivers. A smaller DOUT load can leave a shared enable too slow.

| Placement | Slew failures SS / TT / FF | Capacitance failures SS / TT / FF | B inputs over 320 ps SS / TT / FF | Worst SS B slew (ps) |
|---|---:|---:|---:|---:|
| auto | 383 / 291 / 229 | 17 / 17 / 17 | 48 / 31 / 31 | 698.1 |
| local | 471 / 328 / 264 | 15 / 16 / 16 | 70 / 54 / 41 | 991.5 |
| buffered | 0 / 0 / 0 | 0 / 0 / 0 | 0 / 0 / 0 | 142.3 |
| short | 0 / 0 / 0 | 0 / 0 / 0 | 0 / 0 / 0 | 125.8 |

Both `buffered` and `short` run `repair_design` on placement estimates at TT,
protecting the clock and DOUT nets. Use `buffered` for the lower area
of the two. A 160 µm wire limit with 65% slew and 50% capacitance margins
resizes 59 cells and adds 487 buffers on 203 nets. Use `short` to inspect
writeback parasitics without loop warnings. Its 100 µm limit with 60%
and 45% margins resizes 49 cells and adds 1,020 buffers on 663 nets.
OpenROAD warns of higher wire delay below 144 µm.

`manager_equiv.tcl` compares the surrounding logic at every external
port, 32 macro instances and 2,497 flip-flops. The three DFF strengths
share the same rising-edge function. With all state outputs free,
Yosys proved equivalent outputs and state inputs. Rewiring one SRAM
read enable to the clock in a scratch copy caused the proof to fail.
The standard-cell checks above omit SRAM timing arcs and macro input pin
capacitances. Only the column transients drive the A inputs from an
electrical SRAM model. These checks cannot qualify the block's clock
frequency. Automatic placement remains the default.

### Input load estimates

`pin_loads.py` drives each of the 83 signal inputs with its own voltage
source. The fixture includes the 98 rising-edge registers, clock inverter,
request gate, address predecoders and write-data drivers. Both NAND inputs
driven by each data bit in each bank remain as loads. The write selects are
held low. Metal capacitance on M3–M5 comes from the verified macro GDS.
The experiment omits the array, most of the phase generator, distributed
wire resistance, coupling and the external drivers.

Two cycles capture simultaneous read and write requests to different warps,
then idle ports. Each address pair and the enable pair change one bit at
a time. Every nonclock input switches in both directions with its partner
high and low during both clock phases. For each edge, integrate the signed
source current from 24 ps before to 72 ps after the ramp midpoint, then
divide the delivered or removed charge by the supply voltage. Use the
largest sampled load on each pin in both directions. Each run checks 660
charges, 196 captured values, four inverted clock levels and 20 reference
charges on known 1 fF capacitors. A reference error over 1% invalidates the run.

For 12 ps linear ramps on all inputs with a 1 ps maximum step, the
estimated input loads are as follows. Ranges cover the bits in each bus.
The rightmost column sums only the 32 clock inputs in one CU.

| Corner | CLK (fF) | RE (fF) | WE (fF) | RA (fF) | WA (fF) | DIN (fF) | 32 CLK (pF) |
|---|---:|---:|---:|---:|---:|---:|---:|
| SS | 92.372 | 1.371 | 7.609 | 1.952–2.731 | 1.952–2.743 | 0.685 | 2.956 |
| TT | 96.982 | 1.466 | 7.702 | 2.054–2.852 | 2.054–2.864 | 0.741 | 3.103 |
| FF | 104.096 | 1.616 | 7.852 | 2.212–3.048 | 2.212–3.060 | 0.827 | 3.331 |

The estimated metal contributions to CLK, RE and WE are 58.882, 0.715
and 6.962 fF per macro, respectively. At SS halving the step to 0.5 ps
raises CLK to 92.448 fF. No input estimate changes by more than 0.13%.
At a 1 ps step, increasing the full ramps to 48 ps changes the estimated
loads by at most 0.30% across the three corners.

On the same `buffered` layout the 12 ps load estimates give the following
worst 10%–90% transitions at the macro pins. A 48 ps linear ramp covers
38.4 ps between those thresholds. The last column counts nonclock inputs
above that sample to identify where more characterization is needed.

| Corner | DIN (ps) | RA (ps) | WA (ps) | RE (ps) | WE (ps) | Above 38.4 ps / 2,624 |
|---|---:|---:|---:|---:|---:|---:|
| SS | 279.1 | 202.3 | 276.2 | 133.0 | 342.6 | 1,748 |
| TT | 271.6 | 192.6 | 264.6 | 125.8 | 325.2 | 1,745 |
| FF | 270.9 | 190.4 | 263.5 | 124.7 | 317.7 | 1,750 |

All 2,624 transitions exceed the 9.6 ps sample from the 12 ps ramps.
Using the 48 ps loads leaves both counts unchanged. Both sets of loads
pass the standard-cell slew and capacitance checks. At SS the buffer
driving the slowest WE has a 122.1 ps output slew. The wire contributes
31.48 fF and drives four WE pins and a buffer input. Total load reaches
63.12 fF. The farthest receiver is port 3, slice 3. The check rejects
a mismatched library corner and a zero load on DIN[63].

The input-only Liberty view has no timing arcs, macro transition limits
or power tables. It approximates loading outside the sampled range. The
clock stays ideal and the 12 DIN loop warnings still apply. Sampling the
input current does not establish successful writes or setup and hold
margins at the routed slews.

### Input drivers and capture

`VRF_RECEIVERS=driven` starts with the same fixed DOUT receivers and
repair settings as `buffered`. It adds a dedicated noninverting buffer
beside each of the 2,624 nonclock inputs before placement. DIN uses
BUFx2 along the right edge, RA, WA and RE use BUFx3 at the top and
bottom and WE uses BUFx6f. The local nets are protected during repair.
After routing, the checker requires a private two-terminal net and a
fixed driver of the intended type at each pin. The clock stays ideal.

With input loads from the 48 ps ramps, all 2,624 nonclock transitions
remain below 38.4 ps in `driven`. These are the worst 10–90% transitions.

| Corner | DIN (ps) | RA (ps) | WA (ps) | RE (ps) | WE (ps) |
|---|---:|---:|---:|---:|---:|
| SS | 24.2 | 20.4 | 28.1 | 16.7 | 29.5 |
| TT | 18.4 | 15.1 | 21.4 | 12.3 | 22.4 |
| FF | 17.5 | 13.6 | 20.1 | 11.1 | 20.6 |

The read-enable arrival estimates below refer to the ideal launch edge.
The last two columns use internal launches with no external input delay.

| Corner | Buffered (ps) | Driven (ps) | Driven from writeback valid (ps) | Buffered internal (ps) | Driven internal (ps) |
|---|---:|---:|---:|---:|---:|
| SS | 1,813.1 | 1,912.4 | 1,727.5 | 1,531.4 | 1,573.1 |
| TT | 1,473.7 | 1,562.9 | 1,408.3 | 1,166.0 | 1,202.5 |
| FF | 1,286.9 | 1,367.8 | 1,236.6 | 973.1 | 996.2 |

Both placements have a latest arrival past 1 ns on every RE input at
every corner. This occurs on none of the other 2,592 nonclock inputs.
The slowest RE paths start at `io_writeback_valid` in `buffered` and
`io_writeback_bits_vd[0]` in `driven`. They include the 250 ps input
delay, the scoreboard and the read-enable distribution network. The
internal path starts at `requestBits_warpId[0]`. OpenSTA reports these
as unconstrained paths because the macro has no timing checks. These
are arrival estimates without path sensitization, setup slack or
clock-tree delay. The manager has no 1 GHz timing qualification.

The manager blocks reads on a same-warp write. A release in another
warp cannot clear a dependency of this request. A second SAT proof in
`manager_equiv.tcl` compares all 32 RE outputs against a copy with
the writeback destination forced to zero. Their settled values agree
for arbitrary common state and other inputs. Forcing writeback valid
low instead produced a counterexample. The proof does not exclude
transient glitches. The reports retain both paths with no timing exceptions.

In `driven`, placement repair resized 66 cells and added another 594
buffers on 249 nets. Total cell area increased 0.45% over `buffered`.
Both layouts passed standard-cell slew and capacitance checks with
complete SPEF annotation at all three corners. Yosys proved equivalence
between the two at the ports, flops and macros. The input checker rejected
missing and mismatched loads and a driver changed from fixed to movable
on DIN[0].

At TT, OpenROAD estimated 5.227 and 5.613 mW of standard-cell power in
`buffered` and `driven` at 0.1 transitions per cycle. At 0.2 transitions
per cycle it estimated 7.407 and 8.158 mW. Both use uniform global
activity, 50% duty and a nominal 1 ns period. The increases of 7.4%
and 10.1% include modeled switching, internal power and leakage. The
macro power tables and clock tree are absent. These artificial switching
rates cannot predict workload power.

### Control tree placement

`VRF_RECEIVERS=tree` keeps the local input and output cells of `driven`.
Each quadrant contains four slices from each of two operand ports.
Each of the ten shared signals (RE, WE and WA[7:0]) drives a BUFx8
in each quadrant. Each branch feeds eight local drivers. The checker
traces all 320 drivers back through any added repeaters to the expected
fixed buffer. It rejected the original placement without branches and
a copy with one branch displaced by one 54 nm site.

The last eleven combinational levels feeding RE occupy two central
rows. These 96 gates share the channel with the connections to the
19 writeback, cancellation and issue-ready ports on the left edge.
The same placement repair settings resized 77 cells and inserted 551
buffers on 285 nets. The 40 fixed branches bring the total to 15,396
standard cells and 47,767 µm² including all 32 macros.

Yosys proved the routed logic equivalent to the placed `driven` netlist
and repeated the writeback destination proof. All three corners had
complete SPEF annotation, zero standard-cell slew or capacitance
violations and no nonclock input transitions above 38.4 ps. The largest
10–90% slews at the SRAM pins were as follows.

| Corner | DIN (ps) | RA (ps) | WA (ps) | RE (ps) | WE (ps) |
|---|---:|---:|---:|---:|---:|
| SS | 15.2 | 22.2 | 22.2 | 17.0 | 23.9 |
| TT | 11.4 | 16.5 | 16.2 | 12.5 | 17.2 |
| FF | 10.4 | 15.0 | 14.5 | 11.2 | 14.8 |

| Corner | Latest RE (ps) | From writeback valid (ps) | From internal registers (ps) | RE past 1 ns |
|---|---:|---:|---:|---:|
| SS | 1,257.7 | 1,169.3 | 1,257.7 | 32 / 32 |
| TT | 985.2 | 946.8 | 954.7 | 0 / 32 |
| FF | 851.6 | 820.7 | 786.1 | 0 / 32 |

Compared with `driven`, the last RE arrival moved earlier by 34.2%
at SS, 37.0% at TT and 37.7% at FF. The latest SS path starts at
`requestBits_warpId[0]`. At TT and FF the latest paths start at
`io_cancel_bits_vd[1]` and `io_cancel_bits_vd[3]`, respectively.
The other 2,592 inputs all arrive before 1 ns. The remaining 14.8 ps
at TT excludes setup time and clock uncertainty.

The total wire capacitance fell 2.8% despite a 0.9% increase in wire
length. At the same two activity settings, estimated TT standard-cell
power was 5.597 and 8.123 mW, within 0.5% of `driven`. This estimate
still excludes SRAM and clock-tree power.

### Early read grant

`early_manager.py` prepares a separate copy of the five emitted manager
files. This specialization relies on the joint manager's eight 32-bit
busy words. A writeback to the requesting warp already blocks reservation.
The scoreboard still releases that destination in its state update.
The read grant can omit writeback destination decoding.

`read_grant.svh` decodes the sources, destination and predicate in parallel
with selecting a warp. Rotating the decoded vs2 mask selects its odd
partner. A cancellation can unblock the read only when it clears the
last pending hazard in that warp. The internal ready signal now includes
reservation validity and feeds the register file directly. The manager
still uses it with valid to advance the pipeline. This change is specific
to that connection and does not preserve standalone scoreboard semantics.
The register file retains its own write-conflict check.

Yosys proved the two grants equivalent separately for each store, at
the manager outputs and every register and macro boundary with arbitrary
common state. The paired comparison uses the mapped RTL interfaces
before LEF import (64 banks and 3,525 flops). The native comparison
uses 32 macros and 2,497 flops. Both also passed the writeback
destination independence check on all read enables. These proofs
compare steady logic values and cannot exclude glitches.

`VRF_RECEIVERS=early` starts 1,087 gates and launching registers for
RE and request ready in six central rows near the request-ready pin.
After placement repair the resizer can move and enlarge this logic.
The 40 branch buffers and local drivers retain their fixed sites.
With a 250 ps input delay at TT, the optimizer targets 620 ps after
launch for RE and 490 ps for request ready. It uses a same-edge
data check for RE and a 510 ps output delay for request ready.

Global routing reserves a quarter of the M2–M9 tracks for detailed
routing and prioritizes the most critical 8% of nets. The resizer
uses the global routes to repair transitions and loads with 70% and
50% margins and a 160 µm wire limit. It can add repeaters ahead of
the fixed buffers. A second pass repairs setup with the interface
cells protected. Each pass legalizes placement and updates the routes.
Post-route analysis starts a fresh process with the sampled input
capacitances, the extracted SPEF, 250 ps I/O delays and no data check.

The last global route missed the tighter optimization target by 4.26 ps.
After detailed routing the original and early grants still passed both
Yosys proofs. All three corners had complete SPEF annotation, zero
standard-cell slew or capacitance violations and zero B inputs above
320 ps. At all 2,624 nonclock SRAM pins transitions stayed below 38.4 ps
and both edges arrived before 1 ns.

| Corner | Latest RE (ps) | From writeback valid (ps) | From internal registers (ps) | Logic setup slack (ps) | Logic hold slack (ps) |
|---|---:|---:|---:|---:|---:|
| SS | 896.6 | 620.6 | 896.6 | +11.7 | +45.1 |
| TT | 657.1 | 535.5 | 657.1 | +216.1 | +31.4 |
| FF | 558.1 | 490.4 | 535.4 | +297.0 | +25.5 |

The slowest SS path to RE starts at `requestBits_vd[1]`. That register
also drives the worst constrained setup path to `io_request_ready`.
The slack columns cover only constrained logic paths with ideal clocks.
They exclude SRAM setup, hold and clock-to-output arcs. The 103.4 ps
between the latest SS enable and the next clock edge is time available
for setup and clock uncertainty.

Compared with `tree`, the SS enable arrives 28.7% earlier. Cell area falls
by 18 µm². Wire length increases 13.9% and wire capacitance increases
15.3%. At TT, estimated standard-cell power rises to 5.744 and 8.418 mW
for 0.1 and 0.2 transitions per cycle, up 2.6% and 3.6% respectively.
The estimates omit the clock tree and all 32 SRAMs.

### Input-stage stress tests

`pin_capture.py` uses the input-stage circuit and GDS metal loads from
the charge test. Each of the seven transitions is applied twice. The
ports move from idle through write, idle, simultaneous read and write
to different warps, read, write, read and idle. In the first pass,
the data and control midpoints lead the rising clock midpoint by 62 ps
and the registers must capture the incoming values. In the second pass
they trail it by 34 ps and the old values must survive. The 1 ns clock
has a 48 ps full ramp. The simulation step is at most 2 ps.

Each cycle checks 98 registered values and 64 data complements from
+144 to +844 ps relative to the clock midpoint. Two more checks cover
the request gate from +39 to +484 ps and its recovery at +844 ps.
The maximum allowed error is 20% of VDD. With a common 38.4 ps
10–90% input transition all 2,296 checks per corner passed. The largest
errors were 12.14% of VDD at SS, 0.84% at TT and 0.99% at FF. Repeating
with a 9.6 ps transition on all nonclock inputs gave 11.98%, 0.84%
and 0.99%, respectively.

Rounding each routed `driven` group peak up to the next integer ps
and applying those five slews together passed all 2,296 checks per
corner. Peak errors were 12.06%, 0.84% and 0.99% at SS, TT and FF.
The test keeps the same input midpoints. It reproduces slew samples
without reproducing the late arrival of the read enables.

For `tree`, the latest RE at all three corners belongs to port 3,
slice 7. Use `--re-offset-ps RISE FALL` to move only that signal
in the incoming-value pass. Each offset is the corresponding maximum
arrival at that pin minus the 1,000 ps period, rounded to 0.1 ps.
Positive offsets fall after the intended capture edge. The expected
values, hold pass and other input midpoints stay fixed. Slews round
up by group as in the `driven` case.

| Corner | RE rise (ps) | RE fall (ps) | Failed voltage checks / 2,296 |
|---|---:|---:|---:|
| SS | +246.3 | +257.7 | 6 |
| TT | −36.4 | −14.8 | 0 |
| FF | −168.6 | −148.4 | 0 |

At SS the read-enable register missed two assertions and two
deassertions. The request gate also failed on the final read and
return to idle. Restoring just the RE midpoints to 62 ps before the
edge passed all 2,296 checks at each corner. The largest errors in
this control were 11.98%, 0.84% and 0.99% at SS, TT and FF.

With the same `tree` SS slews, moving both RE midpoints to 28 ps
before the edge failed just the write-to-read request gate (`m5_gate`).
At 29 ps and 30 ps all 2,296 checks passed. Both 2 ps and 1 ps maximum
transient steps gave this split. The result applies to the specified
waveforms and voltage windows only.

With `early`, all 2,296 checks passed at each corner using the new
slews and the offsets of the latest RE pin. All six prior SS failures
cleared with the same capture edge, voltage tolerance and pulse windows.

| Corner | Port / slice | RE rise (ps) | RE fall (ps) | Worst error (% of VDD) |
|---|---:|---:|---:|---:|
| SS | 1 / 7 | −128.7 | −103.4 | 11.98 |
| TT | 2 / 7 | −347.9 | −342.9 | 0.84 |
| FF | 2 / 7 | −441.9 | −443.0 | 0.99 |

Repeating the three `early` tests with the common 62 ps setup and
34 ps hold offsets also passed, with the same peak errors to two
decimal places.

The timing analysis supplies independent transition maxima.
This stress test does not establish that one instruction
sequence can sensitize both paths. It provides no setup or hold
guarantee at any corner.

At SS, applying 280, 203, 277, 133 and 343 ps to DIN, RA, WA, RE and
WE respectively failed 57 checks. These are rounded group peaks from
`buffered` applied simultaneously, a stress pattern that need not
occur on one macro. Keeping just WE at 343 ps with all other inputs at
38.4 ps reproduced the single request-gate failure on the first write.
Keeping WE at 38.4 ps and the other four groups slow reproduced the
remaining 19 read and 37 write predecode failures. All failures were
in the first pass. The input fixture omits the storage array and
distributed internal RC. These samples cannot establish a complete
setup or hold boundary, write success or a qualified operating frequency.

### Electrical test scope

ngspice expands all 64 columns to 142,432 transistors, of which 131,072
are in the bitcells. Transient simulation uses one full-depth column,
all eight row decoders and all 512 wordline drivers. The other 63 columns
are represented by lumped loads on shared controls. Extra loads include
4 fF per bitline before wire modeling, 14/26 fF per read/write wordline,
26/72 fF on the read/write selects and 2 fF at the output. The omitted
columns retain their estimated read-select load. Only the selected column
uses the actual precharge and sense devices in this model.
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

The following input and clock tests used the [tap 44 circuit](https://github.com/OpenGPGPU/OpenGPU/blob/eefd3e4db15d5eb9895b2e895115323247b7232a/sram/vrf_1r1w/README.md#input-timing).
They establish the input fixture's limits for that revision.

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

The [earlier design and its unloaded and bank-only results](https://github.com/OpenGPGPU/OpenGPU/blob/314b5babd2fe732dfbbd771698bdf3f8fa0b4f25/sram/vrf_1r1w/README.md#interconnect-sensitivity)
use an RVT delay line and a two-fin sense inverter. With the M3–M5
buses, SS column 0 missed the +550 ps discharge limit (409.6 mV versus
126 mV), the +600 ps capture minimum (343 mV versus 504 mV) and the
+975 ps precharge check. The tap 44 layout advanced wordline activation
and capture and moved two PMOS fingers from precharge to sense.

### Wordline timing and read margin

The [previous circuit](https://github.com/OpenGPGPU/OpenGPU/blob/eefd3e4db15d5eb9895b2e895115323247b7232a/sram/vrf_1r1w/README.md#switching-with-lumped-metal-capacitance)
opened the wordlines from tap 44. With a 6 ps CLK ramp and a 0.25 ps
step at FF, the first read opened 4.05 ps early and the first write
closed 1.00 ps early. Tap 46 now opens the wordlines. Stage 29 adds
one fin to each device loading release tap 28. Each write pulse gate
retains its RVT NAND and uses eight three-fin LVT fingers per output
transistor in place of eight four-fin RVT fingers. The read pulse
drivers retain 25 PMOS and 20 NMOS fins each.

The limits remain 190 ≤ rise < 530 ps and 650 ≤ fall < 815 ps,
relative to 6 ps before the rising CLK midpoint. The short runs
measure the first write to row 0 and, where shown, the next read
of row 0 and concurrent write to row 63. Each pair gives the rise
and fall in ps. These runs check only the wordlines.

| Model | Corner | CLK ramp (ps) | Max step (ps) | Write 0 | Read 0 | Write 63 |
|---|---|---:|---:|---:|---:|---:|
| Uniform | FF | 12 | 0.5 | 194.88–652.27 | 192.71–656.39 | 195.01–652.44 |
| Uniform | FF | 6 | 0.5 | 193.69–650.92 | 191.53–655.04 | 193.83–651.09 |
| Uniform | FF | 6 | 0.25 | 192.83–650.37 | 190.62–654.49 | 192.96–650.54 |
| Uniform | FF | 6 | 0.125 | 192.58–650.21 | — | — |
| Column 0 | SS | 48 | 1 | 383.82–795.24 | 390.85–808.16 | 390.89–801.69 |
| Column 63 | SS | 48 | 2 | 402.73–812.37 | 386.88–802.54 | 404.74–813.93 |
| Column 63 | SS | 48 | 1 | 398.22–809.43 | 382.28–799.62 | 400.22–810.99 |
| Column 63 | SS | 48 | 0.5 | 396.65–808.38 | 380.61–798.58 | 398.59–809.94 |

The SS runs use the four-section RC trunks described above.
`--guess-first-write` supplies the same DC voltage guesses as the
uniform test for the initial write, including the read stacks, CLKB
and internal decode nodes. The guesses are released before the
transient. They leave the initial storage values, input waveforms,
measurement times and pass criteria unchanged.

With the revised wordlines and the old six-fin precharge and nine-fin
sense PMOS, SS column 0 read row 255 at only 458.4 mV at +550 ps.
Using four fins per PMOS finger raises that sample to 512.1 mV against
a 504 mV minimum. The highest discharged bitline also rises, from
108.2 to 123.9 mV against a 126 mV maximum. Both samples use the
same 48 ps CLK ramp and 2 ps step. These margins are small even
before process variation.

At a 2 ps step and 48 ps CLK ramp, both SS columns passed all
863 measurements over 14 cycles. The slowest write release at
column 63 occurred at +814.01 ps while writing row 255, leaving
0.99 ps. The latest output reached its threshold at +672.3 ps
for both columns.

| Column | Wordline rise (ps) | Wordline fall (ps) | Discharged RBL max (mV) | High sense min (mV) | Capture min (mV) |
|---|---:|---:|---:|---:|---:|
| 0 | 387.5–397.3 | 797.7–812.4 | 123.9 | 512.1 | 521.1 |
| 63 | 386.6–404.8 | 802.3–814.0 | 106.7 | 560.6 | 521.1 |

The shortest FF step covers only the first write. Its release is
0.21 ps above the limit. At SS column 63, the second write
release moves by 3.99 ps between 2 and 0.5 ps steps, larger than
its 1.07 ps margin at the coarser step.

### Switching with lumped metal capacitance

The FF runs above and the three energy tests use identical data across
all columns. `uniform.py` applies an ngspice device multiplier of 64 to
one column, including the data registers, bitline circuits, output
latches and 2 fF output loads. Shared circuits appear once and drive
the replicated gate loads. The model uses all 348 metal routes per
bank and 730 upper-level loads, excluding overlaps. Private wires
are summed across bits, so each column sees the mean load. The 813
resulting capacitors total 5,793.341 fF. There are no numerical shunts.

The 14-cycle tests use a 12 ps CLK ramp and 2 ps maximum step.
Each corner passed all 863 checks. The peak sums the two rails
within a single concurrent access. The mean includes both idle
cycles with CLK running.

| Corner | Wordline rise (ps) | Wordline fall (ps) | Peak (fJ) | Mean (fJ) | Second idle (fJ) |
|---|---:|---:|---:|---:|---:|
| TT | 253.3–257.0 | 697.5–704.1 | 1,146.746 | 644.512 | 46.246 |
| SS | 355.5–361.1 | 776.0–785.1 | 861.161 | 496.059 | 42.180 |
| FF | 198.0–201.4 | 654.4–661.0 | 1,517.103 | 862.923 | 59.051 |

At TT the mean increases by 0.69% from 640.110 fJ with tap 44.
The last output transition reaches the specified level at +582.9 ps.

These models omit coupling, via parasitics, supply drop, device
variation and external pin driver energy. The uniform model also
omits wire resistance. Neither model establishes a clock rating
or workload power savings over the incumbent 1RW pair. See the
[previous column, standby and switching tests](https://github.com/OpenGPGPU/OpenGPU/blob/eefd3e4db15d5eb9895b2e895115323247b7232a/sram/vrf_1r1w/README.md#full-depth-read-and-write-tests)
for the tap 44 results and reproduction commands.

### Standby with identical columns

With CLK, both enables, addresses and DIN low, the cells and output
latches store either all zeros or all ones. The uniform model checks
DC levels and both supply currents after releasing the initialization.
These estimates use device multiplicity. The [explicit 142,432-device
DC results](https://github.com/OpenGPGPU/OpenGPU/blob/eefd3e4db15d5eb9895b2e895115323247b7232a/sram/vrf_1r1w/README.md#full-width-standby-power)
apply to the previous circuit.

| Corner | Supply (V) | °C | Core Q=0 (µW) | Core Q=1 (µW) | Total Q=0 (µW) | Total Q=1 (µW) |
|---|---:|---:|---:|---:|---:|---:|
| TT | 0.70 | 25 | 0.8615 | 0.8858 | 1.0593 | 1.0836 |
| SS | 0.63 | 100 | 3.3065 | 3.5277 | 6.4975 | 6.7187 |
| FF | 0.77 | 0 | 1.4756 | 1.5000 | 1.6003 | 1.6247 |

Using LVT for the four write pulse outputs raises their combined
gate standby power at TT from 2.0436 to 11.5806 nW per macro,
an increase of 0.61 µW across 64 instances. The complete uniform
standby estimate at TT is 67.8–69.4 µW across 64 instances.
Compared with tap 44 under the same uniform bias, the 64 macros
add 1.17 µW at TT, 19.85 µW at SS and 0.45 µW at FF. These totals
include the changes to the pulse gates and column circuits.
The incumbent Liberty files declare zero leakage. A comparison
needs equivalent models and bias conditions.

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
| TT | 2.7715 → 17.4220 | 3.2101 → 3.3223 | 3.2944 → 3.4066 | 2.78 |
| SS | 43.3538 → 198.3284 | 9.9273 → 12.4015 | 10.6687 → 13.1430 | 50.46 |
| FF | 1.8688 → 8.9931 | 5.6904 → 5.7280 | 5.7759 → 5.8135 | 1.07 |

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
| TT | 3.5324 | 2.3903 | 2.7869 | 11.5806 |
| SS | 60.7730 | 37.4797 | 50.3441 | 155.4613 |
| FF | 2.2153 | 1.7366 | 1.6304 | 5.3917 |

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
  -o "$R/test.vvp" "$M"/{vrf256x64_model,VectorOperandStore1R1W,vrf_1r1w_tb}.sv \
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

Use the same `DUT`, `R` and `M` for the register manager comparison.
Set `CHIPAGENT_DIR` to the ChipAgent checkout and run the
[paired manager mapping](../../docs/PHYSICAL_TIMING_RESULTS.md#vector-register-manager-mapping)
to produce `$R/mapped` and the GDS and LEF commands above to produce
`$R/vrf.lef`. Map the early grant separately with the same paired
memory count. The replacement script swaps in native macros after
mapping. The container keeps the replacement netlist in temporary storage.

```bash
export FLASHSIM_DIR="$PWD/../FlashSim"
export CIRCT_VERILOG="$FLASHSIM_DIR/third_party/circt-release/firtool-1.158.0/bin/circt-verilog"
export FLASHSIM_MODULE_JOBS=2 FLASHSIM_CIRCT_SERIAL=1 FLASHSIM_PREFLATTEN_WIRES=1
python3.13 -B "$M/check_manager.py" "$DUT/rtl"
image=opengpgpu/yosys-physical:ebf2d34fabe1
export CHIPAGENT_OPENROAD_IMAGE="$image"
python3.13 -B "$M/early_manager.py" "$DUT/rtl" "$R/early-rtl"
"$CHIPAGENT_DIR/.venv/bin/python" -B scripts/qualify_ppa.py "$R/early-rtl" VectorRegisterManager \
  --clock clock --io-delay .25 --period-ps 1000 --synthesis-engine yosys --yosys-preserve-hierarchy \
  --expected-sram-macro srambank_64x4x64_6t122=64 --output "$R/early-mapped"
V="$R/mapped/flow/orfs-work/results/base/1_2_yosys.v"
early="$R/early-mapped/flow/orfs-work/results/base/1_2_yosys.v"
old="$PWD/depends/asap7_sram_0p0/generated/LEF/srambank_64x4x64_6t122.lef"
for mapped in "$V" "$early"; do
  docker run --rm --pull=never --network none --cpus=1 --memory=3g \
    -v "$M:/src:ro" -v "$mapped:/manager.v:ro" -v "$old:/paired.lef:ro" \
    -v "$R/vrf.lef:/native.lef:ro" -w /tmp "$image" bash -lc 'set -e
      source /OpenROAD-flow-scripts/env.sh >/dev/null
      yosys -T -s /src/replace_operand_store.ys
      for v in 0 1; do
        VRF_NATIVE=$v openroad -no_init -no_splash -threads 1 -exit /src/link_manager.tcl
      done'
done
docker run --rm --pull=never --network none --cpus=1 --memory=3g \
  -v "$M:/src:ro" -v "$V:/out/local.v:ro" -v "$early:/out/buffered.v:ro" \
  -e VRF_PAIRED_MODEL=/banks.sv -v "$DUT/rtl/NativeFourEngineSramModels.sv:/banks.sv:ro" \
  -w /OpenROAD-flow-scripts/flow/platforms/asap7/lib/NLDM "$image" bash -lc 'set -e
    source /OpenROAD-flow-scripts/env.sh >/dev/null
    yosys -T -c /src/manager_equiv.tcl'
```

Use the original mapped netlist for all placements except `early`. The
two-CPU run exports the temporary netlist, database and SPEF. Each
slew check loads the standard cells at a single corner. It checks
annotation coverage, counts violations and rejects violations in
the modes with buffer insertion. Run the `driven`, `tree` and `early`
slew checks below after generating the input load views.

```bash
for mode in auto local buffered short driven tree early; do
  mapped="$V"
  if [ "$mode" = early ]; then mapped="$early"; fi
  mkdir "$R/$mode"
  cat > "$R/$mode/run.tcl" <<'TCL'
source /src/route_manager.tcl
write_verilog /out/manager.v
write_db /out/manager.odb
set_extraction_rules_file $platform/rcx_patterns.rules
define_process_corner -ext_model_index 0 X
extract_parasitics -coupling_threshold 0.0
write_spef /out/manager.spef
TCL
  docker run --rm --pull=never --network none --cpus=2 --memory=12g \
    -e VRF_RECEIVERS="$mode" -v "$M:/src:ro" -v "$mapped:/manager.v:ro" \
    -v "$R/vrf.lef:/native.lef:ro" -v "$R/$mode:/out" -w /tmp "$image" bash -lc 'set -e
      source /OpenROAD-flow-scripts/env.sh >/dev/null
      yosys -T -q -s /src/replace_operand_store.ys
      openroad -no_init -no_splash -threads 2 -exit /out/run.tcl'
  python3 -B "$M/manager_loads.py" "$R/$mode/manager.spef"
  case "$mode" in driven|tree|early) continue ;; esac
  for pvt in SS TT FF; do
    docker run --rm --pull=never --network none --cpus=1 --memory=3g \
      -e PVT="$pvt" -e VRF_RECEIVERS="$mode" -v "$M:/src:ro" -v "$R/$mode:/out:ro" -w /tmp \
      --entrypoint openroad "$image" -no_init -no_splash -threads 1 -exit /src/manager_slew.tcl
  done
done
cmp "$R/auto/manager.v" "$R/local/manager.v"
for mode in buffered short driven tree early; do
  reference=local
  if [ "$mode" = driven ]; then reference=buffered; fi
  if [ "$mode" = tree ]; then reference=driven; fi
  if [ "$mode" = early ]; then reference=tree; fi
  docker run --rm --pull=never --network none --cpus=1 --memory=3g \
    -v "$M:/src:ro" -v "$R/$reference/manager.v:/out/local.v:ro" \
    -v "$R/$mode/manager.v:/out/buffered.v:ro" \
    -w /OpenROAD-flow-scripts/flow/platforms/asap7/lib/NLDM "$image" bash -lc 'set -e
      source /OpenROAD-flow-scripts/env.sh >/dev/null
      yosys -T -c /src/manager_equiv.tcl'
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
  for target in phases column dinb read write; do
    "${probe[@]}" --corner "$corner" --idle-power "$target"
  done
done

uniform=(python3 -B "$M/uniform.py" --models "$R" --osdi "$R/osdilibs" --timeout 7600)
for corner in TT SS FF; do
  for bit in 0 1; do
    "${uniform[@]}" --corner "$corner" --standby "$bit"
  done
done
```

Use the verified GDS and gdstk environment for these interconnect tests.
The wordline checks stop after the indicated number of cycles. Omitting
`--wordline-cycles` runs all 14 cycles and checks data, timing and storage.

```bash
docker run --rm --network none --entrypoint cat opengpgpu/yosys-physical:ebf2d34fabe1 \
  /OpenROAD-flow-scripts/flow/platforms/asap7/setRC.tcl > "$R/setRC.tcl"
"$R/env/bin/python" -B "$M/check_tile.py" --decoded --output "$R/rows64.gds"
"$R/env/bin/python" -B "$M/route_loads.py" --bank-gds "$R/rows64.gds" \
  --macro-gds "$R/vrf.gds" --layer-rc "$R/setRC.tcl"
args=(--models "$R" --osdi "$R/osdilibs" --macro-gds "$R/vrf.gds"
      --layer-rc "$R/setRC.tcl" --timeout 7600)
metal=("$R/env/bin/python" -B "$M/uniform.py" "${args[@]}")
for corner in TT SS FF; do
  "${metal[@]}" --corner "$corner" --clock-slew-ps 12 --step-ps 2
done
"${metal[@]}" --corner FF --clock-slew-ps 12 --step-ps 0.5 --wordline-cycles 2
"${metal[@]}" --corner FF --clock-slew-ps 6 --step-ps 0.5 --wordline-cycles 2
"${metal[@]}" --corner FF --clock-slew-ps 6 --step-ps 0.25 --wordline-cycles 2
"${metal[@]}" --corner FF --clock-slew-ps 6 --step-ps 0.125 --wordline-cycles 1
ss=("$R/env/bin/python" -B "$M/probe.py" "${args[@]}" --corner SS
    --clock-slew-ps 48 --guess-first-write)
for bit in 0 63; do
  "${ss[@]}" --column "$bit" --step-ps 1 --wordline-cycles 2
done
for step in 2 0.5; do
  "${ss[@]}" --column 63 --step-ps "$step" --wordline-cycles 2
done
for bit in 0 63; do
  "${ss[@]}" --column "$bit" --step-ps 2
done
for mode in auto local buffered short early; do
  "${ss[@]}" --manager-spef "$R/$mode/manager.spef" --step-ps 2
done
"${ss[@]}" --manager-spef "$R/local/manager.spef" --column 63 --receiver 0 7 --step-ps 2
"${ss[@]}" --manager-spef "$R/early/manager.spef" --column 63 --receiver 1 7 --step-ps 2
```

Estimate input loads on the same GDS. Reuse the routed `buffered`,
`driven`, `tree` and `early` databases, SPEFs and model inputs above.
Each run writes a temporary Liberty file containing only the sampled
loads. `manager_slew.tcl` checks the library corner and every input on
every macro. The last three modes require the matching load view and
verify the private drivers. For `tree` and `early` the report prints
the corner, group slews and signed RE offsets for `pin_capture.py`.

```bash
mkdir "$R/loads"
pins=("$R/env/bin/python" -B "$M/pin_loads.py" "${args[@]}")
for ramp in 12 48; do
  for pvt in SS TT FF; do
    file="$pvt-$ramp.lib"
    "${pins[@]}" --corner "$pvt" --ramp-ps "$ramp" --output "$R/loads/$file"
    for mode in buffered driven tree early; do
      if [ "$ramp" = 12 ] && [ "$mode" != buffered ]; then continue; fi
      docker run --rm --pull=never --network none --cpus=1 --memory=4g \
        -e PVT="$pvt" -e VRF_RECEIVERS="$mode" -e VRF_PIN_LIB="/loads/$file" \
        -v "$M:/src:ro" -v "$R/loads:/loads:ro" -v "$R/$mode:/out:ro" -w /tmp \
        --entrypoint openroad "$image" -no_init -no_splash -threads 1 -exit /src/manager_slew.tcl
    done
  done
done
"${pins[@]}" --corner SS --step-ps 0.5 --output "$R/loads/SS-half.lib"
# Separate process for each hypothetical receiver slew and corner.
for pvt in SS TT FF; do
  for slew in 12 18 24; do
    if [ "$pvt" != SS ] && [ "$slew" != 18 ]; then continue; fi
    docker run --rm --pull=never --network none --cpus=1 --memory=3g \
      -e PVT="$pvt" -e VRF_RECEIVERS=early -e VRF_A_SLEW_PS="$slew" \
      -e VRF_PIN_LIB="/loads/$pvt-48.lib" -v "$R/loads:/loads:ro" \
      -v "$M:/src:ro" -v "$R/early:/out:ro" -w /tmp --entrypoint openroad \
      "$image" -no_init -no_splash -threads 1 -exit /src/manager_budget.tcl
  done
done
# Test synthetic shifts and rejection cases on the SS timing database.
docker run --rm --pull=never --network none --cpus=1 --memory=3g \
  -e PVT=SS -e VRF_RECEIVERS=early -e VRF_PIN_LIB=/loads/SS-48.lib \
  -v "$R/loads:/loads:ro" -v "$M:/src:ro" -v "$R/early:/out:ro" -w /tmp \
  --entrypoint openroad "$image" -no_init -no_splash -threads 1 -exit /src/receiver_tests.tcl
# Replay measured transitions with the same routed receiver at each corner.
mkdir "$R/samples"
for pvt in SS TT FF; do
  for wire in largest tight; do
    where=()
    if [ "$wire" = tight ]; then where=(--column 63 --receiver 1 7); fi
    file="$pvt-$wire.txt"
    "$R/env/bin/python" -B "$M/probe.py" "${args[@]}" --corner "$pvt" \
      --clock-slew-ps 48 --guess-first-write --step-ps 2 \
      --manager-spef "$R/early/manager.spef" "${where[@]}" --receiver-samples "$R/samples/$file"
    docker run --rm --pull=never --network none --cpus=1 --memory=3g \
      -e PVT="$pvt" -e VRF_RECEIVERS=early -e VRF_A_SAMPLES="/samples/$file" \
      -e VRF_PIN_LIB="/loads/$pvt-48.lib" -v "$R/loads:/loads:ro" \
      -v "$M:/src:ro" -v "$R/early:/out:ro" -v "$R/samples:/samples:ro" \
      -w /tmp --entrypoint openroad "$image" -no_init -no_splash -threads 1 -exit /src/manager_budget.tcl
  done
done
capture=("$R/env/bin/python" -B "$M/pin_capture.py" "${args[@]}")
for pvt in SS TT FF; do
  for slew in 9.6 38.4; do
    "${capture[@]}" --corner "$pvt" --slew-ps "$slew" "$slew" "$slew" "$slew" "$slew"
  done
done
# Rounded group peaks in DIN, RA, WA, RE and WE order
"${capture[@]}" --corner SS --slew-ps 25 21 29 17 30
"${capture[@]}" --corner TT --slew-ps 19 16 22 13 23
"${capture[@]}" --corner FF --slew-ps 18 14 21 12 21
# Tree, common setup and hold
"${capture[@]}" --corner SS --slew-ps 16 23 23 18 24
"${capture[@]}" --corner TT --slew-ps 12 17 17 13 18
"${capture[@]}" --corner FF --slew-ps 11 15 15 12 15
# Tree, latest RE pin at the nominal next edge
"${capture[@]}" --corner TT --slew-ps 12 17 17 13 18 --re-offset-ps -36.4 -14.8
"${capture[@]}" --corner FF --slew-ps 11 15 15 12 15 --re-offset-ps -168.6 -148.4
# Early grant, common setup and hold
"${capture[@]}" --corner SS --slew-ps 18 21 21 17 23
"${capture[@]}" --corner TT --slew-ps 13 16 15 13 17
"${capture[@]}" --corner FF --slew-ps 12 14 14 12 15
# Early grant, latest RE pin
"${capture[@]}" --corner SS --slew-ps 18 21 21 17 23 --re-offset-ps -128.7 -103.4
"${capture[@]}" --corner TT --slew-ps 13 16 15 13 17 --re-offset-ps -347.9 -342.9
"${capture[@]}" --corner FF --slew-ps 12 14 14 12 15 --re-offset-ps -441.9 -443.0
# Tree, paired SS boundary samples
for step in 1 2; do
  for lead in 29 30; do
    "${capture[@]}" --corner SS --step-ps "$step" --slew-ps 16 23 23 18 24 --re-offset-ps "-$lead" "-$lead"
  done
done
```

Run the failing SS cases separately. Expect `VoltageError` with
6, 57, 1 and 56 failed measurements, respectively. The last two commands
should each fail only `m5_gate`.

```bash
"${capture[@]}" --corner SS --slew-ps 16 23 23 18 24 --re-offset-ps 246.3 257.7
"${capture[@]}" --corner SS --slew-ps 280 203 277 133 343
"${capture[@]}" --corner SS --slew-ps 38.4 38.4 38.4 38.4 343
"${capture[@]}" --corner SS --slew-ps 280 203 277 133 38.4
"${capture[@]}" --corner SS --step-ps 2 --slew-ps 16 23 23 18 24 --re-offset-ps -28 -28
"${capture[@]}" --corner SS --step-ps 1 --slew-ps 16 23 23 18 24 --re-offset-ps -28 -28
```

Use the [earlier commands](https://github.com/OpenGPGPU/OpenGPU/blob/eefd3e4db15d5eb9895b2e895115323247b7232a/sram/vrf_1r1w/README.md#reproduction)
at revision `eefd3e4db` for the input and clock sweeps, the 142,432-device
standby solve and the earlier switching results. Regenerate the GDS
at that revision to reproduce the early FF edges. Use the same
`uniform.py --standby` commands on both revisions for the DC comparison.
For the 458.4 mV reading, regenerate the GDS on the parent of the
commit that increases the sense PMOS from nine to twelve fins. Run
the same SS column 0 command at a 2 ps step without a cycle limit.

Remove the scratch directory once reproduction is complete. Replacing
the paired 1RW implementation requires full-chip routing and power checks,
extracted timing and energy, characterized Liberty views, and a new
two-CU synthesis and functional comparison.
