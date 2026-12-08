module majority (input a, input b, input c, output m);
    assign m = (a & b) | (b & c) | (a & c);
endmodule
