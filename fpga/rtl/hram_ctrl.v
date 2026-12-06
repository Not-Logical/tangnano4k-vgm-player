// Minimal HyperRAM controller for the GW1NSR-4C in-package 64 Mbit HyperRAM
// (W956x8MKY, x8 HyperBus), as an AHB-Lite slave for the Cortex-M3.
//
// Slow and small on purpose (the fabric is ~92% full): CK = clk / 2 = 18 MHz,
// one DDR byte per 36 MHz clock ("slot"). Outputs change on posedge clk and CK
// toggles on negedge clk, so every CK edge sits in the middle of a data byte.
// Read data is sampled on posedge clk, 1/4 CK period after the CK edge.
//
// Each transaction moves 4 bytes (2 HyperRAM words, linear burst).
//
// Register map (offset from the slave's base, 32-bit accesses only):
//   0x00 W  ADDR    byte address [22:2] (4-byte aligned)
//        R  ADDR
//   0x04 RW DATA    read : 4 bytes at ADDR, then ADDR += 4 (bus waits ~1 us)
//                   write: 4 bytes to ADDR, then ADDR += 4 (bus waits ~1 us)
//                   byte order: bits [7:0] = byte at ADDR (little endian)
//   0x08 RW CFG     [4:0] write latency in CK cycles between the command and
//                         the first data byte (found by firmware calibration)
//                   [8]   HyperRAM RESET# (1 = run)
//        R          also [21:16] slot of the first read byte (debug),
//                   [23] RWDS seen high during the last command (2x latency),
//                   [31:24] read timeout counter
module hram_ctrl (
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

    // HyperRAM
    output reg         hr_ck,
    output reg         hr_ck_n,
    output reg         hr_cs_n,
    output wire        hr_reset_n,
    inout  wire [7:0]  hr_dq,
    inout  wire        hr_rwds
);

//------------------------------------------------------------------
// AHB address / data phase
//------------------------------------------------------------------
reg       dp_valid, dp_write;
reg [1:0] dp_reg;

always @(posedge clk) begin
    if (rst) begin
        dp_valid <= 1'b0;
        dp_write <= 1'b0;
        dp_reg   <= 2'd0;
    end else if (hready) begin
        dp_valid <= hsel & htrans[1];
        dp_write <= hwrite;
        dp_reg   <= haddr[3:2];
    end
end

wire data_acc = dp_valid & (dp_reg == 2'd1);
reg  done;
assign hreadyout = ~data_acc | done;

//------------------------------------------------------------------
// Registers
//------------------------------------------------------------------
reg [22:2] addr;
reg [4:0]  wlat;
reg        run_n;          // RESET# level
reg [31:0] buf32;          // write data / read data
reg [5:0]  rslot;          // debug: slot of the first read byte
reg        ca_rwds;        // debug: RWDS level during the command
reg [7:0]  tmo_cnt;

assign hr_reset_n = run_n & ~rst;

//------------------------------------------------------------------
// Transaction engine
//------------------------------------------------------------------
localparam ST_IDLE = 2'd0,
           ST_RUN  = 2'd1,
           ST_END  = 2'd2;

reg [1:0] st;
reg       is_read;
reg [6:0] n;               // slot number of the slot being driven now
reg       ck_run;
reg       dq_oe, rwds_oe;
reg [7:0] dq_out;
reg [7:0] dq_s;            // pins sampled on posedge
reg       rwds_s, rwds_p;
reg [2:0] got;             // read bytes captured
reg [1:0] rec;             // CS# high recovery slots

assign hr_dq   = dq_oe   ? dq_out : 8'hzz;
assign hr_rwds = rwds_oe ? 1'b0   : 1'bz;     // write: RWDS low = no byte masked

always @(posedge clk) begin
    dq_s   <= hr_dq;
    rwds_s <= hr_rwds;
    rwds_p <= rwds_s;
end

// command/address, word address = {addr, 1'b0}
wire [21:0] wa = {addr[22:2], 1'b0};
wire [47:0] ca = {is_read, 1'b0, 1'b1, 10'd0, wa[21:3], 13'd0, wa[2:0]};

function [7:0] ca_byte(input [2:0] i, input [47:0] c);
    case (i)
        3'd0:    ca_byte = c[47:40];
        3'd1:    ca_byte = c[39:32];
        3'd2:    ca_byte = c[31:24];
        3'd3:    ca_byte = c[23:16];
        3'd4:    ca_byte = c[15:8];
        default: ca_byte = c[7:0];
    endcase
endfunction

wire [6:0] n1     = n + 7'd1;               // slot being set up now
wire [6:0] wstart = 7'd6 + {1'b0, wlat, 1'b0};

always @(posedge clk) begin
    if (rst) begin
        st      <= ST_IDLE;
        done    <= 1'b0;
        hr_cs_n <= 1'b1;
        ck_run  <= 1'b0;
        dq_oe   <= 1'b0;
        rwds_oe <= 1'b0;
        dq_out  <= 8'd0;
        addr    <= 21'd0;
        wlat    <= 5'd12;
        run_n   <= 1'b1;
        buf32   <= 32'd0;
        rslot   <= 6'd0;
        ca_rwds <= 1'b0;
        tmo_cnt <= 8'd0;
        is_read <= 1'b0;
        n       <= 7'd0;
        got     <= 3'd0;
        rec     <= 2'd0;
    end else begin
        if (done) done <= 1'b0;

        // register writes (no wait)
        if (dp_valid & dp_write & (dp_reg != 2'd1)) begin
            if (dp_reg == 2'd0) addr <= hwdata[22:2];
            if (dp_reg == 2'd2) begin
                wlat  <= hwdata[4:0];
                run_n <= hwdata[8];
            end
        end

        case (st)
        ST_IDLE:
            if (data_acc & ~done) begin
                is_read <= ~dp_write;
                if (dp_write) buf32 <= hwdata;
                n       <= 7'd0;
                got     <= 3'd0;
                hr_cs_n <= 1'b0;
                ck_run  <= 1'b1;
                dq_oe   <= 1'b1;
                dq_out  <= {~dp_write, 1'b0, 1'b1, 5'd0};   // CA[47:40]
                st      <= ST_RUN;
            end

        ST_RUN: begin
            n <= n1;
            if (n == 7'd3)
                ca_rwds <= rwds_s;
            if (n1 <= 7'd5)
                dq_out <= ca_byte(n1[2:0], ca);
            else if (n1 == 7'd6)
                dq_oe <= 1'b0;

            if (!is_read) begin
                // write: data in slots wstart .. wstart+3, then stop
                if (n1 == wstart) begin
                    dq_oe   <= 1'b1;
                    rwds_oe <= 1'b1;
                    dq_out  <= buf32[7:0];
                end else if (n1 == wstart + 7'd1) dq_out <= buf32[15:8];
                else if (n1 == wstart + 7'd2)     dq_out <= buf32[23:16];
                else if (n1 == wstart + 7'd3)     dq_out <= buf32[31:24];
                else if (n1 == wstart + 7'd4) begin
                    ck_run  <= 1'b0;         // slots 0 .. wstart+3: even number of CK edges
                    hr_cs_n <= 1'b1;
                    dq_oe   <= 1'b0;
                    rwds_oe <= 1'b0;
                    rec     <= 2'd2;
                    st      <= ST_END;
                end
            end else begin
                // read: first byte = first sample with RWDS rising after the command
                // (dq_s/rwds_s hold the pins as sampled at the start of this slot)
                if (got == 3'd0) begin
                    if (n >= 7'd8 && rwds_s && !rwds_p) begin
                        buf32[7:0] <= dq_s;
                        got        <= 3'd1;
                        rslot      <= n[5:0];
                    end
                end else if (got != 3'd4) begin
                    case (got)
                        3'd1: buf32[15:8]  <= dq_s;
                        3'd2: buf32[23:16] <= dq_s;
                        default: buf32[31:24] <= dq_s;
                    endcase
                    got <= got + 3'd1;
                end
                // stop on an even slot count, after all bytes or on timeout
                if (!n1[0] && (got == 3'd4 || n1 >= 7'd100)) begin
                    if (got != 3'd4) begin
                        tmo_cnt <= tmo_cnt + 8'd1;
                        buf32   <= 32'hDEAD_BEEF;
                    end
                    ck_run  <= 1'b0;
                    hr_cs_n <= 1'b1;
                    rec     <= 2'd2;
                    st      <= ST_END;
                end
            end
        end

        ST_END:                               // CS# high recovery, then finish
            if (rec != 2'd0) rec <= rec - 2'd1;
            else begin
                addr <= addr + 21'd1;
                done <= 1'b1;
                st   <= ST_IDLE;
            end

        default: st <= ST_IDLE;
        endcase
    end
end

// CK / CK# toggle on the falling clock edge
always @(negedge clk) begin
    if (ck_run) begin
        hr_ck   <= ~hr_ck;
        hr_ck_n <= ~hr_ck_n;
    end else begin
        hr_ck   <= 1'b0;
        hr_ck_n <= 1'b1;
    end
end

//------------------------------------------------------------------
// Read mux
//------------------------------------------------------------------
always @(*) begin
    case (dp_reg)
        2'd0:    hrdata = {9'd0, addr, 2'b00};
        2'd1:    hrdata = buf32;
        2'd2:    hrdata = {tmo_cnt, ca_rwds, 1'b0, rslot, 7'd0, run_n, 3'd0, wlat};
        default: hrdata = 32'h4852_414D;      // "HRAM"
    endcase
end

endmodule
