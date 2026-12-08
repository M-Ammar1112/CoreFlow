// 3-to-8 decoder with enable.
module decoder (input [2:0] in, input en, output [7:0] out);
    assign out = en ? (8'b00000001 << in) : 8'b0;
endmodule
