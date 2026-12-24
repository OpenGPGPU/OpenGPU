# Exercise a single unrotated VRF at an ASAP7 site with one external wire
# per signal. Both the macro LEF and die are in microns. ODB uses 1 nm DBU.
set platform /OpenROAD-flow-scripts/flow/platforms/asap7
read_lef $platform/lef/asap7_tech_1x_201209.lef
read_lef $platform/lef/asap7sc7p5t_28_SL_1x_220121a.lef
read_lef vrf.lef
set f [file tempfile netlist]
puts $f {
    module test(input CLK, RE, WE, input [7:0] RA, WA,
                input [63:0] DIN, output [63:0] DOUT);
        gpu_vrf256x64 dut(.CLK(CLK), .RE(RE), .WE(WE),
            .RA(RA), .WA(WA), .DIN(DIN), .DOUT(DOUT));
    endmodule
}
close $f
try {
    read_verilog $netlist
} finally {
    file delete $netlist
}
link_design test
initialize_floorplan -die_area {0 0 47.25 50.22} -core_area {1.08 1.08 46.17 49.14} -site asap7sc7p5t
source $platform/openRoad/make_tracks.tcl
# Align DIN to the 48 nm M4 tracks and CLK to M5 on legal placement sites.
if {[info exists ::env(VRF_ALIGNED)] && !$::env(VRF_ALIGNED)} {
    set x0 5400
    set y0 5400
} else {
    set x0 5184
    set y0 6210
}
place_macro -macro_name dut -location [list [expr {$x0/1000.0}] [expr {$y0/1000.0}]] -orientation R0 -exact

set block [ord::get_db_block]
set dut [$block findInst dut]
set master [$dut getMaster]
if {[$block getDbUnitsPerMicron] != 1000 || [$master getWidth] != 36450 ||
    [$master getHeight] != 39420 || [llength [$master getMTerms]] != 150} {
    error "Unexpected VRF dimensions, units or pin count"
}
# Space the I/O ports on the nearest M6/M7 tracks facing the actual pins.
proc nearest_track {offset lo hi} {
    set middle [expr {$offset + ($lo + $hi) / 2.0}]
    return [expr {(16 + round(($middle - 16) / 64.0) * 64) / 1000.0}]
}
foreach term [$master getMTerms] {
    set name [$term getName]
    set kind [$term getSigType]
    if {$name in {vdd! vctrl! vss!}} {
        if {$kind ne ($name eq "vss!" ? "GROUND" : "POWER")} {
            error "Wrong use for supply $name"
        }
        continue
    }
    set contacts [$term getMPins]
    set shapes [[lindex $contacts 0] getGeometry]
    if {[llength $contacts] != 1 || [llength $shapes] != 1} {
        error "Expected one contact for $name"
    }
    set pad [lindex $shapes 0]
    if {[string match D* $name]} {
        set x [expr {[string match DIN* $name] ? 47.186 : 0.064}]
        set y [nearest_track $y0 [$pad yMin] [$pad yMax]]
        place_pin -pin_name $name -layer M6 -location [list $x $y] -pin_size {0.128 0.032}
    } else {
        set x [nearest_track $x0 [$pad xMin] [$pad xMax]]
        set y [expr {[string match W* $name] ? 0.064 : 50.156}]
        place_pin -pin_name $name -layer M7 -location [list $x $y] -pin_size {0.032 0.128}
    }
}

# Keep the control and array supplies independent. The 288 nm straps
# match the ASAP7 M6_M5widePWR1p152 via rule.
add_global_connection -net VDD -pin_pattern {^vdd!$} -power
add_global_connection -net VCTRL -pin_pattern {^vctrl!$} -power
add_global_connection -net VSS -pin_pattern {^vss!$} -ground
global_connect
set_voltage_domain -name CORE -power VDD -ground VSS -secondary_power VCTRL
define_pdn_grid -name top -voltage_domains CORE -pins M7
# Keep the M6 straps away from the address escapes at both ends.
foreach {layer offset} {M6 1.92 M7 1.3} {
    add_pdn_stripe -grid top -layer $layer -width 0.288 -spacing 0.288 \
        -pitch 4.32 -offset $offset -nets {VDD VSS VCTRL} -snap_to_grid
}
add_pdn_connect -grid top -layers {M6 M7}
define_pdn_grid -macro -name memory -cells {gpu_vrf256x64} -grid_over_pg_pins
add_pdn_connect -grid memory -layers {M5 M6}
pdngen
foreach rail {VDD VSS VCTRL} {
    set net [$block findNet $rail]
    if {[llength [$net getITerms]] != 1 || ![llength [$net getBTerms]]} {
        error "Missing supply pin on $rail"
    }
    check_power_grid -net $rail
}

set_routing_layers -signal M2-M7 -clock M4-M7
pin_access -verbose 2
global_route
set f [file tempfile report]
close $f
try {
    detailed_route -output_drc $report -droute_end_iter 6
    if {![design_is_routed -verbose] || [detailed_route_num_drvs] != 0 || [file size $report]} {
        error "Incomplete signal routing or detailed router violations"
    }
} finally {
    file delete $report
}
set count 0
foreach net [$block getNets] {
    if {[$net getSigType] in {POWER GROUND}} { continue }
    if {[llength [$net getITerms]] != 1 || [llength [$net getBTerms]] != 1 ||
        [$net getWire] eq "NULL"} {
        error "Missing VRF connection on [$net getName]"
    }
    incr count
}
if {$count != 147} { error "Expected 147 routed signals, got $count" }
puts "VRF at ($x0, $y0) nm routed all $count signals without detailed router violations. Supply connectivity checked. IR drop and timing excluded."
