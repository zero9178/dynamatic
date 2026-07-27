#ifndef HLS_FUZZER_TARGETS_LOOPMEMORYTYPESYSTEM
#define HLS_FUZZER_TARGETS_LOOPMEMORYTYPESYSTEM

#include "hls-fuzzer/TypeSystem.h"
#include "hls-fuzzer/VariableTypeSystem.h"

namespace dynamatic::gen::detail {

/// How the loop a memory access sits in has accessed an array so far. This is
/// the value the 'LoopMemoryTypeSystem' tracks its arrays with.
struct ArrayUse {
  /// True if the array is read within the loop.
  bool read = false;
  /// True if the array is written within the loop.
  bool written = false;

  ArrayUse merge(const ArrayUse &rhs) const {
    return {read || rhs.read, written || rhs.written};
  }

  bool operator==(const ArrayUse &rhs) const {
    return read == rhs.read && written == rhs.written;
  }

  void Profile(llvm::FoldingSetNodeID &id) const {
    id.AddBoolean(read);
    id.AddBoolean(written);
  }
};

/// Typing context for the 'LoopMemoryTypeSystem'.
///
/// The variables it tracks are the arrays the loop currently being generated
/// has read or written so far.
struct LoopMemoryTypingContext : VariableTypingContext<ArrayUse> {
  /// True while selecting the array an array assignment writes to, i.e. while
  /// the access about to be tracked is a write rather than a read.
  bool isWriteTarget = false;

  LoopMemoryTypingContext merge(const LoopMemoryTypingContext &rhs) const {
    // The flag is passed strictly downwards and therefore deliberately kept as
    // is (see 'VariableTypeSystem').
    LoopMemoryTypingContext result = *this;
    result.mergeVariables(rhs);
    return result;
  }
};

/// Sub type system which keeps, within any one loop, the arrays that loop reads
/// disjoint from the arrays it writes.
///
/// This matters because an array that is both read and written within one loop
/// is served by an LSQ rather than a memory controller, and the LSQ's enforced
/// store/load ordering makes such a pair carry a loop-carried recurrence of the
/// LSQ's (comparatively large, and here unmodeled) load latency. That
/// recurrence stacks on top of the scalar spine the 'SpineTypeSystem' grows
/// and would dominate the II -- empirically the main reason a loop overshoots
/// its prescribed II. With reads and writes disjoint inside the loop, the
/// scalar spine is the loop's only loop-carried recurrence, so it alone fixes
/// the II.
///
/// Every array parameter chosen inside a loop is tracked as read or written
/// (see 'getExistingArrayParameterTransferFns' and
/// 'getFreshArrayParameterTransferFns'), and 'discardExistingArrayParameter'
/// then refuses to read an already-written array or to write an already-read
/// one. Because the tracked arrays live in the typing context they are
/// naturally scoped to the current generation path and discarded when the
/// generator backtracks over a subtree -- unlike a member set, which a
/// discarded speculative subtree would pollute (it would both forbid arrays a
/// discarded attempt merely tried and miss uses committed under a different
/// attempt).
///
/// A loop body opens a scope of its own (see
/// 'getStructuredForStatementTransferFns'), so an array may be read in one loop
/// and written in another.
///
/// The type system itself has no notion of *which* loops it should apply to: it
/// is meant to be wrapped in an 'OptionalTypeSystem' and switched on for the
/// parts of the program it should constrain, which is what 'ExactIITypeSystem'
/// does for the bodies of the loops that are innermost (the only ones whose II
/// is measured, and the only ones a memory recurrence would therefore distort).
/// Where it is switched off, memory accesses are neither tracked nor
/// constrained.
class LoopMemoryTypeSystem final
    : public VariableTypeSystem<LoopMemoryTypingContext, LoopMemoryTypeSystem> {
public:
  /// Discards an array chosen as the target of an array assignment if the
  /// current loop already reads it, and an array chosen as a read if the
  /// current loop already writes it.
  static bool
  discardExistingArrayParameter(const ast::ArrayParameter &parameter,
                                const LoopMemoryTypingContext &context) {
    const ArrayUse *use = context.lookupVariable(parameter.getName());
    if (!use)
      return false;

    return context.isWriteTarget ? use->read : use->written;
  }

  /// Tracks the array an array read or an array assignment picked as read
  /// respectively written by the current loop.
  TransferFnArray<ast::ExistingArrayParameter>
  getExistingArrayParameterTransferFns() override {
    return {
        /*output=*/
        OutputTransferFn<ast::ExistingArrayParameter, INPUT_DEPENDENCY>(
            [this](const ast::ExistingArrayParameter &node,
                   LoopMemoryTypingContext context) {
              return trackUse(std::move(context), node.getName());
            }),
    };
  }

  /// Tracks a freshly created array just like an existing one. A fresh array is
  /// by construction neither read nor written yet, but tracking it is what
  /// keeps the rest of the loop from turning it into a read-and-written one.
  TransferFnArray<ast::ArrayParameter>
  getFreshArrayParameterTransferFns() override {
    return {
        /*element type=*/getMergingTransferFn<ast::ArrayParameter>(),
        /*dimension=*/getMergingTransferFn<ast::ArrayParameter>(),
        /*output=*/
        OutputTransferFn<ast::ArrayParameter, INPUT_DEPENDENCY>(
            [this](const ast::ArrayParameter &node,
                   LoopMemoryTypingContext context) {
              return trackUse(std::move(context), node.getName());
            }),
    };
  }

  /// Marks the array subelement of an array assignment as the write target, so
  /// that the access it is about to be tracked with is a write.
  TransferFnArray<ast::ArrayAssignmentStatement>
  getArrayAssignmentStatementTransferFns() override {
    return {
        /*array parameter=*/
        getMergingTransferFn<ast::ArrayAssignmentStatement>(
            [](LoopMemoryTypingContext context) {
              context.isWriteTarget = true;
              return context;
            }),
        // Note that the index and the value merge in the arrays the target
        // write tracked if it has been generated before them, and vice versa:
        // either way an array read and written within one statement is caught.
        /*index=*/getMergingTransferFn<ast::ArrayAssignmentStatement>(),
        /*value=*/getMergingTransferFn<ast::ArrayAssignmentStatement>(),
        /*output=*/
        getMergingOutputTransferFn<ast::ArrayAssignmentStatement>(),
    };
  }

  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override {
    return {
        /*iteration variable=*/copyFromInput<ast::StructuredForStatement>(),
        // The bounds are evaluated by the loop but are not part of its body:
        // they are not subject to the loop's own disjointness, which is why
        // they do not merge in what the body accessed either.
        /*start=*/copyFromInput<ast::StructuredForStatement>(),
        /*end=*/copyFromInput<ast::StructuredForStatement>(),
        /*step=*/copyFromInput<ast::StructuredForStatement>(),
        /*body=*/
        TransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY>(
            [](LoopMemoryTypingContext context) {
              // Open a fresh scope for this loop, so its accesses are kept
              // disjoint only among themselves. A nested loop opens its own
              // (empty) scope in turn. Note that switching the type system on
              // for a body from the outside does the same, as it hands the body
              // a default (and therefore empty) context.
              return clearVariables(std::move(context));
            }),
        /*output=*/
        // The accesses of the body do not escape the loop, which restores the
        // enclosing scope on the way out. The bounds' accesses do escape, as
        // they are evaluated in the enclosing scope.
        getScopedOutputTransferFn<ast::StructuredForStatement,
                                  ast::StructuredForStatement::BODY>(),
    };
  }

private:
  /// Returns 'context' with 'name' tracked as read, or as written if the array
  /// is the target of an array assignment.
  [[nodiscard]] LoopMemoryTypingContext
  trackUse(LoopMemoryTypingContext context, llvm::StringRef name) const {
    ArrayUse use;
    if (context.isWriteTarget)
      use.written = true;
    else
      use.read = true;
    return track(std::move(context), name, use);
  }
};


} // namespace dynamatic::gen::detail

#endif
