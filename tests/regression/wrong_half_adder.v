// Structurally valid but functionally wrong "half adder" netlist (carry uses OR instead of AND).
module half_adder (sum, carry, a, b);
  input a, b;
  output sum, carry;
  XOR2 g0 (.A(a), .B(b), .Y(sum));
  OR2  g1 (.A(a), .B(b), .Y(carry));
endmodule
