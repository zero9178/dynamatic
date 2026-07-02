#include "ResourceSharingTypeSystem.h"

dynamatic::gen::TransferFnArray<dynamatic::ast::StructuredForStatement>
dynamatic::gen::ResourceSharingTypeSystem::getStructuredForStatementTransferFns() {
  return combineGetTransferFns<ast::StructuredForStatement>(
      [&](auto &&typeSystem) {
        if constexpr (std::is_same_v<std::decay_t<decltype(typeSystem)>,
                                     OptionalTypeSystem<BitwidthTypeSystem>>) {
          // Allow loops to run at most 8 times, but restrict the step to the
          // range [0, 3] so that resource-sharing loops iterate at least
          // twice with an unrolling factor 'sharing' can meaningfully
          // exercise.
          return OptionalTypeSystem<BitwidthTypeSystem>::enableTypeSystemFor<
              ast::StructuredForStatement, ast::StructuredForStatement::STEP>(
              OptionalTypeSystem<BitwidthTypeSystem>::enableTypeSystemFor<
                  ast::StructuredForStatement,
                  ast::StructuredForStatement::START,
                  ast::StructuredForStatement::END>(
                  typeSystem.getStructuredForStatementTransferFns(),
                  BitwidthTypingContext(4)),
              BitwidthTypingContext(2));
        } else {
          return typeSystem.getStructuredForStatementTransferFns();
        }
      });
}
