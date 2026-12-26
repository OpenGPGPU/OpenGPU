  // The manager blocks same-warp release before asserting reserve_valid.
  // Decode requested registers in parallel with selecting the busy word.
  wire [31:0] vrfVs1 = 32'h1 << io_reserve_bits_vs1;
  wire [31:0] vrfVs2 = 32'h1 << io_reserve_bits_vs2;
  wire [31:0] vrfVd = 32'h1 << io_reserve_bits_vd;
  // Rotating the one-hot pair base also handles 5-bit wrap from 31 to 0.
  wire [31:0] vrfUsed =
    ({32{io_reserve_bits_useVs1}} & vrfVs1) |
    ({32{io_reserve_bits_useVs2}} & vrfVs2) |
    ({32{io_reserve_bits_useVs2Odd}} & {vrfVs2[30:0], vrfVs2[31]}) |
    ({32{io_reserve_bits_readVd | io_reserve_bits_writeVd}} & vrfVd) |
    {31'h0, io_reserve_bits_useMask};
  wire [31:0] vrfBusy =
    ({32{io_reserve_bits_warpId == 3'd0}} & busy_0) |
    ({32{io_reserve_bits_warpId == 3'd1}} & busy_1) |
    ({32{io_reserve_bits_warpId == 3'd2}} & busy_2) |
    ({32{io_reserve_bits_warpId == 3'd3}} & busy_3) |
    ({32{io_reserve_bits_warpId == 3'd4}} & busy_4) |
    ({32{io_reserve_bits_warpId == 3'd5}} & busy_5) |
    ({32{io_reserve_bits_warpId == 3'd6}} & busy_6) |
    ({32{io_reserve_bits_warpId == 3'd7}} & busy_7);
  // A same-warp cancellation may remove the last pending hazard.
  wire [31:0] vrfPending = vrfUsed & vrfBusy;
  wire io_reserve_ready_0 = ~|vrfPending |
    (io_cancel_valid & (io_cancel_bits_warpId == io_reserve_bits_warpId)
     & ~|(vrfPending & ~cancelOH));
