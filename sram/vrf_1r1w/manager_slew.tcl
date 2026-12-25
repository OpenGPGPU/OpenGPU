# Diagnostic for the manager's standard cells only. SRAM timing arcs and
# the clock tree are absent, so setup slack is not a meaningful result.
if {$::env(PVT) ni {SS TT FF}} { error "Expected SS, TT or FF" }
set platform /OpenROAD-flow-scripts/flow/platforms/asap7
foreach family {AO INVBUF OA SEQ SIMPLE} {
    set libs [glob $platform/lib/NLDM/asap7sc7p5t_${family}_SLVT_$::env(PVT)_nldm_*.lib*]
    if {[llength $libs] != 1} { error "Unexpected $family liberty set" }
    read_liberty [lindex $libs 0]
}
read_db /out/manager.odb
read_spef /out/manager.spef
create_clock -name core_clock -period 1000 [get_ports clock]
set_input_transition 12 [all_inputs]
set_input_delay 250 -clock core_clock [all_inputs -no_clock]
set_output_delay 250 -clock core_clock [all_outputs]
set total 0
set f [file tempfile report]
close $f
try {
    report_parasitic_annotation > $report
    set f [open $report]
    set coverage [read $f]
    close $f
    puts -nonewline $coverage
    if {![regexp -line {^Found 0 unannotated drivers\.$} $coverage] ||
        ![regexp -line {^Found 0 partially unannotated drivers\.$} $coverage]} {
        error "Incomplete manager parasitics"
    }
    foreach kind {max_slew max_capacitance} {
        report_check_types -$kind -violators -digits 3 -no_line_splits > $report
        set f [open $report]
        set text [read $f]
        close $f
        puts -nonewline $text
        set count [regexp -all {\(VIOLATED\)} $text]
        if {$count == 0 && [string trim $text] ne ""} { error "Unexpected $kind report" }
        puts "$::env(PVT) $kind violations $count"
        incr total $count
    }
} finally {
    file delete $report
}

# Track the other input of every gate that receives a DOUT. In the
# pinned SLVT libraries the transition limit on B is 320 ps.
source [file join [file dirname [info script]] manager_receivers.tcl]
set failures 0
set worst 0
dict for {name connection} [vrf_receivers [ord::get_db_block]] {
    set slew [get_property [get_pins $name/B] slew_max]
    if {!($slew > 0 && $slew < Inf)} { error "No slew on $name/B" }
    if {$slew > 320} { incr failures }
    set worst [expr {max($worst, $slew)}]
}
puts "$::env(PVT) enable slews above 320 ps: $failures of 2048, worst $worst ps."
if {[info exists ::env(VRF_RECEIVERS)] && $::env(VRF_RECEIVERS) in {buffered short} &&
    ($total || $failures)} {
    error "Standard-cell limits exceeded after buffer insertion"
}
