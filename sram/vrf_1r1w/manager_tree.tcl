# Each of the four quadrants contains two operand ports and four
# adjacent 64-bit slices. Split shared address and enable loads before
# placement so that repair_design can optimize each branch separately.
proc vrf_control_group {pin} {
    set port [$pin port_name]
    if {![regexp {^(RE|WE|WA\[[0-7]\])$} $port]} { return {} }
    set macro [[sta::sta_to_db_pin $pin] getInst]
    lassign [$macro getLocation] x y
    set dx [expr {$x-3456}]
    set dy [expr {$y-4050}]
    if {$dx < 0 || $dy < 0 || $dx%41040 || $dy%43200 || $dx >= 4*41040 || $dy >= 8*43200} {
        error "Unexpected slice location on [$macro getName]"
    }
    return [list $port [expr {$dx/(2*41040)}] [expr {$dy/(4*43200)}]]
}

# Ten branch buffers in a free row between macro rows, on the 54 nm grid.
proc vrf_branch_location {key} {
    lassign $key port column half
    set index [lsearch -exact {RE WE WA[0] WA[1] WA[2] WA[3] WA[4] WA[5] WA[6] WA[7]} $port]
    if {$index < 0} { error "Unexpected branch port $port" }
    return [list [expr {19440 + 1080*$index + 82080*$column}] [expr {88560 + 172800*$half}]]
}

proc vrf_branches {block} {
    set groups {}
    set nets {}
    foreach inst [get_cells -hierarchical * -filter "ref_name == gpu_vrf256x64"] {
        foreach pin [get_pins -of_objects $inst] {
            set key [vrf_control_group $pin]
            if {![llength $key]} { continue }
            set port [lindex $key 0]
            set driver [check_vrf_driver $pin [string range $port 0 1]]
            set input [get_pins [$driver getName]/A]
            if {[llength $input] != 1} { error "Missing driver input on [$driver getName]" }
            set wire [[$driver findITerm A] getNet]
            if {[dict exists $nets $port] && [dict get $nets $port] ne $wire} {
                error "Expected one shared net for $port"
            }
            dict set nets $port $wire
            dict lappend groups $key [lindex $input 0]
        }
    }

    set fixed {}
    dict for {key pins} $groups {
        if {[llength $pins] != 8} { error "Expected eight local drivers for $key" }
        set cell BUFx8_ASAP7_75t_SL
        set buf [insert_buffer -buffer_cell $cell -load_pins $pins \
            -buffer_name vrf_branch -net_name vrf_branch_net]
        set name [get_full_name $buf]
        set gate [$block findInst $name]
        if {$gate eq "NULL" || [[$gate getMaster] getName] ne $cell || [dict exists $fixed $name]} {
            error "Missing or duplicated branch $name"
        }
        set target [vrf_branch_location $key]
        $gate setOrient R0
        $gate setLocation {*}$target
        $gate setPlacementStatus FIRM
        dict set fixed $name $target
    }
    if {[dict size $fixed] != 40} { error "Incomplete control tree" }
    global_connect
    return [list $fixed [dict get $nets RE]]
}

# The tree baseline fixes the final eleven combinational levels. For
# early grants, seed the grant logic through its launching flops in
# six rows of the center channel. Leave room for repair_design to grow
# inverters and buffers while these locations are still fixed.
proc vrf_read_gates {todo early} {
    set fixed {}
    set ends [lrepeat 6 10800]
    for {set level 0} {[llength $todo] && ($early || $level < 11)} {incr level} {
        set inputs {}
        foreach wire $todo {
            foreach term [$wire getITerms] {
                if {[[$term getMTerm] getIoType] ne "OUTPUT"} { continue }
                set gate [$term getInst]
                set name [$gate getName]
                set master [$gate getMaster]
                set flop [string match "DFF*" [$master getName]]
                if {[$master isBlock] || (!$early && $flop) ||
                    [dict exists $fixed $name]} { continue }
                if {$early} {
                    set x [lindex [lsort -integer $ends] 0]
                    set slot [lsearch -exact $ends $x]
                    set row [expr {645 + $slot}]
                    set pitch [expr {max([$master getWidth]+108,
                        [string match "INV*" [$master getName]] ? 594 : 0,
                        [string match "BUF*" [$master getName]] ? 810 : 0)}]
                    lset ends $slot [expr {$x + $pitch}]
                } else {
                    set idx [dict size $fixed]
                    if {$idx >= 144 || [$master getWidth] > 864} { error "RE slot overflow for $name" }
                    set row [expr {646 + $idx/72}]
                    set x [expr {21600 + 864*($idx%72)}]
                }
                if {$x+[$master getWidth] > 165240 || [$master getHeight] != 270 ||
                    [$gate getPlacementStatus] eq "FIRM"} {
                    error "No slot in the RE channel for $name"
                }
                set target [list $x [expr {270*$row}]]
                $gate setOrient [expr {$row%2 ? "MX" : "R0"}]
                $gate setLocation {*}$target
                $gate setPlacementStatus FIRM
                dict set fixed $name $target
                if {$flop} { continue }
                foreach pin [$gate getITerms] {
                    set port [$pin getMTerm]
                    if {[$port getIoType] eq "INPUT" && [$port getSigType] eq "SIGNAL"} {
                        lappend inputs [$pin getNet]
                    }
                }
            }
        }
        set todo $inputs
    }
    if {![dict size $fixed]} { error "No RE logic" }
    return $fixed
}

proc vrf_control_tree {block early} {
    lassign [vrf_branches $block] branches root
    set roots [list $root]
    if {$early} {
        # The request-ready output and the macro enables share the grant.
        lappend roots [[$block findBTerm io_request_ready] getNet]
        set_io_pin_constraint -pin_names {io_request_ready} -region left:172-178
    }
    set gates [vrf_read_gates $roots $early]
    set controls {}
    foreach p [get_ports *] {
        set name [get_full_name $p]
        if {[regexp {^io_((writeback|cancel)_(valid|bits_(warpId|vd)\[[0-9]+\])|issue_ready)$} $name]} {
            lappend controls $name
        }
    }
    if {[llength $controls] != 19} { error "Unexpected manager control ports" }
    set_io_pin_constraint -pin_names $controls -region left:144-206
    puts "Fixed [dict size $branches] branch buffers and [dict size $gates] gates driving RE."
    return [list $branches $gates]
}

# Optimization only. A same-edge data check with a negative setup margin
# targets arrival 620 ps after launch at TT. The post-route checks reload
# the design with 250 ps I/O delays, no data check and no SRAM arcs.
proc vrf_size_read {block gates} {
    estimate_parasitics -placement
    set_output_delay 510 -clock core_clock [get_ports io_request_ready]
    set_input_delay 250 -clock core_clock [all_inputs -no_clock]
    set pins [get_pins -hierarchical */RE]
    if {[llength $pins] != 32} { error "Expected 32 read enables" }
    foreach pin $pins {
        set_data_check -rise_from [get_ports clock] -to $pin -setup -620
    }
    # Allow legalization after resizing, keeping all interface cells fixed.
    dict for {name target} $gates {
        [$block findInst $name] setPlacementStatus PLACED
    }
    foreach inst [$block getInsts] {
        if {[$inst getPlacementStatus] eq "FIRM" && ![[$inst getMaster] isBlock]} {
            set_dont_touch [get_cells [$inst getName]]
        }
    }
    report_worst_slack -max
    vrf_repair_setup
    report_worst_slack -max
}

proc vrf_repair_setup {} {
    repair_timing -setup -max_iterations 150 -repair_tns 100 \
        -skip_buffer_removal -skip_size_down -skip_pin_swap
}

# Global routing reveals detours that placement alone cannot estimate.
# Leave a quarter of the tracks for detailed routing. Permit repeaters
# before fixed loads during electrical repair, then protect the interface
# cells again for setup repair. DOUT nets and CLK stay untouched throughout.
proc vrf_route_grant {block interfaces} {
    set_global_routing_layer_adjustment M2-M9 0.25
    global_route -verbose -critical_nets_percentage 8
    dict for {name target} $interfaces { unset_dont_touch [get_cells $name] }
    estimate_parasitics -global_routing
    report_worst_slack -max
    foreach pass {electrical setup} {
        if {$pass eq "electrical"} {
            repair_design -slew_margin 70 -cap_margin 50 -max_wire_length 160
        } else {
            dict for {name target} $interfaces { set_dont_touch [get_cells $name] }
            vrf_repair_setup
        }
        global_route -start_incremental
        detailed_placement
        global_route -end_incremental
        estimate_parasitics -global_routing
        report_worst_slack -max
    }
    vrf_receivers $block
    global_connect
    report_design_area
}

# The resizer can split a quadrant further. Follow its noninverting
# repeaters back to the fixed branch that must feed this local driver.
proc vrf_trace_branch {driver key} {
    set seen {}
    set gate $driver
    while {1} {
        set net [[$gate findITerm A] getNet]
        if {$net eq "NULL" || [dict exists $seen $net] || [llength [$net getBTerms]]} {
            error "Missing branch or loop for $key"
        }
        dict set seen $net 1
        set sources {}
        foreach term [$net getITerms] {
            if {[[$term getMTerm] getIoType] eq "OUTPUT"} { lappend sources $term }
        }
        if {[llength $sources] != 1} { error "Expected one driver for $key" }
        set term [lindex $sources 0]
        set gate [$term getInst]
        set cell [[$gate getMaster] getName]
        set name [$gate getName]
        if {[[$term getMTerm] getName] ne "Y" || ![string match "BUFx*_ASAP7_75t_SL" $cell]} {
            error "Unexpected buffer $name for $key"
        }
        if {[regexp {(^|/)vrf_branch[0-9]+$} $name]} {
            if {$cell ne "BUFx8_ASAP7_75t_SL" || [$gate getPlacementStatus] ne "FIRM" ||
                [$gate getLocation] ne [vrf_branch_location $key]} {
                error "Invalid branch $name for $key"
            }
            return $name
        }
    }
}
