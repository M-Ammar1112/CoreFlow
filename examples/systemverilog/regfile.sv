// 8 x 8 register file: memory array, variable indices, two read ports
module regfile (input logic clk, we, input logic [2:0] waddr, raddr1, raddr2, input logic [7:0] wdata,
                output logic [7:0] rdata1, rdata2);
    logic [7:0] mem [0:7];
    always_ff @(posedge clk)
        if (we) mem[waddr] <= wdata;
    assign rdata1 = mem[raddr1];
    assign rdata2 = mem[raddr2];
endmodule
