// Sound domain (clk = 15.340909 MHz): YM2612 (jt12) + SN76489 (jt89), write
// sequencer fed from the cross-clock FIFO, mixer and I2S output at 53.267 kHz.
//
// The FIFO carries a timed command stream, {tgt[1:0], hi[7:0], lo[7:0]}:
//   tgt 0 = YM2612 port 0 write (A1=0), reg = hi, data = lo
//   tgt 1 = YM2612 port 1 write (A1=1)
//   tgt 2 = SN76489 write, data = lo
//   tgt 3 = wait {hi,lo} samples of 1/44100 s (VGM time unit)
// Waits are kept in a signed "time budget" counter that a 44.1 kHz tick (exact,
// NCO on this clock) decrements; commands run while the budget is <= 0. Time is
// therefore absolute: the 25 us a YM2612 write takes is paid back by the next
// wait instead of piling up. When the stream runs dry the budget stops at 0
// (the song just pauses), and 'pause' freezes the time base.
//
// YM2612 writes go out as address then data. After a data write the sequencer
// waits for the chip's busy flag (32 synthesis cycles = 25 us), as on the real
// chip; DAC data (port 0, reg 0x2A) only waits one synthesis cycle so PCM
// streams up to 44.1 kHz are not throttled.
// While chip_rst is high both chips are held in reset and the FIFO is drained
// and discarded.
module snd_core (
    input  wire        clk,
    input  wire        rst,         // power-up reset (synchronous to clk)
    input  wire        chip_rst,    // software reset of both chips (synchronised)
    input  wire        pause,       // freeze the 44.1 kHz time base

    // command FIFO (1 clock read latency)
    input  wire [17:0] cmd,
    input  wire        cmd_empty,
    output wire        cmd_rd,
    output wire        idle,        // nothing in progress and no time budget left

    // quasi-static controls (synchronised, only change between songs)
    input  wire [4:0]  psg_gain,    // PSG level, 16 = 1.0
    input  wire        fm_off,
    input  wire        psg_off,
    input  wire        hifi_pcm,    // jt12 DAC interpolation
    input  wire        mute,
    input  wire [2:0]  atten,
    input  wire [8:0]  volume,      // master volume, 256 = 1.0 (may change any time)

    output reg         smp_toggle,  // flips every output sample (53.267 kHz)
    output reg         play_toggle, // flips every 1/44100 s of stream time consumed
    output reg  [31:0] smp_lr,      // last output sample {right, left}

    output wire        i2s_bck,
    output wire        i2s_lrck,
    output wire        i2s_data
);

//------------------------------------------------------------------
// clock enables
//------------------------------------------------------------------
reg cen_fm;                         // 7.670454 MHz: every 2nd clock
reg [4:0] psg_acc;                  // 7/30 -> 3.579545 MHz
reg cen_psg;
always @(posedge clk) begin
    if (rst) begin
        cen_fm  <= 1'b0;
        psg_acc <= 5'd0;
        cen_psg <= 1'b0;
    end else begin
        cen_fm <= ~cen_fm;
        if (psg_acc >= 5'd23) begin
            psg_acc <= psg_acc - 5'd23;
            cen_psg <= 1'b1;
        end else begin
            psg_acc <= psg_acc + 5'd7;
            cen_psg <= 1'b0;
        end
    end
end

wire crst = rst | chip_rst;

//------------------------------------------------------------------
// write sequencer
//------------------------------------------------------------------
localparam S_IDLE = 3'd0, S_FETCH = 3'd1, S_GAP = 3'd2,
           S_WAIT = 3'd4, S_BUSY = 3'd5;

reg  [2:0]  state;
reg  [5:0]  tmr;
reg  [17:0] cur;
reg  [7:0]  fm_din, psg_din;
reg  [1:0]  fm_addr;
reg         fm_wr_n, psg_wr_n;
reg         dac_wr;
wire [7:0]  fm_dout;
wire        fm_busy = fm_dout[7];

// 44.1 kHz tick: 15.340909 MHz * 539 / 187500 = 44100.000 Hz
reg  [17:0] t_acc;
reg         tick;
always @(posedge clk) begin
    if (rst) begin
        t_acc <= 18'd0;
        tick  <= 1'b0;
    end else if (pause) begin
        tick  <= 1'b0;
    end else if (t_acc >= 18'd186961) begin
        t_acc <= t_acc - 18'd186961;
        tick  <= 1'b1;
    end else begin
        t_acc <= t_acc + 18'd539;
        tick  <= 1'b0;
    end
end

reg  signed [23:0] budget;          // samples still to wait (<= 0: run commands)
wire        run_ok = budget[23] | (budget == 24'sd0);
wire        is_wait = (state == S_FETCH) & (cmd[17:16] == 2'd3);

assign cmd_rd = ~cmd_empty & (crst | ((state == S_IDLE) & run_ok));
assign idle   = (state == S_IDLE) & run_ok;

// stream time advances on every tick unless the stream has run dry
wire consume = tick & (is_wait | ~(run_ok & cmd_empty & (state == S_IDLE)));

always @(posedge clk) begin
    if (crst) begin
        budget      <= 24'sd0;
        play_toggle <= 1'b0;
    end else begin
        if (consume) play_toggle <= ~play_toggle;
        case ({is_wait, consume})
            2'b10: budget <= budget + $signed({8'd0, cmd[15:0]});
            2'b11: budget <= budget + $signed({8'd0, cmd[15:0]}) - 24'sd1;
            2'b01: budget <= budget - 24'sd1;
            default: ;
        endcase
    end
end

always @(posedge clk) begin
    if (crst) begin
        state    <= S_IDLE;
        tmr      <= 6'd0;
        cur      <= 18'd0;
        fm_din   <= 8'd0;
        fm_addr  <= 2'd0;
        fm_wr_n  <= 1'b1;
        psg_din  <= 8'd0;
        psg_wr_n <= 1'b1;
        dac_wr   <= 1'b0;
    end else begin
        fm_wr_n  <= 1'b1;
        psg_wr_n <= 1'b1;
        case (state)
            S_IDLE: if (cmd_rd) state <= S_FETCH;
            S_FETCH: begin                       // cmd valid now
                cur   <= cmd;
                state <= S_IDLE;                 // wait (tgt 3): budget updated above
                case (cmd[17:16])
                    2'd0, 2'd1: begin            // YM2612: address write
                        fm_addr <= {cmd[16], 1'b0};
                        fm_din  <= cmd[15:8];
                        fm_wr_n <= 1'b0;
                        dac_wr  <= ~cmd[16] & (cmd[15:8] == 8'h2A);
                        tmr     <= 6'd3;
                        state   <= S_GAP;
                    end
                    2'd2: begin                  // SN76489: data byte only
                        psg_din  <= cmd[7:0];
                        psg_wr_n <= 1'b0;
                        tmr      <= 6'd47;       // > 3 PSG clocks
                        state    <= S_WAIT;
                    end
                    default: ;                   // wait: handled by the budget logic
                endcase
            end
            S_GAP: if (tmr == 6'd0) begin        // data write
                fm_addr <= {cur[16], 1'b1};
                fm_din  <= cur[7:0];
                fm_wr_n <= 1'b0;
                // DAC: one synthesis cycle (12 clocks); others: wait for busy
                tmr     <= dac_wr ? 6'd24 : 6'd3;
                state   <= dac_wr ? S_WAIT : S_BUSY;
            end else tmr <= tmr - 6'd1;
            S_BUSY: if (tmr == 6'd0) begin       // busy is visible after 2 clocks
                if (!fm_busy) state <= S_IDLE;
            end else tmr <= tmr - 6'd1;
            S_WAIT: if (tmr == 6'd0) state <= S_IDLE;
                    else tmr <= tmr - 6'd1;
            default: state <= S_IDLE;
        endcase
    end
end

//------------------------------------------------------------------
// chips
//------------------------------------------------------------------
wire signed [15:0] fm_l, fm_r;
wire               fm_smp;
wire signed [10:0] psg_snd;

jt12 u_fm (
    .rst         (crst),
    .clk         (clk),
    .cen         (cen_fm),
    .din         (fm_din),
    .addr        (fm_addr),
    .cs_n        (1'b0),
    .wr_n        (fm_wr_n),
    .dout        (fm_dout),
    .irq_n       (),
    .en_hifi_pcm (hifi_pcm),
    .snd_right   (fm_r),
    .snd_left    (fm_l),
    .snd_sample  (fm_smp)
);

jt89 u_psg (
    .rst    (crst),
    .clk    (clk),
    .clk_en (cen_psg),
    .wr_n   (psg_wr_n),
    .cs_n   (1'b0),
    .din    (psg_din),
    .sound  (psg_snd),
    .ready  ()
);

//------------------------------------------------------------------
// mixer
//   PSG: boxcar average over one output sample (288 clocks) as anti-alias
//   filter, sum >> 4 (max +-18414 with all four channels at full volume),
//   then * psg_gain / 16.
//------------------------------------------------------------------
reg  signed [19:0] psg_sum;
reg  signed [15:0] psg_avg;
reg  signed [15:0] fm_hl, fm_hr;
reg  signed [21:0] psg_mul;
reg  [3:0]         pipe;

always @(posedge clk) begin
    if (rst) begin
        psg_sum <= 20'sd0;
        psg_avg <= 16'sd0;
        fm_hl   <= 16'sd0;
        fm_hr   <= 16'sd0;
        psg_mul <= 22'sd0;
        pipe    <= 4'd0;
    end else begin
        pipe <= {pipe[2:0], fm_smp};
        if (fm_smp) begin
            psg_sum <= {{9{psg_snd[10]}}, psg_snd};
            psg_avg <= psg_sum[19:4];
            fm_hl   <= fm_off ? 16'sd0 : fm_l;
            fm_hr   <= fm_off ? 16'sd0 : fm_r;
        end else begin
            psg_sum <= psg_sum + {{9{psg_snd[10]}}, psg_snd};
        end
        if (pipe[0]) psg_mul <= psg_off ? 22'sd0 : psg_avg * $signed({1'b0, psg_gain});
    end
end

wire signed [17:0] psg_lvl = psg_mul[21:4];
wire signed [17:0] mix_l   = fm_hl + psg_lvl;
wire signed [17:0] mix_r   = fm_hr + psg_lvl;

function signed [15:0] sat16(input signed [17:0] v);
    sat16 = (v > 18'sd32767) ? 16'sh7FFF : (v < -18'sd32768) ? 16'sh8000 : v[15:0];
endfunction

// master volume: take the register only when two successive samples agree
// (its bits cross the clock boundary separately)
reg [8:0] vol_s1, vol_s2, vol;
always @(posedge clk) begin
    vol_s1 <= volume;
    vol_s2 <= vol_s1;
    if (rst)                  vol <= 9'd256;
    else if (vol_s1 == vol_s2) vol <= vol_s2;
end

reg signed [15:0] sat_l, sat_r, out_l, out_r;
wire signed [25:0] vol_l = sat_l * $signed({1'b0, vol});
wire signed [25:0] vol_r = sat_r * $signed({1'b0, vol});
always @(posedge clk) begin
    if (rst) begin
        sat_l      <= 16'sd0;
        sat_r      <= 16'sd0;
        out_l      <= 16'sd0;
        out_r      <= 16'sd0;
        smp_lr     <= 32'd0;
        smp_toggle <= 1'b0;
    end else if (pipe[1]) begin
        sat_l      <= sat16(mix_l);
        sat_r      <= sat16(mix_r);
    end else if (pipe[2]) begin
        // vol <= 256, so the product >> 8 always fits in 16 bits
        out_l      <= mute ? 16'sd0 : ($signed(vol_l[23:8]) >>> atten);
        out_r      <= mute ? 16'sd0 : ($signed(vol_r[23:8]) >>> atten);
    end else if (pipe[3]) begin
        smp_lr     <= {out_r, out_l};
        smp_toggle <= ~smp_toggle;
    end
end

i2s_tx32 u_i2s (
    .clk         (clk),
    .rst         (rst),
    .frame_start (pipe[3]),
    .left        (out_l),
    .right       (out_r),
    .bck         (i2s_bck),
    .lrck        (i2s_lrck),
    .sdata       (i2s_data)
);

endmodule
