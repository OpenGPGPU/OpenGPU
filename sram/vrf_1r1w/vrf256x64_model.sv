// Simulation only. Signal pins match the single-clock GDS and LEF.
module gpu_vrf256x64 (
    input wire CLK, RE, WE,
    input wire [7:0] RA, WA,
    input wire [63:0] DIN,
    output reg [63:0] DOUT
);
`ifndef SYNTHESIS
  reg [63:0] data [255:0];
  always @(posedge CLK) begin
    if (RE && WE && RA == WA)
      $fatal(1, "1R1W cannot read and write the same row");
  end

  always @(posedge CLK) begin
    if (RE)
      DOUT <= data[RA];
  end

  always @(posedge CLK) begin
    if (WE)
      data[WA] <= DIN;
  end
`endif
endmodule
