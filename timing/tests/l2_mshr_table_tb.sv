// Exercise both ends of every waiter range on the emitted four-entry product table.
module l2_mshr_table_tb;
  localparam integer Last = 32849;
  reg clock = 0, reset = 1, request = 0, refill = 0, consume = 0;
  reg [15:0] id = 0;
  reg [1:0] slot = 0;
  wire request_ready, allocated, merged, refill_ready, filling, response, fault;
  wire [1:0] entry, fill_entry;
  wire [2:0] sharers;
  wire [3:0] live;
  wire [15:0] result;
  wire [31:0] address;
  wire [511:0] data;
  wire [31:0] line = 32'h1000 + (32'd64 * slot);

  L2MshrTable dut (
    .clock(clock), .reset(reset),
    .io_request_valid(request), .io_request_ready(request_ready),
    .io_request_bits_lineAddress(line), .io_request_bits_transactionId(id),
    .io_request_bits_requester(2'd2), .io_request_bits_trackSharer(1'b1),
    .io_request_bits_victimSet({5'd0, slot}), .io_request_bits_victimWay(2'd0),
    .io_allocation_ready(1'b1), .io_allocation_valid(allocated),
    .io_allocation_bits_entryId(entry), .io_allocation_bits_merged(merged),
    .io_refill_valid(refill), .io_refill_ready(refill_ready), .io_refill_bits_entryId(slot),
    .io_refill_bits_readData({480'd0, line}), .io_refill_bits_fault(slot[0]),
    .io_fill_ready(1'b1), .io_fill_valid(filling), .io_fill_bits_entryId(fill_entry),
    .io_fill_bits_sharers(sharers),
    .io_response_ready(consume), .io_response_valid(response),
    .io_response_bits_lineAddress(address), .io_response_bits_transactionId(result),
    .io_response_bits_readData(data), .io_response_bits_fault(fault), .io_validEntries(live)
  );

  task automatic step;
    begin
      #1 clock = 1;
      #1 clock = 0;
      #1;
    end
  endtask

  task automatic insert(input [15:0] value, input merge);
    begin
      id = value;
      request = 1;
      #1;
      if (request_ready !== 1'b1) $fatal(1, "blocked entry %d ID %d", slot, value);
      step();
      request = 0;
      if ({allocated, entry, merged} !== {1'b1, slot, merge})
        $fatal(1, "wrong allocation for entry %d ID %d", slot, value);
      step();
      // A matching live waiter must block a duplicate without disturbing that entry.
      request = 1;
      #1;
      if (request_ready !== 1'b0) $fatal(1, "missing duplicate entry %d ID %d", slot, value);
      request = 0;
    end
  endtask

  task automatic install;
    begin
      refill = 1;
      #1;
      if (refill_ready !== 1'b1) $fatal(1, "blocked refill for entry %d", slot);
      step();
      refill = 0;
      if ({filling, fill_entry, sharers} !== {1'b1, slot, 3'b100}) $fatal(1, "wrong fill for entry %d", slot);
      step();
    end
  endtask

  integer replies = 0;
  task automatic expect_id(input [15:0] value, input ready);
    begin
      consume = ready;
      #1;
      if ({response, result, address, data, fault} !== {1'b1, value, line, 480'd0, line, slot[0]})
        $fatal(1, "entry %d expected ID %d got %d valid %b", slot, value, result, response);
      step();
      consume = 0;
      if (ready) replies = replies + 1;
    end
  endtask

  integer i;
  initial begin
    step();
    reset = 0;
    for (i = 0; i < 4; i = i + 1) begin
      slot = i;
      insert(Last, 0);
    end
    if (live !== 4'hf) $fatal(1, "lost entries");
    slot = 0;
    insert(32768, 1);
    for (i = 127; i >= 0; i = i - 1) begin
      insert(256 * i + 255, 1);
      insert(256 * i, 1);
    end
    // Hold the original highest ID while a lower ID commits in the same entry.
    slot = 3;
    install();
    expect_id(Last, 0);
    insert(1, 1);
    expect_id(Last, 1);
    expect_id(1, 1);
    slot = 0;
    install();
    for (i = 0; i < 128; i = i + 1) begin
      expect_id(256 * i, 1);
      expect_id(256 * i + 255, 1);
    end
    expect_id(32768, 1);
    expect_id(Last, 1);
    for (i = 2; i > 0; i = i - 1) begin
      slot = i;
      install();
      expect_id(Last, 1);
    end
    if (live !== 0 || response !== 0 || replies != 262) $fatal(1, "incorrect drain");
    $display("L2 MSHR PASS 129 ranges, 262 replies");
    $finish;
  end
endmodule
