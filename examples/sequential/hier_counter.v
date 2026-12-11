// Hierarchy: two toggle flip-flop modules chained into a 2-bit counter
module tff (input clk, input rst_n, input t, output reg q);
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) q <= 1'b0;
        else if (t) q <= ~q;
    end
endmodule

module hier_counter (input clk, input rst_n, input en, output [1:0] count, output carry);
    wire q0, q1;
    tff u0 (.clk(clk), .rst_n(rst_n), .t(en), .q(q0));
    tff u1 (.clk(clk), .rst_n(rst_n), .t(en & q0), .q(q1));
    assign count = {q1, q0};
    assign carry = en & q0 & q1;
endmodule
