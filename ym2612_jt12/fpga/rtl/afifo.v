// Asynchronous FIFO in block RAM (Gray-coded pointers, 2-FF synchronisers).
// Read has one clock of latency: assert rd (only when !empty) and rdata holds
// that entry from the next clock on.
module afifo #(
    parameter W  = 18,
    parameter AW = 10           // depth = 2**AW (1024 x 18 = one SDPB)
) (
    input  wire          wclk,
    input  wire          wrst,
    input  wire          wr,
    input  wire [W-1:0]  wdata,
    output wire          full,
    output wire [AW:0]   wlevel,   // entries in use, as seen from the write side

    input  wire          rclk,
    input  wire          rrst,
    input  wire          rd,
    output reg  [W-1:0]  rdata,
    output wire          empty
);

reg [W-1:0] mem [0:(1<<AW)-1] /* synthesis syn_ramstyle = "block_ram" */;

function [AW:0] bin2gray(input [AW:0] b); bin2gray = b ^ (b >> 1); endfunction
function [AW:0] gray2bin(input [AW:0] g);
    integer i;
    begin
        gray2bin[AW] = g[AW];
        for (i = AW - 1; i >= 0; i = i - 1) gray2bin[i] = gray2bin[i+1] ^ g[i];
    end
endfunction

// write side
reg  [AW:0] wbin, wgray;
reg  [AW:0] rgray_w1, rgray_w2;
wire [AW:0] wbin_n = wbin + 1'b1;
wire [AW:0] rbin_w = gray2bin(rgray_w2);
assign wlevel = wbin - rbin_w;
assign full   = (wbin[AW] != rbin_w[AW]) && (wbin[AW-1:0] == rbin_w[AW-1:0]);

always @(posedge wclk) begin
    if (wr && !full) mem[wbin[AW-1:0]] <= wdata;
end

always @(posedge wclk) begin
    if (wrst) begin
        wbin     <= 0;
        wgray    <= 0;
        rgray_w1 <= 0;
        rgray_w2 <= 0;
    end else begin
        rgray_w1 <= rgray;
        rgray_w2 <= rgray_w1;
        if (wr && !full) begin
            wbin  <= wbin_n;
            wgray <= bin2gray(wbin_n);
        end
    end
end

// read side
reg  [AW:0] rbin, rgray;
reg  [AW:0] wgray_r1, wgray_r2;
wire [AW:0] rbin_n = rbin + 1'b1;
assign empty = (rgray == wgray_r2);

always @(posedge rclk) begin
    if (rd) rdata <= mem[rbin[AW-1:0]];
end

always @(posedge rclk) begin
    if (rrst) begin
        rbin     <= 0;
        rgray    <= 0;
        wgray_r1 <= 0;
        wgray_r2 <= 0;
    end else begin
        wgray_r1 <= wgray;
        wgray_r2 <= wgray_r1;
        if (rd && !empty) begin
            rbin  <= rbin_n;
            rgray <= bin2gray(rbin_n);
        end
    end
end

endmodule
