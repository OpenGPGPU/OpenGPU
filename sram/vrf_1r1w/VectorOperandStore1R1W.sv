// One experimental operand port for the eight-warp, 16-lane host.
// Each 64-bit slice holds two consecutive lanes. The output holds on !io_read.
module VectorOperandStore1R1W (
    input wire clock, io_read,
    input wire [7:0] io_readAddress,
    input wire io_write,
    input wire [7:0] io_writeAddress,
    input wire [511:0] io_writeData,
    output wire [511:0] io_readData
);
  for (genvar k = 0; k < 8; k = k + 1) begin : slice
    gpu_vrf256x64 mem (
      .CLK(clock), .RE(io_read), .WE(io_write),
      .RA(io_readAddress), .WA(io_writeAddress),
      .DIN(io_writeData[64*k +: 64]), .DOUT(io_readData[64*k +: 64])
    );
  end
endmodule
