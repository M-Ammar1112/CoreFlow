// 8-bit serial-in shift register with synchronous load enable (no reset: contents unknown until shifted in)
module shift_reg8 (input clk, input rst_n, input shift, input din, output [7:0] q, output dout);
    reg [7:0] r;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) r <= 8'h00;
        else if (shift) r <= {r[6:0], din};
    end
    assign q = r;
    assign dout = r[7];
endmodule
