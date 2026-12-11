// Unsigned 8x8 multiplier
module mul8 (input logic [7:0] a, input logic [7:0] b, output logic [15:0] p);
    assign p = a * b;
endmodule
