// Optional comparison against the upstream OpenFinRAM dual-port controller.
// Only control signals are modeled. Buffers have no propagation delay.
module BUFx2_ASAP7_75t_R(input wire A, output wire Y);
  assign Y = A;
endmodule

module openfinram_decode_tb #(parameter integer SLICES = 1);
  // Two halves per slice and four words per physical row give 256 addresses.
  localparam integer ROWS = 32 / SLICES;
  localparam integer COLUMNS = 4 * SLICES;
  logic clk = 0, rst_n = 0, wr = 0, rd = 0;
  logic [7:0] wa, ra;
  wire [31:0] wlt_A, wlb_A, wlt_B, wlb_B;
  wire [COLUMNS-1:0] yselt_A, yselb_A, yselt_B, yselb_B;
  wire [COLUMNS-1:0] yseltn_A, yselbn_A, yseltn_B, yselbn_B;
  wire [SLICES-1:0] wrena_A, wrenan_A, sae_A, sae_B, oe_out_A, oe_out_B;
  wire [SLICES-1:0] oeb_out_A, oeb_out_B;
  wire [SLICES-1:0] blprechtn_A, blprechbn_A, blprechtn_B, blprechbn_B;
  integer concurrent = 0, shared = 0, checks = 0;

  ctrl_decode #(.ADDR_WIDTH(8), .NUM_WL(ROWS), .NUM_BANK(SLICES), .COLUMN_MUX(4)) control (
    .clk, .rst_n, .ce_n_A(!wr), .ce_n_B(!rd), .we_n_A(!wr), .oe_n_A(1'b1), .oe_n_B(!rd),
    .A_A(wa), .A_B(ra), .wlt_A, .wlb_A, .wlt_B, .wlb_B, .yselt_A, .yselb_A, .yselt_B, .yselb_B,
    .yseltn_A, .yselbn_A, .yseltn_B, .yselbn_B, .blprechtn_A, .blprechbn_A, .blprechtn_B,
    .blprechbn_B, .wrena_A, .wrenan_A, .sae_A, .sae_B, .oe_out_A, .oe_out_B, .oeb_out_A, .oeb_out_B
  );

  // Decode in terms of the physical slice, half, column mux and wordline.
  task automatic check_port(
    input bit enabled, input integer address,
    input logic [31:0] top, bottom,
    input logic [COLUMNS-1:0] ct, cb,
    input logic [SLICES-1:0] pt, pb, active
  );
    integer slice, half;
    logic [SLICES-1:0] selected;
    logic [COLUMNS-1:0] column;
    logic [31:0] row;
    begin
      slice = address / (ROWS * 8);
      half = (address / (ROWS * 4)) % 2;
      selected = SLICES'(enabled) << slice;
      column = COLUMNS'(enabled) << (4 * slice + (address / ROWS) % 4);
      row = 32'(enabled) << (ROWS * slice + address % ROWS);
      if (active !== selected ||
          {top, bottom} !== (half == 1 ? {row, 32'b0} : {32'b0, row}) ||
          {ct, cb} !== (half == 1 ? {column, {COLUMNS{1'b0}}} : {{COLUMNS{1'b0}}, column}) ||
          {pt, pb} !== (half == 1 ? {selected, {SLICES{1'b0}}} : {{SLICES{1'b0}}, selected}))
        $fatal(1, "Decode mismatch at address %0d, enabled %0d", address, enabled);
    end
  endtask

  task automatic access(input bit write, read, input integer a, b);
    begin
      wr = write;
      rd = read;
      wa = a[7:0];
      ra = b[7:0];
      #2 clk = 1;
      #2;
      check_port(wr, a, wlt_A, wlb_A, yselt_A, yselb_A, blprechtn_A, blprechbn_A, wrena_A);
      check_port(rd, b, wlt_B, wlb_B, yselt_B, yselb_B, blprechtn_B, blprechbn_B, sae_B);
      if (sae_A !== '0 || oe_out_A !== '0 || oe_out_B !== sae_B ||
          {wrenan_A, oeb_out_A, oeb_out_B} !== ~{wrena_A, oe_out_A, oe_out_B} ||
          {yseltn_A, yselbn_A, yseltn_B, yselbn_B} !== ~{yselt_A, yselb_A, yselt_B, yselb_B})
        $fatal(1, "Control polarity mismatch");
      if (wr && rd) begin
        concurrent++;
        if (|(wlt_A & wlt_B) || |(wlb_A & wlb_B)) shared++;
      end
      #1 clk = 0;
      #2;
      if ({wlt_A, wlb_A, wlt_B, wlb_B, wrena_A, sae_A, sae_B,
           blprechtn_A, blprechbn_A, blprechtn_B, blprechbn_B} !== '0)
        $fatal(1, "Release mismatch");
      checks++;
    end
  endtask

  initial begin
    if (SLICES != 1 && SLICES != 4) $fatal(1, "Expected one or four slices");
    #1 clk = 1;
    #1 clk = 0;
    #1 rst_n = 1;
    access(0, 0, 0, 0);
    for (int a = 0; a < 256; a++) begin
      access(1, 0, a, 255 - a);
      for (int b = 0; b < 256; b++)
        if (a / 32 != b / 32) access(1, 1, a, b);
      access(0, 1, 255 - a, a);
      access(0, 0, a, a);
    end
    if (checks != 58113 || concurrent != 57344 || shared != (SLICES == 1 ? 768 : 0))
      $fatal(1, "Unexpected coverage or physical row sharing");
    $display("PASS slices=%0d checks=%0d concurrent=%0d shared_rows=%0d", SLICES, checks, concurrent, shared);
    $finish;
  end
endmodule
