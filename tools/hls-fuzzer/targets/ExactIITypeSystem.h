#ifndef HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM
#define HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM

#include "SpineLatencyModel.h"
#include "hls-fuzzer/Randomly.h"
#include "hls-fuzzer/TypeSystem.h"

#include <cstddef>
#include <optional>
#include <set>
#include <string>

namespace dynamatic::gen {

/// Typing context for the 'ExactIITypeSystem'.
struct ExactIITypingContext {
  /// True while generating any AST node within the body of a loop (of any
  /// nesting depth).
  bool inLoop = false;
  /// True while generating any AST node within the body of a loop that was
  /// chosen to be an innermost loop (see
  /// 'getStructuredForStatementTransferFns'). Recurrences are only grown in
  /// such loops, and such loops never contain a nested loop.
  bool inInnermostLoop = false;
  /// True while generating the target (i.e., the left-hand side) of a scalar
  /// assignment that is inside an innermost loop.
  bool isLoopAssignmentTarget = false;
  /// Name of the variable written by the innermost-loop scalar assignment whose
  /// right-hand side is currently being generated. Empty if no such right-hand
  /// side is being generated; non-empty is what marks "inside a recurrence".
  std::string recurrenceVariable;
  /// Type of 'recurrenceVariable'. Every operator on the spine is the one this
  /// type lowers to, which is what makes the spine's latency predictable.
  std::optional<ast::PrimitiveType> recurrenceType;
  /// Set if and only if the expression being generated is on the spine, in
  /// which case it holds the latency, in cycles, still to be covered by the
  /// operators between here and the leaf that reads 'recurrenceVariable'.
  std::optional<std::size_t> remainingLatency;
  /// Number of expressions between the expression being generated and the
  /// closest enclosing expression that is not part of a spine, i.e. how deep it
  /// is within a freely generated expression. Meaningless while on a spine.
  std::size_t offSpineDepth = 0;
  /// Set while generating the array (not the index) of an array read that is
  /// itself on the spine: the loaded value flows up as an operand of the
  /// recurrence, so the array's element type must match the recurrence's.
  bool spineLoadArray = false;
};

/// Type system whose goal is to give the innermost loops of a generated program
/// a known initiation interval, so that the '--resource-sharing' pass (which
/// must not change any loop's II) can be checked against it.
///
/// A loop's II is lower-bounded by its longest loop-carried dependency: an
/// iteration that reads a variable written by a previous iteration cannot start
/// before that value has been produced. This type system therefore turns every
/// scalar assignment inside an innermost loop into a recurrence
///
///   x = <operators of total latency ~= II>(x)
///
/// by growing a *spine*: a path of expressions from the right-hand side's root
/// down to a single leaf reading 'x' again. The context carries the latency
/// still to be covered between an expression and that leaf; each operator on
/// the spine subtracts its own latency (looked up in 'SpineLatencyModel') from
/// it, and the leaf reading 'x' is what ends the spine.
///
/// Unlike a previous incarnation this makes no attempt to hit the II *exactly*:
/// there is no proof that a chain realizing the wanted latency exists, no
/// backing off, and no getting stuck. Instead the wanted II is made merely
/// *likely* (see below), which is enough for the statistic gathered over many
/// programs and is drastically simpler:
/// * A spine operator is allowed only while its latency is in '(0, remaining]',
///   so the covered latency strictly increases and never overshoots. Once
///   'remaining' reaches zero no operator is left and the spine must read 'x'.
/// * Reading 'x' is *always* a legal way to end the spine, even with latency
///   still to cover. This is what guarantees the generator can never paint
///   itself into a corner, at the cost of the occasional recurrence that ends
///   short of the wanted II (a loop-carried integer recurrence realizes every
///   II exactly through one-cycle array loads, so this mostly affects
///   floating-point recurrences whose operators are too coarse to land on some
///   IIs). The probability tables make an early end unlikely.
///
/// Everything that hangs off the spine (the other operand of each of its
/// operators) stays a freely generated expression, so programs keep their
/// diversity: only one path through each right-hand side is prescribed. Within
/// a recurrence, though, the freely generated parts read no scalar variable at
/// all (array reads and constants only), which keeps each variable used at most
/// once in a loop and keeps the recurrences from entangling.
///
/// Note that the following keep the II well-defined and observable:
/// * 'x' may be read by the spine's leaf only. Every innermost-loop assignment
///   writes to a *freshly created* variable, so no variable is written twice in
///   the same loop and 'x' is the newest variable when its right-hand side is
///   generated, ruling out any second recurrence through it.
/// * No array is ever written, so a load and a store can never form a
///   recurrence through memory and every load is served by a memory controller
///   (whose latency the model describes) rather than an LSQ.
/// * Innermost-loop variables would be dead after the loop (a kernel only
///   observes its return value) and their loops optimized away, so the
///   generator strongly biases the return value and the top-level statements
///   towards reading them (see 'getExistingScalarParameterProbabilityTable').
///   This is a bias, not a guarantee.
///
/// Note that all of this only bounds the II from below: buffer placement may
/// still add latency to a recurrence in order to meet the clock period, and the
/// II of a loop that contains another loop is dominated by the inner loop's
/// execution rather than by any of its own recurrences. The prescribed II is
/// therefore only expected to be met by innermost loops.
class ExactIITypeSystem final
    : public TypeSystem<ExactIITypingContext, ExactIITypeSystem> {
public:
  /// Constructs a type system that makes every scalar assignment in an
  /// innermost loop carry a recurrence of about 'targetII' cycles, using the
  /// latencies in 'latencies'.
  ///
  /// A spine may need to be deeper than an expression would otherwise be
  /// allowed to grow, so the depth of everything hanging off it is limited to
  /// 'maxOffSpineDepth' here, while the generator's own (larger) expression
  /// depth limit is what still bounds the spine itself. Keeping the two apart
  /// is what keeps a program's size independent of the II it is generated for.
  ExactIITypeSystem(Randomly &random, const SpineLatencyModel &latencies,
                    std::size_t targetII, std::size_t maxOffSpineDepth);

  bool discardScalarType(const ast::ScalarType &scalarType,
                         const ExactIITypingContext &context) const;

  bool discardReturnType(const ast::ReturnType &returnType,
                         const ExactIITypingContext &context) const;

  bool discardBinaryExpression(ast::BinaryExpression::Op op,
                               const ExactIITypingContext &context) const;

  /// Discards unary expressions on a spine: the operators they lower to
  /// ('handshake.notop' for '~', a negation for '-') are not characterized in
  /// 'components.json', and '!' is a comparison against zero whose result is an
  /// 'int' regardless of the recurrence's type.
  bool discardUnaryExpression(ast::UnaryExpression::Op,
                              const ExactIITypingContext &context) const {
    if (context.remainingLatency)
      return true;

    return isOffSpineDepthExhausted(context);
  }

  /// Discards cast expressions on a spine: a cast changes the type of its
  /// sub-expression, which would make the operators above it operate on a
  /// different type than the recurrence's and thus have a different latency.
  bool discardCastExpression(const ExactIITypingContext &context) const {
    if (context.remainingLatency)
      return true;

    return isOffSpineDepthExhausted(context);
  }

  bool
  discardConditionalExpression(const ExactIITypingContext &context) const;

  bool discardArrayReadExpression(const ExactIITypingContext &context) const;

  bool
  discardStructuredForStatement(const ExactIITypingContext &context) const {
    // Innermost loops must not contain a nested loop.
    return context.inInnermostLoop;
  }

  bool
  discardScalarAssignmentStatement(const ExactIITypingContext &context) const {
    // Non-innermost loop bodies contain only nested loops; scalar assignments
    // are generated at the top level and in innermost loops.
    return context.inLoop && !context.inInnermostLoop;
  }

  static bool discardArrayAssignmentStatement(const ExactIITypingContext &) {
    // No array is ever written (see the class comment).
    return true;
  }

  // Note that these two are not 'const' as their default implementations in the
  // base class are not either.

  std::optional<ast::Constant>
  discardConstant(const ast::Constant &constant,
                  const ExactIITypingContext &context);

  bool discardExistingScalarParameter(const ast::ScalarParameter &parameter,
                                      const ExactIITypingContext &context);

  /// Discards fresh variables anywhere within a recurrence: the spine's leaf
  /// must read the (necessarily already existing) recurrence variable, and the
  /// freely generated parts read no scalar variable at all.
  static bool discardFreshScalarParameter(const ExactIITypingContext &context) {
    return !context.recurrenceVariable.empty();
  }

  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override;

  TransferFnArray<ast::ScalarAssignmentStatement>
  getScalarAssignmentStatementTransferFns() override;

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override;

  TransferFnArray<ast::UnaryExpression>
  getUnaryExpressionTransferFns(ast::UnaryExpression::Op op) override;

  TransferFnArray<ast::CastExpression> getCastExpressionTransferFns() override;

  TransferFnArray<ast::ConditionalExpression>
  getConditionalExpressionTransferFns() override;

  TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override;

  ProbabilityTable<ExpressionKey>
  getExpressionProbabilityTable(const ExactIITypingContext &context) const;

  ProbabilityTable<ExistingScalarParameterKey>
  getExistingScalarParameterProbabilityTable(
      const ExactIITypingContext &context) const;

private:
  /// Weight, relative to the default, given to array reads. Off a spine it
  /// makes them the encouraged leaf of the freely generated parts of a
  /// recurrence; on a spine it makes an integer recurrence prefer one-cycle
  /// loads, which are what let it realize every II exactly.
  constexpr static std::size_t ARRAY_READ_WEIGHT = 16;

  /// Weight, relative to the default, given to reading a recurrence variable
  /// outside of any loop. This is what biases the return value and top-level
  /// statements towards keeping innermost-loop recurrences (and hence their
  /// loops) alive.
  constexpr static std::size_t USE_AFTER_LOOP_WEIGHT = 32;

  /// Returns whether the spine 'context' is on may continue into an operator of
  /// 'latency' cycles, i.e. whether that operator makes progress ('latency' is
  /// positive) without overshooting the latency still to be covered.
  static bool canContinueSpine(const ExactIITypingContext &context,
                               std::size_t latency) {
    return latency > 0 && latency <= *context.remainingLatency;
  }

  /// Returns whether the target type of an innermost-loop assignment can start
  /// a spine at all, i.e. whether some modeled operator of that type makes a
  /// positive latency step no larger than the wanted II. Types that cannot are
  /// rejected as recurrence targets so that a recurrence always gets off the
  /// ground; this is a far cry from proving the II exactly realizable.
  bool canStartSpine(ast::PrimitiveType type) const;

  /// Returns whether an expression off a spine has grown as deep as it may.
  bool isOffSpineDepthExhausted(const ExactIITypingContext &context) const {
    return context.offSpineDepth >= maxOffSpineDepth;
  }

  /// Returns the context of a subelement of the expression 'context' belongs
  /// to. 'carriesSpine' tells whether the subelement is the one a spine
  /// continues into, 'latency' the latency of the operator the expression
  /// lowers to.
  ///
  /// Note that the subelements that are not expressions (an array read's array)
  /// never carry the spine.
  static ExactIITypingContext descend(ExactIITypingContext context,
                                      bool carriesSpine, std::size_t latency);

  Randomly &random;
  const SpineLatencyModel &latencies;
  std::size_t targetII;
  std::size_t maxOffSpineDepth;

  /// Names of the variables written by innermost-loop recurrences, populated as
  /// they are generated and read back by
  /// 'getExistingScalarParameterProbabilityTable' to keep them alive.
  std::set<std::string> recurrenceVariables;
};

} // namespace dynamatic::gen

#endif
