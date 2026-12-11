// Traffic-light FSM with typedef enum, always_ff / always_comb
module fsm_enum (input logic clk, rst_n, input logic car, output logic [1:0] light);
    typedef enum logic [1:0] {GREEN = 2'd0, YELLOW = 2'd1, RED = 2'd2} state_t;
    state_t state, next;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) state <= GREEN;
        else        state <= next;
    always_comb begin
        next = state;
        case (state)
            GREEN:  if (car) next = YELLOW;
            YELLOW: next = RED;
            RED:    next = GREEN;
            default: next = GREEN;
        endcase
    end
    assign light = state;
endmodule
