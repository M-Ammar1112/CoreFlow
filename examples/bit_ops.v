// Exercises concatenation, replication, part-selects, shifts, reductions and constants.
module bit_ops (input [7:0] x, input [2:0] sh, output [7:0] rev, output [7:0] rot, output [3:0] hi, output [7:0] shl, output any, output all);
    assign rev = {x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7]};
    assign rot = {x[2:0], x[7:3]};
    assign hi  = x[7:4] ^ {4{x[0]}};
    assign shl = x << sh;
    assign any = |x;
    assign all = &x;
endmodule
