# Driver sizes use the estimated input load of each pin group.
proc vrf_driver_cell {group} {
    switch $group {
        DIN { return BUFx2_ASAP7_75t_SL }
        RA - WA - RE { return BUFx3_ASAP7_75t_SL }
        WE { return BUFx6f_ASAP7_75t_SL }
        default { error "Unexpected VRF input group $group" }
    }
}

proc check_vrf_driver {pin group} {
    set load [sta::sta_to_db_pin $pin]
    set net [$load getNet]
    set pair [$net getITerms]
    if {[llength $pair] != 2 || [llength [$net getBTerms]]} {
        error "Expected a private driver on [get_full_name $pin]"
    }
    lassign $pair a b
    set output [expr {$a eq $load ? $b : $a}]
    set gate [$output getInst]
    if {[[$output getMTerm] getName] ne "Y" || [[$gate getMaster] getName] ne [vrf_driver_cell $group] ||
        [$gate getPlacementStatus] ne "FIRM"} {
        error "Unexpected input driver on [get_full_name $pin]"
    }
    return $gate
}

# Terminate long address, enable and write-data wires in standard cells.
# Keep the last hop to each macro input short, and keep CLK on its own net.
proc vrf_input_drivers {block} {
    set fixed {}
    set local {}
    foreach inst [get_cells -hierarchical * -filter "ref_name == gpu_vrf256x64"] {
        set edges {}
        foreach pin [get_pins -of_objects $inst] {
            set name [$pin port_name]
            if {![regexp {^(DIN|RA|WA|RE|WE)(\[[0-9]+\])?$} $name _ group]} { continue }
            set term [sta::sta_to_db_pin $pin]
            set macro [$term getInst]
            set pad [[$term getMTerm] getMPins]
            set shape [[lindex $pad 0] getGeometry]
            if {[llength $pad] != 1 || [llength $shape] != 1 || [$macro getOrient] ne "R0"} {
                error "Unexpected input geometry on [$term getName]"
            }
            set rect [lindex $shape 0]
            lassign [$macro getLocation] x y
            set width [[$macro getMaster] getWidth]
            set height [[$macro getMaster] getHeight]
            if {$group eq "DIN"} {
                if {[$rect xMax] != $width} { error "Expected DIN on the right" }
                set left [expr {$x+$width+756}]
                set row [expr {($y+([$rect yMin]+[$rect yMax])/2)/270}]
            } else {
                # The upper and lower address contacts form tight clusters.
                # Sort on X and leave at least two empty sites between cells.
                if {$group in {RA RE} && [$rect yMax] == $height} {
                    set row [expr {($y+$height+810)/270}]
                } elseif {$group in {WA WE} && [$rect yMin] == 0} {
                    set row [expr {($y-1080)/270}]
                } else {
                    error "Unexpected edge for [$term getName]"
                }
                set left [expr {max($x, (($x+[$rect xMin]-216)/54)*54)}]
            }
            dict lappend edges $row [list $left $pin $group]
        }
        set count 0
        dict for {row items} $edges {
            set limit 0
            foreach item [lsort -integer -index 0 $items] {
                lassign $item left pin group
                set cell [vrf_driver_cell $group]
                set buf [insert_buffer -buffer_cell $cell -load_pins [list $pin] \
                    -buffer_name vrf_driver -net_name vrf_local]
                set name [get_full_name $buf]
                set gate [$block findInst $name]
                if {$gate eq "NULL" || [[$gate getMaster] getName] ne $cell || [dict exists $fixed $name]} {
                    error "Missing or duplicate VRF driver $name"
                }
                set left [expr {max($left,$limit)}]
                set limit [expr {$left+[[$gate getMaster] getWidth]+108}]
                set target [list $left [expr {270*$row}]]
                $gate setOrient [expr {$row%2 ? "MX" : "R0"}]
                $gate setLocation {*}$target
                $gate setPlacementStatus FIRM
                dict set fixed $name $target
                lappend local [$pin net]
                incr count
            }
        }
        if {$count != 82} { error "Missing nonclock drivers on [get_full_name $inst]" }
    }
    if {[dict size $fixed] != 2624} { error "Incomplete VRF input driver placement" }
    set_dont_touch $local
    global_connect
    puts "Fixed [dict size $fixed] input drivers."
    return $fixed
}
