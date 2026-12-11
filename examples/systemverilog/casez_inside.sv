// casez wildcards, inside and the wildcard-equality operator
module casez_inside (input logic [7:0] x, output logic [2:0] cls, output logic hit, output logic pat);
    always_comb begin
        casez (x)
            8'b1???_????: cls = 3'd7;
            8'b01??_????: cls = 3'd6;
            8'b001?_????: cls = 3'd5;
            8'b0001_????: cls = 3'd4;
            8'b0000_1???: cls = 3'd3;
            default:      cls = 3'd0;
        endcase
    end
    assign hit = x inside {8'd3, [8'd10:8'd20], 8'hFF};
    assign pat = x ==? 8'b1010_??01;
endmodule
