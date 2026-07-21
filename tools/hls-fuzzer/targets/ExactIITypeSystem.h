#ifndef HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM
#define HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM

#include "SpineLatencyModel.h"
#include "hls-fuzzer/Randomly.h"
#include "hls-fuzzer/TypeSystem.h"

#include <cstddef>
#include <optional>
#include <string>

namespace dynamatic::gen {

/// Position of an expression on a recurrence spine.
struct SpinePosition {
  /// Latency, in cycles, that the operators from this expression down to the
  /// leaf reading the recurrence variable must add up to. Once it reaches zero
  /// the spine must terminate in that leaf.
  std::size_t remainingLatency = 0;
  /// Number of spine nodes between the root of the right-hand side and this
  /// expression.
  std::size_t depth = 0;
};

/// How the array an AST node belongs to is accessed.
enum class ArrayAccess {
  /// The node is not (part of) an array access.
  None,
  /// The node is the array of an array read.
  Load,
  /// The node is the array of an array assignment.
  Store,
};

/// Typing context for the 'ExactIITypeSystem'.
struct ExactIITypingContext {
  /// Set while generating the array an array read reads from or an array
  /// assignment writes to, which is what keeps the two apart (see
  /// 'discardScalarType').
  ArrayAccess arrayAccess = ArrayAccess::None;
  /// True while generating any AST node within the body of a loop.
  bool inLoop = false;
  /// True while generating the target (i.e., the left-hand side) of a scalar
  /// assignment that is inside a loop.
  bool isLoopAssignmentTarget = false;
  /// Name of the variable written by the in-loop scalar assignment whose
  /// right-hand side is currently being generated. Empty if no such right-hand
  /// side is being generated.
  std::string recurrenceVariable;
  /// Type of 'recurrenceVariable'. Every operator on the spine is the one this
  /// type lowers to, which is what makes the spine's latency predictable.
  std::optional<ast::PrimitiveType> recurrenceType;
  /// Set if and only if the expression being generated is on the spine, i.e. if
  /// it must evaluate 'recurrenceVariable' through operators of a prescribed
  /// total latency.
  std::optional<SpinePosition> spine;
  /// Number of expressions between the expression being generated and the
  /// closest enclosing expression that is not part of a spine, i.e. how deep it
  /// is within a freely generated expression. Meaningless while on a spine.
  std::size_t offSpineDepth = 0;
};

/// Type system whose goal is to make every scalar assignment in a loop have a
/// loop-carried dependency of one exact, prescribed latency, so that the loops
/// of the generated program have a known initiation interval.
///
/// A loop's II is lower-bounded by its longest loop-carried dependency: an
/// iteration that reads a variable written by a previous iteration cannot start
/// before that value has been produced. This type system therefore turns every
/// scalar assignment inside a loop into a recurrence
///
///   x = <operators of total latency II>(x)
///
/// by growing a *spine*: a path of expressions from the right-hand side's root
/// down to a single leaf reading 'x' again. The context carries the latency
/// still to be covered between an expression and that leaf; each operator on
/// the spine subtracts its own latency (looked up in 'SpineLatencyModel', i.e.
/// ultimately in 'data/components.json') from it, and the leaf is only allowed
/// once nothing is left to cover. Operators that would overshoot are discarded.
///
/// Everything that hangs off the spine (the other operand of each of its
/// operators) stays a freely generated expression, so programs keep their
/// diversity: only one path through each right-hand side is prescribed.
///
/// The II of a loop is the *maximum* over all its recurrences, so it is only
/// exact if the program contains no recurrence longer than the prescribed one.
/// Three rules rule the longer ones out:
/// * 'x' may be read by the spine's leaf only ('discardExistingScalarParameter'
///   and 'discardConstant'). A second read of 'x' elsewhere in the right-hand
///   side would form a second, independently long path from 'x' back to 'x'.
/// * Every in-loop assignment writes to a *freshly created* variable
///   ('discardExistingScalarParameter'). This makes 'x' the newest variable in
///   the program at the point its right-hand side is generated, so the
///   right-hand side can only read older variables: dependencies between the
///   variables written by a loop always point from older to newer and can never
///   close a cycle. (Reading 'x' from a second assignment cannot happen either,
///   since that assignment's right-hand side was generated before 'x' existed.)
///   It also guarantees no variable is written twice in the same loop, which
///   would otherwise chain the two assignments' latencies into one recurrence.
/// * No array is both read and written ('discardScalarType'): integer arrays
///   are only ever read and floating-point arrays only ever written. A load and
///   a store can therefore never form a recurrence through memory. It also
///   keeps every array served by a memory controller rather than an LSQ, whose
///   extra load latency the timing models do not describe, which is what makes
///   the one-cycle load the only operator fine-grained enough to realize every
///   II exactly.
///
/// Note that the stores are what keeps the loops in the generated program alive
/// at all: a kernel's only other output is its single return value, whose type
/// pins it to either the integer or the floating-point half of the program (see
/// 'DynamaticTypeSystem'), leaving everything in the other half unobservable
/// and thus dead. A store's index (an integer expression) and its value (a
/// floating-point one) between them keep both halves, and with them the
/// recurrences of both, observable.
///
/// Note that all of this only bounds the II from below: buffer placement may
/// still add latency to a recurrence in order to meet the clock period, and the
/// II of a loop that contains another loop is dominated by the inner loop's
/// execution rather than by any of its own recurrences. The prescribed II is
/// therefore only expected to be met exactly by innermost loops (i.e., depth 0
/// in the 'IIStatistic' breakdown).
class ExactIITypeSystem final
    : public TypeSystem<ExactIITypingContext, ExactIITypeSystem> {
public:
  /// Constructs a type system that makes every scalar assignment in a loop
  /// carry a recurrence of exactly 'targetII' cycles, using the latencies in
  /// 'latencies'. 'targetII' must be realizable by at least one primitive type.
  ///
  /// A spine may need to be deeper than an expression would otherwise be
  /// allowed to grow, so it is exempt from the generator's usual expression
  /// depth limit ('LimitTypeSystem') and this type system limits the depth of
  /// everything hanging off it to 'maxOffSpineDepth' instead. Note that the
  /// generator's limit must still exceed the depth of any spine
  /// ('maxExpressionDepth'), as an unfinished spine has no way of covering its
  /// leftover latency; it is thus expected to be a mere backstop here.
  ///
  /// Keeping the two limits apart is what keeps a program's size independent of
  /// the II it is generated for: expressions do not grow just because a longer
  /// recurrence needs more operators to be realized.
  ExactIITypeSystem(Randomly &random, const SpineLatencyModel &latencies,
                    std::size_t targetII, std::size_t maxOffSpineDepth,
                    std::size_t maxExpressionDepth);

  bool discardScalarType(const ast::ScalarType &scalarType,
                         const ExactIITypingContext &context) const;

  bool discardBinaryExpression(ast::BinaryExpression::Op op,
                               const ExactIITypingContext &context) const;

  /// Discards unary expressions on a spine: the operators they lower to
  /// ('handshake.notop' for '~', a negation for '-') are not characterized in
  /// 'components.json', and '!' is a comparison against zero whose result is an
  /// 'int' regardless of the recurrence's type.
  bool discardUnaryExpression(ast::UnaryExpression::Op,
                              const ExactIITypingContext &context) const {
    if (context.spine)
      return true;

    return isOffSpineDepthExhausted(context);
  }

  bool discardCastExpression(const ExactIITypingContext &context) const;

  bool
  discardConditionalExpression(const ExactIITypingContext &context) const;

  bool discardArrayReadExpression(const ExactIITypingContext &context) const;

  // Note that these two are not 'const' as their default implementations in the
  // base class are not either.

  std::optional<ast::Constant>
  discardConstant(const ast::Constant &constant,
                  const ExactIITypingContext &context);

  bool discardExistingScalarParameter(const ast::ScalarParameter &parameter,
                                      const ExactIITypingContext &context);

  /// Discards fresh variables on the spine: its leaf must read the (necessarily
  /// already existing) recurrence variable.
  static bool discardFreshScalarParameter(const ExactIITypingContext &context) {
    return context.spine.has_value();
  }

  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override;

  TransferFnArray<ast::ScalarAssignmentStatement>
  getScalarAssignmentStatementTransferFns() override;

  TransferFnArray<ast::ArrayAssignmentStatement>
  getArrayAssignmentStatementTransferFns() override;

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override;

  TransferFnArray<ast::UnaryExpression>
  getUnaryExpressionTransferFns(ast::UnaryExpression::Op op) override;

  TransferFnArray<ast::CastExpression> getCastExpressionTransferFns() override;

  TransferFnArray<ast::ConditionalExpression>
  getConditionalExpressionTransferFns() override;

  TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override;

  static ProbabilityTable<ExpressionKey>
  getExpressionProbabilityTable(const ExactIITypingContext &context);

private:
  /// Number of spine nodes a spine may use on top of the shortest chain of
  /// operators realizing its latency. The slack is what allows zero-latency
  /// operators (e.g. an integer addition, a cast, a select) to appear on a
  /// spine at all, while still bounding how deep a spine can grow.
  constexpr static std::size_t SPINE_DEPTH_SLACK = 4;

  /// Returns the deepest a spine of 'type' may grow.
  std::size_t getMaxSpineDepth(ast::PrimitiveType type) const {
    return latencies.getMinNodeCount(type, targetII) + SPINE_DEPTH_SLACK;
  }

  /// Returns whether the spine 'context' is on may continue into an operator of
  /// 'latency' cycles, i.e. whether the latency left over after that operator
  /// can still be realized exactly within the spine's remaining depth.
  ///
  /// This is what keeps the generator from ever painting itself into a corner:
  /// as long as an expression's leftover latency is realizable and its depth
  /// leaves room for the shortest chain realizing it, some operator always
  /// passes this check, and a spine whose latency is covered can always
  /// terminate in the recurrence variable.
  bool canContinueSpine(const ExactIITypingContext &context,
                        std::size_t latency) const;

  /// Returns whether an expression off a spine has grown as deep as it may.
  bool isOffSpineDepthExhausted(const ExactIITypingContext &context) const {
    return context.offSpineDepth >= maxOffSpineDepth;
  }

  /// Returns the context of a subelement of the expression 'context' belongs
  /// to. 'carriesSpine' tells whether the subelement is the one a spine
  /// continues into, 'latency' the latency of the operator the expression
  /// lowers to.
  ///
  /// Note that the subelements that are not expressions (an array read's array
  /// or a cast's target type) never carry the spine.
  static ExactIITypingContext descend(ExactIITypingContext context,
                                      bool carriesSpine, std::size_t latency);

  Randomly &random;
  const SpineLatencyModel &latencies;
  std::size_t targetII;
  std::size_t maxOffSpineDepth;
};

} // namespace dynamatic::gen

#endif
