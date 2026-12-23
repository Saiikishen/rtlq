module lane (
    input  logic [7:0] d, mask,
    output logic [7:0] y
);
    assign y = d & mask;
endmodule

module top (
    input  logic clk, en,
    input  logic [7:0] a, b, mask,
    output logic [7:0] y, q
);
    lane u (.d({a[3:0], b[6:3]}), .mask(mask), .y(y));
    always_ff @(posedge clk)
        if (en) q <= y;
endmodule
