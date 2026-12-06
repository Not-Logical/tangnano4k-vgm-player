// Tang Nano 4K VGM player: Cortex-M3 (EMPU) + IKAOPM (YM2151) + jt89 (SN76489)
// + PCM from the M3, 46.875 kHz I2S output.
module top (
    input  wire clk27,      // 27 MHz oscillator
    input  wire key1_n,     // S1, active low (on-board)
    input  wire key2_n,     // S2, active low (on-board)
    input  wire [3:0] sw_n, // external switches to GND, internal pull-ups
    output wire led,
    output wire uart_tx,    // debug log (TX only)
    // M3 GPIO (bit-banged by firmware)
    inout  wire oled_scl,   // GPIO0  open-drain
    inout  wire oled_sda,   // GPIO1  open-drain
    output wire sd_clk,     // GPIO2
    output wire sd_mosi,    // GPIO3
    input  wire sd_miso,    // GPIO4
    output wire sd_cs_n,    // GPIO5
    input  wire sw5_n,      // extra switch to GND (pin 17), internal pull-up
    output wire i2s_bck,
    output wire i2s_lrck,
    output wire i2s_data,
    // in-package 64 Mbit HyperRAM (dedicated internal pins, no constraints needed)
    output wire [0:0] O_hpram_ck,
    output wire [0:0] O_hpram_ck_n,
    output wire [0:0] O_hpram_cs_n,
    output wire [0:0] O_hpram_reset_n,
    inout  wire [7:0] IO_hpram_dq,
    inout  wire [0:0] IO_hpram_rwds
);

//------------------------------------------------------------------
// Clock / reset
//------------------------------------------------------------------
wire clk;       // 36 MHz
wire pll_lock;
clkgen u_clkgen (.clk27(clk27), .clk36(clk), .lock(pll_lock));

reg [15:0] por_cnt = 16'd0;
reg        rst = 1'b1;
always @(posedge clk) begin
    if (!pll_lock) begin
        por_cnt <= 16'd0;
        rst     <= 1'b1;
    end else if (!por_cnt[15]) begin
        por_cnt <= por_cnt + 16'd1;
        rst     <= 1'b1;
    end else begin
        rst     <= 1'b0;
    end
end

// phiM clock enable: 36 MHz / 9 = 4.000 MHz (same as the X68000's OPM clock)
reg [3:0] phim_div = 4'd0;
always @(posedge clk) phim_div <= (phim_div == 4'd8) ? 4'd0 : phim_div + 4'd1;
wire phim_pcen_n = (phim_div != 4'd0);

//------------------------------------------------------------------
// Keys (synchronised, 1 = pressed)
//------------------------------------------------------------------
reg [6:0] key_s0, key_s1;
always @(posedge clk) begin
    key_s0 <= {~sw5_n, ~sw_n, ~key2_n, ~key1_n};
    key_s1 <= key_s0;
end

//------------------------------------------------------------------
// Cortex-M3
//------------------------------------------------------------------
wire [15:0] gpio_in, gpio_out, gpio_oe;
// I2C lines: firmware keeps gpioout = 0 and toggles the output enable
// SCL is push-pull: pin 1 is the MSPI clock (MCLK) and the board pulls it down
// harder than the I2C pull-ups can lift it. Fine for the SH1106 (no clock
// stretching). "Released" (OE off) now drives high instead of floating.
assign oled_scl = gpio_oe[0] ? gpio_out[0] : 1'b1;
assign oled_sda = gpio_oe[1] ? gpio_out[1] : 1'bz;
// Push-pull outputs are only active once firmware sets OUTEN; until then the
// chip selects stay high (deselected) and clocks/data stay low.
assign sd_clk    = gpio_oe[2] & gpio_out[2];
assign sd_mosi   = gpio_oe[3] & gpio_out[3];
assign sd_cs_n   = ~gpio_oe[5] | gpio_out[5];
// GPIO6..15 are unused (the serial SRAM was replaced by the in-package HyperRAM)
assign gpio_in   = {gpio_out[15:5], sd_miso, gpio_out[3:2], oled_sda, oled_scl};

wire        hsel, hwrite, hreadymux;
wire [31:0] haddr, hwdata, hrdata;
wire [1:0]  htrans;
wire        hreadyout, hresp;
wire [31:0] opm_hrdata, hram_hrdata;
wire        hram_hreadyout;

// AHB2 slaves: 0xA000_0000-0xA000_00FF OPM bridge, 0xA000_0100- HyperRAM.
// The OPM bridge never inserts wait states; HyperRAM data accesses do.
reg dsel_hram;
always @(posedge clk) begin
    if (rst)            dsel_hram <= 1'b0;
    else if (hreadymux) dsel_hram <= hsel & htrans[1] & haddr[8];
end
assign hrdata    = dsel_hram ? hram_hrdata : opm_hrdata;
assign hreadyout = dsel_hram ? hram_hreadyout : 1'b1;
assign hresp     = 1'b0;

Gowin_EMPU_Top u_mcu (
    .sys_clk          (clk),
    .uart0_rxd        (1'b1),
    .gpioin           (gpio_in),
    .gpioout          (gpio_out),
    .gpioouten        (gpio_oe),
    .uart0_txd        (uart_tx),
    .master_hclk      (),
    .master_hrst      (),
    .master_hsel      (hsel),
    .master_haddr     (haddr),
    .master_htrans    (htrans),
    .master_hwrite    (hwrite),
    .master_hsize     (),
    .master_hburst    (),
    .master_hprot     (),
    .master_hmemattr  (),
    .master_hexreq    (),
    .master_hmaster   (),
    .master_hwdata    (hwdata),
    .master_hmastlock (),
    .master_hreadymux (hreadymux),
    .master_hauser    (),
    .master_hwuser    (),
    .master_hrdata    (hrdata),
    .master_hreadyout (hreadyout),
    .master_hresp     (hresp),
    .master_hexresp   (1'b0),
    .master_hruser    (3'b000),
    // Must NOT come from a fabric register: while reset_n is low the EMPU holds
    // the global set/reset (GSR), which would freeze rst itself (deadlock found
    // on hardware 2026-12-03). pll_lock is a hard-macro output, unaffected by GSR.
    .reset_n          (pll_lock)
);

//------------------------------------------------------------------
// OPM bus bridge
//------------------------------------------------------------------
wire        opm_ic_n, opm_cs_n, opm_wr_n, opm_a0, opm_irq_n;
wire [7:0]  opm_din, opm_dout;
wire        mute, ctrl_led;
wire [2:0]  atten;
wire [4:0]  psg_gain;
wire        psg_wr_n;
wire [7:0]  psg_din;
reg  signed [15:0] snd_l, snd_r;
wire        smp_l, smp_r;
wire signed [15:0] out_l, out_r;
wire        pcm_tick;
wire [31:0] pcm_lr;

opm_bus u_bus (
    .clk        (clk),
    .rst        (rst),
    .hsel       (hsel & ~haddr[8]),
    .haddr      (haddr),
    .htrans     (htrans),
    .hwrite     (hwrite),
    .hready     (hreadymux),
    .hwdata     (hwdata),
    .hrdata     (opm_hrdata),
    .hreadyout  (),
    .hresp      (),
    .opm_ic_n   (opm_ic_n),
    .opm_cs_n   (opm_cs_n),
    .opm_wr_n   (opm_wr_n),
    .opm_a0     (opm_a0),
    .opm_din    (opm_din),
    .opm_dout   (opm_dout),
    .opm_irq_n  (opm_irq_n),
    .psg_wr_n   (psg_wr_n),
    .psg_din    (psg_din),
    .keys       (key_s1),
    .sample_tick(smp_l),
    .sample_lr  ({out_r, out_l}),
    .pcm_tick   (pcm_tick),
    .pcm_lr     (pcm_lr),
    .led        (ctrl_led),
    .mute       (mute),
    .atten      (atten),
    .psg_gain   (psg_gain)
);

hram_ctrl u_hram (
    .clk        (clk),
    .rst        (rst),
    .hsel       (hsel & haddr[8]),
    .haddr      (haddr),
    .htrans     (htrans),
    .hwrite     (hwrite),
    .hready     (hreadymux),
    .hwdata     (hwdata),
    .hrdata     (hram_hrdata),
    .hreadyout  (hram_hreadyout),
    .hr_ck      (O_hpram_ck),
    .hr_ck_n    (O_hpram_ck_n),
    .hr_cs_n    (O_hpram_cs_n),
    .hr_reset_n (O_hpram_reset_n),
    .hr_dq      (IO_hpram_dq),
    .hr_rwds    (IO_hpram_rwds)
);

assign led = ctrl_led;      // on-board LED is active high (checked on hardware)

//------------------------------------------------------------------
// YM2151
//------------------------------------------------------------------
wire signed [15:0] opm_l, opm_r;

IKAOPM #(
    .FULLY_SYNCHRONOUS (1),
    .FAST_RESET        (0),
    .USE_BRAM          (0)
) u_opm (
    .i_EMUCLK        (clk),
    .i_phiM_PCEN_n   (phim_pcen_n),
    .i_IC_n          (opm_ic_n),
    .o_phi1          (),
    .i_CS_n          (opm_cs_n),
    .i_RD_n          (1'b1),
    .i_WR_n          (opm_wr_n),
    .i_A0            (opm_a0),
    .i_D             (opm_din),
    .o_D             (opm_dout),
    .o_D_OE          (),
    .o_CT1           (),
    .o_CT2           (),
    .o_IRQ_n         (opm_irq_n),
    .o_SH1           (),
    .o_SH2           (),
    .o_SO            (),
    .o_EMU_R_SAMPLE  (smp_r),
    .o_EMU_R_EX      (),
    .o_EMU_R         (opm_r),
    .o_EMU_L_SAMPLE  (smp_l),
    .o_EMU_L_EX      (),
    .o_EMU_L         (opm_l)
);

// PCM (ADPCM rendered by the M3) runs at 15.625 kHz = OPM rate / 4: pop one
// pair every 4th OPM sample and hold it (zero-order hold) for 4 OPM samples.
reg [1:0] pcm_div;
always @(posedge clk) begin
    if (rst)        pcm_div <= 2'd0;
    else if (smp_l) pcm_div <= pcm_div + 2'd1;
end
assign pcm_tick = smp_l & (pcm_div == 2'd3);

//------------------------------------------------------------------
// SN76489 (jt89), 3.579545 MHz clock enable from 36 MHz:
// 36 MHz * 715909 / 7200000 = 3.579545 MHz (NCO, 1-clock jitter only)
//------------------------------------------------------------------
reg  [22:0] psg_acc;
reg         psg_cen;
always @(posedge clk) begin
    if (rst) begin
        psg_acc <= 23'd0;
        psg_cen <= 1'b0;
    end else if (psg_acc >= 23'd6484091) begin     // 7200000 - 715909
        psg_acc <= psg_acc - 23'd6484091;
        psg_cen <= 1'b1;
    end else begin
        psg_acc <= psg_acc + 23'd715909;
        psg_cen <= 1'b0;
    end
end

wire signed [10:0] psg_snd;
jt89 u_psg (
    .rst    (rst | ~opm_ic_n),
    .clk    (clk),
    .clk_en (psg_cen),
    .wr_n   (psg_wr_n),
    .cs_n   (1'b0),
    .din    (psg_din),
    .sound  (psg_snd),
    .ready  ()
);

// Boxcar average over one OPM sample (576 clocks) as anti-alias filter:
// sum >> 5 is at most +-18414 (all four channels at full volume), then
// * psg_gain / 16.
reg  signed [20:0] psg_sum;
reg  signed [15:0] psg_avg;
always @(posedge clk) begin
    if (rst) begin
        psg_sum <= 21'sd0;
        psg_avg <= 16'sd0;
    end else if (smp_l) begin
        psg_sum <= {{10{psg_snd[10]}}, psg_snd};
        psg_avg <= psg_sum[20:5];
    end else begin
        psg_sum <= psg_sum + {{10{psg_snd[10]}}, psg_snd};
    end
end
wire signed [21:0] psg_mul = psg_avg * $signed({1'b0, psg_gain});
wire signed [17:0] psg_lvl = psg_mul[21:4];

// OPM + PCM + PSG with saturation
wire signed [15:0] pcm_l = pcm_lr[15:0];
wire signed [15:0] pcm_r = pcm_lr[31:16];
wire signed [17:0] mix_l = opm_l + pcm_l + psg_lvl;
wire signed [17:0] mix_r = opm_r + pcm_r + psg_lvl;
wire signed [15:0] sat_l = (mix_l > 18'sd32767) ? 16'sh7FFF : (mix_l < -18'sd32768) ? 16'sh8000 : mix_l[15:0];
wire signed [15:0] sat_r = (mix_r > 18'sd32767) ? 16'sh7FFF : (mix_r < -18'sd32768) ? 16'sh8000 : mix_r[15:0];

// Latch both channels on the left strobe (IKAOPM never updates both at once),
// then hand the pair to the resampler one clock later.
reg in_tick;
always @(posedge clk) begin
    if (rst) begin
        snd_l   <= 16'sd0;
        snd_r   <= 16'sd0;
        in_tick <= 1'b0;
    end else begin
        if (smp_l) snd_l <= sat_l;
        if (smp_r) snd_r <= sat_r;
        in_tick <= smp_l;
    end
end

//------------------------------------------------------------------
// I2S output at the native 62.5 kHz (no resampling, as on the real chip)
//------------------------------------------------------------------
assign out_l = mute ? 16'sd0 : (snd_l >>> atten);
assign out_r = mute ? 16'sd0 : (snd_r >>> atten);

i2s_tx62 u_i2s (
    .clk         (clk),
    .rst         (rst),
    .frame_start (in_tick),
    .left        (out_l),
    .right       (out_r),
    .bck         (i2s_bck),
    .lrck        (i2s_lrck),
    .sdata       (i2s_data)
);

endmodule
