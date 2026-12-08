// 8-bit adder using the '+' operator (lowered to a ripple-carry chain).
module ripple_adder8 (input [7:0] a, input [7:0] b, input cin, output [7:0] sum, output cout);
    assign {cout, sum} = a + b + cin;
endmodule
