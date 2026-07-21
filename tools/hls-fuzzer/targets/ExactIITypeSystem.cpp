#include "ExactIITypeSystem.h"

using namespace dynamatic;
using namespace dynamatic::gen;

/// Weight of a variable relative to the other expressions once a spine's
/// latency is fully covered. Without it the generator would keep growing the
/// spine with zero-latency operators until it runs out of spine depth, since
/// operators are much more likely than variables by default (see
/// 'DepthTypeSystem::getExpressionProbabilityTable'). The spine terminates in
/// the recurrence variable either way, this merely makes it do so early.
constexpr static std::size_t RECURRENCE_VARIABLE_WEIGHT = 100;

ExactIITypeSystem::ExactIITypeSystem(Randomly &random,
                                     const SpineLatencyModel &latencies,
                                     std::size_t targetII,
                                     std::size_t maxOffSpineDepth,
                                     std::size_t maxExpressionDepth)
    : random(random), latencies(latencies), targetII(targetII),
      maxOffSpineDepth(maxOffSpineDepth) {
  (void)maxExpressionDepth;
#ifndef NDEBUG
  bool anyRealizable = false;
  for (ast::PrimitiveType::Type type : ast::PrimitiveType::ALL_PRIMITIVES) {
    if (!latencies.isRealizable(type, targetII))
      continue;

    anyRealizable = true;
    assert(getMaxSpineDepth(type) < maxExpressionDepth &&
           "the expression depth limit must never cut a spine short");
  }
  assert(anyRealizable && "target II must be realizable by at least one type");
#endif
}

bool ExactIITypeSystem::canContinueSpine(const ExactIITypingContext &context,
                                         std::size_t latency) const {
  const SpinePosition &spine = *context.spine;
  if (latency > spine.remainingLatency)
    return false;

  ast::PrimitiveType type = *context.recurrenceType;
  std::size_t leftover = spine.remainingLatency - latency;
  if (!latencies.isRealizable(type, leftover))
    return false;

  return spine.depth + 1 + latencies.getMinNodeCount(type, leftover) <=
         getMaxSpineDepth(type);
}

ExactIITypingContext ExactIITypeSystem::descend(ExactIITypingContext context,
                                                bool carriesSpine,
                                                std::size_t latency) {
  if (!context.spine) {
    context.offSpineDepth++;
    return context;
  }

  if (!carriesSpine) {
    // The subelement hangs off the spine: it is the root of a freely generated
    // expression and its depth is counted from here.
    context.spine.reset();
    context.offSpineDepth = 0;
    return context;
  }

  assert(latency <= context.spine->remainingLatency &&
         "operator must have been discarded");
  context.spine->remainingLatency -= latency;
  context.spine->depth++;
  return context;
}

bool ExactIITypeSystem::discardScalarType(
    const ast::ScalarType &scalarType,
    const ExactIITypingContext &context) const {
  const auto *primitive = llvm::dyn_cast<ast::PrimitiveType>(scalarType);
  if (!primitive)
    return false;

  // Partition the arrays: an array that is read is only ever read (and must be
  // an integer array, as a load is the only fine-grained operator and only an
  // integer recurrence can pass through a load's index), an array that is
  // written is only ever written. No array is thus both read and written, which
  // is what rules out memory-carried recurrences and keeps loads served by a
  // memory controller rather than an LSQ. Note that this is enforced on an
  // array's element type since that is what an array is generated from.
  switch (context.arrayAccess) {
  case ArrayAccess::None:
    break;
  case ArrayAccess::Load:
    if (!primitive->isInteger())
      return true;
    break;
  case ArrayAccess::Store:
    if (primitive->isInteger())
      return true;
    break;
  }

  if (context.isLoopAssignmentTarget)
    // The assignment must be able to build a spine of exactly the target II out
    // of the operators of its target's own type.
    return !latencies.isRealizable(*primitive, targetII);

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
  // floating-point type, and that conversion sits off the spine and does not
  // count towards its latency. Integer types must therefore stay available, not
  // least because 'DynamaticTypeSystem' forces some operands (e.g. those of a
  // bitwise operator nested in a condition) to be integers; discarding those
  // too would leave no generatable type at all.
  return !primitive->isInteger() &&
         primitive->getType() != context.recurrenceType->getType();
}

bool ExactIITypeSystem::discardBinaryExpression(
    ast::BinaryExpression::Op op, const ExactIITypingContext &context) const {
  if (!context.spine)
    return isOffSpineDepthExhausted(context);

  std::optional<std::size_t> latency =
      latencies.getBinaryLatency(op, *context.recurrenceType);
  return !latency || !canContinueSpine(context, *latency);
}

bool ExactIITypeSystem::discardCastExpression(
    const ExactIITypingContext &context) const {
  if (!context.spine)
    return isOffSpineDepthExhausted(context);

  return !canContinueSpine(context, SpineLatencyModel::getCastLatency());
}

bool ExactIITypeSystem::discardConditionalExpression(
    const ExactIITypingContext &context) const {
  if (!context.spine)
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
  if (!context.spine)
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
  if (context.spine)
    return std::nullopt;

  return Super::discardConstant(constant, context);
}

bool ExactIITypeSystem::discardExistingScalarParameter(
    const ast::ScalarParameter &parameter,
    const ExactIITypingContext &context) {
  // Every scalar assignment in a loop writes to a freshly created variable. See
  // the class comment for what this buys.
  if (context.isLoopAssignmentTarget)
    return true;

  if (Super::discardExistingScalarParameter(parameter, context))
    return true;

  if (!context.spine)
    // Off the spine the recurrence variable must not be read: that would form a
    // second path from the variable back to itself, of a latency this type
    // system does not control. Everything else is fair game.
    return parameter.getName() == context.recurrenceVariable;

  // A spine terminates in the recurrence variable and does so only once its
  // latency is fully covered. Reading any other variable would end the
  // recurrence in a variable that is not part of it, reading the recurrence
  // variable too early would make the recurrence too short.
  return parameter.getName() != context.recurrenceVariable ||
         context.spine->remainingLatency != 0;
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
            context.inLoop = true;
            return context;
          }),
      /*output=*/copyInputToOutput<ast::StructuredForStatement>(),
  };
}

TransferFnArray<ast::ScalarAssignmentStatement>
ExactIITypeSystem::getScalarAssignmentStatementTransferFns() {
  return {
      /*target=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            context.isLoopAssignmentTarget = context.inLoop;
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
            // here.
            if (!context.inLoop)
              return context;

            context.recurrenceVariable = target.getName().str();
            context.recurrenceType =
                llvm::cast<ast::PrimitiveType>(target.getDataType());
            context.spine = SpinePosition{targetII, /*depth=*/0};
            return context;
          }),
      /*output=*/copyInputToOutput<ast::ScalarAssignmentStatement>(),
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
          if (context.spine)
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
      /*target type=*/
      TransferFn<ast::CastExpression, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            return descend(std::move(context), /*carriesSpine=*/false,
                                /*latency=*/0);
          }),
      /*operand=*/
      TransferFn<ast::CastExpression, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            return descend(std::move(context), /*carriesSpine=*/true,
                                SpineLatencyModel::getCastLatency());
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
          if (context.spine)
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
      // The array keeps the recurrence's type: the read's result type is the
      // array's element type, and a spine's operators only have the latency
      // attributed to them if all their operands share one type.
      /*array parameter=*/
      TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            context = descend(std::move(context), /*carriesSpine=*/false,
                              /*latency=*/0);
            // The array being read must be an integer, read-only array.
            context.arrayAccess = ArrayAccess::Load;
            return context;
          }),
      /*index=*/
      TransferFn<ast::ArrayReadExpression, INPUT_DEPENDENCY>(
          [this](ExactIITypingContext context) {
            if (!context.spine) {
              // An index is an integer expression, which a floating-point
              // right-hand side would otherwise have no scalar type available
              // for at all (see 'discardScalarType').
              context.recurrenceType.reset();
              return descend(std::move(context), /*carriesSpine=*/false,
                             /*latency=*/0);
            }

            // A spine only ever reaches an index if the recurrence is of
            // integer type, in which case no type is pinned down anyway.
            return descend(
                std::move(context), /*carriesSpine=*/true,
                *latencies.getArrayReadLatency(*context.recurrenceType));
          }),
      /*output=*/copyInputToOutput<ast::ArrayReadExpression>(),
  };
}

TransferFnArray<ast::ArrayAssignmentStatement>
ExactIITypeSystem::getArrayAssignmentStatementTransferFns() {
  return {
      /*array parameter=*/
      TransferFn<ast::ArrayAssignmentStatement, INPUT_DEPENDENCY>(
          [](ExactIITypingContext context) {
            // The array being written must be a floating-point, write-only
            // array.
            context.arrayAccess = ArrayAccess::Store;
            return context;
          }),
      // The index and value are freely generated expressions: an array
      // assignment is a statement and thus never on a spine.
      /*index=*/copyFromInput<ast::ArrayAssignmentStatement>(),
      /*value=*/copyFromInput<ast::ArrayAssignmentStatement>(),
      /*output=*/copyInputToOutput<ast::ArrayAssignmentStatement>(),
  };
}

ProbabilityTable<AbstractTypeSystem::ExpressionKey>
ExactIITypeSystem::getExpressionProbabilityTable(
    const ExactIITypingContext &context) {
  if (!context.spine || context.spine->remainingLatency != 0)
    return {};

  return {{ast::Variable::Tag{}, RECURRENCE_VARIABLE_WEIGHT}};
}
