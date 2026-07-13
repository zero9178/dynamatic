`timescale 1ns/1ps

// Dataless variant of 'stall_tap' for control channels (no data port). See
// stall_tap.v for the description.
module stall_tap_ctrl #(
  parameter COUNT_WIDTH = 32
) (
  input  wire                       ins_valid,
  input  wire                       ins_ready,
  input  wire [COUNT_WIDTH - 1 : 0] accInStall,
  input  wire [COUNT_WIDTH - 1 : 0] accInBp,
  output wire [COUNT_WIDTH - 1 : 0] accOutStall,
  output wire [COUNT_WIDTH - 1 : 0] accOutBp
);

  assign accOutStall = (ins_ready && !ins_valid) ? (accInStall + 1'b1) : accInStall;
  assign accOutBp    = (ins_valid && !ins_ready) ? (accInBp + 1'b1) : accInBp;

endmodule
