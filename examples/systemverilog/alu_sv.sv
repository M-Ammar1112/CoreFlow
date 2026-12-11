// ALU written in SystemVerilog: enum opcodes, logic, always_comb, unique case, signed compare
module alu_sv (input  logic signed [7:0] a, b,
               input  logic [2:0] op,
               output logic signed [7:0] y,
               output logic zero, lt);
    typedef enum logic [2:0] {ADD, SUB, AND, OR, XOR, SLL, SRA, MUL} op_t;
    op_t opcode;
    assign opcode = op_t'(op);
    always_comb begin
        unique case (opcode)
            ADD: y = a + b;
            SUB: y = a - b;
            AND: y = a & b;
            OR:  y = a | b;
            XOR: y = a ^ b;
            SLL: y = a << b[2:0];
            SRA: y = a >>> b[2:0];
            MUL: y = a * b;
            default: y = '0;
        endcase
    end
    assign zero = (y == '0);
    assign lt   = a < b;
endmodule
