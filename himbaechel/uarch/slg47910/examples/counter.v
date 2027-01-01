module top(input clk, output osc_enable, output q);
    assign osc_enable = 1'b1;

    reg [7:0] count = 0;
    always @(posedge clk)
        count <= count + 1'b1;

    assign q = count[7];
endmodule
