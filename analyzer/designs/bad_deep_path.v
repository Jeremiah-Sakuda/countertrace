// Deliberately slow: STAGES add-then-mix steps sit between two registers with
// no pipelining, so the register-to-register path is 2 * STAGES cells deep.
// ct-netlist must flag it against a depth limit.
`default_nettype none
module bad_deep_path #(
    parameter integer STAGES = 24,
    parameter integer WIDTH  = 8
) (
    input  wire             clk,
    input  wire [WIDTH-1:0] din,
    output reg  [WIDTH-1:0] dout
);
    reg  [WIDTH-1:0] start;
    wire [WIDTH-1:0] stage [0:STAGES];
    assign stage[0] = start;

    genvar i;
    generate
        for (i = 0; i < STAGES; i = i + 1) begin : g_stage
            wire [WIDTH-1:0] sum = stage[i] + din;
            assign stage[i+1] = sum ^ {stage[i][WIDTH-2:0], stage[i][WIDTH-1]};
        end
    endgenerate

    always @(posedge clk) begin
        start <= din;
        dout  <= stage[STAGES];
    end
endmodule
`default_nettype wire
