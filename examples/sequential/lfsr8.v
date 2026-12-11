// 8-bit Fibonacci LFSR (x^8 + x^6 + x^5 + x^4 + 1) with seed load
module lfsr8 (input clk, input rst_n, input load, input [7:0] seed, output [7:0] q);
    reg [7:0] r;
    wire fb = r[7] ^ r[5] ^ r[4] ^ r[3];
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) r <= 8'h01;
        else if (load) r <= (seed == 8'h00) ? 8'h01 : seed;
        else r <= {r[6:0], fb};
    end
    assign q = r;
endmodule
