// Deliberately broken: n1 and n2 depend on each other with no register between
// them. ct-netlist must report this as a combinational loop.
`default_nettype none
module bad_loop (
    input  wire clk,
    input  wire a,
    input  wire b,
    output wire y,
    output reg  q
);
    wire n1;
    wire n2;
    assign n1 = a ^ n2;
    assign n2 = b & n1;
    assign y  = n2;

    always @(posedge clk) q <= n1;
endmodule
`default_nettype wire
