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

TransferFnArray<ast::Function> RecurrenceTypeSystem::getFunctionTransferFns() {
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
RecurrenceTypeSystem::getStructuredForStatementTransferFns() {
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
          [](RecurrenceTypingContext context) {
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
      OutputTransferFn<ast::StructuredForStatement, INPUT_DEPENDENCY,
                       ast::StructuredForStatement::BODY>(
          [](const ast::StructuredForStatement &,
             RecurrenceTypingContext context,
             const RecurrenceTypingContext &bodyOutput) {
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
RecurrenceTypeSystem::getStatementListTransferFns() {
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
          [](RecurrenceTypingContext context,
             const RecurrenceTypingContext &headOutput,
             const ast::Statement &) {
            context.inInnermostLoop = headOutput.inInnermostLoop;
            // Whether the body already has its recurrence is threaded the same
            // way, so only the statements up to the first one are constrained
            // (see 'discardArrayAssignmentStatement').
            context.bodyHasSpine = headOutput.bodyHasSpine;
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
RecurrenceTypeSystem::getScalarAssignmentStatementTransferFns() {
  return {
      /*target=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [](RecurrenceTypingContext context) {
            context.isLoopAssignmentTarget = context.inInnermostLoop;
            return context;
          }),
      /*value=*/
      TransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY,
                 ast::ScalarAssignmentStatement::TARGET>(
          [this](RecurrenceTypingContext context,
                 const RecurrenceTypingContext &,
                 const ast::ScalarParameter &target) {
            // Note that depending on the target forces it to be generated
            // before the value, which is what makes its name and type available
            // here. Top-level assignments (not in an innermost loop) are freely
            // generated straight-line code.
            if (!context.inInnermostLoop)
              return context;

            // The spine grown from here closes back on the target, which is
            // what makes the assignment a recurrence (see
            // 'discardSpineEndingIn').
            context.recurrenceVariable = target.getName().str();
            return startSpine(
                std::move(context),
                llvm::cast<ast::PrimitiveType>(target.getDataType()), targetII);
          }),
      /*output=*/
      OutputTransferFn<ast::ScalarAssignmentStatement, INPUT_DEPENDENCY>(
          [this](const ast::ScalarAssignmentStatement &node,
                 RecurrenceTypingContext context) {
            // Record the recurrence variable so it can be kept alive after the
            // loop (see 'getExistingScalarParameterProbabilityTable'), and note
            // that the body now has the recurrence its other statements were
            // waiting for (see 'discardArrayAssignmentStatement').
            if (!context.inInnermostLoop)
              return context;

            context.bodyHasSpine = true;
            return trackRecurrenceVariable(std::move(context),
                                           node.getVariable());
          }),
  };
}

ProbabilityTable<AbstractTypeSystem::ExpressionKey>
RecurrenceTypeSystem::getExpressionProbabilityTable(
    const RecurrenceTypingContext &context) const {
  ProbabilityTable<ExpressionKey> table =
      Spine::getExpressionProbabilityTable(context);
  // Off a spine but inside a recurrence, encourage array reads: they are the
  // encouraged leaf of the freely generated parts (which read no scalar
  // variable at all). See 'ARRAY_READ_WEIGHT' for why a spine is left out.
  if (!context.recurrenceVariable.empty() && !context.remainingLatency)
    table[ast::ArrayReadExpression::Tag{}] *= ARRAY_READ_WEIGHT;

  return table;
}

ProbabilityTable<AbstractTypeSystem::ExistingScalarParameterKey>
RecurrenceTypeSystem::getExistingScalarParameterProbabilityTable(
    const RecurrenceTypingContext &context) {
  ProbabilityTable<ExistingScalarParameterKey> table;
  // Outside of any loop (a top-level statement or the return value), strongly
  // prefer reading the recurrence variables in scope so their loops stay alive.
  if (!context.inLoop)
    for (const auto &entry : context.recurrenceVariables)
      table[entry.first] = USE_AFTER_LOOP_WEIGHT;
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
