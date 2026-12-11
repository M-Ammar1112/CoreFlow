// while loops have no static bound: rejected with a pointer to 'for'
module while_loop (input [3:0] a, output reg [3:0] y);
    integer i;
    always @(*) begin
        y = 0;
        i = 0;
        while (i < 4) begin
            y[i] = a[i];
            i = i + 1;
        end
    end
endmodule
