// AHB-Lite slave on the Cortex-M3 AHB2 master extension (0xA000_0000), sys clock domain.
//
// Register map (32-bit accesses only):
//   0x00 W  CMD push   timed command stream, see snd_core.v:
//                      [17:16] 0 = YM2612 port 0 write, 1 = YM2612 port 1 write,
//                      2 = SN76489 write, 3 = wait [15:0] samples (1/44100 s)
//                      [15:8] register  [7:0] data
//        R  STATUS     [0] FIFO empty  [1] FIFO full
//                      [3] done: FIFO empty, sequencer idle, all waits elapsed
//                      [7] chips in reset
//                      [9:8] on-board keys S1,S2  [13:10] external SW1..SW4  [14] SW5 (1 = pressed)
//                      [26:16] FIFO level (0..1024)
//   0x04 RW CTRL       [0] chip reset (also drains the FIFO)  [1] LED  [2] mute
//                      [6:4] output attenuation (>> n)
//                      [7] YM2612 DAC interpolation (jt12 en_hifi_pcm)
//                      [12:8] PSG gain (16 = 1.0)  [13] FM off  [14] PSG off
//                      [15] pause (stops the stream's time base)
//                      Reset value: chip reset on, PSG gain 16.
//   0x08 R  output sample counter (53.267 kHz)
//   0x0C R  ID = "VGM1" (0x56474D31)
//   0x10 R  last output sample {right[15:0], left[15:0]}
//   0x14 R  free-running 44100 Hz counter (NCO on the 36 MHz clock)
//   0x18 R  stream time played, in 1/44100 s (cleared by the chip reset); the
//           firmware keeps (time pushed - time played) small, about 0.1 s
//   0x1C RW master volume [8:0], 256 = 1.0 (max 256), for fades
//
// Commands go through a 1024-entry clock-crossing FIFO to the sound domain.
// Software must check STATUS.full (or the level) before pushing.
module vgm_bus (
    input  wire        clk,
    input  wire        rst,

    // AHB-Lite slave
    input  wire        hsel,
    input  wire [31:0] haddr,
    input  wire [1:0]  htrans,
    input  wire        hwrite,
    input  wire        hready,
    input  wire [31:0] hwdata,
    output reg  [31:0] hrdata,

    // command FIFO write side
    output wire        cmd_wr,
    output wire [17:0] cmd_wdata,
    input  wire        cmd_full,
    input  wire [10:0] cmd_level,
    input  wire        snd_idle,    // synchronised from the sound domain

    // sound domain status (sync'd here)
    input  wire        smp_toggle,
    input  wire        play_toggle,
    input  wire [31:0] smp_lr,

    input  wire [6:0]  keys,        // 1 = pressed: {SW5, SW4..SW1, S2, S1}
    output wire [15:0] ctrl,
    output reg  [8:0]  volume
);

//------------------------------------------------------------------
// AHB address/data phase
//------------------------------------------------------------------
reg       dp_valid, dp_write;
reg [2:0] dp_addr;

always @(posedge clk) begin
    if (rst) begin
        dp_valid <= 1'b0;
        dp_write <= 1'b0;
        dp_addr  <= 3'd0;
    end else if (hready) begin
        dp_valid <= hsel & htrans[1];
        dp_write <= hwrite;
        dp_addr  <= haddr[4:2];
    end
end

wire wr_cmd  = dp_valid & dp_write & (dp_addr == 3'd0);
wire wr_ctrl = dp_valid & dp_write & (dp_addr == 3'd1);
wire wr_vol  = dp_valid & dp_write & (dp_addr == 3'd7);
reg [15:0] ctrl_r;

always @(posedge clk) begin
    if (rst)         volume <= 9'd256;
    else if (wr_vol) volume <= (hwdata[8:0] > 9'd256) ? 9'd256 : hwdata[8:0];
end

// stream time played (one toggle per 1/44100 s from the sound domain)
reg [2:0]  psync;
reg [31:0] played;
always @(posedge clk) begin
    if (rst) begin
        psync  <= 3'd0;
        played <= 32'd0;
    end else begin
        psync <= {psync[1:0], play_toggle};
        if (ctrl_r[0])                played <= 32'd0;
        else if (psync[2] != psync[1]) played <= played + 32'd1;
    end
end

assign cmd_wr    = wr_cmd & ~cmd_full;
assign cmd_wdata = hwdata[17:0];

//------------------------------------------------------------------
// Control register (chip reset asserted after power-up until software clears it)
//------------------------------------------------------------------

always @(posedge clk) begin
    if (rst)          ctrl_r <= {3'b000, 5'd16, 1'b0, 3'd0, 1'b0, 1'b0, 1'b1};
    else if (wr_ctrl) ctrl_r <= hwdata[15:0];
end
assign ctrl = ctrl_r;

//------------------------------------------------------------------
// Sample counter / last sample (sound domain toggles once per sample;
// smp_lr is stable for 288 sound clocks after each toggle)
//------------------------------------------------------------------
reg [2:0]  tsync;
reg [31:0] sample_cnt, last_lr;
always @(posedge clk) begin
    if (rst) begin
        tsync      <= 3'd0;
        sample_cnt <= 32'd0;
        last_lr    <= 32'd0;
    end else begin
        tsync <= {tsync[1:0], smp_toggle};
        if (tsync[2] != tsync[1]) begin
            sample_cnt <= sample_cnt + 32'd1;
            last_lr    <= smp_lr;
        end
    end
end

// 44100 Hz = 36 MHz * 49 / 40000
reg [15:0] nco;
reg [31:0] vgm_cnt;
always @(posedge clk) begin
    if (rst) begin
        nco     <= 16'd0;
        vgm_cnt <= 32'd0;
    end else if (nco >= 16'd39951) begin
        nco     <= nco - 16'd39951;
        vgm_cnt <= vgm_cnt + 32'd1;
    end else begin
        nco     <= nco + 16'd49;
    end
end

//------------------------------------------------------------------
// Read mux
//------------------------------------------------------------------
wire empty    = (cmd_level == 11'd0);
// 'done' must hold for 16 clocks: the FIFO level and the sequencer's idle flag
// cross the clock boundary separately and may briefly disagree.
reg [4:0] done_cnt;
always @(posedge clk) begin
    if (rst | ~(empty & snd_idle) | wr_cmd)             done_cnt <= 5'd0;
    else if (!done_cnt[4])                              done_cnt <= done_cnt + 5'd1;
end
wire all_done = done_cnt[4];

always @(*) begin
    case (dp_addr)
        3'd0:    hrdata = {5'd0, cmd_level, 1'b0, keys, ctrl_r[0], 3'd0,
                           all_done, 1'b0, cmd_full, empty};
        3'd1:    hrdata = {16'd0, ctrl_r};
        3'd2:    hrdata = sample_cnt;
        3'd3:    hrdata = 32'h56474D31;
        3'd4:    hrdata = last_lr;
        3'd5:    hrdata = vgm_cnt;
        3'd6:    hrdata = played;
        3'd7:    hrdata = {23'd0, volume};
        default: hrdata = 32'd0;
    endcase
end

endmodule
