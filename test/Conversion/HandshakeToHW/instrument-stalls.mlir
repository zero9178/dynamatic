// RUN: dynamatic-opt --lower-handshake-to-hw=instrument-stalls=true %s | FileCheck %s

// Every channel of the circuit (the two data inputs, the control input, and the
// adder's result) is tapped and threaded through the two accumulators (stalled
// and backpressured channels), both seeded by 'stall_zero' and reported once
// per cycle by 'stall_reporter' with the total number of channels (4).

// CHECK-LABEL:   hw.module @simple(
// CHECK:           %[[ADD:.*]] = hw.instance "addi0" @handshake_addi_0(
// CHECK:           %[[Z:.*]] = hw.instance "stall_zero" @stall_zero_32() -> (accOut: i32)
// CHECK:           %[[T0S:.*]], %[[T0B:.*]] = hw.instance "stall_tap_0" @stall_tap_32(ins: %arg0: {{.*}}, accInStall: %[[Z]]: i32, accInBp: %[[Z]]: i32) -> (accOutStall: i32, accOutBp: i32)
// CHECK:           %[[T1S:.*]], %[[T1B:.*]] = hw.instance "stall_tap_1" @stall_tap_32(ins: %arg1: {{.*}}, accInStall: %[[T0S]]: i32, accInBp: %[[T0B]]: i32) -> (accOutStall: i32, accOutBp: i32)
// CHECK:           %[[T2S:.*]], %[[T2B:.*]] = hw.instance "stall_tap_2" @stall_tap_ctrl_0(ins: %start: {{.*}}, accInStall: %[[T1S]]: i32, accInBp: %[[T1B]]: i32) -> (accOutStall: i32, accOutBp: i32)
// CHECK:           %[[T3S:.*]], %[[T3B:.*]] = hw.instance "stall_tap_3" @stall_tap_32(ins: %[[ADD]]: {{.*}}, accInStall: %[[T2S]]: i32, accInBp: %[[T2B]]: i32) -> (accOutStall: i32, accOutBp: i32)
// CHECK:           hw.instance "stall_reporter" @stall_reporter_32_4(countStall: %[[T3S]]: i32, countBp: %[[T3B]]: i32, clk: %clk: i1, rst: %rst: i1) -> ()

// CHECK-DAG:     hw.module.extern @stall_zero_32(out accOut : i32) attributes {hw.name = "stall_zero", hw.parameters = {COUNT_WIDTH = 32 : ui32}}
// CHECK-DAG:     hw.module.extern @stall_tap_32(in {{.*}} : !handshake.channel<i32>, in {{.*}} : i32, in {{.*}} : i32, out accOutStall : i32, out accOutBp : i32) attributes {hw.name = "stall_tap", hw.parameters = {COUNT_WIDTH = 32 : ui32, DATA_TYPE = 32 : ui32}}
// CHECK-DAG:     hw.module.extern @stall_tap_ctrl_0(in {{.*}} : !handshake.control<>, in {{.*}} : i32, in {{.*}} : i32, out accOutStall : i32, out accOutBp : i32) attributes {hw.name = "stall_tap_ctrl", hw.parameters = {COUNT_WIDTH = 32 : ui32, DATA_TYPE = 0 : ui32}}
// CHECK-DAG:     hw.module.extern @stall_reporter_32_4(in {{.*}} : i32, in {{.*}} : i32, in {{.*}} : i1, in {{.*}} : i1) attributes {hw.name = "stall_reporter", hw.parameters = {COUNT_WIDTH = 32 : ui32, TOTAL = 4 : ui32}}

handshake.func @simple(%arg0 : !handshake.channel<i32>, %arg1 : !handshake.channel<i32>, %start: !handshake.control<>) -> !handshake.channel<i32> {
  %0 = addi %arg0, %arg1 : <i32>
  sink %start : <>
  end %0 : <i32>
}
