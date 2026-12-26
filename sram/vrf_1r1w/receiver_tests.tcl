# Run on the SS early-grant route. Use synthetic A-pin arrivals to check
# the timing interface independently of any column simulation.
if {$::env(PVT) ne "SS" || $::env(VRF_RECEIVERS) ne "early"} { error "Expected the SS early route" }
set ::env(VRF_A_SLEW_PS) 18
source [file join [file dirname [info script]] manager_budget.tcl]

set digest [lindex [exec sha256sum /out/manager.spef] 0]
set rows [list "SS 1/7/63 $digest"]
foreach cycle {1 2 4 5 6 7 9 12} edge {rise fall rise fall rise fall rise fall} \
        mid {600 600 605 605 610 610 615 615} slew {18 18 18 18 12 12 24 24} {
    lappend rows [list $cycle $edge $mid $slew]
}
set margins [vrf_sampled_budget $rows]
foreach earlier {1 2} later {4 5} {
    lassign [dict get $margins $earlier] setup0 hold0
    lassign [dict get $margins $later] setup1 hold1
    if {abs($setup0 - $setup1 - 5) > 0.001 || abs($hold1 - $hold0 - 5) > 0.001} {
        error "Moving the midpoint by 5 ps must change setup and hold in opposite directions"
    }
}

proc reject_samples {input reason} {
    if {![catch {vrf_sampled_budget $input} message] || [string first $reason $message] != 0} {
        error "Expected $reason, got $message"
    }
}
reject_samples [lrange $rows 0 end-1] {Expected eight transitions}
reject_samples [lreplace $rows 0 0 "FF 1/7/63 $digest"] {Expected eight transitions}
reject_samples [lreplace $rows 0 0 {SS 1/7/63 wrong}] {Expected eight transitions}
reject_samples [lreplace $rows 0 0 "SS 1/7/64 $digest"] {Unknown receiver}
foreach bad {{2 rise 600 18} {1 fall 600 18} {1 rise 600 321} {1 rise 600 0} {1 rise 894 18}} {
    reject_samples [lreplace $rows 1 1 $bad] {Unexpected sample}
}
# This SS path needs more than the 120 ps left after a late rising edge.
reject_samples [lreplace $rows 1 1 {1 rise 880 18}] {Sampled path violation}
puts "Receiver timing controls passed"
