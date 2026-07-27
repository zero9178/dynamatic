#include "ExactIITypeSystem.h"

using namespace dynamatic;
using namespace dynamatic::gen;
using namespace dynamatic::gen::detail;

namespace {

/// The memory type system as it is conjoined into 'ExactIITypeSystem', i.e.
/// wrapped so it can be switched on and off, and its typing context.
using LoopMemory = OptionalTypeSystem<LoopMemoryTypeSystem>;
using LoopMemoryContext = LoopMemory::Context;

template <std::size_t... deps>
using ListTransferFn =
    TransferFn<LoopMemoryContext, ast::StatementList, deps...>;

using ListOutputTransferFn =
    OutputTransferFn<LoopMemoryContext, ast::StatementList, INPUT_DEPENDENCY,
                     ast::StatementList::STATEMENT>;

/// Returns 'context' with the arrays the head statement of a list accessed
/// merged in, so that everything generated after the head sees them. Both
/// contexts may be disabled, in which case there is nothing to merge.
LoopMemoryContext mergeHead(LoopMemoryContext context,
                            const LoopMemoryContext &head) {
  if (!context || !head)
    return context;

  return context->merge(*head);
}

} // namespace

SpineTypeSystem::SpineTypeSystem(Randomly &random,
                                 const SpineLatencyModel &latencies,
                                 double targetPeriodNs, std::size_t targetII,
                                 std::size_t maxOffSpineDepth)
    : random(random), latencies(latencies), targetPeriodNs(targetPeriodNs),
      targetII(targetII), maxOffSpineDepth(maxOffSpineDepth) {
  assert(targetPeriodNs == latencies.getTargetPeriodNs() &&
         "the period a path must meet is the period the operators on it were "
         "characterized for");
}

std::optional<SpineTypeSystem::SpineState>
SpineTypeSystem::advance(SpineState state,
                         std::optional<SpineNodeTiming> timing) const {
  // Nothing may be appended to a spine that has covered its latency: it has to
  // read the recurrence variable and end. Note that this is what keeps a run of
  // combinational operators, which need not cost anything at all, from growing
  // past the wanted II.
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
  // recurrence nothing.
  double extended = state.delayNs + timing->dataDelayNs;
  if (extended <= targetPeriodNs)
    return SpineState{state.remainingLatency, extended};

  // Once it does not, buffer placement has to cut the path, which registers it
  // and costs the recurrence the one cycle a buffer adds. The cut goes on the
  // operator's *output*, as everything above it was already known to meet the
  // period, so the operand it continues into starts from the operator's own
  // delay alone. An operator no cut can help -- one whose delay exceeds the
  // period by itself -- is rejected rather than modeled as if a single buffer
  // sufficed.
  if (timing->dataDelayNs > targetPeriodNs)
    return std::nullopt;

  return SpineState{state.remainingLatency - 1, timing->dataDelayNs};
}

std::optional<SpineTypeSystem::SpineState>
SpineTypeSystem::extendPath(SpineState state, SpineNodeTiming timing) const {
  assert(timing.latency == 0 &&
         "only a combinational operator extends a path");

  double extended = state.delayNs + timing.dataDelayNs;
  if (extended <= targetPeriodNs)
    return SpineState{state.remainingLatency, extended};

  // The path has to be cut after all, which costs a cycle the spine may not
  // have; from here on the operator is no different from a chosen one.
  return advance(state, timing);
}

std::optional<SpineTypeSystem::SpineState>
SpineTypeSystem::advanceIntoArrayIndex(SpineState state,
                                       ast::PrimitiveType type) const {
  std::optional<SpineState> load =
      advance(state, latencies.getArrayReadTiming(type));
  if (!load)
    return std::nullopt;

  // The index does not drive the load directly: it is masked into the array's
  // bounds first, and that mask sits on the spine like any other combinational
  // operator.
  return extendPath(*load, latencies.getArrayIndexMaskTiming());
}

bool SpineTypeSystem::canStartSpine(ast::PrimitiveType type) const {
  SpineState state = getInitialSpineState(type);
  for (ast::BinaryExpression::Op op : enumRange<ast::BinaryExpression::Op>())
    if (advance(state, latencies.getBinaryTiming(op, type)))
      return true;

  return advanceIntoArrayIndex(state, type).has_value() ||
         advance(state, latencies.getSelectTiming(type)).has_value();
}

SpineTypingContext SpineTypeSystem::descend(SpineTypingContext context,
                                            std::optional<SpineState> state) {
  if (!context.remainingLatency) {
    context.offSpineDepth++;
    return context;
  }

  if (!state) {
    // The subelement hangs off the spine: it is the root of a freely generated
    // expression and its depth is counted from here. The recurrence variable
    // and type are kept so the freely generated part still knows it is inside a
    // recurrence (see 'discardExistingScalarParameter' and 'discardScalarType')
    context.remainingLatency.reset();
    context.offSpineDepth = 0;
    return context;
  }

  context.remainingLatency = state->remainingLatency;
  context.spineDelayNs = state->delayNs;
  return context;
}

bool SpineTypeSystem::discardScalarType(
    const ast::ScalarType &scalarType,
    const SpineTypingContext &context) const {
  const auto *primitive = llvm::dyn_cast<ast::PrimitiveType>(scalarType);
  if (!primitive)
    return false;

  if (context.spineLoadArray)
    // The array of a spine load: its element type is the type of the value that
    // flows up the spine, so it must be exactly the (integer) recurrence type.
    return !context.recurrenceType || *primitive != *context.recurrenceType;

  if (context.isLoopAssignmentTarget)
    // The assignment must be able to get a recurrence off the ground out of the
    // operators of its target's own type.
    return !canStartSpine(*primitive);

  if (!context.recurrenceType || context.recurrenceType->isInteger())
    // Integer operators have the same latency at every bitwidth, and
    // 'DynamaticTypeSystem' already keeps the right-hand side of an integer
    // assignment free of floating-point scalars. There is nothing to pin down.
    return false;

  // A spine's floating-point operators only have the latency attributed to them
  // if they operate on the recurrence variable's exact type: a different, wider
  // floating-point operand would promote the operator to that wider type, and
  // with it to a different latency. Only floating-point operands are a problem,
  // though: an integer operand is harmlessly converted to the operator's
  // floating-point type. Integer types must therefore stay available, not least
  // because 'DynamaticTypeSystem' forces some operands (e.g. an array read's
  // index) to be integers.
  return !primitive->isInteger() &&
         primitive->getType() != context.recurrenceType->getType();
}

bool SpineTypeSystem::discardReturnType(
    const ast::ReturnType &returnType,
    const SpineTypingContext &context) const {
  return llvm::TypeSwitch<ast::ReturnType, bool>(returnType)
      // Force a scalar return: a 'void' kernel observes nothing, so all its
      // recurrences (and their loops) would be optimized away.
      .Case([](const ast::VoidType *) { return true; })
      .Case([&](const ast::ScalarType *scalar) {
        return discardScalarType(*scalar, context);
      });
}

bool SpineTypeSystem::discardBinaryExpression(
    ast::BinaryExpression::Op op, const SpineTypingContext &context) const {
  if (!context.remainingLatency)
    return isOffSpineDepthExhausted(context);

  return !advance(getSpineState(context),
                  latencies.getBinaryTiming(op, *context.recurrenceType));
}

bool SpineTypeSystem::discardConditionalExpression(
    const SpineTypingContext &context) const {
  if (!context.remainingLatency)
    return isOffSpineDepthExhausted(context);

  // A spine passes through one of the two values of a conditional expression,
  // never through its condition: a condition is an implicit comparison against
  // zero whose result is an 'int' regardless of the recurrence's type.
  return !advance(getSpineState(context),
                  latencies.getSelectTiming(*context.recurrenceType));
}

bool SpineTypeSystem::discardArrayReadExpression(
    const SpineTypingContext &context) const {
  if (!context.remainingLatency)
    return isOffSpineDepthExhausted(context);

  // A spine can only pass through an array read's index, never through the
  // array itself, as only the index is an expression.
  return !advanceIntoArrayIndex(getSpineState(context),
                                *context.recurrenceType);
}

std::optional<ast::Constant>
SpineTypeSystem::discardConstant(const ast::Constant &constant,
                                 const SpineTypingContext &context) {
  // A spine must terminate in a read of the recurrence variable, never in a
  // constant.
  if (context.remainingLatency)
    return std::nullopt;

  return Super::discardConstant(constant, context);
}

bool SpineTypeSystem::discardExistingScalarParameter(
    const ast::ScalarParameter &parameter, const SpineTypingContext &context) {
  // Every innermost-loop assignment writes to a freshly created variable, so no
  // variable is written twice in one loop and the recurrence variable is the
  // newest one when its right-hand side is generated.
  if (context.isLoopAssignmentTarget)
    return true;

  if (Super::discardExistingScalarParameter(parameter, context))
    return true;

  if (context.remainingLatency)
    // On the spine only the recurrence variable may be read, and (unlike a
    // previous incarnation) it may be read at any remaining latency: reading it
    // early merely ends the recurrence short of the wanted II.
    return parameter.getName() != context.recurrenceVariable;

  if (!context.recurrenceVariable.empty())
    // Off the spine but inside a recurrence: read no scalar variable at all.
    // The recurrence variable would form a second path back to itself, and any
    // other variable a second use in the loop; array reads take their place.
    return true;

  return false;
}

TransferFnArray<ast::StructuredForStatement>
SpineTypeSystem::getStructuredForStatementTransferFns() {
  return {
      /*iteration variable=*/copyFromInput<ast::StructuredForStatement>(),
      // The bounds are evaluated by the loop but are not part of its body: they
      // are generated before it and can therefore not read any of the variables
      // it writes.
      /*start=*/copyFromInput<ast::StructuredForStatement>(),
      /*end=*/copyFromInput<ast::StructuredForStatement>(),
      /*step=*/copyFromInput<ast::StructuredForStatement>(),
      /*body=*/
      TransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY>(
          [](SpineTypingContext context) {
            // A loop body starts out treated as innermost, so its assignments
            // become recurrences until (and unless) it nests another loop, and
            // it starts out without a recurrence of its own, which is what
            // forces its first statement to be one.
            context.inLoop = true;
            context.inInnermostLoop = true;
            context.bodyHasSpine = false;
            return context;
          }),
      /*output=*/
      OutputTransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY>(
          [](const ast::StructuredForStatement &, SpineTypingContext context) {
            // This loop is a nested loop in its enclosing body; from here on
            // the enclosing loop is no longer innermost (see the class comment
            // and 'getStatementListTransferFns', which carries this bit to the
            // statements that follow).
            context.inInnermostLoop = false;
            return context;
          }),
  };
}

TransferFnArray<ast::StatementList>
SpineTypeSystem::getStatementListTransferFns() {
  return {
      // The list is right-recursive -- STATEMENT holds the head statement,
      // STATEMENT_LIST the rest -- and the generator emits it top-down: the
      // head is generated first, then the statements after it. So the head
      // carries 'inInnermostLoop' straight from the list's input, while the
      // following statements inherit it from the head's *output* (a strong
      // dependency, which is also what forces the head to be generated first).
      // A loop clears the bit on its way out (see
      // 'getStructuredForStatementTransferFns'), so once one is reached going
      // forwards every statement after it is generated as plain straight-line
      // code. A loop with no nested loop therefore keeps recurrences
      // throughout; one that nests a loop keeps them only in the run of
      // statements that precede its first nested loop. Generating the head
      // first is also what lets the top-down recursion terminate, as the
      // statement budget is only spent by generating the head (see
      // 'LimitTypeSystem').
      /*statement=*/copyFromInput<ast::StatementList>(),
      /*statement list=*/
      TransferFn<ast::StatementList, INPUT_DEPENDENCY,
                 ast::StatementList::STATEMENT>(
          [](SpineTypingContext context, const SpineTypingContext &headOutput,
             const ast::Statement &) {
            context.inInnermostLoop = headOutput.inInnermostLoop;
            // Whether the body already has its recurrence is threaded the same
            // way, so only the statements up to the first one are constrained
            // (see 'discardArrayAssignmentStatement').
            context.bodyHasSpine = headOutput.bodyHasSpine;
            return context;
          }),
      /*output=*/copyInputToOutput<ast::StatementList>(),
  };
}

TransferFnArray<ast::ScalarAssignmentStatement>
SpineTypeSystem::getScalarAssignmentStatementTransferFns() {
  return {
      /*target=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [](SpineTypingContext context) {
            context.isLoopAssignmentTarget = context.inInnermostLoop;
            return context;
          }),
      /*value=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY,
                 ast::ScalarAssignmentStatement::TARGET>(
          [this](SpineTypingContext context, const SpineTypingContext &,
                 const ast::ScalarParameter &target) {
            // Note that depending on the target forces it to be generated
            // before the value, which is what makes its name and type available
            // here. Top-level assignments (not in an innermost loop) are freely
            // generated straight-line code.
            if (!context.inInnermostLoop)
              return context;

            ast::PrimitiveType type =
                llvm::cast<ast::PrimitiveType>(target.getDataType());
            SpineState state = getInitialSpineState(type);
            context.recurrenceVariable = target.getName().str();
            context.recurrenceType = type;
            context.remainingLatency = state.remainingLatency;
            context.spineDelayNs = state.delayNs;
            return context;
          }),
      /*output=*/
      OutputTransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [this](const ast::ScalarAssignmentStatement &node,
                 SpineTypingContext context) {
            // Record the recurrence variable so it can be kept alive after the
            // loop (see 'getExistingScalarParameterProbabilityTable'), and note
            // that the body now has the recurrence its other statements were
            // waiting for (see 'discardArrayAssignmentStatement').
            if (context.inInnermostLoop) {
              recurrenceVariables.insert(node.getVariable().str());
              context.bodyHasSpine = true;
            }
            return context;
          }),
  };
}

TransferFnArray<ast::BinaryExpression>
SpineTypeSystem::getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) {
  // Which of the two operands a spine continues into is drawn once per binary
  // expression, as the transfer functions of both operands must agree on it.
  bool spineIntoLhs = random.getBool();

  auto operandTransferFn = [&](bool carriesSpine) {
    return TransferFn<ast::BinaryExpression, INPUT_DEPENDENCY>(
        [this, op, carriesSpine](SpineTypingContext context) {
          std::optional<SpineState> state;
          if (context.remainingLatency && carriesSpine)
            // The operator is known to be usable here: an expression on a spine
            // is otherwise discarded by 'discardBinaryExpression'.
            state = advance(getSpineState(context),
                            latencies.getBinaryTiming(op,
                                                      *context.recurrenceType));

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
SpineTypeSystem::getUnaryExpressionTransferFns(ast::UnaryExpression::Op op) {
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

TransferFnArray<ast::CastExpression>
SpineTypeSystem::getCastExpressionTransferFns() {
  return {
      /*target type=*/copyFromInput<ast::CastExpression>(),
      // Cast expressions never carry a spine (see 'discardCastExpression'), so
      // the operand is always the root of a freely generated expression.
      /*operand=*/
      TransferFn<ast::CastExpression, INPUT_DEPENDENCY>(
          [](SpineTypingContext context) {
            return descend(std::move(context), /*state=*/std::nullopt);
          }),
      /*output=*/copyInputToOutput<ast::CastExpression>(),
  };
}

TransferFnArray<ast::ConditionalExpression>
SpineTypeSystem::getConditionalExpressionTransferFns() {
  // Which of the two values a spine continues into is drawn once per
  // conditional expression, as the transfer functions of both must agree on it.
  bool spineIntoTrueVal = random.getBool();

  auto valueTransferFn = [&](bool carriesSpine) {
    return TransferFn<ast::ConditionalExpression, INPUT_DEPENDENCY>(
        [this, carriesSpine](SpineTypingContext context) {
          std::optional<SpineState> state;
          if (context.remainingLatency && carriesSpine)
            state = advance(getSpineState(context),
                            latencies.getSelectTiming(*context.recurrenceType));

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

TransferFnArray<ast::ArrayReadExpression>
SpineTypeSystem::getArrayReadExpressionTransferFns() {
  return {
      /*array parameter=*/
      TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
          [](SpineTypingContext context) {
            // The array itself hangs off the spine. If the read is on the spine
            // (its index carries it) the loaded value flows up the spine, so
            // its element type must match the recurrence's.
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
              // A spine only ever reaches an index if the recurrence is of
              // integer type, in which case no floating-point type is pinned.
              state = advanceIntoArrayIndex(getSpineState(context),
                                            *context.recurrenceType);

            return descend(std::move(context), state);
          }),
      /*output=*/copyInputToOutput<ast::ArrayReadExpression>(),
  };
}

TransferFnArray<ast::ExistingArrayParameter>
SpineTypeSystem::getExistingArrayParameterTransferFns() {
  return {
      /*output=*/
      OutputTransferFn<ast::ExistingArrayParameter, INPUT_DEPENDENCY>(
          [this](const ast::ExistingArrayParameter &node,
                 SpineTypingContext context) {
            // Record an array a spine loads from so it is never written later
            // (see 'discardExistingArrayParameter').
            if (context.spineLoadArray)
              spineLoadArrays.insert(node.getName().str());
            return context;
          }),
  };
}

TransferFnArray<ast::ArrayParameter>
SpineTypeSystem::getFreshArrayParameterTransferFns() {
  return {
      /*element type=*/copyFromInput<ast::ArrayParameter>(),
      /*dimension=*/copyFromInput<ast::ArrayParameter>(),
      /*output=*/
      OutputTransferFn<ast::ArrayParameter, INPUT_DEPENDENCY>(
          [this](const ast::ArrayParameter &node, SpineTypingContext context) {
            // A freshly created array a spine loads from must be kept off every
            // write just like an existing one (see
            // 'discardExistingArrayParameter').
            if (context.spineLoadArray)
              spineLoadArrays.insert(node.getName().str());
            return context;
          }),
  };
}

TransferFnArray<ast::ArrayAssignmentStatement>
SpineTypeSystem::getArrayAssignmentStatementTransferFns() {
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

ProbabilityTable<AbstractTypeSystem::ExpressionKey>
SpineTypeSystem::getExpressionProbabilityTable(
    const SpineTypingContext &context) const {
  ProbabilityTable<ExpressionKey> table;
  // Off a spine but inside a recurrence, encourage array reads: they are the
  // encouraged leaf of the freely generated parts (which read no scalar
  // variable at all). See 'ARRAY_READ_WEIGHT' for why a spine is left out.
  if (!context.recurrenceVariable.empty() && !context.remainingLatency)
    table[ast::ArrayReadExpression::Tag{}] = ARRAY_READ_WEIGHT;

  if (!context.remainingLatency || *context.remainingLatency == 0)
    return table;

  // On a spine that still has latency to cover, every expression that can
  // continue it is preferred over the leaf that ends it. Reading the recurrence
  // variable stays legal at the default weight -- it is what guarantees the
  // generator can never paint itself into a corner -- but is thereby tried only
  // once every operator that would make progress has been discarded, rather
  // than competing with them on equal terms. Among the operators themselves the
  // pipelined ones are preferred over the combinational ones, which have to be
  // repeated to be worth a cycle (see 'SPINE_PIPELINED_WEIGHT').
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
    table[op] *= weigh(latencies.getBinaryTiming(op, *context.recurrenceType));
  // An array read is weighed on the whole step a spine takes through it, mask
  // included, rather than on the load alone (see 'advanceIntoArrayIndex').
  std::optional<SpineNodeTiming> arrayRead =
      latencies.getArrayReadTiming(*context.recurrenceType);
  table[ast::ArrayReadExpression::Tag{}] *= weightOf(
      arrayRead,
      advanceIntoArrayIndex(state, *context.recurrenceType).has_value());
  table[ast::ConditionalExpression::Tag{}] *=
      weigh(latencies.getSelectTiming(*context.recurrenceType));

  return table;
}

ProbabilityTable<AbstractTypeSystem::ExistingScalarParameterKey>
SpineTypeSystem::getExistingScalarParameterProbabilityTable(
    const SpineTypingContext &context) const {
  ProbabilityTable<ExistingScalarParameterKey> table;
  // Outside of any loop (a top-level statement or the return value), strongly
  // prefer reading the recurrence variables so their loops stay alive.
  if (!context.inLoop)
    for (const std::string &name : recurrenceVariables)
      table[name] = USE_AFTER_LOOP_WEIGHT;
  return table;
}

TransferFnArray<ast::StructuredForStatement>
ExactIITypeSystem::getStructuredForStatementTransferFns() {
  return combineGetTransferFns<ast::StructuredForStatement>(
      [&](auto &&typeSystem) {
        if constexpr (std::is_same_v<std::decay_t<decltype(typeSystem)>,
                                     LoopMemory>) {
          // Every loop body is innermost until it nests a loop of its own, so
          // the memory type system is switched on for all of them (and off
          // again by 'getStatementListTransferFns' as soon as a nested loop
          // appears). The default context it is enabled with is empty, which is
          // also what makes the body a fresh scope: an array read in the
          // enclosing loop may be written in this one.
          return LoopMemory::enableTypeSystemFor<
              ast::StructuredForStatement, ast::StructuredForStatement::BODY>(
              typeSystem.getStructuredForStatementTransferFns(),
              LoopMemoryTypingContext());
        } else {
          return typeSystem.getStructuredForStatementTransferFns();
        }
      });
}

TransferFnArray<ast::StatementList>
ExactIITypeSystem::getStatementListTransferFns() {
  return combineGetTransferFns<ast::StatementList>([&](auto &&typeSystem) {
    if constexpr (std::is_same_v<std::decay_t<decltype(typeSystem)>,
                                 LoopMemory>) {
      // Note that these replace the memory type system's transfer functions
      // rather than wrapping them: this is the one place where it is switched
      // *off*, and 'OptionalTypeSystem' assumes that everything below an
      // enabled AST node stays enabled.
      return TransferFnArray<ast::StatementList>{
          // The head statement is generated with the list's own context, so it
          // is subject to the disjointness if and only if the list is.
          /*statement=*/
          ListTransferFn<INPUT_DEPENDENCY>(
              [](LoopMemoryContext context) { return context; }),
          /*statement list=*/
          ListTransferFn<INPUT_DEPENDENCY, ast::StatementList::STATEMENT>(
              [](LoopMemoryContext context, const LoopMemoryContext &headOutput,
                 const ast::Statement &head) -> LoopMemoryContext {
                // The enclosing loop stops being innermost at its first nested
                // loop; the statements after it are plain straight-line code
                // whose memory accesses no longer distort a measured II.
                if (llvm::isa<ast::StructuredForStatement>(head))
                  return std::nullopt;

                return mergeHead(std::move(context), headOutput);
              }),
          // The accesses of the rest of the list deliberately do not bubble up:
          // everything that must see them already does through the chain of
          // input contexts above, and the rest of the list may have left the
          // scope altogether.
          /*output=*/
          ListOutputTransferFn([](const ast::StatementList &,
                                  LoopMemoryContext context,
                                  const LoopMemoryContext &headOutput) {
            return mergeHead(std::move(context), headOutput);
          }),
      };
    } else {
      return typeSystem.getStatementListTransferFns();
    }
  });
}
