#ifndef HLS_FUZZER_TARGETS_HIGHIITYPESYSTEM
#define HLS_FUZZER_TARGETS_HIGHIITYPESYSTEM

#include "hls-fuzzer/TypeSystem.h"

#include <string>

namespace dynamatic::gen {

/// Typing context for the 'HighIITypeSystem'.
struct HighIITypingContext {
  /// Name of the variable that the expression currently being generated is
  /// assigned to, or empty if the expression is not (part of) the right-hand
  /// side of a scalar assignment.
  std::string assignmentTarget;
};

/// Type system whose goal is to make the generator produce loops with a high
/// initiation interval.
///
/// A loop's II is lower-bounded by its longest loop-carried dependency: an
/// iteration that reads a variable written by a previous iteration cannot start
/// before that value has been produced. A randomly generated program rarely
/// contains such recurrences, since every variable in scope is equally likely
/// to be picked as an operand, and the odds of picking exactly the variable
/// being assigned to shrink as the program introduces more variables.
///
/// This type system counteracts that with deliberately simple logic: while
/// generating the right-hand side of a scalar assignment, the variable being
/// assigned to is weighted much more heavily than every other variable in
/// scope. Statements of the form 'x = x <op> ...' are therefore common, and
/// each one occurring in a loop body forms a recurrence whose latency the II
/// has to cover.
///
/// The bias is expressed purely through
/// 'getExistingScalarParameterProbabilityTable' rather than by discarding the
/// other variables. This retains program diversity and, more importantly,
/// cannot starve the generator: the assignment target may well be rejected by
/// an unrelated constraint of another type system in the same conjunction (e.g.
/// its type not matching what the surrounding expression requires), in which
/// case a non-preferred variable simply keeps its default weight.
class HighIITypeSystem final
    : public TypeSystem<HighIITypingContext, HighIITypeSystem> {
public:
  TransferFnArray<ast::ScalarAssignmentStatement>
  getScalarAssignmentStatementTransferFns() override;

  static ProbabilityTable<ExistingScalarParameterKey>
  getExistingScalarParameterProbabilityTable(
      const HighIITypingContext &context);
};

} // namespace dynamatic::gen

#endif
