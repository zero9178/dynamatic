`timescale 1ns/1ps

// Stall reporter: simulation-only component that prints, on every clock cycle,
// how many of the circuit's TOTAL channels are currently stalled and how many
// are backpressured. Both counts are produced combinationally by the chain of
// stall taps feeding 'countStall'/'countBp'.
module stall_reporter #(
  parameter COUNT_WIDTH = 32,
  parameter TOTAL       = 0
) (
  input  wire                       clk,
  input  wire                       rst,
  input  wire [COUNT_WIDTH - 1 : 0] countStall,
  input  wire [COUNT_WIDTH - 1 : 0] countBp
);

  integer cycle;

  always @(posedge clk) begin
    if (rst) begin
      cycle = 0;
    end else begin
      cycle = cycle + 1;
      $display("STALL_INSTRUMENT: cycle=%0d stalled=%0d/%0d backpressured=%0d/%0d",
               cycle, countStall, TOTAL, countBp, TOTAL);
    end
  end

endmodule
