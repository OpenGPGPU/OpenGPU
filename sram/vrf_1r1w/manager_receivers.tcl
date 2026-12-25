# Match the point-to-point DOUT mapping in both placement and post-route checks.
proc vrf_receivers {block} {
    set receivers {}
    foreach inst [$block getInsts] {
        if {![[$inst getMaster] isBlock]} { continue }
        foreach term [$inst getITerms] {
            set output [$term getMTerm]
            if {![regexp {^DOUT\[[0-9]+\]$} [$output getName]]} { continue }
            set pair [[$term getNet] getITerms]
            if {[llength $pair] != 2} { error "Expected one DOUT receiver" }
            lassign $pair a b
            set input [expr {$a eq $term ? $b : $a}]
            set gate [$input getInst]
            set name [$gate getName]
            if {[[$input getMTerm] getName] ne "A" ||
                [[$gate getMaster] getName] ne "AND2x2_ASAP7_75t_SL" ||
                [dict exists $receivers $name]} {
                error "Unexpected DOUT receiver $name"
            }
            dict set receivers $name [list $inst $output $gate]
        }
    }
    if {[dict size $receivers] != 2048} { error "Incomplete DOUT coverage" }
    return $receivers
}
