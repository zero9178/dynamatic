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
  /// True while generating an AST node inside a loop body that is *innermost so
  /// far*: entering a loop body sets it, and it is cleared for every statement
  /// generated after the first nested loop in that body (see
  /// 'getStructuredForStatementTransferFns' and 'getStatementListTransferFns').
  /// Recurrences are grown only while it holds, so a loop carries recurrences up
  /// until it first nests another loop and is plain straight-line code after.
  bool inInnermostLoop = false;
  /// True while generating the target (i.e., the left-hand side) of a scalar
  /// assignment for which a recurrence is grown (i.e. one in a loop that is
  /// still innermost so far).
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
  /// Set while selecting the array an array assignment writes to. This is what
  /// keeps written arrays and spine-load arrays disjoint (see
  /// 'discardExistingArrayParameter').
  bool isArrayAssignmentTarget = false;
  /// Names of the arrays read and of the arrays written so far *in the current
  /// innermost loop*, along the current generation path. They are grown as reads
  /// and writes are generated (see 'getExistingArrayParameterTransferFns'),
  /// threaded from each statement to the next and bubbled up out of expressions
  /// (see 'mergeUsesOutput' and 'getStatementListTransferFns'), and reset when a
  /// loop body begins (see 'getStructuredForStatementTransferFns'). Because they
  /// live in the context they are naturally scoped to the current generation
  /// path and discarded when the generator backtracks over a subtree -- unlike a
  /// member set, which a discarded speculative subtree would pollute. Consulted
  /// by 'discardExistingArrayParameter' to keep reads and writes disjoint within
  /// one loop. Meaningful only while 'inInnermostLoop' holds.
  std::set<std::string> loopReadArrays;
  std::set<std::string> loopWrittenArrays;
};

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
/// down to a single leaf reading 'x' again. The context carries the latency
/// still to be covered between an expression and that leaf; each operator on
/// the spine subtracts its own latency (looked up in 'SpineLatencyModel') from
/// it, and the leaf reading 'x' is what ends the spine.
///
/// The type system does *not* shape loop or statement structure: loops nest
/// freely and any statement may appear anywhere, exactly as the unconstrained
/// generator would produce. Which assignments become recurrences is decided
/// dynamically instead. A loop body is treated as innermost -- so its scalar
/// assignments become recurrences -- as long as no nested loop appears; a body's
/// first nested loop makes it non-innermost and its other statements plain,
/// unbiased straight-line code (the nested loop, innermost from its own start,
/// carries the recurrences that matter). A loop with no nested loop at all
/// therefore carries recurrences throughout, which is the only case the II
/// statistic measures.
///
/// The generator emits a statement list top-down (its head first; see
/// 'getStatementListTransferFns'), so this bit ('inInnermostLoop') is threaded
/// from the head towards the tail: in a body that does nest a loop, it is thus
/// the statements *preceding* the first nested loop that keep their recurrences
/// rather than those following it. That asymmetry is immaterial -- such a loop
/// is not innermost and is never measured -- and generating top-down is what
/// lets the statement budget terminate the recursion.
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
///
/// Array assignments are permitted (like every other statement), but within any
/// one innermost loop no array is *both* read and written. This matters because
/// an array that is both read and written within one loop is served by an LSQ
/// rather than a memory controller, and the LSQ's enforced store/load ordering
/// makes such a pair carry a loop-carried recurrence of the LSQ's (comparatively
/// large, and here unmodeled) load latency. That recurrence stacks on top of the
/// scalar spine and would dominate the II -- empirically the main reason a loop
/// overshoots its prescribed II. With reads and writes disjoint inside the loop,
/// the scalar spine is the loop's only loop-carried recurrence, so it alone
/// fixes the II.
///
/// The disjointness is enforced by carrying, in the typing context, the set of
/// arrays the current loop has already read ('loopReadArrays') and written
/// ('loopWrittenArrays'): 'discardExistingArrayParameter' refuses to read an
/// already-written array or write an already-read one. These sets live in the
/// context -- not in a member of the type system -- on purpose. The generator
/// builds the program by speculatively growing and backtracking over subtrees,
/// and a record of a read or write made while generating a subtree that is later
/// discarded must not survive that backtracking; a context is naturally scoped
/// to its generation path and thrown away with it, whereas a member set would be
/// polluted by abandoned attempts (it would both forbid arrays a discarded
/// attempt merely tried and miss uses committed under a different attempt). The
/// sets are reset when a loop body begins ('getStructuredForStatementTransferFns')
/// and restored to the enclosing loop's on the way out, so an array may be read
/// in one loop and written in another. They are threaded from each statement to
/// the next ('getStatementListTransferFns') and bubbled up out of expressions
/// and statements ('mergeUsesOutput'), so a read or write anywhere in a
/// statement is visible to everything generated after it. Within one array
/// assignment the target write is recorded on the array parameter, which the
/// index and value depend on ('learnTargetWrite'), so a read and write of the
/// same array in one statement is caught too. In-loop reads and writes both
/// reuse existing arrays (see 'discardFreshArrayParameter').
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

  // Note the absence of 'discardStructuredForStatement',
  // 'discardScalarAssignmentStatement' and 'discardArrayAssignmentStatement':
  // this type system does not constrain loop or statement structure at all (see
  // the class comment). Loops may nest freely and any statement may appear
  // anywhere, exactly as the unconstrained generator would produce them. The
  // only memory constraint is on *which array* a read or write may pick (see
  // 'discardExistingArrayParameter'), not on whether a statement may appear.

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

  /// Discards an existing array chosen as an array read (on a spine or off it)
  /// or as the array an array assignment writes to. Enforces three things:
  /// * A spine load must not use a one-element array: it carries the recurrence
  ///   through the array's index, masked to the array's size, and a one-element
  ///   array indexes as 'arr[x & 0] == arr[0]', a loop-invariant load that the
  ///   frontend's LLVM optimizer hoists out of the loop. That severs the
  ///   loop-carried dependency, so the loop's II collapses towards one. Two or
  ///   more elements keep the load's address dependent on the recurrence.
  /// * Spine-load arrays and written arrays are kept *function-wide disjoint*: a
  ///   spine load's array is never written anywhere. A spine load's modeled
  ///   latency assumes a memory controller, so its array must never be served by
  ///   an LSQ (which a read-and-written array would be), no matter which loop the
  ///   write is in; a larger, unmodeled LSQ load latency would let the spine
  ///   overshoot its prescribed II (see 'SpineLatencyModel').
  /// * Reads and writes are kept *per-loop disjoint*: within one innermost loop
  ///   no array is both read and written. Such an array would be served by an LSQ
  ///   whose store/load ordering carries a loop-carried memory recurrence that
  ///   raises the loop's II above the scalar spine's (see the class comment). The
  ///   arrays the current loop has already read and written are carried in the
  ///   context ('loopReadArrays'/'loopWrittenArrays'); a read may not pick an
  ///   already-written array and a write may not pick an already-read one. The
  ///   sets live in the context (not a member) so that they follow the current
  ///   generation path and are discarded when the generator backtracks over a
  ///   subtree; a member set would be polluted by speculative, later-abandoned
  ///   reads and writes. Because the sets are reset per loop, an array may still
  ///   be read in one loop and written in another.
  bool discardExistingArrayParameter(const ast::ArrayParameter &parameter,
                                     const ExactIITypingContext &context) {
    std::string name = parameter.getName().str();
    if (context.spineLoadArray &&
        (parameter.getDimension() < 2 || writtenArrays.count(name)))
      return true;
    if (context.isArrayAssignmentTarget && spineLoadArrays.count(name))
      return true;
    if (context.inInnermostLoop) {
      if (context.isArrayAssignmentTarget) {
        // A write target must not be an array already read in this loop.
        if (context.loopReadArrays.count(name))
          return true;
      } else {
        // A read must not be an array already written in this loop.
        if (context.loopWrittenArrays.count(name))
          return true;
      }
    }
    // Preserve the base class' element-type check (a spine load's array must
    // have the recurrence's element type, see 'discardScalarType').
    return Super::discardExistingArrayParameter(parameter, context);
  }

  /// Discards a freshly created array as the target of a spine load, and every
  /// fresh array inside an innermost loop. A fresh array's dimension is drawn at
  /// random and may be one, which would break a spine load (see
  /// 'discardExistingArrayParameter'); forcing reuse of an existing (necessarily
  /// >= 2-element, and not-written) array on the spine sidesteps this. Inside an
  /// innermost loop, fresh arrays are refused for a further reason: the per-loop
  /// read/write sets are grown on the *existing* array parameter that is chosen
  /// (see 'getExistingArrayParameterTransferFns'), so an in-loop read or write of
  /// a fresh array would go unrecorded and could reintroduce a read-and-written
  /// array. Existing arrays therefore serve every in-loop read and write.
  static bool discardFreshArrayParameter(const ExactIITypingContext &context) {
    return context.spineLoadArray || context.inInnermostLoop;
  }

  /// Records, once an array is picked as a spine load, that it must not later be
  /// written anywhere (see 'discardExistingArrayParameter').
  TransferFnArray<ast::ExistingArrayParameter>
  getExistingArrayParameterTransferFns() override;

  /// Marks the array subelement as an assignment target (so a spine-load array
  /// is not chosen to be written) and records the written array function-wide
  /// (so a spine never loads from it).
  TransferFnArray<ast::ArrayAssignmentStatement>
  getArrayAssignmentStatementTransferFns() override;

  /// Threads the "innermost" bit ('inInnermostLoop') along the statements of a
  /// list. As the list is generated head-first, the statements after the head
  /// inherit the bit from the head's output, so a loop among them (which clears
  /// it, see 'getStructuredForStatementTransferFns') makes every statement
  /// generated after it -- i.e. every later one -- unbiased straight-line code.
  TransferFnArray<ast::StatementList> getStatementListTransferFns() override;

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

  /// Threads the spine into an array read's index (see the class comment) and
  /// records the array as read in the current innermost-loop scope, so it is not
  /// chosen as a write target in the same loop (see
  /// 'discardExistingArrayParameter').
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

  /// Unions the per-loop read/write sets of 'from' into 'into'.
  static void mergeLoopUses(ExactIITypingContext &into,
                            const ExactIITypingContext &from) {
    into.loopReadArrays.insert(from.loopReadArrays.begin(),
                               from.loopReadArrays.end());
    into.loopWrittenArrays.insert(from.loopWrittenArrays.begin(),
                                  from.loopWrittenArrays.end());
  }

  /// An output transfer function that carries the per-loop read/write sets of
  /// the listed subelements up into the node's own output, so that an array read
  /// or written deep inside an expression or statement becomes visible to
  /// whatever is generated after it -- the next statement (via
  /// 'getStatementListTransferFns') or a sibling that depends on this node. This
  /// bubbling is what lets the context-carried sets (rather than a
  /// backtracking-unsafe member set) enforce the per-loop read/write disjointness
  /// (see 'ExactIITypingContext' and 'discardExistingArrayParameter'). 'Subs' are
  /// the indices of the subelements whose sets to merge.
  template <typename Node, std::size_t... Subs>
  static OutputTransferFn<Node, INPUT_DEPENDENCY, Subs...> mergeUsesOutput() {
    return OutputTransferFn<Node, INPUT_DEPENDENCY, Subs...>(
        [](const Node &, ExactIITypingContext input, const auto &...subs) {
          (mergeLoopUses(input, subs), ...);
          return input;
        });
  }

  /// Transfer function for the index and value subelements of an array
  /// assignment. It forwards the statement's own input context -- so
  /// 'isArrayAssignmentTarget' stays false and the spine/loop flags are the
  /// statement's, not the array parameter's -- but merges in the arrays the
  /// target write recorded (carried on the array parameter's output, generated
  /// first). A read of the just-written array is then refused (see
  /// 'discardExistingArrayParameter'), which is what catches an array read and
  /// written within one statement.
  static TransferFn<ast::ArrayAssignmentStatement,
                    ast::ArrayAssignmentStatement::ARRAY, INPUT_DEPENDENCY>
  learnTargetWrite() {
    return TransferFn<ast::ArrayAssignmentStatement,
                      ast::ArrayAssignmentStatement::ARRAY, INPUT_DEPENDENCY>(
        [](const ExactIITypingContext &arrayCtx, const ast::ArrayParameter &,
           ExactIITypingContext input) {
          mergeLoopUses(input, arrayCtx);
          return input;
        });
  }

  Randomly &random;
  const SpineLatencyModel &latencies;
  std::size_t targetII;
  std::size_t maxOffSpineDepth;

  /// Names of the variables written by innermost-loop recurrences, populated as
  /// they are generated and read back by
  /// 'getExistingScalarParameterProbabilityTable' to keep them alive.
  std::set<std::string> recurrenceVariables;

  /// Names of the arrays a spine loads from and of the arrays an array
  /// assignment writes to *anywhere* in the program. Kept function-wide disjoint
  /// so a spine load never sits on an array behind an LSQ (see
  /// 'discardExistingArrayParameter'); each is consulted when picking the other's
  /// array and grown as they are generated.
  std::set<std::string> spineLoadArrays;
  std::set<std::string> writtenArrays;
};

} // namespace dynamatic::gen

#endif
