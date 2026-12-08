// Basic combinational 4-bit ALU.
module alu (input [3:0] a, input [3:0] b, input [2:0] op, output reg [3:0] y, output zero, output reg carry);
    reg [4:0] wide;
    always @(*) begin
        wide = 5'd0;
        case (op)
            3'd0: wide = {1'b0, a} + {1'b0, b};
            3'd1: wide = {1'b0, a} - {1'b0, b};
            3'd2: wide = {1'b0, a & b};
            3'd3: wide = {1'b0, a | b};
            3'd4: wide = {1'b0, a ^ b};
            3'd5: wide = {1'b0, ~a};
            3'd6: wide = {4'b0, (a < b)};
            default: wide = {1'b0, a};
        endcase
        y = wide[3:0];
        carry = wide[4];
    end
    assign zero = (y == 4'd0);
endmodule
