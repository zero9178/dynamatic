#ifndef DYNAMATIC_HLS_FUZZER_TARGET_RANDOMCTYPESYSTEM
#define DYNAMATIC_HLS_FUZZER_TARGET_RANDOMCTYPESYSTEM

#include "DynamaticTypeSystem.h"
#include "TerminationTypeSystem.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/LimitTypeSystem.h"
#include "hls-fuzzer/TypeSystem.h"

namespace dynamatic::gen {
/// Type system for the '--random-c' target.
/// Combines the dynamatic type system, the limit type system and the
/// termination type system. The latter ensures generated programs always
/// terminate by bounding loop counts and forbidding writes to loop iteration
/// variables.
class RandomCTypeSystem final
    : public ConjunctionTypeSystemBase<RandomCTypeSystem, DynamaticTypeSystem,
                                       LimitTypeSystem, TerminationTypeSystem> {
public:
  /// Returns the generation limits both this target and the
  /// '--resource-sharing' target generate with (see
  /// 'ResourceSharingTypeSystem'). The two targets are compared directly
  /// against each other by 'experiments/compare-generators.sh', so they must
  /// share one set of limits: the numbers then isolate *how* the programs are
  /// generated rather than how large the two generators are allowed to grow
  /// them.
  ///
  /// The budgets are sized for what the '--resource-sharing' generator needs,
  /// which is the more demanding of the two: its 'ExactIITypeSystem' turns
  /// every innermost-loop assignment into a recurrence introducing a fresh
  /// variable, and realizes one-cycle recurrence steps with loads from
  /// integer, never-written arrays that must be creatable when no existing one
  /// fits.
  ///
  /// The expression depth is the one limit '--resource-sharing' raises on top
  /// of this: a recurrence spine may need to be deeper than an expression is
  /// otherwise allowed to grow. Everything hanging off a spine is capped at the
  /// depth below again, so it remains the effective limit for ordinary
  /// expressions in both targets.
  static constexpr LimitTypeSystem::Options getLimitOptions() {
    LimitTypeSystem::Options options{};
    options.maxTotalStatements = 20;
    options.maxScalarParam = 64;
    options.maxArrayParam = 64;
    return options;
  }

  explicit RandomCTypeSystem(Randomly &random)
      : ConjunctionTypeSystemBase(DynamaticTypeSystem(),
                                  LimitTypeSystem(random, getLimitOptions()),
                                  TerminationTypeSystem(random)) {}
};
} // namespace dynamatic::gen
#endif
