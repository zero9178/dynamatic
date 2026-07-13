`timescale 1ns/1ps

// Stall tap: simulation-only, read-only observer of a single data channel. On a
// given cycle the channel is "stalled" when ins_ready && !ins_valid (consumer
// ready, no producer token yet) and "backpressured" when ins_valid &&
// !ins_ready (producer token held back by the consumer). The tap adds these two
// bits to the running counts 'accInStall'/'accInBp' and forwards the results on
// 'accOutStall'/'accOutBp', so that a chain of taps computes the total number
// of stalled and backpressured channels combinationally. All observed-channel
// ports are inputs so the tap never drives the circuit ('ins' is intentionally
// unused).
module stall_tap #(
  parameter DATA_TYPE   = 1,
  parameter COUNT_WIDTH = 32
) (
  input  wire [DATA_TYPE - 1 : 0]   ins,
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
