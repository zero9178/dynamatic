// RUN: dynamatic-opt --lower-handshake-to-hw=instrument-ii=true %s | FileCheck %s

// A loop's recurrence channels are the muxes carrying a value from one of *its*
// iterations to the next, which for a nest means each loop gets exactly its own.
//
// 'muxOuter' selects between a value from outside the nest and one fed back by
// the outer latch, so it is the outer loop's recurrence channel. It sits in a
// block the inner loop does not span, so the inner loop does not observe it.
//
// 'muxInner' selects between the value the outer loop's iteration produced and
// one fed back by the inner latch, so it is the inner loop's. The inner loop's
// block *is* part of the outer loop, but both of the mux's operands come from
// within the outer loop -- it carries nothing from one outer iteration to the
// next -- so the outer loop does not observe it either.

// CHECK-LABEL:   hw.module @nestedLoops
// CHECK:           %[[REC_OUTER:.*]] = hw.instance "muxOuter"
// CHECK:           %[[ENTRY_OUTER:.*]], %{{.*}} = hw.instance "control_merge0"
// CHECK:           %[[REC_INNER:.*]] = hw.instance "muxInner"
// CHECK:           %[[BACK_INNER:.*]], %[[EXIT_INNER:.*]] = hw.instance "cond_brInnerCtrl"
// CHECK:           %[[BACK_OUTER:.*]], %[[EXIT_OUTER:.*]] = hw.instance "cond_brOuterCtrl"

// The outer loop observes only 'muxOuter'.
// CHECK:           hw.instance "ii_monitor_control_merge0" @ii_monitor_1_2_32(
// CHECK-SAME:        backedge: %[[BACK_OUTER]]
// CHECK-SAME:        exit: %[[EXIT_OUTER]]
// CHECK-SAME:        rec0: %[[REC_OUTER]]
// CHECK-SAME:      ) -> ()

// The inner loop observes only 'muxInner'.
// CHECK:           hw.instance "ii_monitor_control_merge1" @ii_monitor_2_2_32(
// CHECK-SAME:        entry: %[[ENTRY_OUTER]]
// CHECK-SAME:        backedge: %[[BACK_INNER]]
// CHECK-SAME:        exit: %[[EXIT_INNER]]
// CHECK-SAME:        rec0: %[[REC_INNER]]
// CHECK-SAME:      ) -> ()

// CHECK:         hw.module.extern @ii_monitor_1_2_32(
// CHECK-SAME:      in %{{[[:alnum:]]+}} : !handshake.control<>
// CHECK-SAME:      in %{{[[:alnum:]]+}} : !handshake.control<>
// CHECK-SAME:      in %{{[[:alnum:]]+}} : !handshake.control<>
// CHECK-SAME:      in %{{[[:alnum:]]+}} : !handshake.channel<i32>
// CHECK-SAME:      attributes {hw.name = "ii_monitor", hw.parameters = {LOOP_DEPTH = 1 : ui32, LOOP_MAX_DEPTH = 2 : ui32}}

// CHECK:         hw.module.extern @ii_monitor_2_2_32(
// CHECK-SAME:      attributes {hw.name = "ii_monitor", hw.parameters = {LOOP_DEPTH = 2 : ui32, LOOP_MAX_DEPTH = 2 : ui32}}

module {
  handshake.func @nestedLoops(%arg0: !handshake.channel<i32>, %arg1: !handshake.channel<i32>, %arg2: !handshake.control<>, ...) -> !handshake.control<> attributes {argNames = ["in0", "in1", "start"], resNames = ["end"]} {
    %start:2 = fork [2] %arg2 {handshake.bb = 0 : ui32, handshake.name = "fork0"} : <>
    %bound:2 = fork [2] %arg1 {handshake.bb = 0 : ui32, handshake.name = "fork1"} : <i32>

    // Outer loop header.
    %outerVal = mux %outerIndex [%arg0, %outerBackVal] {handshake.bb = 1 : ui32, handshake.name = "muxOuter"} : <i1>, [<i32>, <i32>] to <i32>
    %outerVals:2 = fork [2] %outerVal {handshake.bb = 1 : ui32, handshake.name = "fork2"} : <i32>
    %outerCtrl, %outerIndex = control_merge [%start#1, %outerBackCtrl]  {handshake.bb = 1 : ui32, handshake.name = "control_merge0"} : [<>, <>] to <>, <i1>

    // Inner loop header.
    %innerVal = mux %innerIndex [%outerVals#0, %innerBackVal] {handshake.bb = 2 : ui32, handshake.name = "muxInner"} : <i1>, [<i32>, <i32>] to <i32>
    %innerVals:3 = fork [3] %innerVal {handshake.bb = 2 : ui32, handshake.name = "fork3"} : <i32>
    %innerCtrl, %innerIndex = control_merge [%outerCtrl, %innerBackCtrl]  {handshake.bb = 2 : ui32, handshake.name = "control_merge1"} : [<>, <>] to <>, <i1>
    %innerCond = cmpi eq, %innerVals#0, %bound#0 {handshake.bb = 2 : ui32, handshake.name = "cmpiInner"} : <i32>
    %innerConds:2 = fork [2] %innerCond {handshake.bb = 2 : ui32, handshake.name = "fork4"} : <i1>
    %innerBackVal, %innerExitVal = cond_br %innerConds#0, %innerVals#1 {handshake.bb = 2 : ui32, handshake.name = "cond_brInnerVal"} : <i1>, <i32>
    %innerBackCtrl, %innerExitCtrl = cond_br %innerConds#1, %innerCtrl {handshake.bb = 2 : ui32, handshake.name = "cond_brInnerCtrl"} : <i1>, <>
    sink %innerVals#2 {handshake.name = "sink0"} : <i32>

    // Outer loop latch.
    %outerCond = cmpi eq, %innerExitVal, %bound#1 {handshake.bb = 3 : ui32, handshake.name = "cmpiOuter"} : <i32>
    %outerConds:2 = fork [2] %outerCond {handshake.bb = 3 : ui32, handshake.name = "fork5"} : <i1>
    %outerBackVal, %outerExitVal = cond_br %outerConds#0, %outerVals#1 {handshake.bb = 3 : ui32, handshake.name = "cond_brOuterVal"} : <i1>, <i32>
    %outerBackCtrl, %outerExitCtrl = cond_br %outerConds#1, %innerExitCtrl {handshake.bb = 3 : ui32, handshake.name = "cond_brOuterCtrl"} : <i1>, <>
    sink %outerExitVal {handshake.name = "sink1"} : <i32>
    sink %outerExitCtrl {handshake.name = "sink2"} : <>

    end {handshake.bb = 4 : ui32, handshake.name = "end0"} %start#0 : <>
  }
}
