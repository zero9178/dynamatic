#ifndef HLS_FUZZER_TARGETS_SPINETYPESYSTEM
#define HLS_FUZZER_TARGETS_SPINETYPESYSTEM

#include "SpineLatencyModel.h"
#include "hls-fuzzer/Randomly.h"
#include "hls-fuzzer/TypeSystem.h"
#include "hls-fuzzer/Utils.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <optional>
#include <set>
#include <string>

namespace dynamatic::gen {

/// Typing context of the 'SpineTypeSystem', i.e. the state it keeps about the
/// spine it is growing.
struct SpineTypingContext {
  /// Type every operator on the spine operates on, set for as long as an AST
  /// node within a spine expression is being generated (on the spine or off
  /// it). Pinning it is what makes the spine's latency predictable: an operator
  /// of a different type would have a different latency than the one attributed
  /// to it.
  std::optional<ast::PrimitiveType> spineType;
  /// Set if and only if the expression being generated is on the spine, in
  /// which case it holds the latency, in cycles, still to be covered by the
  /// operators between here and the spine's leaf.
  std::optional<std::size_t> remainingLatency;
  /// Combinational delay, in nanoseconds, already on the path the expression
  /// being generated drives: the delay of the spine's operators between here
  /// and the closest register on the way to the spine's root. Meaningful only
  /// while on a spine (i.e. while 'remainingLatency' is set), where it is what
  /// decides when buffer placement has to cut that path and charge the spine a
  /// cycle for it (see 'SpineTypeSystem::advance').
  double spineDelayNs = 0.0;
  /// Number of expressions between the expression being generated and the
  /// closest enclosing expression that is not part of a spine, i.e. how deep it
  /// is within a freely generated expression. Meaningless while on a spine.
  std::size_t offSpineDepth = 0;
  /// Set while generating the array (not the index) of an array read that is
  /// itself on the spine: the loaded value flows up as an operand of the spine,
  /// so the array's element type must match the spine's.
  bool spineLoadArray = false;
  /// Set while selecting the array an array assignment writes to. This is what
  /// keeps written arrays and spine-load arrays disjoint (see
  /// 'discardExistingArrayParameter').
  bool isArrayAssignmentTarget = false;
  /// Name of the variable the spine must end in, or empty if the spine may end
  /// in whatever the generator draws. Set for as long as an AST node within a
  /// *pinned* spine expression is being generated, on the spine or off it (see
  /// 'SpineTypeSystem::startLatencyPath').
  std::string terminal;
};

/// Type system growing a *spine* through an expression: a path from the
/// expression's root down to a single leaf whose total latency is about a
/// wanted number of cycles.
///
/// The context carries the latency still to be covered between an expression
/// and that leaf; each operator on the spine subtracts what it costs (looked up
/// in 'SpineLatencyModel') from it, and the leaf is what ends the spine.
///
/// A spine may be *pinned* to a terminal: the name of the variable it has to
/// end in (see 'startLatencyPath'). A pinned spine expression then depends on
/// exactly one variable -- the terminal, read once, at the spine's leaf --
/// which is what makes it usable as a self-contained dependency of a known
/// length, a loop-carried recurrence being the reason this type system exists.
/// Everything hanging off a pinned spine therefore reads no scalar variable at
/// all, array reads taking their place. An unpinned spine promises only the
/// latency and ends in whatever the generator draws.
///
/// Nothing here knows what a spine is grown *for*: where spines start, what
/// they close through and what their terminal is are all decided by whoever
/// this type system is conjoined with (see 'ExactIITypeSystem', which starts
/// one for every scalar assignment in an innermost loop and pins it to the
/// assignment's own target).
///
/// The latency comes from two sources, and the spine accounts for both (see
/// 'advance'):
/// * The latency of the pipelined operators on it, which is what the term
///   usually means.
/// * The cycles buffer placement adds to it. The FPGA20 algorithm the generated
///   programs are compiled with does not only balance latency, it also has to
///   meet the clock period: it sums the combinational delay along every path
///   and places a buffer once that sum would exceed the period. A buffer on a
///   spine registers it and therefore costs it a cycle exactly like a pipeline
///   register does. A chain of combinational operators is thus not free, it
///   merely charges its cycles in coarser steps -- and it is the *only* way a
///   floating-point spine can cover an odd number of cycles, as the operators
///   it does have (a multiplication of two or three cycles, an addition of six
///   or seven) are too coarse to land on every latency.
///
/// No attempt is made to hit the wanted latency *exactly*: there is no proof
/// that a chain realizing it exists, no backing off, and no getting stuck.
/// Instead the wanted latency is made merely *likely*, which is enough for a
/// statistic gathered over many programs and is drastically simpler:
/// * A spine operator is allowed only while what it costs is at most the
///   latency still to be covered, so the covered latency never overshoots.
///   Once 'remainingLatency' reaches zero no operator is left and the spine
///   must end. Note that a combinational operator often costs nothing at all,
///   in which case it makes no progress towards the wanted latency but does
///   towards the clock period the path it lands on must still meet; the spine
///   terminates on the delay budget rather than on the latency budget alone.
/// * Ending the spine is *always* legal, even with latency still to cover.
///   This is what guarantees the generator can never paint itself into a
///   corner, at the cost of the occasional spine that ends short of the wanted
///   latency (an integer spine realizes every latency exactly through one-cycle
///   array loads, so this mostly affects floating-point spines whose operators
///   are too coarse to land on some of them). The probability tables make an
///   early end a last resort: every operator that still fits outweighs it by
///   'SPINE_CONTINUE_WEIGHT', so the spine only ends early once every one of
///   them has been discarded.
///
/// The one-cycle array loads an integer spine needs are not left to chance
/// either: an array a spine may load from must have at least two elements, must
/// not be written anywhere in the program, and must have exactly the spine's
/// element type, and few enough programs happen to contain one that a spine
/// which had to find one would usually fail to. A spine may therefore *create*
/// the array it loads from (see 'discardArrayDimension'), which is what makes
/// every latency reachable rather than only the multiples of a multiplication's
/// latency.
///
/// Everything that hangs off the spine (the other operand of each of its
/// operators) stays a freely generated expression -- bar the scalar reads a
/// pinned spine rules out -- so programs keep their diversity: only one path
/// through each expression is prescribed. Because a
/// spine may need to be deeper than an expression would otherwise be allowed to
/// grow, the depth of everything hanging off it is limited separately (see the
/// constructor's 'maxOffSpineDepth'), which is what keeps a program's size
/// independent of the latency it is generated for.
///
/// Delay is only accounted for along the spine itself: the combinational paths
/// walked are the spine's own operators plus whatever comes with them (the
/// masking of an array index on it, and whatever the caller closes the spine
/// through, see 'startLatencyPath'). Delay elsewhere in the circuit is not
/// modeled, which is sound as long as buffer placement prefers to cut a path
/// that is not on a spine -- it can do so without costing any loop throughput,
/// whereas cutting a spine costs the very initiation interval it is optimizing.
/// Two approximations remain and both are deliberate: the combinational path is
/// cut greedily rather than as the MILP would place its buffers optimally, and
/// delays are looked up at the bitwidths the C program declares even though
/// '--handshake-optimize-bitwidths' may narrow an operator (and thereby speed
/// it up) before buffer placement sees it.
class SpineTypeSystem final
    : public TypeSystem<SpineTypingContext, SpineTypeSystem> {
public:
  /// Constructs a type system growing spines out of the operators the timing
  /// models in 'latencies' describe.
  ///
  /// 'targetPeriodNs' is the clock period, in nanoseconds, the generated
  /// program is compiled with. It is the budget a spine's combinational paths
  /// must fit in before buffer placement cuts them and charges a cycle for it
  /// (see 'advance'). Because it is also the period 'latencies' selects its
  /// operator implementations for, the two must agree, which the constructor
  /// asserts.
  ///
  /// 'maxOffSpineDepth' bounds the depth of everything hanging off a spine,
  /// while the generator's own (larger) expression depth limit is what still
  /// bounds the spine itself.
  SpineTypeSystem(Randomly &random, const SpineLatencyModel &latencies,
                  double targetPeriodNs, std::size_t maxOffSpineDepth)
      : random(random), latencies(latencies), targetPeriodNs(targetPeriodNs),
        maxOffSpineDepth(maxOffSpineDepth) {
    assert(targetPeriodNs == latencies.getTargetPeriodNs() &&
           "the period a path must meet is the period the operators on it were "
           "characterized for");
  }

  /// Returns whether a spine of 'latency' cycles can be grown out of a value of
  /// 'type' at all, i.e. whether some modeled operator of that type may follow
  /// the spine's root, given that 'initialDelayNs' already sits on the path
  /// that root drives. This is a far cry from proving the latency exactly
  /// realizable.
  ///
  /// One half of the interface a latency type system offers 'ExactIITypeSystem'
  /// (see that class); 'startLatencyPath' below is the other.
  bool canRealizeLatency(ast::PrimitiveType type, std::size_t latency,
                         double initialDelayNs) const {
    SpineState state{latency, initialDelayNs};
    for (ast::BinaryExpression::Op op : enumRange<ast::BinaryExpression::Op>())
      if (advance(state, latencies.getBinaryTiming(op, type)))
        return true;

    return advanceIntoArrayIndex(state, type).has_value() ||
           advance(state, latencies.getSelectTiming(type)).has_value();
  }

  /// Returns 'context' with a spine of 'latency' cycles started for a value of
  /// 'type'. The expression generated with the returned context is the spine's
  /// root; every operator between it and the spine's leaf is one this type
  /// system has attributed a cost to.
  ///
  /// 'terminal' pins the spine: it names the variable the spine must end in,
  /// and is what makes the expression depend on exactly that one variable (see
  /// the class comment). Pass an empty name to leave the spine unpinned, in
  /// which case it may end in whatever the generator draws.
  ///
  /// 'initialDelayNs' is the combinational delay already on the path the
  /// spine's root drives, i.e. of whatever the caller closes the spine through.
  /// It is charged to the spine like the delay of any operator on it.
  static SpineTypingContext startLatencyPath(SpineTypingContext context,
                                             ast::PrimitiveType type,
                                             std::size_t latency,
                                             llvm::StringRef terminal,
                                             double initialDelayNs) {
    context.spineType = type;
    context.remainingLatency = latency;
    context.spineDelayNs = initialDelayNs;
    context.terminal = terminal.str();
    return context;
  }

  bool discardScalarType(const ast::ScalarType &scalarType,
                         const SpineTypingContext &context) const {
    const auto *primitive = llvm::dyn_cast<ast::PrimitiveType>(scalarType);
    if (!primitive)
      return false;

    if (context.spineLoadArray)
      // The array of a spine load: its element type is the type of the value
      // that flows up the spine, so it must be exactly the (integer) spine
      // type.
      return !context.spineType || *primitive != *context.spineType;

    if (!context.spineType || context.spineType->isInteger())
      // Integer operators have the same latency at every bitwidth, and
      // 'DynamaticTypeSystem' already keeps the right-hand side of an integer
      // assignment free of floating-point scalars. There is nothing to pin
      // down.
      return false;

    // A spine's floating-point operators only have the latency attributed to
    // them if they operate on the spine's exact type: a different, wider
    // floating-point operand would promote the operator to that wider type, and
    // with it to a different latency. Only floating-point operands are a
    // problem, though: an integer operand is harmlessly converted to the
    // operator's floating-point type. Integer types must therefore stay
    // available, not least because 'DynamaticTypeSystem' forces some operands
    // (e.g. an array read's index) to be integers.
    return !primitive->isInteger() &&
           primitive->getType() != context.spineType->getType();
  }

  bool discardBinaryExpression(ast::BinaryExpression::Op op,
                               const SpineTypingContext &context) const {
    if (!context.remainingLatency)
      return isOffSpineDepthExhausted(context);

    return !advance(getSpineState(context),
                    latencies.getBinaryTiming(op, *context.spineType));
  }

  /// Discards unary expressions on a spine: the operators they lower to
  /// ('handshake.notop' for '~', a negation for '-') are not characterized in
  /// 'components.json', and '!' is a comparison against zero whose result is an
  /// 'int' regardless of the spine's type.
  bool discardUnaryExpression(ast::UnaryExpression::Op,
                              const SpineTypingContext &context) const {
    if (context.remainingLatency)
      return true;

    return isOffSpineDepthExhausted(context);
  }

  /// Discards cast expressions on a spine: a cast changes the type of its
  /// sub-expression, which would make the operators above it operate on a
  /// different type than the spine's and thus have a different latency.
  bool discardCastExpression(const SpineTypingContext &context) const {
    if (context.remainingLatency)
      return true;

    return isOffSpineDepthExhausted(context);
  }

  bool discardConditionalExpression(const SpineTypingContext &context) const {
    if (!context.remainingLatency)
      return isOffSpineDepthExhausted(context);

    // A spine passes through one of the two values of a conditional expression,
    // never through its condition: a condition is an implicit comparison
    // against zero whose result is an 'int' regardless of the spine's type.
    return !advance(getSpineState(context),
                    latencies.getSelectTiming(*context.spineType));
  }

  bool discardArrayReadExpression(const SpineTypingContext &context) const {
    if (!context.remainingLatency)
      return isOffSpineDepthExhausted(context);

    // A spine can only pass through an array read's index, never through the
    // array itself, as only the index is an expression.
    return !advanceIntoArrayIndex(getSpineState(context), *context.spineType);
  }

  // Note that these two are not 'const' as their default implementations in the
  // base class are not either.

  /// Discards a constant on a pinned spine: such a spine has to *reach* its
  /// terminal, so it may only end in a read of it.
  std::optional<ast::Constant>
  discardConstant(const ast::Constant &constant,
                  const SpineTypingContext &context) {
    if (context.remainingLatency && !context.terminal.empty())
      return std::nullopt;

    return Super::discardConstant(constant, context);
  }

  /// Keeps a pinned spine expression dependent on its terminal and on nothing
  /// else (see the class comment).
  bool discardExistingScalarParameter(const ast::ScalarParameter &parameter,
                                      const SpineTypingContext &context) {
    if (Super::discardExistingScalarParameter(parameter, context))
      return true;

    if (context.terminal.empty())
      // An unpinned spine expression may read whatever it likes; reading a
      // variable simply ends the spine.
      return false;

    if (context.remainingLatency)
      // On the spine, reading the terminal is what ends it, and it may end at
      // any remaining latency: ending early merely leaves the spine short of
      // the wanted latency.
      return parameter.getName() != context.terminal;

    // Off the spine but inside a pinned spine expression: read no scalar
    // variable at all. The terminal would form a second, shorter path to
    // itself, and any other variable would make the expression depend on more
    // than the one variable it promises to.
    return true;
  }

  /// Discards fresh variables anywhere within a pinned spine expression: the
  /// spine's leaf must read the (necessarily already existing) terminal, and
  /// the freely generated parts read no scalar variable at all.
  static bool
  discardFreshScalarParameter(const SpineTypingContext &context) {
    return !context.terminal.empty();
  }

  /// Minimum number of elements of an array a spine loads from. The spine is
  /// carried through the array's index, masked to the array's size, and a
  /// one-element array indexes as 'arr[x & 0] == arr[0]', a loop-invariant load
  /// that the frontend's LLVM optimizer hoists out of the loop. That severs the
  /// dependency the spine is made of, so its latency collapses. Two or more
  /// elements keep the load's address dependent on the spine.
  constexpr static std::size_t MIN_SPINE_LOAD_DIMENSION = 2;

  /// Discards an existing array chosen as an array read (on a spine or off it)
  /// or as the array an array assignment writes to. Enforces two things:
  /// * A spine load must not use a one-element array (see
  ///   'MIN_SPINE_LOAD_DIMENSION').
  /// * Spine-load arrays and written arrays are kept *function-wide disjoint*:
  ///   a spine load's array is never written anywhere. A spine load's modeled
  ///   latency assumes a memory controller, so its array must never be served
  ///   by an LSQ (which a read-and-written array would be), no matter where the
  ///   write is; a larger, unmodeled LSQ load latency would let the spine
  ///   overshoot its prescribed latency (see 'SpineLatencyModel').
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
    // have the spine's element type, see 'discardScalarType').
    return Super::discardExistingArrayParameter(parameter, context);
  }

  /// Widens a freshly created array to at least 'MIN_SPINE_LOAD_DIMENSION'
  /// elements when it is the array a spine loads from. The dimension the
  /// generator drew may be one, which would break the spine load; overriding it
  /// here is what lets a spine *create* the array it needs rather than depend
  /// on the program happening to contain a suitable one. That matters because a
  /// spine load is the only one-cycle step an integer spine has, and thus the
  /// only way it can realize a latency that is not a multiple of a
  /// multiplication's.
  ///
  /// Note that this is deliberately the only place the dimension is
  /// constrained: off a spine, arrays keep the dimensions the generator draws
  /// for them, and a one-element array remains a perfectly interesting thing to
  /// generate.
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
  getExistingArrayParameterTransferFns() override {
    return {
        /*output=*/
        OutputTransferFn<ast::ExistingArrayParameter, INPUT_DEPENDENCY>(
            [this](const ast::ExistingArrayParameter &node,
                   SpineTypingContext context) {
              if (context.spineLoadArray)
                spineLoadArrays.insert(node.getName().str());
              return context;
            }),
    };
  }

  /// Records a freshly created array picked as a spine load just like an
  /// existing one, so it is never written later either.
  TransferFnArray<ast::ArrayParameter>
  getFreshArrayParameterTransferFns() override {
    return {
        /*element type=*/copyFromInput<ast::ArrayParameter>(),
        /*dimension=*/copyFromInput<ast::ArrayParameter>(),
        /*output=*/
        OutputTransferFn<ast::ArrayParameter, INPUT_DEPENDENCY>(
            [this](const ast::ArrayParameter &node,
                   SpineTypingContext context) {
              if (context.spineLoadArray)
                spineLoadArrays.insert(node.getName().str());
              return context;
            }),
    };
  }

  /// Marks the array subelement as an assignment target (so a spine-load array
  /// is not chosen to be written) and records the written array function-wide
  /// (so a spine never loads from it).
  TransferFnArray<ast::ArrayAssignmentStatement>
  getArrayAssignmentStatementTransferFns() override {
    return {
        /*array parameter=*/
        TransferFn<ast::ArrayAssignmentStatement, INPUT_DEPENDENCY>(
            [](SpineTypingContext context) {
              // The array being selected is a write target: keep it off any
              // spine.
              context.isArrayAssignmentTarget = true;
              return context;
            }),
        // The flags of the index and the value come from the statement's own
        // input context, not the array parameter's (which carries
        // 'isArrayAssignmentTarget').
        /*index=*/copyFromInput<ast::ArrayAssignmentStatement>(),
        /*value=*/copyFromInput<ast::ArrayAssignmentStatement>(),
        /*output=*/
        OutputTransferFn<ast::ArrayAssignmentStatement, INPUT_DEPENDENCY>(
            [this](const ast::ArrayAssignmentStatement &node,
                   SpineTypingContext context) {
              // Record the written array function-wide, so no spine ever loads
              // from it (a spine load must stay on a memory controller).
              writtenArrays.insert(node.getArrayParameter().str());
              return context;
            }),
    };
  }

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override {
    // Which of the two operands a spine continues into is drawn once per binary
    // expression, as the transfer functions of both operands must agree on it.
    bool spineIntoLhs = random.getBool();

    auto operandTransferFn = [&](bool carriesSpine) {
      return TransferFn<ast::BinaryExpression, INPUT_DEPENDENCY>(
          [this, op, carriesSpine](SpineTypingContext context) {
            std::optional<SpineState> state;
            if (context.remainingLatency && carriesSpine)
              // The operator is known to be usable here: an expression on a
              // spine is otherwise discarded by 'discardBinaryExpression'.
              state =
                  advance(getSpineState(context),
                          latencies.getBinaryTiming(op, *context.spineType));

            return descend(std::move(context), state);
          });
    };

    return {
        /*lhs=*/operandTransferFn(spineIntoLhs),
        /*rhs=*/operandTransferFn(!spineIntoLhs),
        /*output=*/copyInputToOutput<ast::BinaryExpression>(),
    };
  }

  TransferFnArray<ast::UnaryExpression>
  getUnaryExpressionTransferFns(ast::UnaryExpression::Op) override {
    return {
        // Unary expressions never carry a spine (see 'discardUnaryExpression'),
        // so the operand is always the root of a freely generated expression.
        /*operand=*/
        TransferFn<ast::UnaryExpression, INPUT_DEPENDENCY>(
            [](SpineTypingContext context) {
              return descend(std::move(context), /*state=*/std::nullopt);
            }),
        /*output=*/copyInputToOutput<ast::UnaryExpression>(),
    };
  }

  TransferFnArray<ast::CastExpression> getCastExpressionTransferFns() override {
    return {
        /*target type=*/copyFromInput<ast::CastExpression>(),
        // Cast expressions never carry a spine (see 'discardCastExpression'),
        // so the operand is always the root of a freely generated expression.
        /*operand=*/
        TransferFn<ast::CastExpression, INPUT_DEPENDENCY>(
            [](SpineTypingContext context) {
              return descend(std::move(context), /*state=*/std::nullopt);
            }),
        /*output=*/copyInputToOutput<ast::CastExpression>(),
    };
  }

  TransferFnArray<ast::ConditionalExpression>
  getConditionalExpressionTransferFns() override {
    // Which of the two values a spine continues into is drawn once per
    // conditional expression, as the transfer functions of both must agree on
    // it.
    bool spineIntoTrueVal = random.getBool();

    auto valueTransferFn = [&](bool carriesSpine) {
      return TransferFn<ast::ConditionalExpression, INPUT_DEPENDENCY>(
          [this, carriesSpine](SpineTypingContext context) {
            std::optional<SpineState> state;
            if (context.remainingLatency && carriesSpine)
              state = advance(getSpineState(context),
                              latencies.getSelectTiming(*context.spineType));

            return descend(std::move(context), state);
          });
    };

    return {
        /*condition=*/
        TransferFn<ast::ConditionalExpression, INPUT_DEPENDENCY>(
            [](SpineTypingContext context) {
              return descend(std::move(context), /*state=*/std::nullopt);
            }),
        /*true value=*/valueTransferFn(spineIntoTrueVal),
        /*false value=*/valueTransferFn(!spineIntoTrueVal),
        /*output=*/copyInputToOutput<ast::ConditionalExpression>(),
    };
  }

  /// Threads the spine into an array read's index (see the class comment).
  TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override {
    return {
        /*array parameter=*/
        TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
            [](SpineTypingContext context) {
              // The array itself hangs off the spine. If the read is on the
              // spine (its index carries it) the loaded value flows up the
              // spine, so its element type must match the spine's.
              bool onSpine = context.remainingLatency.has_value();
              context = descend(std::move(context), /*state=*/std::nullopt);
              context.spineLoadArray = onSpine;
              return context;
            }),
        /*index=*/
        TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
            [this](SpineTypingContext context) {
              std::optional<SpineState> state;
              if (context.remainingLatency)
                // A spine only ever reaches an index if it is of integer type,
                // in which case no floating-point type is pinned.
                state = advanceIntoArrayIndex(getSpineState(context),
                                              *context.spineType);

              return descend(std::move(context), state);
            }),
        /*output=*/copyInputToOutput<ast::ArrayReadExpression>(),
    };
  }

  /// On a spine that still has latency to cover, every expression that can
  /// continue it is preferred over the leaf that ends it. Ending the spine
  /// stays legal at the default weight -- it is what guarantees the generator
  /// can never paint itself into a corner -- but is thereby tried only once
  /// every operator that would make progress has been discarded, rather than
  /// competing with them on equal terms. Among the operators themselves the
  /// pipelined ones are preferred over the combinational ones, which have to be
  /// repeated to be worth a cycle (see 'SPINE_PIPELINED_WEIGHT').
  ProbabilityTable<AbstractTypeSystem::ExpressionKey>
  getExpressionProbabilityTable(const SpineTypingContext &context) const {
    ProbabilityTable<AbstractTypeSystem::ExpressionKey> table;
    // Off a spine but inside a pinned spine expression, encourage array reads:
    // they are the encouraged leaf of the freely generated parts, which read no
    // scalar variable at all (see 'discardExistingScalarParameter' and
    // 'ARRAY_READ_WEIGHT').
    if (!context.terminal.empty() && !context.remainingLatency)
      table[ast::ArrayReadExpression::Tag{}] = ARRAY_READ_WEIGHT;

    if (!context.remainingLatency || *context.remainingLatency == 0)
      return table;

    SpineState state = getSpineState(context);
    auto weightOf = [&](std::optional<SpineNodeTiming> timing,
                        bool usable) -> std::size_t {
      if (!usable)
        return 1;
      if (timing->latency > 0)
        return SPINE_CONTINUE_WEIGHT * SPINE_PIPELINED_WEIGHT;
      return SPINE_CONTINUE_WEIGHT;
    };
    auto weigh = [&](std::optional<SpineNodeTiming> timing) {
      return weightOf(timing, advance(state, timing).has_value());
    };

    for (ast::BinaryExpression::Op op : enumRange<ast::BinaryExpression::Op>())
      table[op] *= weigh(latencies.getBinaryTiming(op, *context.spineType));
    // An array read is weighed on the whole step a spine takes through it, mask
    // included, rather than on the load alone (see 'advanceIntoArrayIndex').
    std::optional<SpineNodeTiming> arrayRead =
        latencies.getArrayReadTiming(*context.spineType);
    table[ast::ArrayReadExpression::Tag{}] *=
        weightOf(arrayRead,
                 advanceIntoArrayIndex(state, *context.spineType).has_value());
    table[ast::ConditionalExpression::Tag{}] *=
        weigh(latencies.getSelectTiming(*context.spineType));

    return table;
  }

protected:
  /// Returns whether an expression off a spine has grown as deep as it may.
  bool isOffSpineDepthExhausted(const SpineTypingContext &context) const {
    return context.offSpineDepth >= maxOffSpineDepth;
  }

private:
  /// Weight, relative to the default, given to array reads off a spine but
  /// inside a pinned spine expression, where it makes them the encouraged leaf
  /// of the freely generated parts (which read no scalar variable at all).
  ///
  /// Deliberately not applied on a spine: it used to be, back when a spine load
  /// usually had no array it could legally use and the weight was really
  /// compensating for how often it was discarded. Now that a spine can create
  /// the array it loads from, the same weight would make almost every step of
  /// an integer spine a load and leave it with no multiplications at all --
  /// which are the very operators the '--resource-sharing' target this exists
  /// for wants to see shared. The continuation weights below are all a spine
  /// needs.
  constexpr static std::size_t ARRAY_READ_WEIGHT = 16;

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
  /// route keeps a spine's expression from growing several times deeper than
  /// the latency it realizes, and thereby keeps programs from growing with it.
  ///
  /// This is a preference, not a restriction: where no pipelined operator fits
  /// the latency still to be covered -- which is the situation a floating-point
  /// spine needing an odd number of cycles is in -- the combinational ones are
  /// all that is left and still comfortably outweigh ending the spine early.
  constexpr static std::size_t SPINE_PIPELINED_WEIGHT = 64;

  /// How far along a spine is: the latency, in cycles, still to be covered
  /// before it must end, and the combinational delay already on the path the
  /// next operator will drive.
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
  advance(SpineState state, std::optional<SpineNodeTiming> timing) const {
    // Nothing may be appended to a spine that has covered its latency: it has
    // to end. Note that this is what keeps a run of combinational operators,
    // which need not cost anything at all, from growing past the wanted
    // latency.
    if (!timing || state.remainingLatency == 0)
      return std::nullopt;

    if (timing->latency > 0) {
      // A pipelined operator costs its latency and registers its output, so the
      // operand it continues into starts a combinational path of its own.
      if (timing->latency > state.remainingLatency)
        return std::nullopt;

      return SpineState{state.remainingLatency - timing->latency, 0.0};
    }

    // A combinational operator instead extends the path it drives by its own
    // delay. While the extended path still meets the clock period it costs the
    // spine nothing.
    double extended = state.delayNs + timing->dataDelayNs;
    if (extended <= targetPeriodNs)
      return SpineState{state.remainingLatency, extended};

    // Once it does not, buffer placement has to cut the path, which registers
    // it and costs the spine the one cycle a buffer adds. The cut goes on the
    // operator's *output*, as everything above it was already known to meet the
    // period, so the operand it continues into starts from the operator's own
    // delay alone. An operator no cut can help -- one whose delay exceeds the
    // period by itself -- is rejected rather than modeled as if a single buffer
    // sufficed.
    if (timing->dataDelayNs > targetPeriodNs)
      return std::nullopt;

    return SpineState{state.remainingLatency - 1, timing->dataDelayNs};
  }

  /// Returns the state a spine in 'state' reaches by passing through a
  /// combinational operator it did not choose but that comes with a node it
  /// did (an array read's index mask). Such an operator is on the path either
  /// way, so unlike in 'advance' it may extend a spine that has just covered
  /// its last cycle. It is rejected only if the path it lands on would have to
  /// be cut after all, as that cycle is one the spine has no budget left for.
  std::optional<SpineState> extendPath(SpineState state,
                                       SpineNodeTiming timing) const {
    assert(timing.latency == 0 &&
           "only a combinational operator extends a path");

    double extended = state.delayNs + timing.dataDelayNs;
    if (extended <= targetPeriodNs)
      return SpineState{state.remainingLatency, extended};

    // The path has to be cut after all, which costs a cycle the spine may not
    // have; from here on the operator is no different from a chosen one.
    return advance(state, timing);
  }

  /// Returns the state a spine in 'state' reaches by continuing into the
  /// *index* of an array read, which passes through the mask the generator
  /// wraps every index in before it reaches the load itself (see
  /// 'SpineLatencyModel::getArrayIndexMaskTiming'). Returns none if a spine may
  /// not continue there.
  std::optional<SpineState>
  advanceIntoArrayIndex(SpineState state, ast::PrimitiveType type) const {
    std::optional<SpineState> load =
        advance(state, latencies.getArrayReadTiming(type));
    if (!load)
      return std::nullopt;

    // The index does not drive the load directly: it is masked into the array's
    // bounds first, and that mask sits on the spine like any other
    // combinational operator.
    return extendPath(*load, latencies.getArrayIndexMaskTiming());
  }

  /// Returns the context of a subelement of the expression 'context' belongs
  /// to. 'state' is the state the spine continues into the subelement with, or
  /// none if the subelement hangs off the spine -- which every subelement of an
  /// expression that is not itself on a spine does, as do the subelements that
  /// are not expressions at all (an array read's array).
  static SpineTypingContext descend(SpineTypingContext context,
                               std::optional<SpineState> state) {
    if (!context.remainingLatency) {
      context.offSpineDepth++;
      return context;
    }

    if (!state) {
      // The subelement hangs off the spine: it is the root of a freely
      // generated expression and its depth is counted from here. The spine's
      // type is kept so the freely generated part still knows it is inside a
      // spine expression (see 'discardScalarType').
      context.remainingLatency.reset();
      context.offSpineDepth = 0;
      return context;
    }

    context.remainingLatency = state->remainingLatency;
    context.spineDelayNs = state->delayNs;
    return context;
  }

  Randomly &random;
  const SpineLatencyModel &latencies;
  double targetPeriodNs;
  std::size_t maxOffSpineDepth;

  /// Names of the arrays a spine loads from and of the arrays an array
  /// assignment writes to *anywhere* in the program. Kept function-wide
  /// disjoint so a spine load never sits on an array behind an LSQ (see
  /// 'discardExistingArrayParameter'); each is consulted when picking the
  /// other's array and grown as they are generated.
  std::set<std::string> spineLoadArrays;
  std::set<std::string> writtenArrays;
};

} // namespace dynamatic::gen

#endif
