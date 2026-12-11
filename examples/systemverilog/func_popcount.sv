// Functions with loops, $clog2 and a constant function in a localparam
module func_popcount #(parameter W = 12) (input logic [W-1:0] x, output logic [$clog2(W+1)-1:0] count,
                                         output logic [W-1:0] rev, output logic onehot);
    function automatic logic [$clog2(W+1)-1:0] popcnt(input logic [W-1:0] v);
        logic [$clog2(W+1)-1:0] n;
        n = '0;
        for (int i = 0; i < W; i++) n = n + v[i];
        return n;
    endfunction
    function automatic logic [W-1:0] reverse(input logic [W-1:0] v);
        for (int i = 0; i < W; i++) reverse[i] = v[W-1-i];
    endfunction
    assign count  = popcnt(x);
    assign rev    = reverse(x);
    assign onehot = (popcnt(x) == 1);
endmodule
