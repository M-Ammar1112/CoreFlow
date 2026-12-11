// Moore FSM: detects the bit sequence 1011 (overlapping), synchronous reset
module seq_detector (input clk, input rst, input x, output detected);
    localparam S0 = 3'd0, S1 = 3'd1, S2 = 3'd2, S3 = 3'd3, S4 = 3'd4;
    reg [2:0] state, next;
    always @(posedge clk) begin
        if (rst) state <= S0;
        else state <= next;
    end
    always @(*) begin
        case (state)
            S0: next = x ? S1 : S0;
            S1: next = x ? S1 : S2;
            S2: next = x ? S3 : S0;
            S3: next = x ? S4 : S2;
            S4: next = x ? S1 : S2;
            default: next = S0;
        endcase
    end
    assign detected = (state == S4);
endmodule
