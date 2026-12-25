# Run with yosys -c in the ASAP7 NLDM directory. Check the logic at the
# ports and at every DFF and macro pin, independently of stored values.
foreach family {AO INVBUF OA SIMPLE} {
    yosys read_liberty {*}[glob asap7sc7p5t_${family}_SLVT_TT_nldm_*.lib*]
}
yosys read_liberty -lib asap7sc7p5t_SEQ_SLVT_TT_nldm_220123.lib
yosys read_verilog -sv -lib /src/vrf256x64_model.sv
yosys design -save cells
set top VectorRegisterManager
# Both drive strengths have QN = !D on the rising edge of CLK.
set flops [list $top/t:DFFHQNx1_ASAP7_75t_SL $top/t:DFFHQNx3_ASAP7_75t_SL]
foreach mode {local buffered} {
    yosys design -load cells
    yosys read_verilog /out/$mode.v
    yosys hierarchy -check -top $top
    yosys select -assert-count 32 $top/t:gpu_vrf256x64
    yosys select -assert-count 2497 {*}$flops
    yosys expose -evert $top/t:gpu_vrf256x64 {*}$flops
    yosys select -assert-none $top/t:DFF* $top/t:gpu_vrf256x64
    yosys flatten
    yosys rename -top $mode
    yosys design -stash $mode
}
foreach mode {local buffered} {
    yosys design -copy-from $mode $mode
}
yosys miter -equiv -flatten local buffered equiv
yosys hierarchy -check -top equiv
yosys opt -full
yosys check -assert
yosys sat -verify -prove trigger 0 equiv
