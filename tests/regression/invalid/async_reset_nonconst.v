module arn (input clk, input rst_n, input [1:0] a, input [1:0] d, output reg [1:0] q);
    always @(posedge clk or negedge rst_n)
        if (!rst_n) q <= a;
        else q <= d;
endmodule
