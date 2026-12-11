// Falling-edge register with asynchronous set (resets to all ones)
module negedge_reg (input clk, input set_n, input [3:0] d, output reg [3:0] q);
    always @(negedge clk or negedge set_n) begin
        if (!set_n) q <= 4'hF;
        else q <= d;
    end
endmodule
