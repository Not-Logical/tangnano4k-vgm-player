// AHB-Lite slave on the Cortex-M3 AHB2 master extension (0xA000_0000).
//
// Register map (32-bit accesses only):
//   0x00 W  FIFO push  [16] 0: YM2151 write, [15:8] register address, [7:0] data
//                      [16] 1: SN76489 write, [7:0] data
//        R  STATUS     [0] FIFO empty  [1] FIFO full  [2] OPM busy  [3] all writes done
//                      [4] OPM IRQ_n   [5] timer A flag [6] timer B flag [7] OPM in reset
//                      [9:8] on-board keys S1,S2  [13:10] external SW1..SW4  [14] SW5 (1 = pressed)
//                      [18:16] FIFO level
//   0x04 RW CTRL       [0] OPM + PSG reset (IC)  [1] LED  [2] mute  [6:4] output attenuation (>> n)
//                      [12:8] PSG gain (16 = 1.0, reset value)
//   0x08 R  sample counter (increments at 62.5 kHz, the OPM's native rate)
//   0x0C R  ID = "OPM2" (0x4F504D32): OPM1 + SN76489
//   0x10 R  last output sample {right[15:0], left[15:0]} (62.5 kHz, as sent to the I2S DAC)
//   0x14 W  PCM FIFO push {right[15:0], left[15:0]} (15.625 kHz, mixed into the OPM output)
//        R  PCM status [2:0] FIFO level (0..4)  [15:8] underrun counter (wraps)
//
// Writes are queued in a 4-entry FIFO (kept out of block RAM, which is needed by
// the EMPU SRAM and the IKAOPM). A sequencer replays them to IKAOPM as an
// address write followed by a data write, honouring the YM2151 busy flag.
// Software must check STATUS.full before each push.
module opm_bus (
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
    output wire        hreadyout,
    output wire        hresp,

    // IKAOPM bus side
    output reg         opm_ic_n,
    output reg         opm_cs_n,
    output reg         opm_wr_n,
    output reg         opm_a0,
    output reg  [7:0]  opm_din,
    input  wire [7:0]  opm_dout,   // status byte: [7] busy, [1] timer B, [0] timer A
    input  wire        opm_irq_n,

    // SN76489 (jt89) bus side
    output reg         psg_wr_n,
    output reg  [7:0]  psg_din,

    // misc
    input  wire [6:0]  keys,       // 1 = pressed (already synchronised): {SW5, SW4..SW1, S2, S1}
    input  wire        sample_tick,
    input  wire        pcm_tick,   // 15.625 kHz: pop one PCM sample pair
    output reg  [31:0] pcm_lr,     // current PCM sample {right, left}, 0 on underrun
    input  wire [31:0] sample_lr,
    output wire        led,
    output wire        mute,
    output wire [2:0]  atten,
    output wire [4:0]  psg_gain
);

assign hreadyout = 1'b1;
assign hresp     = 1'b0;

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

wire wr_fifo = dp_valid & dp_write & (dp_addr == 3'd0);
wire wr_ctrl = dp_valid & dp_write & (dp_addr == 3'd1);
wire wr_pcm  = dp_valid & dp_write & (dp_addr == 3'd5);

//------------------------------------------------------------------
// Control register
//------------------------------------------------------------------
reg [12:0] ctrl;
always @(posedge clk) begin
    if (rst)          ctrl <= {5'd16, 8'd0};
    else if (wr_ctrl) ctrl <= hwdata[12:0];
end
assign psg_gain = ctrl[12:8];
assign led   = ctrl[1];
assign mute  = ctrl[2];
assign atten = ctrl[6:4];

// power-on / software OPM reset, stretched to >= 1024 clocks (>= 64 phiM cycles)
reg [10:0] ic_cnt;
always @(posedge clk) begin
    if (rst | ctrl[0]) begin
        ic_cnt   <= 11'd0;
        opm_ic_n <= 1'b0;
    end else if (!ic_cnt[10]) begin
        ic_cnt   <= ic_cnt + 11'd1;
        opm_ic_n <= 1'b0;
    end else begin
        opm_ic_n <= 1'b1;
    end
end

//------------------------------------------------------------------
// Write FIFO (4 x 17, logic)
//------------------------------------------------------------------
reg [16:0] fifo_mem [0:3] /* synthesis syn_ramstyle = "registers" */;
reg [1:0]  wp, rp;
reg [2:0]  level;
reg [16:0] fifo_q;
wire       fifo_empty = (level == 3'd0);
wire       fifo_full  = level[2];
wire       fifo_rd;

always @(posedge clk) begin
    if (wr_fifo & ~fifo_full) fifo_mem[wp] <= hwdata[16:0];
end

always @(posedge clk) begin
    fifo_q <= fifo_mem[rp];
end

wire push = wr_fifo & ~fifo_full;
always @(posedge clk) begin
    if (rst | ~opm_ic_n) begin
        wp    <= 2'd0;
        rp    <= 2'd0;
        level <= 3'd0;
    end else begin
        if (push)    wp <= wp + 2'd1;
        if (fifo_rd) rp <= rp + 2'd1;
        case ({push, fifo_rd})
            2'b10:   level <= level + 3'd1;
            2'b01:   level <= level - 3'd1;
            default: level <= level;
        endcase
    end
end

//------------------------------------------------------------------
// OPM write sequencer
//   36 MHz clock, phiM = 4 MHz (9 clocks), phi1 = 2 MHz (18 clocks).
//   IKAOPM's input path needs ~2.5 phi1 cycles to absorb a write, so wait
//   80 clocks after each strobe and then for the busy flag to drop.
//------------------------------------------------------------------
localparam S_IDLE  = 3'd0,
           S_FETCH = 3'd1,
           S_ADDR  = 3'd2,
           S_AWAIT = 3'd3,
           S_DATA  = 3'd4,
           S_DWAIT = 3'd5,
           S_BUSY  = 3'd6,
           S_PSG   = 3'd7;

localparam [6:0] PULSE_LEN = 7'd4;
localparam [6:0] WAIT_LEN  = 7'd80;

reg [2:0]  state;
reg [6:0]  tmr;
reg [7:0]  data_hold;
wire       opm_busy = opm_dout[7];

assign fifo_rd = (state == S_IDLE) & ~fifo_empty & opm_ic_n;

always @(posedge clk) begin
    if (rst | ~opm_ic_n) begin
        state     <= S_IDLE;
        tmr       <= 7'd0;
        opm_cs_n  <= 1'b1;
        opm_wr_n  <= 1'b1;
        opm_a0    <= 1'b0;
        opm_din   <= 8'd0;
        data_hold <= 8'd0;
        psg_wr_n  <= 1'b1;
        psg_din   <= 8'd0;
    end else begin
        case (state)
            S_IDLE: if (fifo_rd) state <= S_FETCH;
            S_FETCH: if (fifo_q[16]) begin       // SN76489: one strobe, then a short gap
                psg_din   <= fifo_q[7:0];
                psg_wr_n  <= 1'b0;
                tmr       <= PULSE_LEN;
                state     <= S_PSG;
            end else begin                       // YM2151: address, then data
                opm_a0    <= 1'b0;
                opm_din   <= fifo_q[15:8];
                data_hold <= fifo_q[7:0];
                opm_cs_n  <= 1'b0;
                opm_wr_n  <= 1'b0;
                tmr       <= PULSE_LEN;
                state     <= S_ADDR;
            end
            S_ADDR: if (tmr == 7'd0) begin
                opm_cs_n <= 1'b1;
                opm_wr_n <= 1'b1;
                tmr      <= WAIT_LEN;
                state    <= S_AWAIT;
            end else tmr <= tmr - 7'd1;
            S_AWAIT: if (tmr == 7'd0) begin
                opm_a0   <= 1'b1;
                opm_din  <= data_hold;
                opm_cs_n <= 1'b0;
                opm_wr_n <= 1'b0;
                tmr      <= PULSE_LEN;
                state    <= S_DATA;
            end else tmr <= tmr - 7'd1;
            S_DATA: if (tmr == 7'd0) begin
                opm_cs_n <= 1'b1;
                opm_wr_n <= 1'b1;
                tmr      <= WAIT_LEN;
                state    <= S_DWAIT;
            end else tmr <= tmr - 7'd1;
            S_DWAIT: if (tmr == 7'd0) state <= S_BUSY;
                     else tmr <= tmr - 7'd1;
            S_BUSY: if (!opm_busy) state <= S_IDLE;
            S_PSG: if (tmr == 7'd0) begin
                psg_wr_n <= 1'b1;
                tmr      <= 7'd40;               // > 4 PSG clocks before the next write
                state    <= S_DWAIT;
            end else tmr <= tmr - 7'd1;
            default: state <= S_IDLE;
        endcase
    end
end

//------------------------------------------------------------------
// PCM FIFO (4 x 32, logic). Software keeps it topped up from its own ring
// buffer at 15.625 kHz; the FIFO only absorbs interrupt latency.
//------------------------------------------------------------------
reg [31:0] pcm_mem [0:3] /* synthesis syn_ramstyle = "registers" */;
reg [1:0]  pwp, prp;
reg [2:0]  plevel;
reg [7:0]  purun;
wire       ppush = wr_pcm & ~plevel[2];
wire       ppop  = pcm_tick & (plevel != 3'd0);

always @(posedge clk) begin
    if (ppush) pcm_mem[pwp] <= hwdata;
end

always @(posedge clk) begin
    if (rst) begin
        pwp    <= 2'd0;
        prp    <= 2'd0;
        plevel <= 3'd0;
        purun  <= 8'd0;
        pcm_lr <= 32'd0;
    end else begin
        if (ppush) pwp <= pwp + 2'd1;
        if (ppop)  prp <= prp + 2'd1;
        case ({ppush, ppop})
            2'b10:   plevel <= plevel + 3'd1;
            2'b01:   plevel <= plevel - 3'd1;
            default: plevel <= plevel;
        endcase
        if (pcm_tick) begin
            if (ppop) pcm_lr <= pcm_mem[prp];
            else begin
                pcm_lr <= 32'd0;
                purun  <= purun + 8'd1;
            end
        end
    end
end

//------------------------------------------------------------------
// Sample counter and read mux
//------------------------------------------------------------------
reg [31:0] sample_cnt;
always @(posedge clk) begin
    if (rst)              sample_cnt <= 32'd0;
    else if (sample_tick) sample_cnt <= sample_cnt + 32'd1;
end

wire all_done = fifo_empty & (state == S_IDLE) & ~opm_busy;

always @(*) begin
    case (dp_addr)
        3'd0:    hrdata = {13'd0, level, 1'd0, keys,
                           ~opm_ic_n, opm_dout[1], opm_dout[0], opm_irq_n,
                           all_done, opm_busy, fifo_full, fifo_empty};
        3'd1:    hrdata = {19'd0, ctrl};
        3'd2:    hrdata = sample_cnt;
        3'd3:    hrdata = 32'h4F504D32;
        3'd4:    hrdata = sample_lr;
        3'd5:    hrdata = {16'd0, purun, 5'd0, plevel};
        default: hrdata = 32'd0;
    endcase
end

endmodule
