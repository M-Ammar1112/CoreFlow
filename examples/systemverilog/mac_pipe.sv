// Pipelined multiply-accumulate (sequential + arithmetic)
module mac_pipe (input logic clk, rst_n, input logic signed [7:0] a, b, output logic signed [19:0] acc);
    logic signed [15:0] prod;
    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            prod <= '0;
            acc  <= '0;
        end else begin
            prod <= a * b;
            acc  <= acc + prod;
        end
    end
endmodule
