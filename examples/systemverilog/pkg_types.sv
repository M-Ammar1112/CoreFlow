// Package with parameter, typedef and function, used through import
package defs;
    parameter int WIDTH = 6;
    typedef logic [WIDTH-1:0] word_t;
    function automatic word_t gray(input word_t b);
        return b ^ (b >> 1);
    endfunction
endpackage

module pkg_types import defs::*; (input word_t bin, output word_t g, output word_t back);
    assign g = gray(bin);
    always_comb begin
        back[WIDTH-1] = g[WIDTH-1];
        for (int i = WIDTH-2; i >= 0; i--) back[i] = back[i+1] ^ g[i];
    end
endmodule
