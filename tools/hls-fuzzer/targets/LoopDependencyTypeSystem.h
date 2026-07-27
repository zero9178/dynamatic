#ifndef HLS_FUZZER_TARGETS_LOOPDEPENDENCYTYPESYSTEM
#define HLS_FUZZER_TARGETS_LOOPDEPENDENCYTYPESYSTEM

#include "hls-fuzzer/TypeSystem.h"
#include "hls-fuzzer/VariableTypeSystem.h"

namespace dynamatic::gen::detail {

/// How the loop an access sits in has used a variable so far. This is the value
/// the 'LoopDependencyTypeSystem' tracks its variables -- arrays and scalars
/// alike -- with.
struct VariableUse {
  /// True if the variable is read within the loop.
  bool read = false;
  /// True if the variable is written within the loop.
  bool written = false;

  VariableUse merge(const VariableUse &rhs) const {
    return {read || rhs.read, written || rhs.written};
  }

  bool operator==(const VariableUse &rhs) const {
    return read == rhs.read && written == rhs.written;
  }

  void Profile(llvm::FoldingSetNodeID &id) const {
    id.AddBoolean(read);
    id.AddBoolean(written);
  }
};

/// Typing context for the 'LoopDependencyTypeSystem'.
///
/// The variables it tracks are the arrays and scalars the loop currently being
/// generated has read or written so far.
struct LoopDependencyTypingContext : VariableTypingContext<VariableUse> {
  /// True while selecting the variable an assignment writes to, i.e. while the
  /// access about to be tracked is a write rather than a read.
  bool isWriteTarget = false;
  /// True while generating one of the expressions a loop re-evaluates on every
  /// iteration, i.e. its end or its step.
  bool isLoopCondition = false;
  /// Variables read by such an expression of this loop or of any loop it is
  /// nested in. Unlike the variables above they are kept across the scope a
  /// loop body opens (see 'LoopDependencyTypeSystem::enterLoopBody'): the
  /// condition of a loop is re-evaluated on every iteration of everything
  /// nested inside it, so a write to one of them from anywhere in there makes
  /// the trip count depend on it.
  VariableMap<NoValue> conditionVariables;

  LoopDependencyTypingContext
  merge(const LoopDependencyTypingContext &rhs) const {
    // The flags are passed strictly downwards and therefore deliberately kept
    // as is (see 'VariableTypeSystem').
    LoopDependencyTypingContext result = *this;
    result.mergeVariables(rhs);
    result.conditionVariables =
        result.conditionVariables.merge(rhs.conditionVariables);
    return result;
  }
};

/// Sub type system which keeps, within any one loop, what that loop reads
/// disjoint from what it writes -- for its arrays as much as for its scalars.
///
/// Its purpose is to leave the loop with no loop-carried dependency other than
/// the one deliberately put there: the scalar recurrence the 'SpineTypeSystem'
/// grows, whose length is what fixes the II. Any other one stacks on top of it
/// and can only make the II longer than prescribed. The two kinds of variable
/// would carry one for different reasons:
/// * An array that is both read and written within one loop is served by an LSQ
///   rather than a memory controller, and the LSQ's enforced store/load
///   ordering makes such a pair carry a recurrence of the LSQ's (comparatively
///   large, and here unmodeled) load latency. Empirically the main reason a
///   loop overshoots its prescribed II.
/// * A scalar read by one statement and written by a later one is read back at
///   the value the *previous* iteration left in it, so the path from that write
///   to that read is loop-carried, and it is not the recurrence's. A scalar
///   written twice is worse still: the two spines the two assignments grow
///   chain into a single loop-carried path of twice the prescribed length.
///
/// Every variable chosen inside a loop is tracked as read or written (see
/// 'getExistingScalarParameterTransferFns' and the three like it), and the
/// 'discardExisting*Parameter' hooks then refuse the accesses above. Because
/// the tracked variables live in the typing context they are naturally scoped
/// to the current generation path and discarded when the generator backtracks
/// over a subtree -- unlike a member set, which a discarded speculative subtree
/// would pollute (it would both forbid variables a discarded attempt merely
/// tried and miss uses committed under a different attempt).
///
/// A loop body opens a scope of its own (see
/// 'getStructuredForStatementTransferFns'), so a variable may be read in one
/// loop and written in another. The one thing a scope inherits from the
/// enclosing ones is what their end and step expressions read: C re-evaluates
/// those on every iteration, so writing to one of the variables they read --
/// from the loop's own body or from any loop nested in it -- would make the
/// trip count depend on the very recurrence whose length is supposed to be the
/// loop's II, and put the loop's exit on that recurrence's path.
///
/// The type system tracks the accesses of a loop's own condition, but it has to
/// be switched on for it from the outside like everything else; a loop whose
/// enclosing scope is not constrained must have its condition switched on
/// alongside its body, or the body inherits nothing (see 'ExactIITypeSystem').
/// Note that a loop nested in a scope the type system was switched *off* for
/// therefore only inherits its own condition, the conditions of the loops
/// around it having gone with the scope. Such a write does not distort the
/// nested loop's own II -- the condition it escapes belongs to a loop that is
/// not innermost and is evaluated outside of it -- it merely leaves that
/// enclosing loop with a trip count that varies.
///
/// The type system itself has no notion of *which* loops it should apply to: it
/// is meant to be wrapped in an 'OptionalTypeSystem' and switched on for the
/// parts of the program it should constrain, which is what 'ExactIITypeSystem'
/// does for the bodies of the loops that are innermost (the only ones whose II
/// is measured, and the only ones an extra dependency would therefore distort).
/// Where it is switched off, accesses are neither tracked nor constrained.
class LoopDependencyTypeSystem final
    : public VariableTypeSystem<LoopDependencyTypingContext,
                                LoopDependencyTypeSystem> {
public:
  /// Returns the context an expression a loop re-evaluates on every iteration
  /// is generated with, i.e. 'context' marked as being such an expression.
  [[nodiscard]] static LoopDependencyTypingContext
  enterLoopCondition(LoopDependencyTypingContext context) {
    context.isLoopCondition = true;
    return context;
  }

  /// Returns the context the body of a loop starts out with, given the context
  /// 'scope' the loop itself was generated in and the ones its end and step
  /// left behind: a fresh scope, so the body's accesses are kept disjoint only
  /// among themselves, into which the variables the conditions of this loop and
  /// of the loops it is nested in read are carried over.
  [[nodiscard]] static LoopDependencyTypingContext
  enterLoopBody(const LoopDependencyTypingContext &scope,
                const LoopDependencyTypingContext &end,
                const LoopDependencyTypingContext &step) {
    LoopDependencyTypingContext body;
    body.conditionVariables = scope.conditionVariables
                                  .merge(end.conditionVariables)
                                  .merge(step.conditionVariables);
    return body;
  }

  /// Discards an array chosen as the target of an array assignment if the
  /// current loop already reads it or an enclosing loop's condition does, and
  /// an array chosen as a read if the current loop already writes it. Note that
  /// an array written twice is fine: unlike a scalar it carries a dependency
  /// only through the memory interface it is given, which two stores alone do
  /// not turn into an LSQ.
  static bool
  discardExistingArrayParameter(const ast::ArrayParameter &parameter,
                                const LoopDependencyTypingContext &context) {
    if (isWriteToLoopCondition(parameter.getName(), context))
      return true;

    const VariableUse *use = context.lookupVariable(parameter.getName());
    if (!use)
      return false;

    return context.isWriteTarget ? use->read : use->written;
  }

  /// Discards a variable chosen as the target of a scalar assignment if the
  /// current loop already reads *or* writes it, and one chosen as a read if the
  /// current loop already writes it. A write to a variable an enclosing loop's
  /// condition reads is discarded as well, as it would make that loop's trip
  /// count depend on this one.
  ///
  /// A scalar assignment in an innermost loop grows a recurrence that reads its
  /// own target, which this deliberately does not stand in the way of: the two
  /// sides of an assignment are checked against the statements before it and
  /// not against each other (see 'getScalarAssignmentStatementTransferFns'), so
  /// the target is still unwritten when the value reading it is generated.
  static bool
  discardExistingScalarParameter(const ast::ScalarParameter &parameter,
                                 const LoopDependencyTypingContext &context) {
    if (isWriteToLoopCondition(parameter.getName(), context))
      return true;

    const VariableUse *use = context.lookupVariable(parameter.getName());
    if (!use)
      return false;

    return context.isWriteTarget ? (use->read || use->written) : use->written;
  }

  // The four hooks below track the variable an expression or an assignment
  // picked as read respectively written by the current loop. A fresh variable
  // is tracked just like an existing one: it is by construction neither read
  // nor written yet, but tracking it is what keeps the rest of the loop from
  // turning it into a read-and-written one.

  TransferFnArray<ast::ExistingArrayParameter>
  getExistingArrayParameterTransferFns() override {
    return {
        /*output=*/
        OutputTransferFn<ast::ExistingArrayParameter, INPUT_DEPENDENCY>(
            [this](const ast::ExistingArrayParameter &node,
                   LoopDependencyTypingContext context) {
              return trackUse(std::move(context), node.getName());
            }),
    };
  }

  TransferFnArray<ast::ArrayParameter>
  getFreshArrayParameterTransferFns() override {
    return {
        /*element type=*/getMergingTransferFn<ast::ArrayParameter>(),
        /*dimension=*/getMergingTransferFn<ast::ArrayParameter>(),
        /*output=*/
        OutputTransferFn<ast::ArrayParameter, INPUT_DEPENDENCY>(
            [this](const ast::ArrayParameter &node,
                   LoopDependencyTypingContext context) {
              return trackUse(std::move(context), node.getName());
            }),
    };
  }

  TransferFnArray<ast::ExistingScalarParameter>
  getExistingScalarParameterTransferFns() override {
    return {
        /*output=*/
        OutputTransferFn<ast::ExistingScalarParameter, INPUT_DEPENDENCY>(
            [this](const ast::ExistingScalarParameter &node,
                   LoopDependencyTypingContext context) {
              return trackUse(std::move(context), node.getName());
            }),
    };
  }

  TransferFnArray<ast::ScalarParameter>
  getFreshScalarParameterTransferFns() override {
    return {
        /*data type=*/getMergingTransferFn<ast::ScalarParameter>(),
        /*output=*/
        OutputTransferFn<ast::ScalarParameter, INPUT_DEPENDENCY>(
            [this](const ast::ScalarParameter &node,
                   LoopDependencyTypingContext context) {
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
            [](LoopDependencyTypingContext context) {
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

  /// Marks the target of a scalar assignment as the write target and -- unlike
  /// everywhere else -- keeps the two sides of the assignment from seeing each
  /// other: both are generated with the statement's own input context, so each
  /// is checked against the statements *before* it only.
  ///
  /// That is what leaves room for the one loop-carried dependency this type
  /// system exists to leave alone: the recurrence, whose value reads the very
  /// variable the statement writes (see 'ExactIITypeSystem'). Were the value to
  /// merge in what the target tracked, it would be reading an already-written
  /// variable and be discarded. Both accesses do meet in the statement's output
  /// context, so the statements *after* it see a variable that is read and
  /// written and can neither read nor write it again.
  TransferFnArray<ast::ScalarAssignmentStatement>
  getScalarAssignmentStatementTransferFns() override {
    return {
        /*target=*/
        TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
            [](LoopDependencyTypingContext context) {
              context.isWriteTarget = true;
              return context;
            }),
        /*value=*/copyFromInput<ast::ScalarAssignmentStatement>(),
        /*output=*/
        getMergingOutputTransferFn<ast::ScalarAssignmentStatement>(),
    };
  }

  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override {
    return {
        /*iteration variable=*/copyFromInput<ast::StructuredForStatement>(),
        // The bounds are evaluated by the loop but are not part of its body:
        // they are not subject to the loop's own disjointness, which is why
        // they do not merge in what the body accessed either. The start is
        // evaluated once, before the loop; the end and the step are
        // re-evaluated on every iteration and their reads marked as such.
        /*start=*/copyFromInput<ast::StructuredForStatement>(),
        /*end=*/
        TransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY>(
            &enterLoopCondition),
        /*step=*/
        TransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY>(
            &enterLoopCondition),
        /*body=*/
        // Note that the end and the step are dependencies rather than merely
        // subelements that happen to have been generated: the body must not be
        // generated before what it inherits from them is known.
        TransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY,
                   ast::StructuredForStatement::END,
                   ast::StructuredForStatement::STEP>(
            [](const LoopDependencyTypingContext &context,
               const LoopDependencyTypingContext &end, const ast::Expression &,
               const LoopDependencyTypingContext &step,
               const ast::Expression &) {
              return enterLoopBody(context, end, step);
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
  /// Returns whether 'name' is about to be written to although the condition of
  /// an enclosing loop reads it.
  static bool
  isWriteToLoopCondition(llvm::StringRef name,
                         const LoopDependencyTypingContext &context) {
    return context.isWriteTarget && context.conditionVariables.contains(name);
  }

  /// Returns 'context' with 'name' tracked as read, or as written if the
  /// variable is the target of an assignment, and additionally as read by a
  /// loop condition if that is what is being generated.
  [[nodiscard]] LoopDependencyTypingContext
  trackUse(LoopDependencyTypingContext context, llvm::StringRef name) const {
    VariableUse use;
    if (context.isWriteTarget)
      use.written = true;
    else
      use.read = true;

    if (use.read && context.isLoopCondition)
      context.conditionVariables = context.conditionVariables.insert(
          *conditionVariableFactory, name, NoValue());

    return track(std::move(context), name, use);
  }

  /// Factory backing every 'LoopDependencyTypingContext::conditionVariables'
  /// map. Held behind a 'unique_ptr' as the type system itself must stay
  /// movable for conjunction, and as the maps in the contexts point to it.
  std::unique_ptr<VariableMap<NoValue>::Factory> conditionVariableFactory =
      std::make_unique<VariableMap<NoValue>::Factory>();
};

} // namespace dynamatic::gen::detail

#endif
