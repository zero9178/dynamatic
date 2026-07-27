#ifndef HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM
#define HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM

#include "LoopMemoryTypeSystem.h"
#include "SpineLatencyModel.h"
#include "SpineTypeSystem.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/OptionalTypeSystem.h"
#include "hls-fuzzer/Randomly.h"
#include "hls-fuzzer/TypeSystem.h"
#include "hls-fuzzer/VariableTypeSystem.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace dynamatic::gen {

/// Implementation details of 'ExactIITypeSystem' that are not part of its
/// public interface.
namespace detail {

/// Typing context for the 'RecurrenceTypeSystem'. The state of the spine a
/// recurrence is built out of is inherited from 'SpineTypingContext'.
struct RecurrenceTypingContext : SpineTypingContext {
  /// True while generating any AST node within the body of a loop (of any
  /// nesting depth).
  bool inLoop = false;
  /// True while generating an AST node inside a loop body that is *innermost so
  /// far*: entering a loop body sets it, and it is cleared for every statement
  /// generated after the first nested loop in that body (see
  /// 'getStructuredForStatementTransferFns' and 'getStatementListTransferFns').
  /// Recurrences are grown only while it holds, so a loop carries recurrences
  /// up until it first nests another loop and is plain straight-line code
  /// after.
  bool inInnermostLoop = false;
  /// True while generating the target (i.e., the left-hand side) of a scalar
  /// assignment for which a recurrence is grown (i.e. one in a loop that is
  /// still innermost so far).
  bool isLoopAssignmentTarget = false;
  /// True while generating a statement of a loop body in which some assignment
  /// has already grown a recurrence. It is cleared when a loop body is entered
  /// and threaded along the body's statements, so it holds for every statement
  /// but those preceding the body's first recurrence (see
  /// 'discardStructuredForStatement').
  bool bodyHasSpine = false;
  /// Name of the variable written by the innermost-loop scalar assignment whose
  /// right-hand side is currently being generated. Empty if no such right-hand
  /// side is being generated; non-empty is what marks "inside a recurrence".
  std::string recurrenceVariable;
  /// Variables written by the innermost-loop recurrences generated so far that
  /// are in scope here, read back by
  /// 'getExistingScalarParameterProbabilityTable' to keep them alive.
  ///
  /// They are threaded through the context rather than collected in a member
  /// set so that they are naturally scoped to the current generation path and
  /// discarded when the generator backtracks over a subtree; a member set would
  /// keep the variables of a discarded attempt forever and bias later draws
  /// towards variables the program does not end up containing. It is also what
  /// makes the dependency explicit: a recurrence can only be kept alive by
  /// something generated *after* it, which is why the return statement depends
  /// on the function's statements (see 'getFunctionTransferFns').
  VariableMap<NoValue> recurrenceVariables;
};

/// Sub type system turning the scalar assignments of an innermost loop into the
/// loop-carried recurrences that give it its initiation interval. See
/// 'ExactIITypeSystem' for what a recurrence is and why it fixes the II.
///
/// What this type system decides is *where* recurrences go and what they close
/// through; growing the chain of operators that gives one its latency is the
/// 'SpineTypeSystem' it derives from. A recurrence is a spine whose leaf is
/// pinned to the assignment's own target, which is what 'discardSpineEndingIn'
/// and 'discardSpineEndingInConstant' -- the hooks the spine leaves open -- are
/// implemented for here.
///
/// The type system barely shapes loop or statement structure: loops nest freely
/// and any statement may appear anywhere, exactly as the unconstrained
/// generator would produce, with the single exception that a loop body must
/// *start* with a scalar assignment (see 'discardArrayAssignmentStatement'), so
/// that every innermost loop carries at least one recurrence rather than being
/// a loop whose II is measured but which nothing in it bounds. Which
/// assignments become recurrences is decided dynamically. A loop body is
/// treated as innermost -- so its scalar assignments become recurrences -- as
/// long as no nested loop appears; a body's first nested loop makes it
/// non-innermost and its other statements plain, unbiased straight-line code
/// (the nested loop, innermost from its own start, carries the recurrences that
/// matter). A loop with no nested loop at all therefore carries recurrences
/// throughout, which is the only case the II statistic measures.
///
/// The generator emits a statement list top-down (its head first; see
/// 'getStatementListTransferFns'), so this bit ('inInnermostLoop') is threaded
/// from the head towards the tail: in a body that does nest a loop, it is thus
/// the statements *preceding* the first nested loop that keep their recurrences
/// rather than those following it. That asymmetry is immaterial -- such a loop
/// is not innermost and is never measured -- and generating top-down is what
/// lets the statement budget terminate the recursion.
///
/// Within a recurrence the freely generated parts hanging off the spine read no
/// scalar variable at all (array reads and constants only), which keeps each
/// variable used at most once in a loop and keeps the recurrences from
/// entangling.
///
/// Note that the following keep the II well-defined and observable:
/// * 'x' may be read by the spine's leaf only. Every innermost-loop assignment
///   writes to a *freshly created* variable, so no variable is written twice in
///   the same loop and 'x' is the newest variable when its right-hand side is
///   generated, ruling out any second recurrence through it.
/// * Innermost-loop variables would be dead after the loop (a kernel only
///   observes its return value) and their loops optimized away, so the
///   generator strongly biases the return value and the top-level statements
///   towards reading them (see 'getExistingScalarParameterProbabilityTable').
///   This is a bias, not a guarantee.
class RecurrenceTypeSystem final
    : public SpineTypeSystem<RecurrenceTypingContext, RecurrenceTypeSystem> {
public:
  /// Constructs a type system that makes every scalar assignment in an
  /// innermost loop carry a recurrence of about 'targetII' cycles, using the
  /// timing models in 'latencies'. See 'SpineTypeSystem' for 'targetPeriodNs'
  /// and 'maxOffSpineDepth'.
  RecurrenceTypeSystem(Randomly &random, const SpineLatencyModel &latencies,
                       double targetPeriodNs, std::size_t targetII,
                       std::size_t maxOffSpineDepth)
      : SpineTypeSystem(random, latencies, targetPeriodNs, maxOffSpineDepth),
        targetII(targetII) {}

  /// Rejects, as the target of an innermost-loop assignment, a type no
  /// recurrence can be grown out of, so that a recurrence always gets off the
  /// ground. Everything else is the spine's own type pinning.
  bool discardScalarType(const ast::ScalarType &scalarType,
                         const RecurrenceTypingContext &context) const {
    const auto *primitive = llvm::dyn_cast<ast::PrimitiveType>(scalarType);
    if (primitive && context.isLoopAssignmentTarget)
      return !canGrowSpine(*primitive, targetII);

    return Spine::discardScalarType(scalarType, context);
  }

  /// Forces a scalar return: a 'void' kernel observes nothing, so all its
  /// recurrences (and their loops) would be optimized away.
  bool discardReturnType(const ast::ReturnType &returnType,
                         const RecurrenceTypingContext &context) const {
    return llvm::TypeSwitch<ast::ReturnType, bool>(returnType)
        .Case([](const ast::VoidType *) { return true; })
        .Case([&](const ast::ScalarType *scalar) {
          return discardScalarType(*scalar, context);
        });
  }

  /// A recurrence's spine must close through the recurrence variable, so
  /// reading any other variable may not end it.
  static bool discardSpineEndingIn(const ast::ScalarParameter &parameter,
                                   const RecurrenceTypingContext &context) {
    return parameter.getName() != context.recurrenceVariable;
  }

  /// A recurrence's spine must close through the recurrence variable, so it may
  /// not end in a constant at all.
  static bool discardSpineEndingInConstant(const RecurrenceTypingContext &) {
    return true;
  }

  /// Reports the delay of the multiplexer a recurrence closes through at its
  /// loop's header, where it is selected between the value the loop was entered
  /// with and the one the previous iteration produced. Every recurrence closes
  /// through this multiplexer, so its delay is on the spine's path just like
  /// that of the operators the spine chooses itself.
  static double getInitialSpineDelayNs(const SpineLatencyModel &latencies,
                                       ast::PrimitiveType type) {
    return latencies.getLoopMuxTiming(type).dataDelayNs;
  }

  /// Discards a nested loop as long as the loop body it would appear in has not
  /// grown a recurrence yet, which is what makes every loop body start with one
  /// (see 'discardArrayAssignmentStatement').
  static bool
  discardStructuredForStatement(const RecurrenceTypingContext &context) {
    return needsSpineFirst(context);
  }

  /// Discards an array assignment as long as the loop body it would appear in
  /// has not grown a recurrence yet. Together with
  /// 'discardStructuredForStatement' this leaves a scalar assignment as the
  /// only statement a loop body can start with, and a scalar assignment in a
  /// body that is still innermost always grows a recurrence (see
  /// 'getScalarAssignmentStatementTransferFns'). Every innermost loop therefore
  /// carries at least one recurrence, rather than being a loop whose II is
  /// measured but which nothing in it ever bounds.
  ///
  /// Only the *first* statement is constrained: once the body has its
  /// recurrence, loops nest and statements appear as freely as before.
  static bool
  discardArrayAssignmentStatement(const RecurrenceTypingContext &context) {
    return needsSpineFirst(context);
  }

  // Note the absence of 'discardScalarAssignmentStatement': a scalar assignment
  // may appear anywhere, and the only memory constraint is on *which array* a
  // read or write may pick (see 'SpineTypeSystem'), not on whether a statement
  // may appear.

  /// Discards, off the spine but inside a recurrence, every scalar variable
  /// read: the recurrence variable would form a second path back to itself, and
  /// any other variable a second use in the loop; array reads take their place.
  /// The spine's own leaf is the spine type system's business.
  bool
  discardExistingScalarParameter(const ast::ScalarParameter &parameter,
                                 const RecurrenceTypingContext &context) {
    // Every innermost-loop assignment writes to a freshly created variable, so
    // no variable is written twice in one loop and the recurrence variable is
    // the newest one when its right-hand side is generated.
    if (context.isLoopAssignmentTarget)
      return true;

    if (Spine::discardExistingScalarParameter(parameter, context))
      return true;

    return !context.remainingLatency && !context.recurrenceVariable.empty();
  }

  /// Discards fresh variables anywhere within a recurrence: the spine's leaf
  /// must read the (necessarily already existing) recurrence variable, and the
  /// freely generated parts read no scalar variable at all.
  static bool
  discardFreshScalarParameter(const RecurrenceTypingContext &context) {
    return !context.recurrenceVariable.empty();
  }

  /// Makes the return statement see the recurrence variables the function's
  /// statements created, which is what lets it read one and thereby keep its
  /// loop alive. Note that this is also what orders the two: a return value can
  /// only keep a recurrence alive if the recurrence is generated first.
  TransferFnArray<ast::Function> getFunctionTransferFns() override;

  /// Threads the "innermost" bit ('inInnermostLoop'), and the recurrence
  /// variables created so far, along the statements of a list. As the list is
  /// generated head-first, the statements after the head inherit both from the
  /// head's output, so a loop among them (which clears the bit, see
  /// 'getStructuredForStatementTransferFns') makes every statement generated
  /// after it -- i.e. every later one -- unbiased straight-line code, and the
  /// recurrences it carries are visible to every one of them.
  TransferFnArray<ast::StatementList> getStatementListTransferFns() override;

  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override;

  /// Starts a spine for the right-hand side of every innermost-loop assignment,
  /// pinned to the assignment's own target, which is what makes it a
  /// recurrence.
  TransferFnArray<ast::ScalarAssignmentStatement>
  getScalarAssignmentStatementTransferFns() override;

  ProbabilityTable<ExpressionKey>
  getExpressionProbabilityTable(const RecurrenceTypingContext &context) const;

  static ProbabilityTable<ExistingScalarParameterKey>
  getExistingScalarParameterProbabilityTable(
      const RecurrenceTypingContext &context);

private:
  /// Shorthand for the spine type system's own implementations, which several
  /// of the overrides above defer to.
  using Spine = SpineTypeSystem<RecurrenceTypingContext, RecurrenceTypeSystem>;

  /// Weight, relative to the default, given to array reads off a spine but
  /// inside a recurrence, where it makes them the encouraged leaf of the freely
  /// generated parts (which read no scalar variable at all).
  ///
  /// Deliberately not applied on a spine: it used to be, back when a spine load
  /// usually had no array it could legally use and the weight was really
  /// compensating for how often it was discarded. Now that a spine can create
  /// the array it loads from, the same weight would make almost every step of
  /// an integer recurrence a load and leave it with no multiplications at all
  /// -- which are the very operators the '--sharing' pass this target exists
  /// for would share. The spine's own continuation weights are what it needs.
  constexpr static std::size_t ARRAY_READ_WEIGHT = 16;

  /// Weight, relative to the default, given to reading a recurrence variable
  /// outside of any loop. This is what biases the return value and top-level
  /// statements towards keeping innermost-loop recurrences (and hence their
  /// loops) alive.
  constexpr static std::size_t USE_AFTER_LOOP_WEIGHT = 32;

  /// Returns whether the statement 'context' belongs to must be the recurrence
  /// its loop body still lacks, i.e. whether it sits in a body that is
  /// innermost so far and has not grown one yet.
  static bool needsSpineFirst(const RecurrenceTypingContext &context) {
    return context.inInnermostLoop && !context.bodyHasSpine;
  }

  /// Returns 'context' with 'name' tracked as a recurrence variable that is in
  /// scope from here on (see 'RecurrenceTypingContext::recurrenceVariables').
  [[nodiscard]] RecurrenceTypingContext
  trackRecurrenceVariable(RecurrenceTypingContext context,
                          llvm::StringRef name) const {
    context.recurrenceVariables =
        context.recurrenceVariables.insert(*recurrenceVariableFactory, name,
                                           NoValue());
    return context;
  }

  /// Initiation interval every recurrence is grown for, i.e. the latency of the
  /// spine each of them is built out of.
  std::size_t targetII;

  /// Factory backing every 'RecurrenceTypingContext::recurrenceVariables' map.
  /// Held behind a 'unique_ptr' as the type system itself must stay movable for
  /// conjunction, and as the maps in the contexts point to it.
  std::unique_ptr<VariableMap<NoValue>::Factory> recurrenceVariableFactory =
      std::make_unique<VariableMap<NoValue>::Factory>();
};

} // namespace detail

/// Type system whose goal is to give the innermost loops of a generated program
/// a known initiation interval, so that the '--resource-sharing' pass (which
/// must not change any loop's II) can be checked against it.
///
/// A loop's II is lower-bounded by its longest loop-carried dependency: an
/// iteration that reads a variable written by a previous iteration cannot start
/// before that value has been produced. This type system therefore turns
/// scalar assignments in innermost loops into a recurrence
///
///   x = <operators of total latency ~= II>(x)
///
/// by growing a *spine*: a path of expressions from the right-hand side's root
/// down to a single leaf reading 'x' again. An operator on it costs either its
/// own latency or, if it is combinational, the cycle buffer placement charges
/// once the delay accumulated along the spine no longer meets the clock period
/// (see 'SpineTypeSystem', which grows spines, and 'RecurrenceTypeSystem',
/// which decides where they go and pins their leaves to 'x').
///
/// It combines two independent sub type systems:
/// * The 'RecurrenceTypeSystem', which grows those recurrences.
/// * An optionally enabled 'LoopMemoryTypeSystem', which keeps the arrays a
///   loop reads disjoint from the ones it writes, so that no LSQ adds a second
///   (and larger) loop-carried recurrence on top of the spine.
///
/// Only the loops that are innermost carry a recurrence and only their II is
/// ever measured, so only they need that disjointness; everywhere else it would
/// merely cost the generated programs some diversity. Which loops those are is
/// decided dynamically (see 'RecurrenceTypeSystem'), which is why the memory
/// type system is switched on and off as generation proceeds rather than
/// applied throughout: 'getStructuredForStatementTransferFns' switches it on
/// for every loop body -- a body is innermost until proven otherwise -- and
/// 'getStatementListTransferFns' switches it off again for everything following
/// a nested loop, exactly where the enclosing loop stops being innermost.
///
/// Note that all of this only bounds the II from below, and that the II of a
/// loop containing another loop is dominated by the inner loop's execution
/// rather than by any of its own recurrences. The prescribed II is therefore
/// only expected to be met by innermost loops.
class ExactIITypeSystem final
    : public ConjunctionTypeSystemBase<
          ExactIITypeSystem, detail::RecurrenceTypeSystem,
          OptionalTypeSystem<detail::LoopMemoryTypeSystem>> {
public:
  /// Constructs a type system that makes every scalar assignment in an
  /// innermost loop carry a recurrence of about 'targetII' cycles, using the
  /// timing models in 'latencies'. See 'SpineTypeSystem' for 'targetPeriodNs'
  /// and 'maxOffSpineDepth'.
  ExactIITypeSystem(Randomly &random, const SpineLatencyModel &latencies,
                    double targetPeriodNs, std::size_t targetII,
                    std::size_t maxOffSpineDepth)
      : ConjunctionTypeSystemBase(
            detail::RecurrenceTypeSystem(random, latencies, targetPeriodNs,
                                         targetII, maxOffSpineDepth),
            detail::LoopMemoryTypeSystem()) {}

  /// Switches the memory type system on for the body of every loop, which is
  /// also what opens the fresh per-loop scope its disjointness is enforced
  /// within.
  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override;

  /// Switches the memory type system off for the statements following a nested
  /// loop, which is where the enclosing loop stops being innermost.
  TransferFnArray<ast::StatementList> getStatementListTransferFns() override;
};

} // namespace dynamatic::gen

#endif
