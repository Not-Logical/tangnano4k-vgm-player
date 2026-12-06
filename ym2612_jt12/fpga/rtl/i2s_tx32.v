// I2S transmitter, 32 BCK per frame (Philips format, 16-bit samples, MSB first).
// clk = 15.340909 MHz, one frame = 288 clocks -> fs = 53.267 kHz (YM2612 native rate).
// One BCK period = 9 clocks (low 5, high 4); every edge is an integer clock count,
// so the DAC sees no jitter apart from the 5:4 duty. Tie the PCM5102A's SCK low.
// frame_start must pulse once every 288 clocks (the YM2612 sample strobe);
// the transmitter re-aligns to it so the output follows the chip's sample grid.
module i2s_tx32 (
    input  wire        clk,
    input  wire        rst,
    input  wire        frame_start, // 1-clock pulse, latch left/right and start a frame
    input  wire [15:0] left,
    input  wire [15:0] right,
    output reg         bck,
    output reg         lrck,
    output reg         sdata
);

reg [3:0]  div;     // 0..8 within one bit
reg [4:0]  bitn;    // 0..31
reg [31:0] sh;      // {left, right}, shifted out MSB first
reg        run;

always @(posedge clk) begin
    if (rst) begin
        div   <= 4'd0;
        bitn  <= 5'd0;
        sh    <= 32'd0;
        run   <= 1'b0;
        bck   <= 1'b0;
        lrck  <= 1'b0;
        sdata <= 1'b0;
    end else if (frame_start) begin
        // bit 0 of the frame: LRCK goes low (left); I2S sends the MSB one BCK later,
        // so slot 0 still carries the LSB of the previous right sample (sh[31]).
        run   <= 1'b1;
        div   <= 4'd0;
        bitn  <= 5'd0;
        bck   <= 1'b0;
        lrck  <= 1'b0;
        sdata <= sh[31];
        sh    <= {left, right};
    end else if (run) begin
        div <= (div == 4'd8) ? 4'd0 : div + 4'd1;
        if (div == 4'd4) bck <= 1'b1;               // rising edge: DAC samples
        if (div == 4'd8) begin                      // next clock is the falling edge
            bck   <= 1'b0;
            bitn  <= bitn + 5'd1;
            lrck  <= (bitn + 5'd1) >= 5'd16;        // high = right
            sdata <= sh[31];
            sh    <= {sh[30:0], 1'b0};
        end
    end
end

endmodule
