// Cycle contract for the experimental phased array. Simulation only.
// The integration boundary must supply valid internal window/fire/sample timing.
module vrf256x64_model (
    input wire clk, re, we,
    input wire [7:0] ra, wa,
    input wire [63:0] din,
    output reg [63:0] dout
);
  reg [63:0] data [0:255];
  always @(posedge clk) begin
    if (re && we && ra == wa)
      $fatal(1, "1R1W cannot read and write the same row");
    if (re)
      dout <= data[ra];
    if (we)
      data[wa] <= din;
  end
endmodule
