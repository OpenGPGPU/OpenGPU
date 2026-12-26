# Run the unmodified electrical and logic checks before applying any
# arrivals. Start at the receiver A pins so the external route
# from each SRAM output is charged only in the column transient.
source [file join [file dirname [info script]] manager_slew.tcl]

proc vrf_issue_input {inst output} {
    set path [string map [list "\\" ""] [$inst getName]]
    if {![regexp {^registerFile/port(?:_([1-3]))?/slice\[([0-7])\]\.mem$} $path _ port slice] ||
        ![regexp {^DOUT\[([0-9]+)\]$} [$output getName] _ bit] || $bit >= 64} {
        error "Unexpected operand output $path/[$output getName]"
    }
    if {$port eq ""} { set port 0 }
    set operand [lindex {vs1 vs2 vs2Odd oldVd} $port]
    set lane [expr {2*$slice + $bit/32}]
    set end [format {issueBits_%sData_%d[%d]$_DFFE_PP_/D} $operand $lane [expr {$bit%32}]]
    return [list $end "$port/$slice/$bit"]
}

proc vrf_receiver_budget {slew} {
    if {![string is double -strict $slew] || !($slew > 0 && $slew <= 320)} {
        error "Expected a positive A-pin slew within the 320 ps receiver limit"
    }
    set pins {}
    set expected {}
    dict for {name connection} [vrf_receivers [ord::get_db_block]] {
        lassign $connection inst output gate
        set pin [get_pins $name/A]
        lappend pins $pin
        lassign [vrf_issue_input $inst $output] end source
        dict set expected [get_full_name $pin] $end
        dict set sources [get_full_name $pin] $source
    }
    if {[llength [lsort -unique [dict values $expected]]] != 2048} {
        error "Expected 2,048 distinct operand registers"
    }
    # Use hypothetical receiver midpoints at 900 ps and 0 ps. The column
    # probe measures a different voltage threshold and clock reference.
    set_input_delay -clock core_clock -max 900 $pins
    set_input_delay -clock core_clock -min 0 $pins
    set_assigned_transition $slew $pins
    foreach edge {rise fall} {
        foreach type {max min} {
            set paths [find_timing_paths -${edge}_from $pins -path_delay $type \
                -group_path_count 2049 -endpoint_path_count 1]
            set pending $expected
            set negative 0
            set worst Inf
            foreach path $paths {
                set start [get_property $path startpoint]
                set name [get_full_name $start]
                set end [get_full_name [get_property $path endpoint]]
                if {$end ne [dict get $pending $name] ||
                    abs([get_property $start slew_$type] - $slew) > 0.001} {
                    error "Unexpected $edge $type path or slew from $name to $end"
                }
                dict unset pending $name
                set slack [get_property $path slack]
                if {!($slack > -Inf && $slack < Inf)} { error "Missing slack at $end" }
                if {$slack < 0} { incr negative }
                if {$slack < $worst} {
                    set worst $slack
                    set source [dict get $sources $name]
                    set endpoint $end
                }
            }
            if {[dict size $pending]} { error "Incomplete $edge $type receiver paths" }
            # With a fixed slew, shifting the receiver midpoint changes
            # arrival time one for one. Return the zero-slack boundary.
            set limit [expr {$type eq "max" ? 900 + $worst : -$worst}]
            puts [format {%s A slew %g ps, %s %s limit %.3f ps, %d/2048 negative at test delay, worst port/slice/bit %s to %s} \
                $::env(PVT) $slew $edge $type $limit $negative $source $endpoint]
        }
    }
}

# Replay each measured transition at its own receiver and issue register.
# The column transient has already charged the routed DOUT net and A pin.
proc vrf_sampled_budget {rows} {
    lassign [lindex $rows 0] corner source digest
    if {[llength $rows] != 9 || [llength [lindex $rows 0]] != 3 ||
        $corner ne $::env(PVT) || $digest ne [lindex [exec sha256sum /out/manager.spef] 0]} {
        error "Expected eight transitions for this corner and manager SPEF"
    }
    dict for {name connection} [vrf_receivers [ord::get_db_block]] {
        lassign $connection inst output gate
        lassign [vrf_issue_input $inst $output] end id
        if {$id eq $source} {
            if {[info exists pin]} { error "Duplicate receiver $source" }
            set pin [get_pins $name/A]
            set expected $end
        }
    }
    if {![info exists pin] || [llength $pin] != 1} { error "Unknown receiver $source" }
    # The 14-cycle column workload changes DOUT on these eight reads.
    # Check both directions independently of the transient generator.
    foreach row [lrange $rows 1 end] cycle {1 2 4 5 6 7 9 12} edge {rise fall rise fall rise fall rise fall} {
        lassign $row n direction mid slew
        if {[llength $row] != 4 || $n ne $cycle || $direction ne $edge ||
            ![string is double -strict $mid] || !($mid > 0 && $mid < 894) ||
            ![string is double -strict $slew] || !($slew > 0 && $slew <= 320)} {
            error "Unexpected sample at cycle $cycle"
        }
        set_input_delay -clock core_clock $mid $pin
        set_assigned_transition $slew $pin
        foreach type {max min} {
            set paths [find_timing_paths -${edge}_from $pin -path_delay $type \
                -group_path_count 2 -endpoint_path_count 1]
            if {[llength $paths] != 1} { error "Expected one $type path at $source cycle $cycle" }
            set path [lindex $paths 0]
            # A pin arrival query can invalidate OpenSTA's path objects.
            # Read every path property before checking the pin annotation.
            set start [get_property $path startpoint]
            set endpoint [get_full_name [get_property $path endpoint]]
            set slack($type) [get_property $path slack]
            if {[get_full_name $start] ne [get_full_name $pin] ||
                $endpoint ne $expected ||
                abs([get_property $start arrival_${type}_$edge] - $mid) > 0.001 ||
                abs([get_property $start slew_$type] - $slew) > 0.001} {
                error "Wrong $type path, arrival or slew at $source cycle $cycle"
            }
            if {!($slack($type) > -Inf && $slack($type) < Inf)} { error "Missing $type slack" }
        }
        puts [format {%s %s cycle %d %s A midpoint %.3f ps slew %.3f ps setup %.3f ps hold %.3f ps to %s} \
            $corner $source $cycle $edge $mid $slew $slack(max) $slack(min) $expected]
        if {$slack(max) < 0 || $slack(min) < 0} { error "Sampled path violation at $source cycle $cycle" }
        dict set margins $cycle [list $slack(max) $slack(min)]
    }
    return $margins
}

if {[info exists ::env(VRF_A_SAMPLES)]} {
    if {[info exists ::env(VRF_A_SLEW_PS)]} { error "Choose sampled or fixed slew" }
    set stream [open $::env(VRF_A_SAMPLES)]
    try {
        vrf_sampled_budget [split [string trimright [read $stream] "\n"] "\n"]
    } finally {
        close $stream
    }
} else {
    vrf_receiver_budget $::env(VRF_A_SLEW_PS)
}
