#include "HighIITypeSystem.h"

/// Weight applied to the variable an assignment writes to while generating that
/// assignment's right-hand side. Chosen to noticeably skew selection towards
/// the assignment target (weights merge multiplicatively across type systems in
/// a conjunction, see 'ProbabilityTable::inplaceMerge') without fully starving
/// out the other variables in scope, which would collapse program diversity.
constexpr static std::size_t ASSIGNMENT_TARGET_WEIGHT = 20;

auto dynamatic::gen::HighIITypeSystem::getScalarAssignmentStatementTransferFns()
    -> TransferFnArray<ast::ScalarAssignmentStatement> {
  return {
      /*target=*/copyFromInput<ast::ScalarAssignmentStatement>(),
      /*value=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY,
                 ast::ScalarAssignmentStatement::TARGET>(
          [](HighIITypingContext context, const HighIITypingContext &,
             const ast::ScalarParameter &target) {
            // Note that depending on the target forces it to be generated
            // before the value, which is what makes its name available here.
            context.assignmentTarget = target.getName().str();
            return context;
          }),
      /*output=*/copyInputToOutput<ast::ScalarAssignmentStatement>(),
  };
}

dynamatic::ProbabilityTable<
    dynamatic::gen::AbstractTypeSystem::ExistingScalarParameterKey>
dynamatic::gen::HighIITypeSystem::getExistingScalarParameterProbabilityTable(
    const HighIITypingContext &context) {
  if (context.assignmentTarget.empty())
    return {};

  return {{context.assignmentTarget, ASSIGNMENT_TARGET_WEIGHT}};
}
