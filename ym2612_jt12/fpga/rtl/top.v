// Tang Nano 4K VGM player: Cortex-M3 (EMPU) + YM2612 (jt12) + SN76489 (jt89),
// I2S output at the YM2612's native 53.267 kHz.
//
// Clock domains
//   clk     36 MHz        M3, AHB, HyperRAM, register bridge (PLL 1, as in the MDX player)
//   clk_snd 15.340909 MHz YM2612 / SN76489 / mixer / I2S (PLL 2, = 2 x 7.670454 MHz)
// Both PLLs run from the 27 MHz oscillator, so the 44.1 kHz VGM time base (36 MHz
// domain) and the chips' sample clock never drift apart.
module top (
    input  wire clk27,      // 27 MHz oscillator
    input  wire key1_n,     // S1, active low (on-board)
    input  wire key2_n,     // S2, active low (on-board)
    input  wire [3:0] sw_n, // external switches to GND, internal pull-ups
    output wire led,
    output wire uart_tx,    // debug log (TX only)
    // M3 GPIO (bit-banged by firmware)
    inout  wire oled_scl,   // GPIO0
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
// Clocks / resets
//------------------------------------------------------------------
wire clk;       // 36 MHz
wire pll_lock;
clkgen u_clkgen (.clk27(clk27), .clk36(clk), .lock(pll_lock));

wire clk_snd;   // 15.340909 MHz
wire snd_lock;
clkgen_snd u_clkgen_snd (.clk27(clk27), .clk_snd(clk_snd), .lock(snd_lock));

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

// sound domain reset: released after both PLLs are locked and the sys reset is over
reg [1:0]  srst_sync = 2'b11;
reg [7:0]  srst_cnt  = 8'd0;
reg        rst_snd   = 1'b1;
always @(posedge clk_snd) begin
    srst_sync <= {srst_sync[0], rst | ~snd_lock};
    if (srst_sync[1]) begin
        srst_cnt <= 8'd0;
        rst_snd  <= 1'b1;
    end else if (!srst_cnt[7]) begin
        srst_cnt <= srst_cnt + 8'd1;
        rst_snd  <= 1'b1;
    end else begin
        rst_snd  <= 1'b0;
    end
end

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
// SCL is push-pull: pin 1 is the MSPI clock (MCLK) and the board pulls it down
// harder than the I2C pull-ups can lift it. "Released" (OE off) drives high.
assign oled_scl = gpio_oe[0] ? gpio_out[0] : 1'b1;
assign oled_sda = gpio_oe[1] ? gpio_out[1] : 1'bz;
// Push-pull outputs are only active once firmware sets OUTEN; until then the
// chip select stays high (deselected) and clock/data stay low.
assign sd_clk    = gpio_oe[2] & gpio_out[2];
assign sd_mosi   = gpio_oe[3] & gpio_out[3];
assign sd_cs_n   = ~gpio_oe[5] | gpio_out[5];
assign gpio_in   = {gpio_out[15:5], sd_miso, gpio_out[3:2], oled_sda, oled_scl};

wire        hsel, hwrite, hreadymux;
wire [31:0] haddr, hwdata, hrdata;
wire [1:0]  htrans;
wire        hreadyout, hresp;
wire [31:0] bus_hrdata, hram_hrdata;
wire        hram_hreadyout;

// AHB2 slaves: 0xA000_0000-0xA000_00FF sound bridge, 0xA000_0100- HyperRAM.
// The sound bridge never inserts wait states; HyperRAM data accesses do.
reg dsel_hram;
always @(posedge clk) begin
    if (rst)            dsel_hram <= 1'b0;
    else if (hreadymux) dsel_hram <= hsel & htrans[1] & haddr[8];
end
assign hrdata    = dsel_hram ? hram_hrdata : bus_hrdata;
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

//------------------------------------------------------------------
// Register bridge and clock-crossing command FIFO
//------------------------------------------------------------------
wire        cmd_wr, cmd_full, cmd_empty, cmd_rd;
wire [17:0] cmd_wdata, cmd_rdata;
wire [10:0] cmd_level;
wire [15:0] ctrl;
wire        snd_idle, smp_toggle, play_toggle;
wire [8:0]  volume;
wire [31:0] smp_lr;

reg [1:0] idle_sync;
always @(posedge clk) idle_sync <= {idle_sync[0], snd_idle};

vgm_bus u_bus (
    .clk        (clk),
    .rst        (rst),
    .hsel       (hsel & ~haddr[8]),
    .haddr      (haddr),
    .htrans     (htrans),
    .hwrite     (hwrite),
    .hready     (hreadymux),
    .hwdata     (hwdata),
    .hrdata     (bus_hrdata),
    .cmd_wr     (cmd_wr),
    .cmd_wdata  (cmd_wdata),
    .cmd_full   (cmd_full),
    .cmd_level  (cmd_level),
    .snd_idle   (idle_sync[1]),
    .smp_toggle (smp_toggle),
    .play_toggle(play_toggle),
    .smp_lr     (smp_lr),
    .volume     (volume),
    .keys       (key_s1),
    .ctrl       (ctrl)
);

assign led = ctrl[1];       // on-board LED is active high (checked on hardware)

afifo #(.W(18), .AW(10)) u_cmdq (
    .wclk   (clk),
    .wrst   (rst),
    .wr     (cmd_wr),
    .wdata  (cmd_wdata),
    .full   (cmd_full),
    .wlevel (cmd_level),
    .rclk   (clk_snd),
    .rrst   (rst_snd),
    .rd     (cmd_rd),
    .rdata  (cmd_rdata),
    .empty  (cmd_empty)
);

//------------------------------------------------------------------
// Sound domain. CTRL bits only change between songs (quasi-static), so a plain
// 2-FF synchroniser per bit is enough.
//------------------------------------------------------------------
reg [15:0] ctrl_s1, ctrl_s2;
always @(posedge clk_snd) begin
    ctrl_s1 <= ctrl;
    ctrl_s2 <= ctrl_s1;
end

snd_core u_snd (
    .clk        (clk_snd),
    .rst        (rst_snd),
    .chip_rst   (ctrl_s2[0]),
    .pause      (ctrl_s2[15]),
    .cmd        (cmd_rdata),
    .cmd_empty  (cmd_empty),
    .cmd_rd     (cmd_rd),
    .idle       (snd_idle),
    .psg_gain   (ctrl_s2[12:8]),
    .fm_off     (ctrl_s2[13]),
    .psg_off    (ctrl_s2[14]),
    .hifi_pcm   (ctrl_s2[7]),
    .mute       (ctrl_s2[2]),
    .atten      (ctrl_s2[6:4]),
    .volume     (volume),
    .smp_toggle (smp_toggle),
    .play_toggle(play_toggle),
    .smp_lr     (smp_lr),
    .i2s_bck    (i2s_bck),
    .i2s_lrck   (i2s_lrck),
    .i2s_data   (i2s_data)
);

endmodule
