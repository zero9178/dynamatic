#ifndef HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM
#define HLS_FUZZER_TARGETS_EXACTIITYPESYSTEM

#include "SpineLatencyModel.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/OptionalTypeSystem.h"
#include "hls-fuzzer/Randomly.h"
#include "hls-fuzzer/TypeSystem.h"
#include "hls-fuzzer/VariableTypeSystem.h"

#include <cstddef>
#include <optional>
#include <set>
#include <string>

namespace dynamatic::gen {

/// Implementation details of 'ExactIITypeSystem' that are not part of its
/// public interface.
namespace detail {

/// Typing context for the 'SpineTypeSystem'.
struct SpineTypingContext {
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
  /// Type of 'recurrenceVariable'. Every operator on the spine is the one this
  /// type lowers to, which is what makes the spine's latency predictable.
  std::optional<ast::PrimitiveType> recurrenceType;
  /// Set if and only if the expression being generated is on the spine, in
  /// which case it holds the latency, in cycles, still to be covered by the
  /// operators between here and the leaf that reads 'recurrenceVariable'.
  std::optional<std::size_t> remainingLatency;
  /// Combinational delay, in nanoseconds, already on the path the expression
  /// being generated drives: the delay of the spine's operators between here
  /// and the closest register on the way to the recurrence's root. Meaningful
  /// only while on a spine (i.e. while 'remainingLatency' is set), where it is
  /// what decides when buffer placement has to cut that path and charge the
  /// recurrence a cycle for it (see 'SpineTypeSystem::advance').
  double spineDelayNs = 0.0;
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
};

/// Sub type system growing the loop-carried recurrences that give an innermost
/// loop its initiation interval. See 'ExactIITypeSystem' for what a recurrence
/// is and why it fixes the II.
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
/// A recurrence's latency comes from two sources, and the spine accounts for
/// both (see 'advance'):
/// * The latency of the pipelined operators on it, which is what the term
///   usually means.
/// * The cycles buffer placement adds to it. The FPGA20 algorithm the
///   generated programs are compiled with does not only balance latency, it
///   also has to meet the clock period: it sums the combinational delay along
///   every path and places a buffer once that sum would exceed the period. A
///   buffer on a recurrence registers it and therefore costs it a cycle
///   exactly like a pipeline register does. A chain of combinational operators
///   is thus not free, it merely charges its cycles in coarser steps -- and it
///   is the *only* way a floating-point recurrence can cover an odd number of
///   cycles, as the operators it does have (a multiplication of two or three
///   cycles, an addition of six or seven) are too coarse to land on every II.
///
/// Unlike a previous incarnation this makes no attempt to hit the II *exactly*:
/// there is no proof that a chain realizing the wanted latency exists, no
/// backing off, and no getting stuck. Instead the wanted II is made merely
/// *likely* (see below), which is enough for the statistic gathered over many
/// programs and is drastically simpler:
/// * A spine operator is allowed only while what it costs is at most the
///   latency still to be covered, so the covered latency never overshoots.
///   Once 'remaining' reaches zero no operator is left and the spine must read
///   'x'. Note that a combinational operator often costs nothing at all, in
///   which case it makes no progress towards the wanted latency but does
///   towards the clock period the path it lands on must still meet; the spine
///   terminates on the delay budget rather than on the latency budget alone.
/// * Reading 'x' is *always* a legal way to end the spine, even with latency
///   still to cover. This is what guarantees the generator can never paint
///   itself into a corner, at the cost of the occasional recurrence that ends
///   short of the wanted II (a loop-carried integer recurrence realizes every
///   II exactly through one-cycle array loads, so this mostly affects
///   floating-point recurrences whose operators are too coarse to land on some
///   IIs). The probability tables make an early end a last resort: every
///   operator that still fits outweighs it by 'SPINE_CONTINUE_WEIGHT', so the
///   spine only ends early once every one of them has been discarded.
///
/// The one-cycle array loads an integer recurrence needs are not left to chance
/// either: an array a spine may load from must have at least two elements, must
/// not be written anywhere in the program, and must have exactly the
/// recurrence's element type, and few enough programs happen to contain one
/// that a spine which had to find one would usually fail to. A spine may
/// therefore *create* the array it loads from (see 'discardArrayDimension'),
/// which is what makes every II reachable rather than only the multiples of a
/// multiplication's latency.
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
class SpineTypeSystem final
    : public TypeSystem<SpineTypingContext, SpineTypeSystem> {
public:
  /// Constructs a type system that makes every scalar assignment in an
  /// innermost loop carry a recurrence of about 'targetII' cycles, using the
  /// timing models in 'latencies'.
  ///
  /// 'targetPeriodNs' is the clock period, in nanoseconds, the generated
  /// program is compiled with. It is the budget a recurrence's combinational
  /// paths must fit in before buffer placement cuts them and charges a cycle
  /// for it (see 'advance'). Because it is also the period 'latencies' selects
  /// its operator implementations for, the two must agree, which the
  /// constructor asserts.
  /// A spine may need to be deeper than an expression would otherwise be
  /// allowed to grow, so the depth of everything hanging off it is limited to
  /// 'maxOffSpineDepth' here, while the generator's own (larger) expression
  /// depth limit is what still bounds the spine itself. Keeping the two apart
  /// is what keeps a program's size independent of the II it is generated for.
  SpineTypeSystem(Randomly &random, const SpineLatencyModel &latencies,
                  double targetPeriodNs, std::size_t targetII,
                  std::size_t maxOffSpineDepth);

  bool discardScalarType(const ast::ScalarType &scalarType,
                         const SpineTypingContext &context) const;

  bool discardReturnType(const ast::ReturnType &returnType,
                         const SpineTypingContext &context) const;

  bool discardBinaryExpression(ast::BinaryExpression::Op op,
                               const SpineTypingContext &context) const;

  /// Discards unary expressions on a spine: the operators they lower to
  /// ('handshake.notop' for '~', a negation for '-') are not characterized in
  /// 'components.json', and '!' is a comparison against zero whose result is an
  /// 'int' regardless of the recurrence's type.
  bool discardUnaryExpression(ast::UnaryExpression::Op,
                              const SpineTypingContext &context) const {
    if (context.remainingLatency)
      return true;

    return isOffSpineDepthExhausted(context);
  }

  /// Discards cast expressions on a spine: a cast changes the type of its
  /// sub-expression, which would make the operators above it operate on a
  /// different type than the recurrence's and thus have a different latency.
  bool discardCastExpression(const SpineTypingContext &context) const {
    if (context.remainingLatency)
      return true;

    return isOffSpineDepthExhausted(context);
  }

  bool discardConditionalExpression(const SpineTypingContext &context) const;

  bool discardArrayReadExpression(const SpineTypingContext &context) const;

  /// Discards a nested loop as long as the loop body it would appear in has not
  /// grown a recurrence yet, which is what makes every loop body start with one
  /// (see 'discardArrayAssignmentStatement').
  static bool discardStructuredForStatement(const SpineTypingContext &context) {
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
  discardArrayAssignmentStatement(const SpineTypingContext &context) {
    return needsSpineFirst(context);
  }

  // Note the absence of 'discardScalarAssignmentStatement': a scalar assignment
  // may appear anywhere, and the only memory constraint is on *which array* a
  // read or write may pick (see 'discardExistingArrayParameter'), not on
  // whether a statement may appear.

  // Note that these two are not 'const' as their default implementations in the
  // base class are not either.

  std::optional<ast::Constant>
  discardConstant(const ast::Constant &constant,
                  const SpineTypingContext &context);

  bool discardExistingScalarParameter(const ast::ScalarParameter &parameter,
                                      const SpineTypingContext &context);

  /// Discards fresh variables anywhere within a recurrence: the spine's leaf
  /// must read the (necessarily already existing) recurrence variable, and the
  /// freely generated parts read no scalar variable at all.
  static bool discardFreshScalarParameter(const SpineTypingContext &context) {
    return !context.recurrenceVariable.empty();
  }

  /// Minimum number of elements of an array a spine loads from. The recurrence
  /// is carried through the array's index, masked to the array's size, and a
  /// one-element array indexes as 'arr[x & 0] == arr[0]', a loop-invariant load
  /// that the frontend's LLVM optimizer hoists out of the loop. That severs the
  /// loop-carried dependency, so the loop's II collapses towards one. Two or
  /// more elements keep the load's address dependent on the recurrence.
  constexpr static std::size_t MIN_SPINE_LOAD_DIMENSION = 2;

  /// Discards an existing array chosen as an array read (on a spine or off it)
  /// or as the array an array assignment writes to. Enforces two things:
  /// * A spine load must not use a one-element array (see
  ///   'MIN_SPINE_LOAD_DIMENSION').
  /// * Spine-load arrays and written arrays are kept *function-wide disjoint*:
  ///   a spine load's array is never written anywhere. A spine load's modeled
  ///   latency assumes a memory controller, so its array must never be served
  ///   by an LSQ (which a read-and-written array would be), no matter which
  ///   loop the write is in; a larger, unmodeled LSQ load latency would let the
  ///   spine overshoot its prescribed II (see 'SpineLatencyModel').
  ///
  /// Keeping reads and writes disjoint *within a loop* -- which an LSQ would
  /// serialize into a loop-carried memory recurrence -- is the job of the
  /// 'LoopMemoryTypeSystem' this is conjoined with instead.
  bool discardExistingArrayParameter(const ast::ArrayParameter &parameter,
                                     const SpineTypingContext &context) {
    std::string name = parameter.getName().str();
    if (context.spineLoadArray &&
        (parameter.getDimension() < MIN_SPINE_LOAD_DIMENSION ||
         writtenArrays.count(name)))
      return true;
    if (context.isArrayAssignmentTarget && spineLoadArrays.count(name))
      return true;
    // Preserve the base class' element-type check (a spine load's array must
    // have the recurrence's element type, see 'discardScalarType').
    return Super::discardExistingArrayParameter(parameter, context);
  }

  /// Widens a freshly created array to at least 'MIN_SPINE_LOAD_DIMENSION'
  /// elements when it is the array a spine loads from. The dimension the
  /// generator drew may be one, which would break the spine load; overriding it
  /// here is what lets a spine *create* the array it needs rather than depend
  /// on the program happening to contain a suitable one. That matters because a
  /// spine load is the only one-cycle step an integer recurrence has, and thus
  /// the only way it can realize an II that is not a multiple of a
  /// multiplication's latency.
  ///
  /// Note that this is deliberately the only place the dimension is
  /// constrained: off a spine, arrays keep the dimensions the generator draws
  /// for them, and a one-element array remains a perfectly interesting thing
  /// to generate.
  static std::optional<std::size_t>
  discardArrayDimension(std::size_t dimension,
                        const SpineTypingContext &context) {
    if (!context.spineLoadArray)
      return dimension;

    return std::max(dimension, MIN_SPINE_LOAD_DIMENSION);
  }

  /// Records, once an array is picked as a spine load, that it must not later
  /// be written anywhere (see 'discardExistingArrayParameter').
  TransferFnArray<ast::ExistingArrayParameter>
  getExistingArrayParameterTransferFns() override;

  /// Records a freshly created array picked as a spine load just like an
  /// existing one, so it is never written later either.
  TransferFnArray<ast::ArrayParameter>
  getFreshArrayParameterTransferFns() override;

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

  /// Threads the spine into an array read's index (see the class comment).
  TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override;

  ProbabilityTable<ExpressionKey>
  getExpressionProbabilityTable(const SpineTypingContext &context) const;

  ProbabilityTable<ExistingScalarParameterKey>
  getExistingScalarParameterProbabilityTable(
      const SpineTypingContext &context) const;

private:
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
  /// for would share. 'SPINE_CONTINUE_WEIGHT' alone is what a spine needs.
  constexpr static std::size_t ARRAY_READ_WEIGHT = 16;

  /// Weight, relative to the default, given to reading a recurrence variable
  /// outside of any loop. This is what biases the return value and top-level
  /// statements towards keeping innermost-loop recurrences (and hence their
  /// loops) alive.
  constexpr static std::size_t USE_AFTER_LOOP_WEIGHT = 32;

  /// Weight, relative to the default, given to the expressions that can
  /// continue a spine which still has latency to cover. Large enough that
  /// ending the spine early -- always legal, and left at the default weight --
  /// is a last resort rather than one alternative among many (see
  /// 'getExpressionProbabilityTable').
  constexpr static std::size_t SPINE_CONTINUE_WEIGHT = 1024;

  /// Additional weight, on top of 'SPINE_CONTINUE_WEIGHT', given to a
  /// *pipelined* operator that can continue a spine. A pipelined operator buys
  /// its cycles with a single level of expression depth, whereas a
  /// combinational one has to be repeated until its accumulated delay no longer
  /// meets the clock period -- up to eight times per cycle at the periods and
  /// delays the components are characterized with. Preferring the pipelined
  /// route keeps a recurrence's expression from growing several times deeper
  /// than the II it realizes, and thereby keeps programs from growing with it.
  ///
  /// This is a preference, not a restriction: where no pipelined operator fits
  /// the latency still to be covered -- which is the situation a floating-point
  /// recurrence needing an odd number of cycles is in -- the combinational ones
  /// are all that is left and still comfortably outweigh ending the spine
  /// early.
  constexpr static std::size_t SPINE_PIPELINED_WEIGHT = 64;

  /// How far along a spine is: the latency, in cycles, still to be covered
  /// before it must read the recurrence variable, and the combinational delay
  /// already on the path the next operator will drive.
  struct SpineState {
    std::size_t remainingLatency;
    double delayNs;
  };

  /// Returns the state of the spine 'context' is on. Only valid on a spine,
  /// i.e. while 'context.remainingLatency' is set.
  static SpineState getSpineState(const SpineTypingContext &context) {
    return {*context.remainingLatency, context.spineDelayNs};
  }

  /// Returns the state a spine in 'state' reaches by continuing into an
  /// operator of 'timing', or none if that operator may not be used there at
  /// all -- which is also what makes this the single place deciding whether a
  /// spine may continue into a given operator.
  ///
  /// A pipelined operator costs its own latency and registers its output, so
  /// the operand it continues into starts a fresh combinational path. A
  /// combinational one instead extends the path it sits on by its own delay; as
  /// long as that path still meets the clock period it costs nothing, and once
  /// it does not, buffer placement has to cut it, which costs the one cycle a
  /// buffer adds. Either way the cost may not exceed the latency still to be
  /// covered.
  std::optional<SpineState>
  advance(SpineState state, std::optional<SpineNodeTiming> timing) const;

  /// Returns the state a spine in 'state' reaches by passing through a
  /// combinational operator it did not choose but that comes with a node it
  /// did (an array read's index mask). Such an operator is on the path either
  /// way, so unlike in 'advance' it may extend a spine that has just covered
  /// its last cycle. It is rejected only if the path it lands on would have to
  /// be cut after all, as that cycle is one the spine has no budget left for.
  std::optional<SpineState> extendPath(SpineState state,
                                       SpineNodeTiming timing) const;

  /// Returns the state a spine in 'state' reaches by continuing into the
  /// *index* of an array read, which passes through the mask the generator
  /// wraps every index in before it reaches the load itself (see
  /// 'SpineLatencyModel::getArrayIndexMaskTiming'). Returns none if a spine may
  /// not continue there.
  std::optional<SpineState>
  advanceIntoArrayIndex(SpineState state, ast::PrimitiveType type) const;

  /// Returns whether the target type of an innermost-loop assignment can start
  /// a spine at all, i.e. whether some modeled operator of that type may follow
  /// the recurrence's root. Types that cannot are rejected as recurrence
  /// targets so that a recurrence always gets off the ground; this is a far cry
  /// from proving the II exactly realizable.
  bool canStartSpine(ast::PrimitiveType type) const;

  /// Returns the state a spine starts out in for a recurrence of 'type': the
  /// whole wanted II still to cover, and the delay of the multiplexer the
  /// recurrence closes through at its loop's header already on its path (see
  /// 'SpineLatencyModel::getLoopMuxTiming').
  SpineState getInitialSpineState(ast::PrimitiveType type) const {
    return {targetII, latencies.getLoopMuxTiming(type).dataDelayNs};
  }

  /// Returns whether an expression off a spine has grown as deep as it may.
  bool isOffSpineDepthExhausted(const SpineTypingContext &context) const {
    return context.offSpineDepth >= maxOffSpineDepth;
  }

  /// Returns whether the statement 'context' belongs to must be the recurrence
  /// its loop body still lacks, i.e. whether it sits in a body that is
  /// innermost so far and has not grown one yet.
  static bool needsSpineFirst(const SpineTypingContext &context) {
    return context.inInnermostLoop && !context.bodyHasSpine;
  }

  /// Returns the context of a subelement of the expression 'context' belongs
  /// to. 'state' is the state the spine continues into the subelement with, or
  /// none if the subelement hangs off the spine -- which every subelement of an
  /// expression that is not itself on a spine does, as do the subelements that
  /// are not expressions at all (an array read's array).
  static SpineTypingContext descend(SpineTypingContext context,
                                    std::optional<SpineState> state);

  Randomly &random;
  const SpineLatencyModel &latencies;
  double targetPeriodNs;
  std::size_t targetII;
  std::size_t maxOffSpineDepth;

  /// Names of the variables written by innermost-loop recurrences, populated as
  /// they are generated and read back by
  /// 'getExistingScalarParameterProbabilityTable' to keep them alive.
  std::set<std::string> recurrenceVariables;

  /// Names of the arrays a spine loads from and of the arrays an array
  /// assignment writes to *anywhere* in the program. Kept function-wide
  /// disjoint so a spine load never sits on an array behind an LSQ (see
  /// 'discardExistingArrayParameter'); each is consulted when picking the
  /// other's array and grown as they are generated.
  std::set<std::string> spineLoadArrays;
  std::set<std::string> writtenArrays;
};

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
/// down to a single leaf reading 'x' again. The context carries the latency
/// still to be covered between an expression and that leaf; each operator on
/// the spine subtracts what it costs (looked up in 'SpineLatencyModel') from
/// it, and the leaf reading 'x' is what ends the spine. An operator costs
/// either its own latency or, if it is combinational, the cycle buffer
/// placement charges once the delay accumulated along the spine no longer meets
/// the clock period (see 'SpineTypeSystem').
///
/// It combines two independent sub type systems:
/// * The 'SpineTypeSystem', which grows those recurrences.
/// * An optionally enabled 'LoopMemoryTypeSystem', which keeps the arrays a
///   loop reads disjoint from the ones it writes, so that no LSQ adds a second
///   (and larger) loop-carried recurrence on top of the spine.
///
/// Only the loops that are innermost carry a recurrence and only their II is
/// ever measured, so only they need that disjointness; everywhere else it would
/// merely cost the generated programs some diversity. Which loops those are is
/// decided dynamically (see 'SpineTypeSystem'), which is why the memory type
/// system is switched on and off as generation proceeds rather than applied
/// throughout: 'getStructuredForStatementTransferFns' switches it on for every
/// loop body -- a body is innermost until proven otherwise -- and
/// 'getStatementListTransferFns' switches it off again for everything following
/// a nested loop, exactly where the enclosing loop stops being innermost.
///
/// Note that all of this only bounds the II from below, and that the II of a
/// loop containing another loop is dominated by the inner loop's execution
/// rather than by any of its own recurrences. The prescribed II is therefore
/// only expected to be met by innermost loops.
///
/// The cycles buffer placement adds in order to meet the clock period are part
/// of what the spine accounts for, but only along the recurrence itself: the
/// combinational paths the model walks are the spine's own operators plus the
/// multiplexer the recurrence closes through and the masking of any array index
/// on it. Delay elsewhere in the circuit is not modeled, which is sound as long
/// as buffer placement prefers to cut a path that is not on a recurrence -- it
/// can do so without costing any loop throughput, whereas cutting the
/// recurrence costs the very II it is optimizing. Two approximations remain and
/// both are deliberate: the combinational path is cut greedily rather than as
/// the MILP would place its buffers optimally, and delays are looked up at the
/// bitwidths the C program declares even though
/// '--handshake-optimize-bitwidths' may narrow an operator (and thereby speed
/// it up) before buffer placement sees it.
class ExactIITypeSystem final
    : public ConjunctionTypeSystemBase<
          ExactIITypeSystem, detail::SpineTypeSystem,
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
            detail::SpineTypeSystem(random, latencies, targetPeriodNs, targetII,
                                    maxOffSpineDepth),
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
