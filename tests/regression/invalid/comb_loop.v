module loop (input a, output y);
    wire w1, w2;
    assign w1 = a & w2;
    assign w2 = ~w1;
    assign y = w2;
endmodule
