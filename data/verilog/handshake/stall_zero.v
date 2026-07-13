`timescale 1ns/1ps

// Seeds a stall-tap accumulator chain with a zero count.
module stall_zero #(
  parameter COUNT_WIDTH = 32
) (
  output wire [COUNT_WIDTH - 1 : 0] accOut
);

  assign accOut = {COUNT_WIDTH{1'b0}};

endmodule
