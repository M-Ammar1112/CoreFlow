// Level-sensitive latch (transparent while en is high) feeding a combinational output
module latch_dlatch (input en, input [3:0] d, input sel, output [3:0] y);
    reg [3:0] q;
    always @* begin
        if (en) q = d;
    end
    assign y = sel ? q : ~q;
endmodule
