// Packed struct fields and assignment patterns
module struct_pack (input logic [3:0] a, input logic [3:0] b, input logic sel, output logic [8:0] y, output logic parity);
    typedef struct packed {
        logic       valid;
        logic [3:0] hi;
        logic [3:0] lo;
    } pkt_t;
    pkt_t p;
    always_comb begin
        p = '{valid: sel, hi: a, lo: b};
        if (p.hi > p.lo) p.lo = p.hi;
    end
    assign y = p;
    assign parity = ^p;
endmodule
