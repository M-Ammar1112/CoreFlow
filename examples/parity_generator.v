// Even-parity bit of an 8-bit word.
module parity_generator (input [7:0] data, output parity);
    assign parity = ^data;
endmodule
