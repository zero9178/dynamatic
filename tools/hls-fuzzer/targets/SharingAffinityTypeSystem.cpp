#include "SharingAffinityTypeSystem.h"

#include "llvm/Support/Casting.h"

/// Weight applied to an operator or type that has already taken part in a
/// shareable operation elsewhere in the program. Chosen to noticeably skew
/// selection towards reinforcement (weights merge multiplicatively across type
/// systems in a conjunction, see 'ProbabilityTable::inplaceMerge') without
/// fully starving out the other candidates the generator would otherwise reach
/// for, which would collapse program diversity.
constexpr static std::size_t REINFORCEMENT_WEIGHT = 20;

bool dynamatic::gen::SharingAffinityTypeSystem::isResourceShareable(
    ast::BinaryExpression::Op op, const ast::ScalarType &type) {
  switch (op) {
  case ast::BinaryExpression::Mul:
    // Both 'arith.muli' and 'arith.mulf' are considered for sharing.
    return true;
  case ast::BinaryExpression::Plus:
  case ast::BinaryExpression::Minus:
    // Only the floating-point variants ('arith.addf'/'arith.subf') are
    // considered for sharing; 'arith.addi'/'arith.subi' are not part of
    // 'CreditBasedSharingPass::getSharingTargets's allow-list.
    return !type.isInteger();
  case ast::BinaryExpression::BitAnd:
  case ast::BinaryExpression::BitOr:
  case ast::BinaryExpression::BitXor:
  case ast::BinaryExpression::ShiftLeft:
  case ast::BinaryExpression::ShiftRight:
  case ast::BinaryExpression::Greater:
  case ast::BinaryExpression::GreaterEqual:
  case ast::BinaryExpression::Less:
  case ast::BinaryExpression::LessEqual:
  case ast::BinaryExpression::Equal:
  case ast::BinaryExpression::NotEqual:
    return false;
  }
  llvm_unreachable("all enum values handled");
}

auto dynamatic::gen::SharingAffinityTypeSystem::getBinaryExpressionTransferFns(
    ast::BinaryExpression::Op op) -> TransferFnArray<ast::BinaryExpression> {
  return {
      /*lhs=*/getMergingTransferFn<ast::BinaryExpression>(),
      /*rhs=*/getMergingTransferFn<ast::BinaryExpression>(),
      /*output=*/
      OutputTransferFn<ast::BinaryExpression, INPUT_DEPENDENCY,
                       ast::BinaryExpression::LHS, ast::BinaryExpression::RHS>(
          [op](const ast::BinaryExpression &node,
               SharingAffinityTypingContext input,
               const SharingAffinityTypingContext &lhs,
               const SharingAffinityTypingContext &rhs) {
            SharingAffinityTypingContext result = input.merge(lhs).merge(rhs);
            ast::ScalarType type = node.getType();
            if (isResourceShareable(op, type)) {
              if (auto *primitive = llvm::dyn_cast<ast::PrimitiveType>(type))
                result.record(op, primitive->getType());
            }
            return result;
          }),
  };
}

dynamatic::ProbabilityTable<dynamatic::gen::AbstractTypeSystem::ScalarTypeKey>
dynamatic::gen::SharingAffinityTypeSystem::getScalarTypeProbabilityTable(
    const SharingAffinityTypingContext &context) {
  std::vector<std::pair<ScalarTypeKey, std::size_t>> probs;
  for (ast::PrimitiveType::Type type : ast::PrimitiveType::ALL_PRIMITIVES)
    if (context.hasType(type))
      probs.emplace_back(type, REINFORCEMENT_WEIGHT);

  return ProbabilityTable<ScalarTypeKey>(std::move(probs));
}

dynamatic::ProbabilityTable<dynamatic::gen::AbstractTypeSystem::ExpressionKey>
dynamatic::gen::SharingAffinityTypeSystem::getExpressionProbabilityTable(
    const SharingAffinityTypingContext &context) {
  std::vector<std::pair<ExpressionKey, std::size_t>> probs;
  for (ast::BinaryExpression::Op op :
       {ast::BinaryExpression::Mul, ast::BinaryExpression::Plus,
        ast::BinaryExpression::Minus})
    if (context.hasOp(op))
      probs.emplace_back(op, REINFORCEMENT_WEIGHT);

  return ProbabilityTable<ExpressionKey>(std::move(probs));
}
