// 27 MHz -> 15.340909 MHz sound clock = 2 x 7.670454 MHz (NTSC Mega Drive YM2612 clock).
// PLLVR: CLKOUT = 27 / (IDIV_SEL+1) * (FBDIV_SEL+1) = 27 / 2 * 25 = 337.5 MHz
//        VCO    = CLKOUT * ODIV_SEL = 675 MHz, PFD = 13.5 MHz
//        CLKOUTD = CLKOUT / 22 = 15.340909 MHz   (27 * 25 / 44 = 53.693175 MHz / 3.5)
// The YM2612 runs from a 1-in-2 clock enable, the SN76489 from a 7-in-30 enable
// (3.579545 MHz), so both chips are exactly at their NTSC Mega Drive clocks.
module clkgen_snd (
    input  wire clk27,
    output wire clk_snd,
    output wire lock
);

PLLVR pll (
    .CLKOUT  (),
    .LOCK    (lock),
    .CLKOUTP (),
    .CLKOUTD (clk_snd),
    .CLKOUTD3(),
    .RESET   (1'b0),
    .RESET_P (1'b0),
    .CLKIN   (clk27),
    .CLKFB   (1'b0),
    .FBDSEL  (6'd0),
    .IDSEL   (6'd0),
    .ODSEL   (6'd0),
    .PSDA    (4'd0),
    .DUTYDA  (4'd0),
    .FDLY    (4'd0),
    .VREN    (1'b1)
);
defparam pll.FCLKIN           = "27";
defparam pll.DYN_IDIV_SEL     = "false";
defparam pll.IDIV_SEL         = 1;
defparam pll.DYN_FBDIV_SEL    = "false";
defparam pll.FBDIV_SEL        = 24;
defparam pll.DYN_ODIV_SEL     = "false";
defparam pll.ODIV_SEL         = 2;
defparam pll.PSDA_SEL         = "0000";
defparam pll.DYN_DA_EN        = "false";
defparam pll.DUTYDA_SEL       = "1000";
defparam pll.CLKOUT_FT_DIR    = 1'b1;
defparam pll.CLKOUTP_FT_DIR   = 1'b1;
defparam pll.CLKOUT_DLY_STEP  = 0;
defparam pll.CLKOUTP_DLY_STEP = 0;
defparam pll.CLKFB_SEL        = "internal";
defparam pll.CLKOUT_BYPASS    = "false";
defparam pll.CLKOUTP_BYPASS   = "false";
defparam pll.CLKOUTD_BYPASS   = "false";
defparam pll.DYN_SDIV_SEL     = 22;
defparam pll.CLKOUTD_SRC      = "CLKOUT";
defparam pll.CLKOUTD3_SRC     = "CLKOUT";
defparam pll.DEVICE           = "GW1NSR-4C";

endmodule
