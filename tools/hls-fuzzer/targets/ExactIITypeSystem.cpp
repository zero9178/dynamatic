#include "ExactIITypeSystem.h"

using namespace dynamatic;
using namespace dynamatic::gen;

ExactIITypeSystem::ExactIITypeSystem(Randomly &random,
                                     const SpineLatencyModel &latencies,
                                     std::size_t targetII,
                                     std::size_t maxOffSpineDepth)
    : random(random), latencies(latencies), targetII(targetII),
      maxOffSpineDepth(maxOffSpineDepth) {}

bool ExactIITypeSystem::canStartSpine(ast::PrimitiveType type) const {
  auto fits = [&](std::optional<std::size_t> latency) {
    return latency && *latency > 0 && *latency <= targetII;
  };

  for (ast::BinaryExpression::Op op : enumRange<ast::BinaryExpression::Op>())
    if (fits(latencies.getBinaryLatency(op, type)))
      return true;
  return fits(latencies.getArrayReadLatency(type)) ||
         fits(latencies.getSelectLatency(type));
}

ExactIITypingContext ExactIITypeSystem::descend(ExactIITypingContext context,
                                                bool carriesSpine,
                                                std::size_t latency) {
  if (!context.remainingLatency) {
    context.offSpineDepth++;
    return context;
  }

  if (!carriesSpine) {
    // The subelement hangs off the spine: it is the root of a freely generated
    // expression and its depth is counted from here. The recurrence variable
    // and type are kept so the freely generated part still knows it is inside a
    // recurrence (see 'discardExistingScalarParameter' and 'discardScalarType')
    context.remainingLatency.reset();
    context.offSpineDepth = 0;
    return context;
  }

  assert(latency <= *context.remainingLatency &&
         "operator must have been discarded");
  *context.remainingLatency -= latency;
  return context;
}

bool ExactIITypeSystem::discardScalarType(
    const ast::ScalarType &scalarType,
    const ExactIITypingContext &context) const {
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

bool ExactIITypeSystem::discardReturnType(
    const ast::ReturnType &returnType,
    const ExactIITypingContext &context) const {
  return llvm::TypeSwitch<ast::ReturnType, bool>(returnType)
      // Force a scalar return: a 'void' kernel observes nothing, so all its
      // recurrences (and their loops) would be optimized away.
      .Case([](const ast::VoidType *) { return true; })
      .Case([&](const ast::ScalarType *scalar) {
        return discardScalarType(*scalar, context);
      });
}

bool ExactIITypeSystem::discardBinaryExpression(
    ast::BinaryExpression::Op op, const ExactIITypingContext &context) const {
  if (!context.remainingLatency)
    return isOffSpineDepthExhausted(context);

  std::optional<std::size_t> latency =
      latencies.getBinaryLatency(op, *context.recurrenceType);
  return !latency || !canContinueSpine(context, *latency);
}

bool ExactIITypeSystem::discardConditionalExpression(
    const ExactIITypingContext &context) const {
  if (!context.remainingLatency)
    return isOffSpineDepthExhausted(context);

  // A spine passes through one of the two values of a conditional expression,
  // never through its condition: a condition is an implicit comparison against
  // zero whose result is an 'int' regardless of the recurrence's type.
  std::optional<std::size_t> latency =
      latencies.getSelectLatency(*context.recurrenceType);
  return !latency || !canContinueSpine(context, *latency);
}

bool ExactIITypeSystem::discardArrayReadExpression(
    const ExactIITypingContext &context) const {
  if (!context.remainingLatency)
    return isOffSpineDepthExhausted(context);

  // A spine can only pass through an array read's index, never through the
  // array itself, as only the index is an expression.
  std::optional<std::size_t> latency =
      latencies.getArrayReadLatency(*context.recurrenceType);
  return !latency || !canContinueSpine(context, *latency);
}

std::optional<ast::Constant>
ExactIITypeSystem::discardConstant(const ast::Constant &constant,
                                   const ExactIITypingContext &context) {
  // A spine must terminate in a read of the recurrence variable, never in a
  // constant.
  if (context.remainingLatency)
    return std::nullopt;

  return Super::discardConstant(constant, context);
}

bool ExactIITypeSystem::discardExistingScalarParameter(
    const ast::ScalarParameter &parameter,
    const ExactIITypingContext &context) {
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
ExactIITypeSystem::getStructuredForStatementTransferFns() {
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
          [](ExactIITypingContext context) {
            // A loop body starts out treated as innermost, so its assignments
            // become recurrences until (and unless) it nests another loop.
            context.inLoop = true;
            context.inInnermostLoop = true;
            return context;
          }),
      /*output=*/
      OutputTransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY>(
          [](const ast::StructuredForStatement &,
             ExactIITypingContext context) {
            // This loop is a nested loop in its enclosing body; from here on the
            // enclosing loop is no longer innermost (see the class comment and
            // 'getStatementListTransferFns', which carries this bit to the
            // statements that follow).
            context.inInnermostLoop = false;
            return context;
          }),
  };
}

TransferFnArray<ast::StatementList>
ExactIITypeSystem::getStatementListTransferFns() {
  return {
      // The list is left-recursive -- STATEMENT_LIST holds the earlier
      // statements, STATEMENT the tail -- and the generator emits it bottom-up:
      // the tail is generated first, then the statements before it. So the tail
      // carries 'inInnermostLoop' straight from the list's input, while the
      // earlier statements inherit it from the tail's *output* (a weak
      // dependency, since the tail is generated first). A loop clears the bit on
      // its way out (see 'getStructuredForStatementTransferFns'), so once one is
      // reached going backwards every statement before it is generated as plain
      // straight-line code. A loop with no nested loop therefore keeps
      // recurrences throughout; one that nests a loop keeps them only in the run
      // of statements that follow its last nested loop. The weak dependency
      // matters for termination: a strong one would force the earlier statements
      // to be generated before the tail, which breaks the bottom-up recursion
      // the statement budget relies on (see 'LimitTypeSystem').
      /*statement list=*/
      TransferFn<ast::StatementList, INPUT_DEPENDENCY,
                 weak(ast::StatementList::STATEMENT)>(
          [](ExactIITypingContext context,
             const ExactIITypingContext *tailOutput,
             const std::optional<ast::Statement> &) {
            if (tailOutput)
              context.inInnermostLoop = tailOutput->inInnermostLoop;
            return context;
          }),
      /*statement=*/copyFromInput<ast::StatementList>(),
      /*output=*/copyInputToOutput<ast::StatementList>(),
  };
}

TransferFnArray<ast::ScalarAssignmentStatement>
ExactIITypeSystem::getScalarAssignmentStatementTransferFns() {
  return {
      /*target=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            context.isLoopAssignmentTarget = context.inInnermostLoop;
            return context;
          }),
      /*value=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY,
                 ast::ScalarAssignmentStatement::TARGET>(
          [targetII = targetII](ExactIITypingContext context,
                                const ExactIITypingContext &,
                                const ast::ScalarParameter &target) {
            // Note that depending on the target forces it to be generated
            // before the value, which is what makes its name and type available
            // here. Top-level assignments (not in an innermost loop) are freely
            // generated straight-line code.
            if (!context.inInnermostLoop)
              return context;

            context.recurrenceVariable = target.getName().str();
            context.recurrenceType =
                llvm::cast<ast::PrimitiveType>(target.getDataType());
            context.remainingLatency = targetII;
            return context;
          }),
      /*output=*/
      OutputTransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [this](const ast::ScalarAssignmentStatement &node,
                 ExactIITypingContext context) {
            // Record the recurrence variable so it can be kept alive after the
            // loop (see 'getExistingScalarParameterProbabilityTable').
            if (context.inInnermostLoop)
              recurrenceVariables.insert(node.getVariable().str());
            return context;
          }),
  };
}

TransferFnArray<ast::BinaryExpression>
ExactIITypeSystem::getBinaryExpressionTransferFns(
    ast::BinaryExpression::Op op) {
  // Which of the two operands a spine continues into is drawn once per binary
  // expression, as the transfer functions of both operands must agree on it.
  bool spineIntoLhs = random.getBool();

  auto operandTransferFn = [&](bool carriesSpine) {
    return TransferFn<ast::BinaryExpression, INPUT_DEPENDENCY>(
        [this, op, carriesSpine](ExactIITypingContext context) {
          std::size_t latency = 0;
          if (context.remainingLatency)
            // The operator is known to be modeled: an expression on a spine is
            // otherwise discarded by 'discardBinaryExpression'.
            latency = *latencies.getBinaryLatency(op, *context.recurrenceType);

          return descend(std::move(context), carriesSpine, latency);
        });
  };

  return {
      /*lhs=*/operandTransferFn(spineIntoLhs),
      /*rhs=*/operandTransferFn(!spineIntoLhs),
      /*output=*/copyInputToOutput<ast::BinaryExpression>(),
  };
}

TransferFnArray<ast::UnaryExpression>
ExactIITypeSystem::getUnaryExpressionTransferFns(ast::UnaryExpression::Op op) {
  return {
      // Unary expressions never carry a spine (see 'discardUnaryExpression'),
      // so the operand is always the root of a freely generated expression.
      /*operand=*/
      TransferFn<ast::UnaryExpression, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            return descend(std::move(context), /*carriesSpine=*/false,
                           /*latency=*/0);
          }),
      /*output=*/copyInputToOutput<ast::UnaryExpression>(),
  };
}

TransferFnArray<ast::CastExpression>
ExactIITypeSystem::getCastExpressionTransferFns() {
  return {
      /*target type=*/copyFromInput<ast::CastExpression>(),
      // Cast expressions never carry a spine (see 'discardCastExpression'), so
      // the operand is always the root of a freely generated expression.
      /*operand=*/
      TransferFn<ast::CastExpression, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            return descend(std::move(context), /*carriesSpine=*/false,
                           /*latency=*/0);
          }),
      /*output=*/copyInputToOutput<ast::CastExpression>(),
  };
}

TransferFnArray<ast::ConditionalExpression>
ExactIITypeSystem::getConditionalExpressionTransferFns() {
  // Which of the two values a spine continues into is drawn once per
  // conditional expression, as the transfer functions of both must agree on it.
  bool spineIntoTrueVal = random.getBool();

  auto valueTransferFn = [&](bool carriesSpine) {
    return TransferFn<ast::ConditionalExpression, INPUT_DEPENDENCY>(
        [this, carriesSpine](ExactIITypingContext context) {
          std::size_t latency = 0;
          if (context.remainingLatency)
            latency = *latencies.getSelectLatency(*context.recurrenceType);

          return descend(std::move(context), carriesSpine, latency);
        });
  };

  return {
      /*condition=*/
      TransferFn<ast::ConditionalExpression, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            return descend(std::move(context), /*carriesSpine=*/false,
                           /*latency=*/0);
          }),
      /*true value=*/valueTransferFn(spineIntoTrueVal),
      /*false value=*/valueTransferFn(!spineIntoTrueVal),
      /*output=*/copyInputToOutput<ast::ConditionalExpression>(),
  };
}

TransferFnArray<ast::ArrayReadExpression>
ExactIITypeSystem::getArrayReadExpressionTransferFns() {
  return {
      /*array parameter=*/
      TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            // The array itself hangs off the spine. If the read is on the spine
            // (its index carries it) the loaded value flows up the spine, so
            // its element type must match the recurrence's.
            bool onSpine = context.remainingLatency.has_value();
            context = descend(std::move(context), /*carriesSpine=*/false,
                              /*latency=*/0);
            context.spineLoadArray = onSpine;
            return context;
          }),
      /*index=*/
      TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
          [this](ExactIITypingContext context) {
            if (!context.remainingLatency)
              return descend(std::move(context), /*carriesSpine=*/false,
                             /*latency=*/0);

            // A spine only ever reaches an index if the recurrence is of
            // integer type, in which case no floating-point type is pinned.
            return descend(
                std::move(context), /*carriesSpine=*/true,
                *latencies.getArrayReadLatency(*context.recurrenceType));
          }),
      /*output=*/copyInputToOutput<ast::ArrayReadExpression>(),
  };
}

TransferFnArray<ast::ExistingArrayParameter>
ExactIITypeSystem::getExistingArrayParameterTransferFns() {
  return {
      /*output=*/
      OutputTransferFn<ast::ExistingArrayParameter, INPUT_DEPENDENCY>(
          [this](const ast::ExistingArrayParameter &node,
                 ExactIITypingContext context) {
            // Record an array a spine loads from so it is never written later
            // (see 'discardExistingArrayParameter').
            if (context.spineLoadArray)
              spineLoadArrays.insert(node.getName().str());
            return context;
          }),
  };
}

TransferFnArray<ast::ArrayAssignmentStatement>
ExactIITypeSystem::getArrayAssignmentStatementTransferFns() {
  return {
      /*array parameter=*/
      TransferFn<ast::ArrayAssignmentStatement, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            // The array being selected is a write target: keep it off any spine.
            context.isArrayAssignmentTarget = true;
            return context;
          }),
      /*index=*/ copyFromInput<ast::ArrayAssignmentStatement>(),
      /*value=*/ copyFromInput<ast::ArrayAssignmentStatement>(),
      /*output=*/
      OutputTransferFn<ast::ArrayAssignmentStatement, INPUT_DEPENDENCY>(
          [this](const ast::ArrayAssignmentStatement &node,
                 ExactIITypingContext context) {
            // Record the written array so no spine loads from it later.
            writtenArrays.insert(node.getArrayParameter().str());
            return context;
          }),
  };
}

ProbabilityTable<AbstractTypeSystem::ExpressionKey>
ExactIITypeSystem::getExpressionProbabilityTable(
    const ExactIITypingContext &context) const {
  ProbabilityTable<ExpressionKey> table;
  // Inside a recurrence, encourage array reads: on the spine they are the
  // fine-grained one-cycle operator that lets an integer recurrence hit every
  // II, and off it they are the encouraged leaf of the freely generated parts
  // (which read no scalar variable at all).
  if (!context.recurrenceVariable.empty())
    table[ast::ArrayReadExpression::Tag{}] = ARRAY_READ_WEIGHT;
  return table;
}

ProbabilityTable<AbstractTypeSystem::ExistingScalarParameterKey>
ExactIITypeSystem::getExistingScalarParameterProbabilityTable(
    const ExactIITypingContext &context) const {
  ProbabilityTable<ExistingScalarParameterKey> table;
  // Outside of any loop (a top-level statement or the return value), strongly
  // prefer reading the recurrence variables so their loops stay alive.
  if (!context.inLoop)
    for (const std::string &name : recurrenceVariables)
      table[name] = USE_AFTER_LOOP_WEIGHT;
  return table;
}
