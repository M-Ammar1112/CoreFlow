// Signed division and remainder
module sdiv8 (input logic signed [7:0] n, input logic signed [7:0] d,
              output logic signed [7:0] q, output logic signed [7:0] r);
    assign q = n / d;
    assign r = n % d;
endmodule
