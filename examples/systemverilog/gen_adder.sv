// Parameterised ripple-carry adder built with generate
module gen_adder #(parameter int W = 8) (input logic [W-1:0] a, b, input logic cin,
                                         output logic [W-1:0] sum, output logic cout);
    logic [W:0] c;
    assign c[0] = cin;
    genvar i;
    generate
        for (i = 0; i < W; i++) begin : fa
            assign sum[i] = a[i] ^ b[i] ^ c[i];
            assign c[i+1] = (a[i] & b[i]) | (c[i] & (a[i] ^ b[i]));
        end
    endgenerate
    assign cout = c[W];
endmodule
