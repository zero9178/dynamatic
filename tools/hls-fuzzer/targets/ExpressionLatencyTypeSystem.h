#ifndef HLS_FUZZER_TARGETS_EXPRESSIONLATENCYTYPESYSTEM
#define HLS_FUZZER_TARGETS_EXPRESSIONLATENCYTYPESYSTEM

#include "LatencyPlan.h"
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

/// Typing context of the 'ExpressionLatencyTypeSystem', i.e. the state it keeps
/// about the expression whose latency it is realizing.
struct ExpressionLatencyTypingContext {
  /// Type every operator realizing the latency operates on, set for as long as
  /// an AST node within such an expression is being generated (on its path or
  /// off it). Pinning it is what makes the latency predictable: an operator of
  /// a different type would have a different latency than the one planned for
  /// it.
  std::optional<ast::PrimitiveType> pathType;
  /// Set if and only if the expression being generated is on the path, in which
  /// case it holds the operators still to be placed between here and the path's
  /// leaf (see 'LatencyPlan').
  std::optional<LatencyPlan> plan;
  /// Combinational delay, in nanoseconds, already on the path the expression
  /// being generated drives: the delay of the operators between here and the
  /// closest register on the way to the expression's root. Meaningful only
  /// while on the path (i.e. while 'plan' is set), where it is what decides
  /// when buffer placement has to cut that path and thereby place one of the
  /// plan's one-cycle steps (see 'ExpressionLatencyTypeSystem::advance').
  double pathDelayNs = 0.0;
  /// Number of expressions between the expression being generated and the
  /// closest enclosing expression that is not part of a planned path, i.e. how
  /// deep it is within a freely generated expression. Meaningless while on the
  /// path.
  std::size_t offPathDepth = 0;
  /// Set while generating the array (not the index) of an array read that is
  /// itself on the path: the loaded value flows up the path, so the array's
  /// element type must match the path's.
  bool pathLoadArray = false;
  /// Set while selecting the array an array assignment writes to. This is what
  /// keeps written arrays and the arrays a path loads from disjoint (see
  /// 'discardExistingArrayParameter').
  bool isArrayAssignmentTarget = false;
  /// Name of the variable the path must end in, or empty if it may end in
  /// whatever the generator draws. Set for as long as an AST node within a
  /// *pinned* expression is being generated, on the path or off it (see
  /// 'ExpressionLatencyTypeSystem::startLatencyPath').
  std::string terminal;
};

/// Type system building an expression of a chosen latency, by planning which
/// operators it is to contain before generating it and then letting the
/// generator place them.
///
/// It is an alternative to 'SpineTypeSystem', which realizes the same thing the
/// other way around: that one grows a path operator by operator and subtracts
/// what each of them costs from a remaining budget, taking whatever fits and
/// accepting whatever latency it lands on. Here the whole composition is
/// decided up front by 'LatencyPlanner' -- as an integer program whose distance
/// to the wanted latency is minimized, see that class -- and generation is left
/// with nothing but realizing it:
/// * The plan is a multiset of *latencies*, never of operators. An operator may
///   be placed on the path if and only if the plan still asks for one of its
///   latency, so which of two equally long operators realizes a step is
///   entirely the generator's choice and the programs stay as diverse as the
///   ones an unplanned path produces.
/// * Because a best plan is committed to before anything is generated, the
///   latency an expression is *asked* for is the closest to the wanted one that
///   the modeled operators can be composed to at all, rather than whatever a
///   greedy walk happens to leave over.
///
/// What the plan buys in exactness it gives up in freedom, and the trade is not
/// obviously a good one: a greedy walk may take any operator that still fits
/// the latency left to cover, whereas here only an operator of a latency the
/// plan still asks for will do. Where that operator cannot be generated -- an
/// array read needs an array it is allowed to read, a combinational cut a chain
/// of operators the expression may still grow deep enough for -- a greedy walk
/// substitutes another operator and lands on the wanted latency anyway, while a
/// planned expression has to end short of it. That is what the planner's depth
/// constraint and its weighted draw are there to avoid (see 'LatencyPlanner'):
/// both push a plan towards the operators that can always be placed.
///
/// The expression may be *pinned* to a terminal: the name of the variable its
/// path has to end in (see 'startLatencyPath'). A pinned expression then
/// reads the terminal exactly once, at the path's leaf, which is what makes it
/// usable as a self-contained dependency of a known length -- a loop-carried
/// recurrence being the reason this type system exists. Everything hanging off
/// such an expression may read any *other* variable: within the loop the
/// recurrence belongs to, a variable that is read and not written carries no
/// dependency from one iteration to the next, so an operand reading it is
/// available as early as a constant is (whoever pins the expression is
/// responsible for that disjointness; see 'LoopDependencyTypeSystem'). An
/// unpinned expression promises only the latency and ends in whatever the
/// generator draws.
///
/// Nothing here knows what the expression is built *for*: where such
/// expressions start, what they close through and what their terminal is are
/// all decided by whoever this type system is conjoined with (see
/// 'ExactIITypeSystem', which starts one for every scalar assignment in an
/// innermost loop and pins it to the assignment's own target).
///
/// The latency comes from two sources, and both the plan and its realization
/// account for both:
/// * The latency of the pipelined operators on the path, which is what the term
///   usually means.
/// * The cycles buffer placement adds to it. The FPGA20 algorithm the generated
///   programs are compiled with does not only balance latency, it also has to
///   meet the clock period: it sums the combinational delay along every path
///   and places a buffer once that sum would exceed the period. A buffer
///   registers the path and therefore costs a cycle exactly like a pipeline
///   register does. A chain of combinational operators is thus not free, it
///   merely charges its cycle at the end -- and it is the *only* way a
///   floating-point expression can cover an odd number of cycles, as the
///   operators it does have (a multiplication of two or three cycles, an
///   addition of six or seven) are too coarse to land on every latency.
///
/// A planned step is therefore placed in one of two ways, and 'advance' is the
/// single place that decides both: a pipelined operator places the step of its
/// own latency, and a combinational operator places a one-cycle step exactly
/// when it is the one whose delay pushes the path over the clock period. A
/// combinational operator that does not is free -- it makes no progress through
/// the plan but does towards the cut that will -- and stays legal, so that a
/// chain long enough to be cut can be grown in the first place.
///
/// Ending the expression is *always* legal, even with steps left to place. That
/// is what guarantees the generator can never paint itself into a corner: the
/// plan fits the expression depth the generator may grow to, but nothing forces
/// the generator to realize each step as cheaply as the planner assumed it
/// could, so it may still run out of depth. The probability tables make an
/// early end a last resort: every operator that still places a step outweighs
/// it by 'CONTINUE_WEIGHT', so the expression only ends early once every one of
/// them has been discarded.
///
/// The one-cycle array loads an integer expression needs are not left to chance
/// either: an array a path may load from must have at least two elements, must
/// not be written anywhere in the program, and must have exactly the path's
/// element type, and few enough programs happen to contain one that a path
/// which had to find one would usually fail to. A path may therefore *create*
/// the array it loads from (see 'discardArrayDimension').
///
/// Everything that hangs off the path (the other operand of each of its
/// operators) stays a freely generated expression -- bar the reads of the
/// terminal a pinned expression rules out -- so programs keep their diversity:
/// only one path through each expression is prescribed. Because that path may
/// need to be deeper than an expression would otherwise be allowed to grow, the
/// depth of everything hanging off it is limited separately (see the
/// constructor's 'maxOffPathDepth'), which is what keeps a program's size
/// independent of the latency it is generated for.
///
/// Delay is only accounted for along the path itself: the combinational paths
/// walked are its own operators plus whatever comes with them (the masking of
/// an array index on it, and whatever the caller closes the path through, see
/// 'startLatencyPath'). Delay elsewhere in the circuit is not modeled, which is
/// sound as long as buffer placement prefers to cut a path that is not a
/// planned one -- it can do so without costing any loop throughput, whereas
/// cutting a planned path costs the very initiation interval it is optimizing.
/// Two approximations remain and both are deliberate: the combinational path is
/// cut greedily rather than as the MILP would place its buffers optimally, and
/// delays are looked up at the bitwidths the C program declares even though
/// '--handshake-optimize-bitwidths' may narrow an operator (and thereby speed
/// it up) before buffer placement sees it.
class ExpressionLatencyTypeSystem final
    : public TypeSystem<ExpressionLatencyTypingContext,
                        ExpressionLatencyTypeSystem> {
public:
  /// Constructs a type system building expressions out of the operators the
  /// timing models in 'latencies' describe.
  ///
  /// 'targetPeriodNs' is the clock period, in nanoseconds, the generated
  /// program is compiled with. It is the budget a planned path's combinational
  /// paths must fit in before buffer placement cuts them and thereby places a
  /// one-cycle step (see 'advance'). Because it is also the period 'latencies'
  /// selects its operator implementations for, the two must agree, which the
  /// constructor asserts.
  ///
  /// 'maxOffPathDepth' bounds the depth of everything hanging off a planned
  /// path, while 'maxPathDepth' -- the generator's own, larger, expression
  /// depth limit -- is what bounds the path itself and is therefore the budget
  /// the planner has to fit its operators in.
  ExpressionLatencyTypeSystem(Randomly &random,
                              const SpineLatencyModel &latencies,
                              double targetPeriodNs,
                              std::size_t maxOffPathDepth,
                              std::size_t maxPathDepth)
      : random(random), latencies(latencies), targetPeriodNs(targetPeriodNs),
        maxOffPathDepth(maxOffPathDepth),
        planner(latencies, targetPeriodNs, maxPathDepth) {
    assert(targetPeriodNs == latencies.getTargetPeriodNs() &&
           "the period a path must meet is the period the operators on it were "
           "characterized for");
  }

  /// Returns whether an expression of 'latency' cycles is worth planning for a
  /// value of 'type' at all, i.e. whether the operators of that type can be
  /// composed to anything closer to it than the empty expression is.
  ///
  /// The delay already on the path the expression's root drives is
  /// deliberately not consulted -- and its parameter therefore unnamed -- as it
  /// decides how long the first combinational chain of the expression is, never
  /// which latencies its operators can be composed to.
  ///
  /// One half of the interface a latency type system offers 'ExactIITypeSystem'
  /// (see that class); 'startLatencyPath' below is the other.
  bool canRealizeLatency(ast::PrimitiveType type, std::size_t latency,
                         double /*initialDelayNs*/) const {
    return planner.getRealizableLatency(type, latency) > 0;
  }

  /// Returns 'context' with an expression of about 'latency' cycles planned for
  /// a value of 'type'. The expression generated with the returned context is
  /// the path's root; every operator between it and the path's leaf places one
  /// of the planned steps.
  ///
  /// 'terminal' pins the expression: it names the variable the path must end
  /// in, and is what makes the expression depend on exactly that one variable
  /// (see the class comment). Pass an empty name to leave it unpinned, in which
  /// case the path may end in whatever the generator draws.
  ///
  /// 'initialDelayNs' is the combinational delay already on the path the root
  /// drives, i.e. of whatever the caller closes the expression through. It is
  /// charged like the delay of any operator on the path.
  ExpressionLatencyTypingContext
  startLatencyPath(ExpressionLatencyTypingContext context,
                   ast::PrimitiveType type, std::size_t latency,
                   llvm::StringRef terminal, double initialDelayNs) {
    context.pathType = type;
    context.plan = planner.plan(random, type, latency);
    context.pathDelayNs = initialDelayNs;
    context.terminal = terminal.str();
    return context;
  }

  bool discardScalarType(const ast::ScalarType &scalarType,
                         const ExpressionLatencyTypingContext &context) const {
    const auto *primitive = llvm::dyn_cast<ast::PrimitiveType>(scalarType);
    if (!primitive)
      return false;

    if (context.pathLoadArray)
      // The array of a load on the path: its element type is the type of the
      // value that flows up the path, so it must be exactly the (integer) path
      // type.
      return !context.pathType || *primitive != *context.pathType;

    if (!context.pathType || context.pathType->isInteger())
      // Integer operators have the same latency at every bitwidth, and
      // 'DynamaticTypeSystem' already keeps the right-hand side of an integer
      // assignment free of floating-point scalars. There is nothing to pin
      // down.
      return false;

    // A planned floating-point operator only has the latency it was planned
    // with if it operates on the expression's exact type: a different, wider
    // floating-point operand would promote the operator to that wider type, and
    // with it to a different latency. Only floating-point operands are a
    // problem, though: an integer operand is harmlessly converted to the
    // operator's floating-point type. Integer types must therefore stay
    // available, not least because 'DynamaticTypeSystem' forces some operands
    // (e.g. an array read's index) to be integers.
    return !primitive->isInteger() &&
           primitive->getType() != context.pathType->getType();
  }

  bool
  discardBinaryExpression(ast::BinaryExpression::Op op,
                          const ExpressionLatencyTypingContext &context) const {
    if (!context.plan)
      return isOffPathDepthExhausted(context);

    return !advance(getPathState(context),
                    latencies.getBinaryTiming(op, *context.pathType));
  }

  /// Discards unary expressions on a planned path: the operators they lower to
  /// ('handshake.notop' for '~', a negation for '-') are not characterized in
  /// 'components.json', and '!' is a comparison against zero whose result is an
  /// 'int' regardless of the expression's type.
  bool
  discardUnaryExpression(ast::UnaryExpression::Op,
                         const ExpressionLatencyTypingContext &context) const {
    if (context.plan)
      return true;

    return isOffPathDepthExhausted(context);
  }

  /// Discards cast expressions on a planned path: a cast changes the type of
  /// its sub-expression, which would make the operators above it operate on a
  /// different type than the one they were planned for and thus have a
  /// different latency.
  bool
  discardCastExpression(const ExpressionLatencyTypingContext &context) const {
    if (context.plan)
      return true;

    return isOffPathDepthExhausted(context);
  }

  bool discardConditionalExpression(
      const ExpressionLatencyTypingContext &context) const {
    if (!context.plan)
      return isOffPathDepthExhausted(context);

    // A path passes through one of the two values of a conditional expression,
    // never through its condition: a condition is an implicit comparison
    // against zero whose result is an 'int' regardless of the expression's
    // type.
    return !advance(getPathState(context),
                    latencies.getSelectTiming(*context.pathType));
  }

  bool discardArrayReadExpression(
      const ExpressionLatencyTypingContext &context) const {
    if (!context.plan)
      return isOffPathDepthExhausted(context);

    // A path can only pass through an array read's index, never through the
    // array itself, as only the index is an expression.
    return !advanceIntoArrayIndex(getPathState(context), *context.pathType);
  }

  // Note that these two are not 'const' as their default implementations in the
  // base class are not either.

  /// Discards a constant on a pinned path: such a path has to *reach* its
  /// terminal, so it may only end in a read of it.
  std::optional<ast::Constant>
  discardConstant(const ast::Constant &constant,
                  const ExpressionLatencyTypingContext &context) {
    if (context.plan && !context.terminal.empty())
      return std::nullopt;

    return Super::discardConstant(constant, context);
  }

  /// Keeps the *path* of a pinned expression dependent on its terminal and on
  /// nothing else (see the class comment).
  bool discardExistingScalarParameter(
      const ast::ScalarParameter &parameter,
      const ExpressionLatencyTypingContext &context) {
    if (Super::discardExistingScalarParameter(parameter, context))
      return true;

    if (context.terminal.empty())
      // An unpinned expression may read whatever it likes; reading a variable
      // simply ends its path.
      return false;

    if (context.plan)
      // On the path, reading the terminal is what ends it, and it may end with
      // any number of steps left: ending early merely leaves the expression
      // short of the planned latency.
      return parameter.getName() != context.terminal;

    // Off the path but inside a pinned expression: any variable but the
    // terminal may be read. Reading the terminal again would give it a second
    // path to itself, of a length nothing here planned, whereas any other
    // variable is one the enclosing loop does not write -- the
    // 'LoopDependencyTypeSystem' is what guarantees that, and a variable the
    // loop only reads carries no dependency from one iteration to the next.
    //
    // The one variable that changes per iteration and may still be read here is
    // the loop's own iteration variable, which the dependency type system
    // tracks as read rather than written. Reading it is harmless all the same:
    // it puts the counter's recurrence *into* the expression rather than around
    // it, so no cycle longer than the planned one is closed.
    return parameter.getName() == context.terminal;
  }

  /// Discards fresh variables on the path of a pinned expression: its leaf must
  /// read the (necessarily already existing) terminal. Off the path a fresh
  /// variable is a fresh kernel parameter, which the loop by construction only
  /// reads, so it is as good an operand as an existing one -- and a better one
  /// for what an operand is needed for here, being opaque to the compiler in a
  /// way no expression the generator writes down can be.
  static bool
  discardFreshScalarParameter(const ExpressionLatencyTypingContext &context) {
    return !context.terminal.empty() && context.plan.has_value();
  }

  /// Minimum number of elements of an array a planned path loads from. The path
  /// is carried through the array's index, masked to the array's size, and a
  /// one-element array indexes as 'arr[x & 0] == arr[0]', a loop-invariant load
  /// that the frontend's LLVM optimizer hoists out of the loop. That severs the
  /// dependency the path is made of, so its latency collapses. Two or more
  /// elements keep the load's address dependent on the path.
  constexpr static std::size_t MIN_PATH_LOAD_DIMENSION = 2;

  /// Discards an existing array chosen as an array read (on a planned path or
  /// off it) or as the array an array assignment writes to. Enforces two
  /// things:
  /// * A load on a path must not use a one-element array (see
  ///   'MIN_PATH_LOAD_DIMENSION').
  /// * The arrays paths load from and the arrays that are written are kept
  ///   *function-wide disjoint*: a path's load is never on an array that is
  ///   written anywhere. Its planned latency assumes a memory controller, so
  ///   its array must never be served by an LSQ (which a read-and-written array
  ///   would be), no matter where the write is; a larger, unmodeled LSQ load
  ///   latency would let the expression overshoot its planned latency (see
  ///   'SpineLatencyModel').
  bool
  discardExistingArrayParameter(const ast::ArrayParameter &parameter,
                                const ExpressionLatencyTypingContext &context) {
    std::string name = parameter.getName().str();
    if (context.pathLoadArray &&
        (parameter.getDimension() < MIN_PATH_LOAD_DIMENSION ||
         writtenArrays.count(name)))
      return true;
    if (context.isArrayAssignmentTarget && pathLoadArrays.count(name))
      return true;
    // Preserve the base class' element-type check (a path load's array must
    // have the path's element type, see 'discardScalarType').
    return Super::discardExistingArrayParameter(parameter, context);
  }

  /// Widens a freshly created array to at least 'MIN_PATH_LOAD_DIMENSION'
  /// elements when it is the array a planned path loads from. The dimension the
  /// generator drew may be one, which would break the load; overriding it here
  /// is what lets a path *create* the array it needs rather than depend on the
  /// program happening to contain a suitable one. That matters because a load
  /// is the only one-cycle step an integer expression can place without a whole
  /// chain of combinational operators.
  ///
  /// Note that this is deliberately the only place the dimension is
  /// constrained: off a path, arrays keep the dimensions the generator draws
  /// for them, and a one-element array remains a perfectly interesting thing to
  /// generate.
  static std::optional<std::size_t>
  discardArrayDimension(std::size_t dimension,
                        const ExpressionLatencyTypingContext &context) {
    if (!context.pathLoadArray)
      return dimension;

    return std::max(dimension, MIN_PATH_LOAD_DIMENSION);
  }

  /// Records, once an array is picked as the array a path loads from, that it
  /// must not later be written anywhere (see
  /// 'discardExistingArrayParameter').
  TransferFnArray<ast::ExistingArrayParameter>
  getExistingArrayParameterTransferFns() override {
    return {
        /*output=*/
        OutputTransferFn<ast::ExistingArrayParameter, INPUT_DEPENDENCY>(
            [this](const ast::ExistingArrayParameter &node,
                   ExpressionLatencyTypingContext context) {
              if (context.pathLoadArray)
                pathLoadArrays.insert(node.getName().str());
              return context;
            }),
    };
  }

  /// Records a freshly created array picked as a path's load just like an
  /// existing one, so it is never written later either.
  TransferFnArray<ast::ArrayParameter>
  getFreshArrayParameterTransferFns() override {
    return {
        /*element type=*/copyFromInput<ast::ArrayParameter>(),
        /*dimension=*/copyFromInput<ast::ArrayParameter>(),
        /*output=*/
        OutputTransferFn<ast::ArrayParameter, INPUT_DEPENDENCY>(
            [this](const ast::ArrayParameter &node,
                   ExpressionLatencyTypingContext context) {
              if (context.pathLoadArray)
                pathLoadArrays.insert(node.getName().str());
              return context;
            }),
    };
  }

  /// Marks the array subelement as an assignment target (so an array a path
  /// loads from is not chosen to be written) and records the written array
  /// function-wide (so no path ever loads from it).
  TransferFnArray<ast::ArrayAssignmentStatement>
  getArrayAssignmentStatementTransferFns() override {
    return {
        /*array parameter=*/
        TransferFn<ast::ArrayAssignmentStatement, INPUT_DEPENDENCY>(
            [](ExpressionLatencyTypingContext context) {
              // The array being selected is a write target: keep it off any
              // planned path.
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
                   ExpressionLatencyTypingContext context) {
              // Record the written array function-wide, so no path ever loads
              // from it (such a load must stay on a memory controller).
              writtenArrays.insert(node.getArrayParameter().str());
              return context;
            }),
    };
  }

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override {
    // Which of the two operands the path continues into is drawn once per
    // binary expression, as the transfer functions of both operands must agree
    // on it.
    bool pathIntoLhs = random.getBool();

    auto operandTransferFn = [&](bool carriesPath) {
      return TransferFn<ast::BinaryExpression, INPUT_DEPENDENCY>(
          [this, op, carriesPath](ExpressionLatencyTypingContext context) {
            std::optional<PathState> state;
            if (context.plan && carriesPath)
              // The operator is known to be usable here: an expression on a
              // path is otherwise discarded by 'discardBinaryExpression'.
              state = advance(getPathState(context),
                              latencies.getBinaryTiming(op, *context.pathType));

            return descend(std::move(context), std::move(state));
          });
    };

    return {
        /*lhs=*/operandTransferFn(pathIntoLhs),
        /*rhs=*/operandTransferFn(!pathIntoLhs),
        /*output=*/copyInputToOutput<ast::BinaryExpression>(),
    };
  }

  TransferFnArray<ast::UnaryExpression>
  getUnaryExpressionTransferFns(ast::UnaryExpression::Op) override {
    return {
        // Unary expressions never carry a path (see
        // 'discardUnaryExpression'), so the operand is always the root of a
        // freely generated expression.
        /*operand=*/
        TransferFn<ast::UnaryExpression, INPUT_DEPENDENCY>(
            [](ExpressionLatencyTypingContext context) {
              return descend(std::move(context), /*state=*/std::nullopt);
            }),
        /*output=*/copyInputToOutput<ast::UnaryExpression>(),
    };
  }

  TransferFnArray<ast::CastExpression> getCastExpressionTransferFns() override {
    return {
        /*target type=*/copyFromInput<ast::CastExpression>(),
        // Cast expressions never carry a path (see 'discardCastExpression'), so
        // the operand is always the root of a freely generated expression.
        /*operand=*/
        TransferFn<ast::CastExpression, INPUT_DEPENDENCY>(
            [](ExpressionLatencyTypingContext context) {
              return descend(std::move(context), /*state=*/std::nullopt);
            }),
        /*output=*/copyInputToOutput<ast::CastExpression>(),
    };
  }

  TransferFnArray<ast::ConditionalExpression>
  getConditionalExpressionTransferFns() override {
    // Which of the two values the path continues into is drawn once per
    // conditional expression, as the transfer functions of both must agree on
    // it.
    bool pathIntoTrueVal = random.getBool();

    auto valueTransferFn = [&](bool carriesPath) {
      return TransferFn<ast::ConditionalExpression, INPUT_DEPENDENCY>(
          [this, carriesPath](ExpressionLatencyTypingContext context) {
            std::optional<PathState> state;
            if (context.plan && carriesPath)
              state = advance(getPathState(context),
                              latencies.getSelectTiming(*context.pathType));

            return descend(std::move(context), std::move(state));
          });
    };

    return {
        /*condition=*/
        TransferFn<ast::ConditionalExpression, INPUT_DEPENDENCY>(
            [](ExpressionLatencyTypingContext context) {
              return descend(std::move(context), /*state=*/std::nullopt);
            }),
        /*true value=*/valueTransferFn(pathIntoTrueVal),
        /*false value=*/valueTransferFn(!pathIntoTrueVal),
        /*output=*/copyInputToOutput<ast::ConditionalExpression>(),
    };
  }

  /// Threads the path into an array read's index (see the class comment).
  TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override {
    return {
        /*array parameter=*/
        TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
            [](ExpressionLatencyTypingContext context) {
              // The array itself hangs off the path. If the read is on it (its
              // index carries the path) the loaded value flows up, so its
              // element type must match the path's.
              bool onPath = context.plan.has_value();
              context = descend(std::move(context), /*state=*/std::nullopt);
              context.pathLoadArray = onPath;
              return context;
            }),
        /*index=*/
        TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
            [this](ExpressionLatencyTypingContext context) {
              std::optional<PathState> state;
              if (context.plan)
                // A path only ever reaches an index if it is of integer type,
                // in which case no floating-point type is pinned.
                state = advanceIntoArrayIndex(getPathState(context),
                                              *context.pathType);

              return descend(std::move(context), std::move(state));
            }),
        /*output=*/copyInputToOutput<ast::ArrayReadExpression>(),
    };
  }

  /// On a path that still has steps to place, every expression that can place
  /// one is preferred over the leaf that ends the path. Ending it stays legal
  /// at the default weight -- it is what guarantees the generator can never
  /// paint itself into a corner -- but is thereby tried only once every
  /// operator that would make progress has been discarded, rather than
  /// competing with them on equal terms. Among the operators themselves the
  /// pipelined ones are preferred over the combinational ones, which have to be
  /// repeated to place even a single step (see 'PIPELINED_WEIGHT').
  ProbabilityTable<AbstractTypeSystem::ExpressionKey>
  getExpressionProbabilityTable(
      const ExpressionLatencyTypingContext &context) const {
    ProbabilityTable<AbstractTypeSystem::ExpressionKey> table;
    if (!context.plan || context.plan->isEmpty())
      return table;

    PathState state = getPathState(context);
    auto weightOf = [&](std::optional<SpineNodeTiming> timing,
                        bool usable) -> std::size_t {
      if (!usable)
        return 1;
      if (timing->latency > 0)
        return CONTINUE_WEIGHT * PIPELINED_WEIGHT;
      // A combinational operator that does not cut the path yet places no step
      // of the plan, but it is what a cut is built out of -- as long as the
      // plan still asks for the cycle such a cut would cost.
      if (!state.plan.contains(1))
        return 1;
      return CONTINUE_WEIGHT;
    };
    auto weigh = [&](std::optional<SpineNodeTiming> timing) {
      return weightOf(timing, advance(state, timing).has_value());
    };

    for (ast::BinaryExpression::Op op : enumRange<ast::BinaryExpression::Op>())
      table[op] *= weigh(latencies.getBinaryTiming(op, *context.pathType));
    // An array read is weighed on the whole step a path takes through it, mask
    // included, rather than on the load alone (see 'advanceIntoArrayIndex').
    std::optional<SpineNodeTiming> arrayRead =
        latencies.getArrayReadTiming(*context.pathType);
    table[ast::ArrayReadExpression::Tag{}] *=
        weightOf(arrayRead,
                 advanceIntoArrayIndex(state, *context.pathType).has_value());
    table[ast::ConditionalExpression::Tag{}] *=
        weigh(latencies.getSelectTiming(*context.pathType));

    return table;
  }

protected:
  /// Returns whether an expression off a planned path has grown as deep as it
  /// may.
  bool
  isOffPathDepthExhausted(const ExpressionLatencyTypingContext &context) const {
    return context.offPathDepth >= maxOffPathDepth;
  }

private:
  /// Weight, relative to the default, given to the expressions that can make
  /// progress through a plan that still has steps left. Large enough that
  /// ending the path early -- always legal, and left at the default weight --
  /// is a last resort rather than one alternative among many (see
  /// 'getExpressionProbabilityTable').
  constexpr static std::size_t CONTINUE_WEIGHT = 1024;

  /// Additional weight, on top of 'CONTINUE_WEIGHT', given to a *pipelined*
  /// operator that places a step. Such an operator buys the step's cycles with
  /// a single level of expression depth, whereas a combinational one has to be
  /// repeated until its accumulated delay no longer meets the clock period --
  /// up to eight times per cycle at the periods and delays the components are
  /// characterized with. Preferring the pipelined route keeps an expression
  /// from growing several times deeper than the latency it realizes, and is
  /// what makes the depth the planner assumed each step would cost the depth it
  /// usually does cost.
  ///
  /// This is a preference, not a restriction: where no pipelined operator
  /// places a remaining step -- which is the situation a floating-point
  /// expression with a one-cycle step left is in -- the combinational ones are
  /// all that is left and still comfortably outweigh ending the path early.
  constexpr static std::size_t PIPELINED_WEIGHT = 64;

  /// How far along a planned path is: the steps still to be placed before it
  /// must end, and the combinational delay already on the path the next
  /// operator will drive.
  struct PathState {
    LatencyPlan plan;
    double delayNs;
  };

  /// Returns the state of the path 'context' is on. Only valid on a path, i.e.
  /// while 'context.plan' is set.
  static PathState getPathState(const ExpressionLatencyTypingContext &context) {
    return {*context.plan, context.pathDelayNs};
  }

  /// Returns the state a path in 'state' reaches by continuing into an operator
  /// of 'timing', or none if that operator may not be used there at all --
  /// which is also what makes this the single place deciding whether a path may
  /// continue into a given operator.
  ///
  /// A pipelined operator places the planned step of its own latency and
  /// registers its output, so the operand it continues into starts a fresh
  /// combinational path. A combinational one instead extends the path it sits
  /// on by its own delay; as long as that path still meets the clock period it
  /// places no step at all, and once it does not, buffer placement has to cut
  /// it, which places the one-cycle step the cut's buffer costs. Either way the
  /// step has to be one the plan still asks for.
  std::optional<PathState>
  advance(PathState state, std::optional<SpineNodeTiming> timing) const {
    // Nothing may be appended to a path whose plan is exhausted: it has
    // realized its latency and has to end. Note that this is what keeps a run
    // of combinational operators, which need not place any step at all, from
    // growing past the planned latency.
    if (!timing || state.plan.isEmpty())
      return std::nullopt;

    if (timing->latency > 0) {
      // A pipelined operator places the step of its own latency and registers
      // its output, so the operand it continues into starts a combinational
      // path of its own.
      if (!state.plan.contains(timing->latency))
        return std::nullopt;

      return PathState{state.plan.take(timing->latency), 0.0};
    }

    // A combinational operator instead extends the path it drives by its own
    // delay. While the extended path still meets the clock period it places no
    // step, but it is what grows the chain that will.
    double extended = state.delayNs + timing->dataDelayNs;
    if (extended <= targetPeriodNs)
      return PathState{state.plan, extended};

    // Once it does not, buffer placement has to cut the path, which registers
    // it and places the one-cycle step the buffer costs. The cut goes on the
    // operator's *output*, as everything above it was already known to meet the
    // period, so the operand it continues into starts from the operator's own
    // delay alone. An operator no cut can help -- one whose delay exceeds the
    // period by itself -- is rejected rather than modeled as if a single buffer
    // sufficed.
    if (timing->dataDelayNs > targetPeriodNs)
      return std::nullopt;

    if (!state.plan.contains(1))
      return std::nullopt;

    return PathState{state.plan.take(1), timing->dataDelayNs};
  }

  /// Returns the state a path in 'state' reaches by passing through a
  /// combinational operator it did not choose but that comes with a node it did
  /// (an array read's index mask). Such an operator is on the path either way,
  /// so unlike in 'advance' it may extend a path whose plan has just been
  /// exhausted. It is rejected only if the path it lands on would have to be
  /// cut after all, as the plan has no step left for that cycle.
  std::optional<PathState> extendPath(PathState state,
                                      SpineNodeTiming timing) const {
    assert(timing.latency == 0 &&
           "only a combinational operator extends a path");

    double extended = state.delayNs + timing.dataDelayNs;
    if (extended <= targetPeriodNs)
      return PathState{std::move(state.plan), extended};

    // The path has to be cut after all, which places a step the plan may not
    // have; from here on the operator is no different from a chosen one.
    return advance(std::move(state), timing);
  }

  /// Returns the state a path in 'state' reaches by continuing into the *index*
  /// of an array read, which passes through the mask the generator wraps every
  /// index in before it reaches the load itself (see
  /// 'SpineLatencyModel::getArrayIndexMaskTiming'). Returns none if a path may
  /// not continue there.
  std::optional<PathState>
  advanceIntoArrayIndex(PathState state, ast::PrimitiveType type) const {
    std::optional<PathState> load =
        advance(std::move(state), latencies.getArrayReadTiming(type));
    if (!load)
      return std::nullopt;

    // The index does not drive the load directly: it is masked into the array's
    // bounds first, and that mask sits on the path like any other combinational
    // operator.
    return extendPath(std::move(*load), latencies.getArrayIndexMaskTiming());
  }

  /// Returns the context of a subelement of the expression 'context' belongs
  /// to. 'state' is the state the path continues into the subelement with, or
  /// none if the subelement hangs off the path -- which every subelement of an
  /// expression that is not itself on a path does, as do the subelements that
  /// are not expressions at all (an array read's array).
  static ExpressionLatencyTypingContext
  descend(ExpressionLatencyTypingContext context,
          std::optional<PathState> state) {
    if (!context.plan) {
      context.offPathDepth++;
      return context;
    }

    if (!state) {
      // The subelement hangs off the path: it is the root of a freely generated
      // expression and its depth is counted from here. The path's type is kept
      // so the freely generated part still knows it is inside a planned
      // expression (see 'discardScalarType').
      context.plan.reset();
      context.offPathDepth = 0;
      return context;
    }

    context.plan = std::move(state->plan);
    context.pathDelayNs = state->delayNs;
    return context;
  }

  Randomly &random;
  const SpineLatencyModel &latencies;
  double targetPeriodNs;
  std::size_t maxOffPathDepth;
  LatencyPlanner planner;

  /// Names of the arrays a planned path loads from and of the arrays an array
  /// assignment writes to *anywhere* in the program. Kept function-wide
  /// disjoint so such a load never sits on an array behind an LSQ (see
  /// 'discardExistingArrayParameter'); each is consulted when picking the
  /// other's array and grown as they are generated.
  std::set<std::string> pathLoadArrays;
  std::set<std::string> writtenArrays;
};

} // namespace dynamatic::gen

#endif
