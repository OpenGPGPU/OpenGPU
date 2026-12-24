# OpenROAD diagnostic for the two SRAM Liberty models, with quiet data pins.
# Keep the clock running in every mode. This does not model a GPU workload.
set flow /OpenROAD-flow-scripts/flow
read_lef $flow/platforms/asap7/lef/asap7_tech_1x_201209.lef
foreach width {32 64} {
  set name srambank_64x4x${width}_6t122
  read_liberty /sram/LIB/$name.lib
  read_lef /sram/LEF/$name.lef
}
set f [file tempfile netlist]
puts $f {
  module SramProbe(input clock, input [7:0] addr, input [63:0] wd,
                   input sel, input rd, input wr, output [31:0] a, output [63:0] b);
    srambank_64x4x32_6t122 m32 (.clk(clock), .ADDRESS(addr), .wd(wd[31:0]),
      .banksel(sel), .read(rd), .write(wr), .dataout(a));
    srambank_64x4x64_6t122 m64 (.clk(clock), .ADDRESS(addr), .wd(wd),
      .banksel(sel), .read(rd), .write(wr), .dataout(b));
  endmodule
}
close $f
read_verilog $netlist
file delete $netlist
link_design SramProbe
# Both pinned libraries use ns. Check the printed units before comparing runs.
report_units
foreach period {1 2} {
  create_clock -name core_clock -period $period [get_ports clock]
  set_power_activity -input -activity 0 -duty 0
  foreach {mode select read write} {idle 0 0 0 read 1 1 0 write 1 0 1} {
    set_power_activity -input_ports [get_ports sel] -activity 0 -duty $select
    set_power_activity -input_ports [get_ports rd] -activity 0 -duty $read
    set_power_activity -input_ports [get_ports wr] -activity 0 -duty $write
    puts "Period $period ns, $mode"
    report_power -instances [get_cells {m32 m64}] -digits 7
  }
}
