// Built-in gate primitives (gate-level style): a 4-bit parity tree plus a majority gate
module gate_prims (input [3:0] a, input b, c, output parity, output maj, output nb);
    wire t0, t1, ab, ac, bc;
    xor x0 (t0, a[0], a[1]);
    xor x1 (t1, a[2], a[3]);
    xor (parity, t0, t1);
    and g0 (ab, a[0], b), g1 (ac, a[0], c), g2 (bc, b, c);
    or  (maj, ab, ac, bc);
    not (nb, b);
endmodule
