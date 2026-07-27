#ifndef HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM
#define HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM

#include "ExpressionLatencyTypeSystem.h"
#include "LoopDependencyTypeSystem.h"
#include "SpineLatencyModel.h"
#include "SpineTypeSystem.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/OptionalTypeSystem.h"
#include "hls-fuzzer/Randomly.h"
#include "hls-fuzzer/TypeSystem.h"
#include "hls-fuzzer/VariableTypeSystem.h"

#include <cstddef>
#include <memory>

namespace dynamatic::gen {

/// Implementation details of 'ExactIITypeSystem' that are not part of its
/// public interface.
namespace detail {

/// Typing context for the 'LoopStructureTypeSystem'.
struct LoopStructureTypingContext {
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
  bool bodyHasRecurrence = false;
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

/// Sub type system deciding *where* an innermost loop's recurrences go, and
/// keeping them observable once they are there. See 'ExactIITypeSystem' for
/// what a recurrence is and why it fixes the II.
///
/// It knows nothing about how a recurrence is built -- that is the
/// 'SpineTypeSystem' it is conjoined with, and the two are wired together by
/// 'ExactIITypeSystem'. What it contributes is the loop structure that decision
/// rests on, plus the two things that keep a recurrence from being optimized
/// away again.
///
/// It barely shapes loop or statement structure: loops nest freely and any
/// statement may appear anywhere, exactly as the unconstrained generator would
/// produce, with the single exception that a loop body must *start* with a
/// scalar assignment (see 'discardArrayAssignmentStatement'), so that every
/// innermost loop carries at least one recurrence rather than being a loop
/// whose II is measured but which nothing in it bounds. Which assignments
/// become recurrences is decided dynamically. A loop body is treated as
/// innermost -- so its scalar assignments become recurrences -- as long as no
/// nested loop appears; a body's first nested loop makes it non-innermost and
/// its other statements plain, unbiased straight-line code (the nested loop,
/// innermost from its own start, carries the recurrences that matter). A loop
/// with no nested loop at all therefore carries recurrences throughout, which
/// is the only case the II statistic measures.
///
/// The generator emits a statement list top-down (its head first; see
/// 'getStatementListTransferFns'), so this bit ('inInnermostLoop') is threaded
/// from the head towards the tail: in a body that does nest a loop, it is thus
/// the statements *preceding* the first nested loop that keep their recurrences
/// rather than those following it. That asymmetry is immaterial -- such a loop
/// is not innermost and is never measured -- and generating top-down is what
/// lets the statement budget terminate the recursion.
///
/// Note that what keeps the II *observable* is a bias rather than a guarantee:
/// a recurrence variable would be dead after its loop (a kernel only observes
/// its return value) and the loop therefore optimized away, so the generator
/// strongly prefers reading one wherever it may (see
/// 'getExistingScalarParameterProbabilityTable').
class LoopStructureTypeSystem final
    : public TypeSystem<LoopStructureTypingContext, LoopStructureTypeSystem> {
public:
  /// Forces a scalar return: a 'void' kernel observes nothing, so all its
  /// recurrences (and their loops) would be optimized away.
  static bool discardReturnType(const ast::ReturnType &returnType,
                                const LoopStructureTypingContext &) {
    return llvm::isa<ast::VoidType>(returnType);
  }

  /// Discards a nested loop as long as the loop body it would appear in has not
  /// grown a recurrence yet, which is what makes every loop body start with one
  /// (see 'discardArrayAssignmentStatement').
  static bool
  discardStructuredForStatement(const LoopStructureTypingContext &context) {
    return needsRecurrenceFirst(context);
  }

  /// Discards an array assignment as long as the loop body it would appear in
  /// has not grown a recurrence yet. Together with
  /// 'discardStructuredForStatement' this leaves a scalar assignment as the
  /// only statement a loop body can start with, and a scalar assignment in a
  /// body that is still innermost always grows a recurrence (see
  /// 'ExactIITypeSystem::getScalarAssignmentStatementTransferFns'). Every
  /// innermost loop therefore carries at least one recurrence, rather than
  /// being a loop whose II is measured but which nothing in it ever bounds.
  ///
  /// Only the *first* statement is constrained: once the body has its
  /// recurrence, loops nest and statements appear as freely as before.
  static bool
  discardArrayAssignmentStatement(const LoopStructureTypingContext &context) {
    return needsRecurrenceFirst(context);
  }

  // Note the absence of 'discardScalarAssignmentStatement': a scalar assignment
  // may appear anywhere.

  // Note the absence of 'discardExistingScalarParameter': which variable a
  // recurrence may write to is the 'LoopDependencyTypeSystem's business, this
  // one only says which assignments are recurrences at all.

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

  /// Marks an innermost-loop assignment's target as such and records the
  /// variable it wrote as a recurrence variable.
  TransferFnArray<ast::ScalarAssignmentStatement>
  getScalarAssignmentStatementTransferFns() override;

  static ProbabilityTable<ExistingScalarParameterKey>
  getExistingScalarParameterProbabilityTable(
      const LoopStructureTypingContext &context);

private:
  /// Weight, relative to the default, given to reading a recurrence variable
  /// outside of any loop. This is what biases the return value and top-level
  /// statements towards keeping innermost-loop recurrences (and hence their
  /// loops) alive.
  constexpr static std::size_t USE_AFTER_LOOP_WEIGHT = 32;

  /// Returns whether the statement 'context' belongs to must be the recurrence
  /// its loop body still lacks, i.e. whether it sits in a body that is
  /// innermost so far and has not grown one yet.
  static bool needsRecurrenceFirst(const LoopStructureTypingContext &context) {
    return context.inInnermostLoop && !context.bodyHasRecurrence;
  }

  /// Returns 'context' with 'name' tracked as a recurrence variable that is in
  /// scope from here on (see
  /// 'LoopStructureTypingContext::recurrenceVariables').
  [[nodiscard]] LoopStructureTypingContext
  trackRecurrenceVariable(LoopStructureTypingContext context,
                          llvm::StringRef name) const {
    context.recurrenceVariables = context.recurrenceVariables.insert(
        *recurrenceVariableFactory, name, NoValue());
    return context;
  }

  /// Factory backing every 'LoopStructureTypingContext::recurrenceVariables'
  /// map. Held behind a 'unique_ptr' as the type system itself must stay
  /// movable for conjunction, and as the maps in the contexts point to it.
  std::unique_ptr<VariableMap<NoValue>::Factory> recurrenceVariableFactory =
      std::make_unique<VariableMap<NoValue>::Factory>();
};

/// The dependency type system as it is conjoined into 'ExactIITypeSystem', i.e.
/// wrapped so it can be switched on and off.
using LoopDependency = OptionalTypeSystem<LoopDependencyTypeSystem>;

/// Returns the transfer functions of a loop, taken from the dependency type
/// system, with the ones of the subelements that are subject to the loop's
/// disjointness -- its condition and its body -- wrapped so that they switch
/// the type system on where it is still off. Where it is already on, the type
/// system's own transfer function runs and does the same to the scope it
/// inherits from the enclosing loop.
///
/// Defined out of line as it depends on none of the type systems
/// 'ExactIITypeSystem' is instantiated with.
TransferFnArray<ast::StructuredForStatement>
enableLoopDependencyForLoop(TransferFnArray<ast::StructuredForStatement>);

/// Returns the transfer functions with which a statement list switches the
/// dependency type system *off* for everything following a nested loop, which
/// is where the enclosing loop stops being innermost. Like the above, this
/// depends on no other conjoined type system.
TransferFnArray<ast::StatementList>
getLoopDependencyStatementListTransferFns();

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
/// by building a right-hand side of a prescribed latency: a path of expressions
/// from its root down to a single leaf reading 'x' again. An operator on that
/// path costs either its own latency or, if it is combinational, the cycle
/// buffer placement charges once the delay accumulated along the path no longer
/// meets the clock period.
///
/// It conjoins three sub type systems, none of which knows about the others:
/// * A latency type system, which builds an expression of a wanted latency and
///   pins its leaf to a variable it is told to end in. Which one it is, is what
///   'LatencySystem' selects: 'ExpressionLatencyTypeSystem' plans the operators
///   the expression is to contain before generating it, 'SpineTypeSystem' grows
///   them greedily. Both offer the two operations used below --
///   'canRealizeLatency' and 'startLatencyPath' -- and nothing else here
///   distinguishes them.
/// * The 'LoopStructureTypeSystem', which tracks the loop nesting the decision
///   rests on and keeps the recurrences observable afterwards.
/// * An optionally enabled 'LoopDependencyTypeSystem', which keeps what a loop
///   reads disjoint from what it writes, so that nothing but the recurrence
///   carries a loop-carried dependency.
///
/// Wiring the first two together is this class' own job, and it is what a
/// recurrence *is*: at every scalar assignment in a loop that is still
/// innermost, an expression of the target II is started for the right-hand side
/// and pinned to the assignment's own target (see
/// 'getScalarAssignmentStatementTransferFns'). That crossing has to live here
/// because a sub type system's transfer functions only ever see their own
/// context, so neither of the two could reach the other's (see
/// 'ConjunctionTypeSystemBase::mapSubElementContexts').
///
/// The recurrence is also the *only* dependency its loop may carry, which is
/// what the third one is for: a loop that reads a scalar it writes elsewhere,
/// or an array it also stores to, carries a second one whose length is none of
/// the latency type system's business and which can only push the II past what
/// was asked for. It is also what decides which variable a recurrence may write
/// to; this class only decides which assignments grow one.
///
/// Only the loops that are innermost carry a recurrence and only their II is
/// ever measured, so only they need that disjointness; everywhere else it would
/// merely cost the generated programs some diversity. Which loops those are is
/// decided dynamically, which is why the dependency type system is switched on
/// and off as generation proceeds rather than applied throughout:
/// 'getStructuredForStatementTransferFns' switches it on for every loop body --
/// a body is innermost until proven otherwise -- along with the condition that
/// body inherits from, and 'getStatementListTransferFns' switches it off again
/// for everything following a nested loop, exactly where the enclosing loop
/// stops being innermost.
///
/// Note that all of this only bounds the II from below, and that the II of a
/// loop containing another loop is dominated by the inner loop's execution
/// rather than by any of its own recurrences. The prescribed II is therefore
/// only expected to be met by innermost loops.
template <class LatencySystem>
class ExactIITypeSystem final
    : public ConjunctionTypeSystemBase<
          ExactIITypeSystem<LatencySystem>, LatencySystem,
          detail::LoopStructureTypeSystem, detail::LoopDependency> {
  using Base =
      ConjunctionTypeSystemBase<ExactIITypeSystem<LatencySystem>, LatencySystem,
                                detail::LoopStructureTypeSystem,
                                detail::LoopDependency>;

  /// Typing context of the latency type system, i.e. the sub-context this class
  /// starts a recurrence's expression in.
  using LatencyContext = typename LatencySystem::Context;

public:
  using Context = typename Base::Context;

  /// Constructs a type system that makes every scalar assignment in an
  /// innermost loop carry a recurrence of about 'targetII' cycles, built by
  /// 'latencySystem' out of the operators the timing models in 'latencies'
  /// describe.
  ///
  /// Note that 'latencySystem' is handed over already constructed rather than
  /// built here: what one needs to know (the clock period, the depth its
  /// expressions may grow to) is not what the other does, and a recurrence is
  /// none the wiser either way.
  ExactIITypeSystem(LatencySystem latencySystem,
                    const SpineLatencyModel &latencies, std::size_t targetII)
      : Base(std::move(latencySystem), detail::LoopStructureTypeSystem(),
             detail::LoopDependencyTypeSystem()),
        latencies(latencies), targetII(targetII) {}

  /// Additionally rejects, as the type of a freshly created target of an
  /// innermost-loop assignment, one no expression of the target II can be built
  /// out of, so that a recurrence always gets off the ground. This crosses the
  /// two sub type systems -- whether the type is such a target's is the loop
  /// structure's business, whether the latency fits is the latency system's --
  /// which a 'discard' may do because it is handed every sub-context at once.
  bool discardScalarType(const ast::ScalarType &scalarType,
                         const Context &context) {
    if (Base::discardScalarType(scalarType, context))
      return true;

    if (!std::get<detail::LoopStructureTypingContext>(context)
             .isLoopAssignmentTarget)
      return false;

    return !canCarryRecurrence(scalarType);
  }

  /// Rejects an already existing variable as the target of an innermost-loop
  /// assignment for the same reason, its type being fixed rather than drawn
  /// (which is what 'discardScalarType' above sees).
  bool discardExistingScalarParameter(const ast::ScalarParameter &parameter,
                                      const Context &context) {
    if (Base::discardExistingScalarParameter(parameter, context))
      return true;

    if (!std::get<detail::LoopStructureTypingContext>(context)
             .isLoopAssignmentTarget)
      return false;

    return !canCarryRecurrence(parameter.getDataType());
  }

  /// Starts an expression of the target II for the right-hand side of every
  /// scalar assignment in a loop that is still innermost, pinned to the
  /// assignment's own target. This is the one place the two sub type systems
  /// have to cross.
  TransferFnArray<ast::ScalarAssignmentStatement>
  getScalarAssignmentStatementTransferFns() override {
    constexpr std::size_t TARGET = ast::ScalarAssignmentStatement::TARGET;
    constexpr std::size_t VALUE = ast::ScalarAssignmentStatement::VALUE;

    TransferFnArray<ast::ScalarAssignmentStatement> transferFns =
        Base::getScalarAssignmentStatementTransferFns();

    // Both sub type systems have already had their say about the value: the
    // loop structure has decided whether the assignment sits in a loop that is
    // still innermost, and the latency system has produced its own (still
    // empty) state. All that is left is to hand the one to the other, which
    // neither of them could do on its own as a transfer function only ever sees
    // its own context.
    //
    // The expression is pinned to the target, so the target has to be generated
    // before the value; no sub type system depends on it, so the dependency is
    // declared here.
    std::get<VALUE>(transferFns) =
        std::move(std::get<VALUE>(transferFns))
            .template wrap<Context, TARGET>(
                [this](auto &&wrapped, const Context &,
                       const ast::ScalarParameter &target) {
                  Context context = wrapped();
                  // Top-level assignments (not in an innermost loop) are freely
                  // generated straight-line code.
                  if (!std::get<detail::LoopStructureTypingContext>(context)
                           .inInnermostLoop)
                    return context;

                  auto type =
                      llvm::cast<ast::PrimitiveType>(target.getDataType());
                  // Pinning the expression to the assignment's own target is
                  // what closes the loop-carried dependency, and therefore what
                  // makes this a recurrence rather than merely a long
                  // expression.
                  LatencyContext &latency = std::get<LatencyContext>(context);
                  latency =
                      this->template getTypeSystem<LatencySystem>()
                          .startLatencyPath(std::move(latency), type, targetII,
                                            /*terminal=*/target.getName(),
                                            /*initialDelayNs=*/
                                            getLoopMuxDelayNs(type));
                  return context;
                });

    return transferFns;
  }

  /// Switches the dependency type system on for the body of every loop, which
  /// is also what opens the fresh per-loop scope its disjointness is enforced
  /// within.
  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override {
    return this->template combineGetTransferFns<ast::StructuredForStatement>(
        [&](auto &&typeSystem) {
          if constexpr (std::is_same_v<std::decay_t<decltype(typeSystem)>,
                                       detail::LoopDependency>) {
            // Every loop body is innermost until it nests a loop of its own, so
            // the dependency type system is switched on for all of them (and
            // off again by 'getStatementListTransferFns' as soon as a nested
            // loop appears). The context a body starts out with is empty but
            // for what the loop's condition reads, which is what makes it a
            // fresh scope: a variable read in the enclosing loop may be written
            // in this one.
            return detail::enableLoopDependencyForLoop(
                typeSystem.getStructuredForStatementTransferFns());
          } else {
            return typeSystem.getStructuredForStatementTransferFns();
          }
        });
  }

  /// Switches the dependency type system off for the statements following a
  /// nested loop, which is where the enclosing loop stops being innermost.
  TransferFnArray<ast::StatementList> getStatementListTransferFns() override {
    return this->template combineGetTransferFns<ast::StatementList>(
        [&](auto &&typeSystem) {
          if constexpr (std::is_same_v<std::decay_t<decltype(typeSystem)>,
                                       detail::LoopDependency>) {
            return detail::getLoopDependencyStatementListTransferFns();
          } else {
            return typeSystem.getStatementListTransferFns();
          }
        });
  }

private:
  // Note that the sub-contexts are reached by *type* rather than by position
  // ('std::get<LatencyContext>(context)'), so that conjoining one more sub type
  // system, or reordering them, cannot silently reinterpret one as another.

  /// Returns the combinational delay, in nanoseconds, a recurrence of 'type'
  /// closes through: that of the multiplexer at its loop's header, where the
  /// value the loop was entered with is selected against the one the previous
  /// iteration produced. Every recurrence passes through it, so it is on the
  /// expression's path just like the delay of the operators the expression is
  /// built out of.
  double getLoopMuxDelayNs(ast::PrimitiveType type) const {
    return latencies.getLoopMuxTiming(type).dataDelayNs;
  }

  /// Returns whether an assignment to a target of 'type' can get a recurrence
  /// off the ground at all, i.e. whether the latency system can build anything
  /// of the target II out of that type's operators.
  bool canCarryRecurrence(const ast::ScalarType &type) const {
    const auto *primitive = llvm::dyn_cast<ast::PrimitiveType>(type);
    if (!primitive)
      return false;

    return this->template getTypeSystem<LatencySystem>().canRealizeLatency(
        *primitive, targetII, getLoopMuxDelayNs(*primitive));
  }

  const SpineLatencyModel &latencies;

  /// Initiation interval every recurrence is built for, i.e. the latency of the
  /// expression each of them is made of.
  std::size_t targetII;
};

} // namespace dynamatic::gen

#endif
