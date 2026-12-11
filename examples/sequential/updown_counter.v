// 6-bit up/down counter with synchronous load and active-high asynchronous reset
module updown_counter (input clk, input rst, input load, input up, input [5:0] d, output reg [5:0] q);
    always @(posedge clk or posedge rst) begin
        if (rst) q <= 6'd0;
        else if (load) q <= d;
        else if (up) q <= q + 6'd1;
        else q <= q - 6'd1;
    end
endmodule
