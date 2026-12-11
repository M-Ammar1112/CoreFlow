// Two-stage pipelined 8-bit adder (registered inputs and registered sum), always_ff style
module pipelined_adder (input clk, input rst_n, input [7:0] a, input [7:0] b, output reg [8:0] sum);
    reg [7:0] ra, rb;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin ra <= 8'd0; rb <= 8'd0; sum <= 9'd0; end
        else begin
            ra <= a;
            rb <= b;
            sum <= {1'b0, ra} + {1'b0, rb};
        end
    end
endmodule
