// 27 MHz -> 36 MHz system clock (= 9 x 4.000 MHz OPM master clock).
// PLLVR: 27 / (IDIV_SEL+1) * (FBDIV_SEL+1) = 27 / 3 * 4 = 36 MHz, VCO = 36 * 32 = 1152 MHz.
module clkgen (
    input  wire clk27,
    output wire clk36,
    output wire lock
);

PLLVR pll (
    .CLKOUT  (clk36),
    .LOCK    (lock),
    .CLKOUTP (),
    .CLKOUTD (),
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
defparam pll.IDIV_SEL         = 2;
defparam pll.DYN_FBDIV_SEL    = "false";
defparam pll.FBDIV_SEL        = 3;
defparam pll.DYN_ODIV_SEL     = "false";
defparam pll.ODIV_SEL         = 32;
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
defparam pll.DYN_SDIV_SEL     = 2;
defparam pll.CLKOUTD_SRC      = "CLKOUT";
defparam pll.CLKOUTD3_SRC     = "CLKOUT";
defparam pll.DEVICE           = "GW1NSR-4C";

endmodule
