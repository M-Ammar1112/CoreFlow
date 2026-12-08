// Deliberately redundant RTL: constant folding, absorption, duplicated subexpressions,
// double negation and complement terms. Good for watching the optimiser work.
module redundant_logic (input a, input b, input c, input d, output y0, output y1, output y2, output y3);
    wire t1 = a & b;
    wire t2 = b & a;                    // duplicate of t1
    assign y0 = (t1 | t2) | (a & b & 1'b1);
    assign y1 = a | (a & c);            // absorption: = a
    assign y2 = ~(~(c ^ d)) ^ (c ^ 1'b0) ^ d; // folds to constant 0 after simplification
    assign y3 = (a & b) | (a & c) | (a & d); // common factor: a & (b | c | d)
endmodule
