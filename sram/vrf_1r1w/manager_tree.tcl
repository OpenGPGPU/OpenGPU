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

# Walk back from RE through combinational drivers only. Keep the final
# eleven levels close to the distribution tree in the center channel.
proc vrf_read_gates {net} {
    set fixed {}
    set todo [list $net]
    for {set level 0} {$level < 11} {incr level} {
        set inputs {}
        foreach wire $todo {
            foreach term [$wire getITerms] {
                if {[[$term getMTerm] getIoType] ne "OUTPUT"} { continue }
                set gate [$term getInst]
                set name [$gate getName]
                set master [$gate getMaster]
                if {[$master isBlock] || [string match "DFF*" [$master getName]] ||
                    [dict exists $fixed $name]} { continue }
                set idx [dict size $fixed]
                if {$idx >= 144 || [$master getWidth] > 864 || [$master getHeight] != 270 ||
                    [$gate getPlacementStatus] eq "FIRM"} {
                    error "No slot in the RE channel for $name"
                }
                set row [expr {646 + $idx/72}]
                set target [list [expr {21600 + 864*($idx%72)}] [expr {270*$row}]]
                $gate setOrient [expr {$row%2 ? "MX" : "R0"}]
                $gate setLocation {*}$target
                $gate setPlacementStatus FIRM
                dict set fixed $name $target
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

proc vrf_control_tree {block} {
    lassign [vrf_branches $block] branches root
    set gates [vrf_read_gates $root]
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
    return [dict merge $branches $gates]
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
