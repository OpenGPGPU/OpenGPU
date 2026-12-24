// Differential test against a production vector operand port, two 1RW banks
// versus eight width slices of the proposed 256 x 64 1R1W macro.
module vrf_1r1w_tb;
  reg clk = 0, re, we;
  reg [7:0] ra, wa;
  reg [511:0] din;
  wire [511:0] actual, candidate;
  reg [511:0] expected [0:255];
  reg [511:0] held;
  reg have_read = 0;
  integer i, j;

  VectorOperandStore packed_store (
    .clock(clk), .io_read(re), .io_readAddress(ra), .io_readData(actual),
    .io_write(we), .io_writeAddress(wa), .io_writeData(din)
  );
  for (genvar k = 0; k < 8; k = k + 1) begin : slice
    vrf256x64_model mem (
      .clk(clk), .re(re), .ra(ra), .we(we), .wa(wa),
      .din(din[64*k +: 64]), .dout(candidate[64*k +: 64])
    );
  end

  task automatic step(input ren, input [7:0] r, input wen, input [7:0] w);
    integer word;
    begin
      re = ren;
      we = wen;
      ra = r;
      wa = w;
      for (word = 0; word < 16; word = word + 1)
        din[32*word +: 32] = $urandom;
      if (re) begin
        held = expected[ra];
        have_read = 1;
      end
      if (we)
        expected[wa] = din;
      #2 clk = 1;
      #2 clk = 0;
      if (have_read && (actual !== held || candidate !== held || ^held === 1'bx))
        $fatal(1, "1R1W mismatch at read %b %h write %b %h", re, ra, we, wa);
    end
  endtask

  initial begin
    #2;
    for (i = 0; i < 256; i = i + 1)
      step(0, 0, 1, i);
    // The manager blocks same-warp collisions. Cover every legal row pair.
    for (i = 0; i < 256; i = i + 1) begin
      for (j = 0; j < 256; j = j + 1)
        if (i / 32 != j / 32)
          step(1, i, 1, j);
      step(0, 0, 1, i);
      step(0, i, 0, 0);
    end
    for (i = 0; i < 256; i = i + 1)
      step(1, i, 0, 0);
    $display("PASS 1R1W contract against packed RTL, 57344 cross-warp row pairs");
    $finish;
  end
endmodule
