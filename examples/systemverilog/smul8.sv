// Signed 8x8 multiplier with a saturating 8-bit result
module smul8 (input logic signed [7:0] a, input logic signed [7:0] b,
              output logic signed [15:0] full, output logic signed [7:0] sat);
    assign full = a * b;
    always_comb begin
        if (full > 16'sd127)       sat = 8'sd127;
        else if (full < -16'sd128) sat = -8'sd128;
        else                       sat = full[7:0];
    end
endmodule
