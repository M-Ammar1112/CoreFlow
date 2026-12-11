// Priority encoder with a for loop and break
module prio_enc (input logic [7:0] req, output logic [2:0] idx, output logic valid);
    always_comb begin
        idx = 3'd0;
        valid = 1'b0;
        for (int i = 0; i < 8; i++) begin
            if (req[i]) begin
                idx = i[2:0];
                valid = 1'b1;
                break;
            end
        end
    end
endmodule
