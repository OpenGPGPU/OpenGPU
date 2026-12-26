# SRAM timing arcs and the clock tree are absent even with input loads.
# Report electrical limits, input arrivals and standard-cell power sensitivity.
if {$::env(PVT) ni {SS TT FF}} { error "Expected SS, TT or FF" }
set platform /OpenROAD-flow-scripts/flow/platforms/asap7
foreach family {AO INVBUF OA SEQ SIMPLE} {
    set libs [glob $platform/lib/NLDM/asap7sc7p5t_${family}_SLVT_$::env(PVT)_nldm_*.lib*]
    if {[llength $libs] != 1} { error "Unexpected $family liberty set" }
    read_liberty [lindex $libs 0]
}
set with_loads [info exists ::env(VRF_PIN_LIB)]
set mode auto
if {[info exists ::env(VRF_RECEIVERS)]} { set mode $::env(VRF_RECEIVERS) }
if {$mode ni {auto local buffered short driven tree early}} { error "Unexpected VRF receiver mode" }
set driven [expr {$mode in {driven tree early}}]
set tree [expr {$mode in {tree early}}]
if {$driven && !$with_loads} { error "Expected the VRF load library for local input drivers" }
if {$with_loads} {
    read_liberty $::env(VRF_PIN_LIB)
    if {[llength [get_lib_cells -quiet vrf_loads_$::env(PVT)/gpu_vrf256x64]] != 1} {
        error "Expected the matching VRF load library"
    }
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

# Check each bound terminal, not just the library pin definitions. Count the
# clock separately because the ideal tree cannot predict its slew or power.
proc report_vrf_inputs {driven tree} {
    set instances [get_cells -hierarchical * -filter "ref_name == gpu_vrf256x64"]
    if {[llength $instances] != 32} { error "Expected 32 native macros" }
    set scene [sta::cmd_scene]
    set count {}
    set worst {}
    set slowest {}
    set first {}
    set last {}
    set late_count {}
    set branches {}
    set read_enables {}
    set clock 0
    set above_fast 0
    set above_slow 0
    foreach inst $instances {
        set inputs 0
        foreach pin [get_pins -of_objects $inst] {
            if {![$pin is_load] || [$pin is_pwr_gnd]} { continue }
            set port [$pin liberty_port]
            if {$port eq "NULL" || $port eq ""} { error "Unbound pin [get_full_name $pin]" }
            set name [$port name]
            set ff [sta::capacitance_sta_ui [$port capacitance $scene max]]
            if {!($ff > 0 && $ff < Inf)} { error "Missing load on $name" }
            incr inputs
            if {$name eq "CLK"} {
                set clock [expr {$clock + $ff}]
                continue
            }
            if {![regexp {^(DIN|RA|WA|RE|WE)(\[[0-9]+\])?$} $name _ group]} {
                error "Unexpected macro input $name"
            }
            dict incr count $group
            if {$group eq "RE"} { lappend read_enables $pin }
            if {$driven} { set driver [check_vrf_driver $pin $group] }
            if {$tree && $group in {RE WA WE}} {
                set key [vrf_control_group $pin]
                dict incr branches [vrf_trace_branch $driver $key]
            }
            set slew [get_property $pin slew_max]
            if {!($slew > 0 && $slew < Inf)} { error "No slew on [get_full_name $pin]" }
            # Measure arrival relative to the ideal launch edge. These
            # values exclude SRAM setup and hold constraints and clock skew.
            set past_edge 0
            foreach edge {rise fall} {
                set early [get_property $pin arrival_min_$edge]
                set late [get_property $pin arrival_max_$edge]
                if {!($early > -Inf && $early <= $late && $late < Inf)} {
                    error "No $edge arrivals at [get_full_name $pin]"
                }
                if {![dict exists $first $group] || $early < [dict get $first $group]} {
                    dict set first $group $early
                }
                if {![dict exists $last $group] || $late > [dict get $last $group]} {
                    dict set last $group $late
                    if {$group eq "RE"} { set latest_re $pin }
                }
                if {$late > 1000} { set past_edge 1 }
            }
            dict incr late_count $group $past_edge
            # Compare the two full ramps at the 10% and 90% Liberty
            # thresholds. Neither sample is a maximum transition limit.
            if {$slew > 9.6} { incr above_fast }
            if {$slew > 38.4} { incr above_slow }
            if {![dict exists $worst $group] || $slew > [dict get $worst $group]} {
                dict set worst $group $slew
                dict set slowest $group $pin
            }
        }
        if {$inputs != 83} { error "Expected 83 loaded inputs per instance" }
    }
    if {$tree} {
        if {[dict size $branches] != 40 || [lsort -unique [dict values $branches]] ne "8"} {
            error "Expected 40 branches of 8 drivers"
        }
        puts "$::env(PVT) verified 40 control branches feeding 320 local drivers"
    }
    puts "$::env(PVT) 32 CLK inputs, $clock fF without clock tree"
    puts "$::env(PVT) $above_fast / $above_slow of 2624 input slews exceed 9.6 / 38.4 ps"
    set slews {}
    foreach {group n} {DIN 2048 RA 256 WA 256 RE 32 WE 32} {
        if {[dict get $count $group] != $n} { error "Missing $group pins" }
        lappend slews [expr {int(ceil([dict get $worst $group]))}]
        set pin [dict get $slowest $group]
        puts "$::env(PVT) $group arrivals [dict get $first $group] to [dict get $last $group] ps, [dict get $late_count $group] past 1 ns"
        puts "$::env(PVT) $n $group inputs, worst [dict get $worst $group] ps on [get_full_name $pin]"
    }
    # Keep both transitions on one physical pin. Use the nominal next
    # sampling edge for pin_capture.py, without assigning setup slack.
    set rise [expr {[get_property $latest_re arrival_max_rise] - 1000}]
    set fall [expr {[get_property $latest_re arrival_max_fall] - 1000}]
    puts "$::env(PVT) RE rise/fall offsets $rise $fall ps on [get_full_name $latest_re]"
    if {$tree} {
        # Include both RE edges from this pin. Other groups use the
        # fixed setup/hold stimulus in pin_capture.py.
        puts [format {pin_capture.py --corner %s --slew-ps %s --re-offset-ps %.1f %.1f} \
            $::env(PVT) $slews $rise $fall]
    }
    # A legal standard-cell output can drive a much slower write-enable
    # edge at the far end of a shared net.
    set net [[dict get $slowest WE] net]
    foreach driver [get_pins -of_objects $net] {
        if {[$driver is_driver]} {
            puts "WE driver [get_full_name $driver] slew [get_property $driver slew_max] ps"
        }
    }
    report_net -digits 4 [get_full_name $net]
    # The load-only Liberty intentionally leaves the receiving pin
    # unconstrained. Trace the worst RE arrival without assigning it slack.
    report_checks -to $read_enables -unconstrained -path_delay max \
        -fields {slew net capacitance fanout} -digits 2 -group_path_count 1
    report_checks -from [get_ports io_writeback_valid] -to $read_enables \
        -unconstrained -path_delay max -digits 2 -group_path_count 1
    # Separate the internal launch from the external writeback path.
    # This comparison has no input delay and still includes the scoreboard.
    report_checks -from [all_registers -clock_pins] -to $read_enables \
        -unconstrained -path_delay max -digits 2 -group_path_count 1
}
if {$driven} { source [file join [file dirname [info script]] manager_inputs.tcl] }
if {$tree} { source [file join [file dirname [info script]] manager_tree.tcl] }
if {$with_loads} { report_vrf_inputs $driven $tree }

if {$mode in {buffered short driven tree early} && ($total || $failures)} {
    error "Standard-cell limits exceeded after buffer insertion"
}

# The RE placement target is deliberately absent. These reports cover
# constrained logic paths only, with ideal clocks and no macro arcs.
if {$with_loads} {
    puts "$::env(PVT) constrained paths excluding SRAM timing"
    report_worst_slack -max -digits 3
    report_worst_slack -min -digits 3
}

# Compare placements with identical artificial switching. The
# input-only SRAM views contain no macro power tables. The clock is ideal.
if {$with_loads && $::env(PVT) eq "TT"} {
    foreach activity {0.1 0.2} {
        set_power_activity -global -activity $activity -duty 0.5
        puts "TT standard-cell sensitivity, global activity $activity per 1 ns cycle"
        report_power -digits 7
    }
}
