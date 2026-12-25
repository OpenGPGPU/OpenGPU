# Link the original manager or the same gates with the 1R1W operand store.
set platform /OpenROAD-flow-scripts/flow/platforms/asap7
read_lef $platform/lef/asap7_tech_1x_201209.lef
read_lef $platform/lef/asap7sc7p5t_28_SL_1x_220121a.lef
foreach family {AO INVBUF OA SEQ SIMPLE} {
    set libs [glob $platform/lib/NLDM/asap7sc7p5t_${family}_SLVT_TT_nldm_*.lib*]
    if {[llength $libs] != 1} { error "Unexpected $family liberty set" }
    read_liberty [lindex $libs 0]
}
if {$::env(VRF_NATIVE)} {
    set master gpu_vrf256x64
    set count 32
    set pins 147
    read_lef /native.lef
    read_verilog native.v
} else {
    set master srambank_64x4x64_6t122
    set count 64
    set pins 140
    read_lef /paired.lef
    read_verilog /manager.v
}
link_design VectorRegisterManager
set block [ord::get_db_block]
set units [$block getDbUnitsPerMicron]
set clock [[$block findBTerm clock] getNet]
if {$units != 1000 || $clock eq "NULL"} { error "Unexpected length units or missing clock" }
set logic 0
set memory 0
set macros 0
set cells 0
set ports {}
foreach inst [$block getInsts] {
    set cell [$inst getMaster]
    set area [expr {[$cell getWidth] * [$cell getHeight]}]
    if {$area <= 0} { error "No LEF area for [$cell getName]" }
    if {[$cell getName] ne $master} {
        if {[$cell isBlock]} { error "Unexpected block [$cell getName]" }
        incr logic $area
        incr cells
        continue
    }
    incr memory $area
    incr macros
    if {![$cell isBlock]} { error "Expected SRAM block" }
    set connected 0
    set clocks 0
    set spare 0
    foreach iterm [$inst getITerms] {
        set term [$iterm getMTerm]
        if {[$term getSigType] in {POWER GROUND}} { continue }
        set net [$iterm getNet]
        # The reference LEF has five extra delay-select pins absent from the RTL and Liberty.
        if {!$::env(VRF_NATIVE) && [regexp {^sdel\[[0-4]\]$} [$term getName]]} {
            if {$net ne "NULL"} { error "Unexpected delay-select connection" }
            incr spare
            continue
        }
        if {$net eq "NULL"} { error "Unconnected [$inst getName] [$term getName]" }
        if {[llength [$net getITerms]] == 1 && ![llength [$net getBTerms]]} {
            error "Dangling [$inst getName] [$term getName]"
        }
        if {[$term getName] in {CLK clk}} {
            if {$net ne $clock} { error "Wrong clock on [$inst getName]" }
            incr clocks
        }
        incr connected
    }
    if {$spare != ($::env(VRF_NATIVE) ? 0 : 5)} { error "Unexpected delay-select inventory" }
    if {$connected != $pins || $clocks != 1} { error "Unexpected pin count $connected on [$inst getName]" }
    if {![regexp {^registerFile/(port(_[1-3])?)/} [$inst getName] _ port]} {
        error "Unexpected operand instance [$inst getName]"
    }
    dict incr ports $port
}
if {$macros != $count || [dict size $ports] != 4} { error "Unexpected memory count $macros or ports $ports" }
dict for {name n} $ports {
    if {$n != $count/4} { error "Unexpected slices for $name" }
}
set scale [expr {1.0/$units/$units}]
puts [format "%s x %d + %d cells, macro %.6f logic %.6f total %.6f um2" \
    $master $macros $cells [expr {$memory*$scale}] [expr {$logic*$scale}] [expr {($memory+$logic)*$scale}]]
