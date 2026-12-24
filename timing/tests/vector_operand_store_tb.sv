// Run against the emitted eight-warp store with concrete cold selector bits.
// Data in unwritten rows is unspecified. A concurrent write must still commit.
module vector_operand_store_tb;
  reg clock = 0, rd, wr;
  reg [7:0] ra, wa;
  reg [511:0] wd;
  wire [511:0] q;
  reg [511:0] model [0:255];
  reg [255:0] written = 0;
  reg [511:0] response;
  reg valid = 0;

  VectorOperandStore dut (
    .clock(clock), .io_read(rd), .io_readAddress(ra), .io_readData(q),
    .io_write(wr), .io_writeAddress(wa), .io_writeData(wd)
  );
  wire ar = dut.a_data_slices_memory.io_readEnable;
  wire aw = dut.a_data_slices_memory.io_writeEnable;
  wire br = dut.b_data_slices_memory.io_readEnable;
  wire bw = dut.b_data_slices_memory.io_writeEnable;

  task automatic step(input re, input [7:0] raddr, input we, input [7:0] waddr);
    integer j;
    begin
      rd = re;
      ra = raddr;
      wr = we;
      wa = waddr;
      for (j = 0; j < 16; j = j + 1)
        wd[j*32 +: 32] = $urandom;
      #1;
      if ((ar ^ br) !== rd || (aw ^ bw) !== wr ||
          ((ar && aw) || (br && bw) || (ar && br) || (aw && bw)) !== 1'b0)
        $fatal(1, "invalid bank enables for read %h write %h", ra, wa);
      if (rd) begin
        valid = written[ra];
        response = model[ra];
      end
      if (wr) begin
        written[wa] = 1;
        model[wa] = wd;
      end
      #1 clock = 1;
      #1 clock = 0;
      if (valid && response !== q)
        $fatal(1, "incorrect operand with read %b at %h", rd, ra);
    end
  endtask

  integer i;
  initial begin
    #2;
    for (i = 0; i < 256; i = i + 1)
      step(1, i ^ 8'h80, 1, i);
    for (i = 0; i < 256; i = i + 1)
      step(1, i, 0, 0);
    for (i = 0; i < 256; i = i + 1) begin
      step(1, i, 1, i ^ 8'h20);
      step(0, 0, 1, i);
      step(0, i, 0, i);
    end
    for (i = 0; i < 256; i = i + 1)
      step(1, i, 0, 0);
    $display("PASS vector operand routing and response hold");
    $finish;
  end
endmodule
