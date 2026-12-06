// I2S transmitter at the YM2151's native rate: clk = 36 MHz, one frame = 576
// clocks -> fs = 62.5 kHz, 64 BCK per frame (Philips format, 16-bit samples in
// 32-bit slots, MSB first). One BCK period = 9 clocks (low 5, high 4); every
// edge is an integer clock count. Tie the PCM5102A's SCK low (BCK PLL mode).
// frame_start must pulse once every 576 clocks (the OPM sample strobe); the
// transmitter re-aligns to it, so the output follows the chip's sample grid.
module i2s_tx62 (
    input  wire        clk,
    input  wire        rst,
    input  wire        frame_start, // 1-clock pulse: latch left/right, start a frame
    input  wire [15:0] left,
    input  wire [15:0] right,
    output reg         bck,
    output reg         lrck,
    output reg         sdata
);

reg [3:0]  div;     // 0..8 within one bit
reg [5:0]  bitn;    // 0..63
reg [15:0] sh;
reg [15:0] right_hold;
reg        run;

wire [5:0] nb = bitn + 6'd1;    // slot that starts at the next falling edge

always @(posedge clk) begin
    if (rst) begin
        div        <= 4'd0;
        bitn       <= 6'd0;
        sh         <= 16'd0;
        right_hold <= 16'd0;
        run        <= 1'b0;
        bck        <= 1'b0;
        lrck       <= 1'b0;
        sdata      <= 1'b0;
    end else if (frame_start) begin
        // slot 0: LRCK low (left); I2S sends the MSB one BCK later
        run        <= 1'b1;
        div        <= 4'd0;
        bitn       <= 6'd0;
        bck        <= 1'b0;
        lrck       <= 1'b0;
        sdata      <= 1'b0;
        sh         <= left;
        right_hold <= right;
    end else if (run) begin
        div <= (div == 4'd8) ? 4'd0 : div + 4'd1;
        if (div == 4'd4) bck <= 1'b1;               // rising edge: DAC samples
        if (div == 4'd8) begin                      // next clock: falling edge
            bck  <= 1'b0;
            bitn <= nb;
            lrck <= nb[5];                          // slots 32..63 = right
            if (nb == 6'd32) begin
                sh    <= right_hold;
                sdata <= 1'b0;                      // I2S one-bit delay slot
            end else if ((nb >= 6'd1 && nb <= 6'd16) || (nb >= 6'd33 && nb <= 6'd48)) begin
                sdata <= sh[15];
                sh    <= {sh[14:0], 1'b0};
            end else begin
                sdata <= 1'b0;
            end
        end
    end
end

endmodule
