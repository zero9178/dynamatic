#include "ExactIITypeSystem.h"

using namespace dynamatic;
using namespace dynamatic::gen;
using namespace dynamatic::gen::detail;

namespace {

/// Typing context of the dependency type system as it is conjoined into
/// 'ExactIITypeSystem', i.e. wrapped so it can be switched on and off.
using LoopDependencyContext = LoopDependency::Context;

template <std::size_t... deps>
using ListTransferFn =
    TransferFn<LoopDependencyContext, ast::StatementList, deps...>;

using ListOutputTransferFn =
    OutputTransferFn<LoopDependencyContext, ast::StatementList,
                     INPUT_DEPENDENCY, ast::StatementList::STATEMENT>;

/// Returns 'context' with the variables the head statement of a list accessed
/// merged in, so that everything generated after the head sees them. Both
/// contexts may be disabled, in which case there is nothing to merge.
LoopDependencyContext mergeHead(LoopDependencyContext context,
                                const LoopDependencyContext &head) {
  if (!context || !head)
    return context;

  return context->merge(*head);
}

} // namespace

//===----------------------------------------------------------------------===//
// Loop dependency wiring
//===----------------------------------------------------------------------===//

/// Note that the condition is switched on alongside the body: a body inherits
/// what its loop's condition reads, so the reads of a loop whose condition is
/// not tracked would be invisible to it (see 'LoopDependencyTypeSystem').
TransferFnArray<ast::StructuredForStatement>
dynamatic::gen::detail::enableLoopDependencyForLoop(
    TransferFnArray<ast::StructuredForStatement> transferFns) {
  constexpr std::size_t END = ast::StructuredForStatement::END;
  constexpr std::size_t STEP = ast::StructuredForStatement::STEP;
  constexpr std::size_t BODY = ast::StructuredForStatement::BODY;

  auto enableCondition = [](OpaqueTransferFn<ast::StructuredForStatement> fn) {
    return std::move(fn).wrap<LoopDependencyContext, INPUT_DEPENDENCY>(
        [](auto &&wrapped,
           const LoopDependencyContext &input) -> LoopDependencyContext {
          if (input)
            return wrapped();

          return LoopDependencyTypeSystem::enterLoopCondition({});
        });
  };

  std::get<END>(transferFns) =
      enableCondition(std::move(std::get<END>(transferFns)));
  std::get<STEP>(transferFns) =
      enableCondition(std::move(std::get<STEP>(transferFns)));
  std::get<BODY>(transferFns) =
      std::move(std::get<BODY>(transferFns))
          .wrap<LoopDependencyContext, INPUT_DEPENDENCY, END, STEP>(
              [](auto &&wrapped, const LoopDependencyContext &input,
                 const LoopDependencyContext &end, const ast::Expression &,
                 const LoopDependencyContext &step,
                 const ast::Expression &) -> LoopDependencyContext {
                if (input)
                  return wrapped();

                // The condition was switched on above, so what it read is
                // known even though nothing else here is constrained yet.
                return LoopDependencyTypeSystem::enterLoopBody({}, *end, *step);
              });
  return transferFns;
}

TransferFnArray<ast::StatementList>
dynamatic::gen::detail::getLoopDependencyStatementListTransferFns() {
  // Note that these replace the dependency type system's transfer functions
  // rather than wrapping them: this is the one place where it is switched
  // *off*, and 'OptionalTypeSystem' assumes that everything below an enabled
  // AST node stays enabled.
  return TransferFnArray<ast::StatementList>{
      // The head statement is generated with the list's own context, so it is
      // subject to the disjointness if and only if the list is.
      /*statement=*/
      ListTransferFn<INPUT_DEPENDENCY>(
          [](LoopDependencyContext context) { return context; }),
      /*statement list=*/
      ListTransferFn<INPUT_DEPENDENCY, ast::StatementList::STATEMENT>(
          [](LoopDependencyContext context,
             const LoopDependencyContext &headOutput,
             const ast::Statement &head) -> LoopDependencyContext {
            // The enclosing loop stops being innermost at its first nested
            // loop; the statements after it are plain straight-line code whose
            // accesses no longer distort a measured II.
            if (llvm::isa<ast::StructuredForStatement>(head))
              return std::nullopt;

            return mergeHead(std::move(context), headOutput);
          }),
      // The accesses of the rest of the list deliberately do not bubble up:
      // everything that must see them already does through the chain of input
      // contexts above, and the rest of the list may have left the scope
      // altogether.
      /*output=*/
      ListOutputTransferFn([](const ast::StatementList &,
                              LoopDependencyContext context,
                              const LoopDependencyContext &headOutput) {
        return mergeHead(std::move(context), headOutput);
      }),
  };
}

//===----------------------------------------------------------------------===//
// LoopStructureTypeSystem
//===----------------------------------------------------------------------===//

TransferFnArray<ast::Function>
LoopStructureTypeSystem::getFunctionTransferFns() {
  return {
      /*return type=*/copyFromInput<ast::Function>(),
      /*statements=*/copyFromInput<ast::Function>(),
      // The return statement is generated with the context the statements left
      // behind, so it sees the recurrence variables they created (see
      // 'getExistingScalarParameterProbabilityTable'). Depending on them is
      // also what forces them to be generated first, which they have to be for
      // there to be anything to keep alive.
      /*return statement=*/copyFrom<ast::Function, ast::Function::STATEMENTS>(),
      /*output=*/copyInputToOutput<ast::Function>(),
  };
}

TransferFnArray<ast::StructuredForStatement>
LoopStructureTypeSystem::getStructuredForStatementTransferFns() {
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
          [](LoopStructureTypingContext context) {
            // A loop body starts out treated as innermost, so its assignments
            // become recurrences until (and unless) it nests another loop, and
            // it starts out without a recurrence of its own, which is what
            // forces its first statement to be one.
            context.inLoop = true;
            context.inInnermostLoop = true;
            context.bodyHasRecurrence = false;
            return context;
          }),
      /*output=*/
      OutputTransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY,
                       ast::StructuredForStatement::BODY>(
          [](const ast::StructuredForStatement &,
             LoopStructureTypingContext context,
             const LoopStructureTypingContext &bodyOutput) {
            // This loop is a nested loop in its enclosing body; from here on
            // the enclosing loop is no longer innermost (see the class comment
            // and 'getStatementListTransferFns', which carries this bit to the
            // statements that follow).
            context.inInnermostLoop = false;
            // The recurrences the body carries do escape the loop, unlike the
            // rest of what the body did with the context: every scalar the
            // generator creates is a function parameter, so a recurrence
            // variable is in scope after its loop and reading it there is the
            // whole point of tracking it.
            context.recurrenceVariables = context.recurrenceVariables.merge(
                bodyOutput.recurrenceVariables);
            return context;
          }),
  };
}

TransferFnArray<ast::StatementList>
LoopStructureTypeSystem::getStatementListTransferFns() {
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
          [](LoopStructureTypingContext context,
             const LoopStructureTypingContext &headOutput,
             const ast::Statement &) {
            context.inInnermostLoop = headOutput.inInnermostLoop;
            // Whether the body already has its recurrence is threaded the same
            // way, so only the statements up to the first one are constrained
            // (see 'discardArrayAssignmentStatement').
            context.bodyHasRecurrence = headOutput.bodyHasRecurrence;
            // Everything the head created is in scope for the statements after
            // it.
            context.recurrenceVariables = headOutput.recurrenceVariables;
            return context;
          }),
      // The list's own output is the tail's, which by the chain above has
      // accumulated what every statement in the list created. This is what
      // carries a loop body's recurrences up to the loop and a function's up to
      // its return statement.
      /*output=*/
      copyToOutput<ast::StatementList, ast::StatementList::STATEMENT_LIST>(),
  };
}

TransferFnArray<ast::ScalarAssignmentStatement>
LoopStructureTypeSystem::getScalarAssignmentStatementTransferFns() {
  return {
      /*target=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [](LoopStructureTypingContext context) {
            context.isLoopAssignmentTarget = context.inInnermostLoop;
            return context;
          }),
      // Note that the value is deliberately generated with the statement's own
      // input context: giving it a latency is 'ExactIITypeSystem's job, and
      // it does so by wrapping this very transfer function.
      /*value=*/copyFromInput<ast::ScalarAssignmentStatement>(),
      /*output=*/
      OutputTransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [this](const ast::ScalarAssignmentStatement &node,
                 LoopStructureTypingContext context) {
            // Record the recurrence variable so it can be kept alive after the
            // loop (see 'getExistingScalarParameterProbabilityTable'), and note
            // that the body now has the recurrence its other statements were
            // waiting for (see 'discardArrayAssignmentStatement').
            if (!context.inInnermostLoop)
              return context;

            context.bodyHasRecurrence = true;
            return trackRecurrenceVariable(std::move(context),
                                           node.getVariable());
          }),
  };
}

ProbabilityTable<AbstractTypeSystem::ExistingScalarParameterKey>
LoopStructureTypeSystem::getExistingScalarParameterProbabilityTable(
    const LoopStructureTypingContext &context) {
  ProbabilityTable<ExistingScalarParameterKey> table;
  // Outside of any loop (a top-level statement or the return value), strongly
  // prefer reading the recurrence variables in scope so their loops stay alive.
  if (!context.inLoop)
    for (const auto &entry : context.recurrenceVariables)
      table[entry.first] = USE_AFTER_LOOP_WEIGHT;
  return table;
}
