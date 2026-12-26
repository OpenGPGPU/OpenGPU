# Experimental physical integration on the mapped single-CU manager.
# Use the actual 32 SRAM abstracts with no timing or clock tree model.
set ::env(VRF_NATIVE) 1
source [file join [file dirname [info script]] link_manager.tcl]
initialize_floorplan -die_area {0 0 166.32 349.92} -core_area {1.08 1.08 165.24 348.84} -site asap7sc7p5t
source $platform/openRoad/make_tracks.tcl

# One column per read port, one row per pair of lanes. The site-aligned
# pitch preserves the isolated test's DIN and CLK alignment on M4 and M5.
set placed {}
foreach inst [$block getInsts] {
    if {![[$inst getMaster] isBlock]} { continue }
    set name [$inst getName]
    set plain [string map [list \\ ""] $name]
    if {![regexp {^registerFile/port(_([1-3]))?/slice\[([0-7])\]\.mem$} $plain _ _ col row]} {
        error "Unexpected operand slice $name"
    }
    if {$col eq ""} { set col 0 }
    set x [expr {3456 + 41040*$col}]
    set y [expr {4050 + 43200*$row}]
    place_macro -macro_name $name -location [list [expr {$x/1000.0}] [expr {$y/1000.0}]] -orientation R0 -exact
    if {[$inst getLocation] ne [list $x $y] || [dict exists $placed $col,$row]} {
        error "Unexpected macro position for $name"
    }
    dict set placed $col,$row $name
}
if {[dict size $placed] != 32} { error "Expected all 32 operand slices" }
cut_rows -halo_width_x 0.54 -halo_width_y 0.54

# Separate array and peripheral supplies, with standard-cell rails on
# M1/M2 and the same three upper straps as the single-macro fixture.
add_global_connection -net VDD -pin_pattern {^(VDD|vdd!)$} -power
add_global_connection -net VCTRL -pin_pattern {^vctrl!$} -power
add_global_connection -net VSS -pin_pattern {^(VSS|vss!)$} -ground
global_connect
set_voltage_domain -name CORE -power VDD -ground VSS -secondary_power VCTRL
define_pdn_grid -name top -voltage_domains CORE -pins M7
foreach layer {M1 M2} {
    add_pdn_stripe -grid top -layer $layer -width 0.018 -pitch 0.54 -offset 0 -followpins
}
add_pdn_stripe -grid top -layer M5 -width 0.12 -spacing 0.072 -pitch 2.16 -offset 1.5 -nets {VDD VSS}
# Leave room for full vias near the ends of the M5 control stripes.
foreach {layer offset} {M6 1.30 M7 1.30} {
    add_pdn_stripe -grid top -layer $layer -width 0.288 -spacing 0.288 \
        -pitch 4.32 -offset $offset -nets {VDD VSS VCTRL} -snap_to_grid
}
foreach pair {{M1 M2} {M2 M5} {M5 M6} {M6 M7}} {
    add_pdn_connect -grid top -layers $pair
}
define_pdn_grid -macro -name memory -cells {gpu_vrf256x64} -grid_over_pg_pins -halo {0.54 0.54 0.54 0.54}
add_pdn_connect -grid memory -layers {M5 M6}
pdngen

# A connected supply net can still miss some of the parallel macro stripes.
# Check full-width M5/M6 via landings on each of the eight M5 stripes per rail.
# This translation uses the fixed R0 orientation above and 1 nm database units.
proc check_stripes {net pin_name} {
    set vias {}
    foreach wire [$net getSWires] {
        foreach box [$wire getWires] {
            if {![$box isVia]} { continue }
            set via [$box getTechVia]
            if {$via eq "NULL"} { set via [$box getBlockVia] }
            if {[[$via getBottomLayer] getName] eq "M5" && [[$via getTopLayer] getName] eq "M6"} {
                dict set vias [list [$box xMin] [$box xMax]] [$box yMin] [$box yMax]
            }
        }
    }
    set pins 0
    set expected [expr {$pin_name eq "vctrl!" ? 6 : 7}]
    foreach term [$net getITerms] {
        set inst [$term getInst]
        if {![[$inst getMaster] isBlock]} { continue }
        set master_pin [$term getMTerm]
        if {[$master_pin getName] ne $pin_name || [$inst getOrient] ne "R0"} {
            error "Wrong supply or orientation for [$inst getName]"
        }
        lassign [$inst getLocation] x y
        set stripes 0
        foreach port [$master_pin getMPins] {
            foreach rect [$port getGeometry] {
                if {[[$rect getTechLayer] getName] ne "M5"} { continue }
                set span [list [expr {$x+[$rect xMin]}] [expr {$x+[$rect xMax]}]]
                set n 0
                if {[dict exists $vias $span]} {
                    dict for {lo hi} [dict get $vias $span] {
                        if {$lo >= $y+[$rect yMin] && $hi <= $y+[$rect yMax]} { incr n }
                    }
                }
                if {$n != $expected} {
                    error "Found $n of $expected vias on [$inst getName]/$pin_name M5 stripe at $span"
                }
                incr stripes
            }
        }
        if {$stripes != 8} { error "Unexpected stripe count for [$inst getName]/$pin_name" }
        incr pins
    }
    if {$pins != 32} { error "Expected all VRF instances on [$net getName]" }
    puts "[$net getName] has [expr {8*$pins}] M5 stripes with $expected vias per stripe."
}
foreach {rail pin_name} {VDD vdd! VSS vss! VCTRL vctrl!} {
    check_stripes [$block findNet $rail] $pin_name
}

# Identify the unbuffered clock for the router. This fixture has no SRAM
# Liberty model and never uses the nominal period to infer a frequency.
create_clock -name core_clock -period 1000 [get_ports clock]
set_routing_layers -signal M2-M9 -clock M4-M9
set mode auto
if {[info exists ::env(VRF_RECEIVERS)]} { set mode $::env(VRF_RECEIVERS) }
if {$mode ni {auto local buffered short driven tree early}} { error "Unexpected VRF receiver mode" }
set fixed {}
if {$mode ne "auto"} {
    # Leave 18 sites between gate and macro, including the 10-site halo.
    # Each 432 nm bit pitch supplies at least one separate 270 nm row.
    # Place the A-input receiver of each read bit beside its M2 contact.
    source [file join [file dirname [info script]] manager_receivers.tcl]
    dict for {name connection} [vrf_receivers $block] {
        lassign $connection inst output gate
        lassign [$inst getLocation] x y
        set cell [$gate getMaster]
        if {[$cell getWidth] != 324 || [$cell getHeight] != 270} { error "Unexpected receiver size" }
        set pads [[lindex [$output getMPins] 0] getGeometry]
        set rect [lindex $pads 0]
        if {[llength $pads] != 1 || [[$rect getTechLayer] getName] ne "M2" ||
            [$rect xMin] != 0} { error "Unexpected DOUT geometry" }
        set row [expr {($y + ([$rect yMin] + [$rect yMax])/2)/270}]
        $gate setOrient [expr {$row%2 ? "MX" : "R0"}]
        set target [list [expr {$x-1296}] [expr {270*$row}]]
        $gate setLocation {*}$target
        $gate setPlacementStatus FIRM
        dict set fixed $name $target
    }
    puts "Fixed [dict size $fixed] read data receivers."
}
set drivers {}
if {$mode in {driven tree early}} {
    source [file join [file dirname [info script]] manager_inputs.tcl]
    set drivers [vrf_input_drivers $block]
    if {$mode in {tree early}} {
        source [file join [file dirname [info script]] manager_tree.tcl]
        lassign [vrf_control_tree $block [expr {$mode eq "early"}]] branches gates
        set drivers [dict merge $drivers $branches]
        if {$mode eq "tree"} { set drivers [dict merge $drivers $gates] }
    }
}
global_placement -skip_io -density 0.35
place_pins -hor_layers M8 -ver_layers M9
global_placement -density 0.35
if {$mode in {buffered short driven tree early}} {
    # Keep the clock and every SRAM-to-A wire intact. The shared enables
    # on B must remain free to take repeater buffers.
    source $platform/setRC.tcl
    set_input_transition 12 [all_inputs]
    set_dont_touch [get_nets clock]
    dict for {name target} $fixed {
        set_dont_touch [get_nets -of_objects [get_pins $name/A]]
    }
    estimate_parasitics -placement
    if {$mode in {buffered driven tree early}} {
        repair_design -slew_margin 65 -cap_margin 50 -max_wire_length 160
        if {$mode eq "early"} { vrf_size_read $block $gates }
    } else {
        # More repeaters to split long writeback nets, at a wire-delay cost.
        repair_design -slew_margin 60 -cap_margin 45 -max_wire_length 100
    }
    vrf_receivers $block
    global_connect
    set cells [expr {[llength [$block getInsts]]-$macros}]
    report_design_area
}
proc check_manager_placement {block interfaces macros cells} {
    check_placement -verbose
    dict for {name target} $interfaces {
        set gate [$block findInst $name]
        if {[$gate getPlacementStatus] ne "FIRM" || [$gate getLocation] ne $target} {
            error "Displaced interface cell $name"
        }
    }
    foreach rail {VDD VSS VCTRL} {
        set net [$block findNet $rail]
        set expected [expr {$rail eq "VCTRL" ? $macros : $macros+$cells}]
        if {[llength [$net getITerms]] != $expected || ![llength [$net getBTerms]]} {
            error "Missing supply pin on $rail"
        }
        check_power_grid -net $rail
    }
}
set interfaces [dict merge $fixed $drivers]
detailed_placement
check_manager_placement $block $interfaces $macros $cells
pin_access -verbose 2
if {$mode eq "early"} {
    vrf_route_grant $block $interfaces
    set cells [expr {[llength [$block getInsts]]-$macros}]
    check_manager_placement $block $interfaces $macros $cells
} else {
    global_route -verbose
}
set f [file tempfile report]
close $f
try {
    detailed_route -output_drc $report -droute_end_iter 24
    if {![design_is_routed -verbose] || [detailed_route_num_drvs] != 0 || [file size $report]} {
        set f [open $report]
        puts [read $f 1800]
        close $f
        error "Incomplete signal routing or detailed router violations"
    }
} finally {
    file delete $report
}
set signals 0
set contacts 0
foreach net [$block getNets] {
    if {[$net getSigType] in {POWER GROUND}} { continue }
    if {[$net getWire] eq "NULL"} { error "Missing wire on [$net getName]" }
    foreach pin [$net getITerms] {
        if {[[[$pin getInst] getMaster] isBlock]} { incr contacts }
    }
    incr signals
}
if {$contacts != 32*147} { error "Unexpected VRF connections on routed nets" }
puts "Routed $signals nets with $contacts SRAM signal pins across $macros macros and $cells standard cells."
