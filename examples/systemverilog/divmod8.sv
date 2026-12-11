// Unsigned divider / remainder
module divmod8 (input logic [7:0] n, input logic [7:0] d, output logic [7:0] q, output logic [7:0] r);
    assign q = n / d;
    assign r = n % d;
endmodule
