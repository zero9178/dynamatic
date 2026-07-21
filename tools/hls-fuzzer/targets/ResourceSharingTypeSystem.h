#ifndef DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM
#define DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM

#include "DynamaticTypeSystem.h"
#include "ExactIITypeSystem.h"
#include "SharingAffinityTypeSystem.h"
#include "SpineLatencyModel.h"
#include "TerminationTypeSystem.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/LimitTypeSystem.h"
#include "hls-fuzzer/Randomly.h"
#include "hls-fuzzer/SequenceLoopGeneratorTypeSystem.h"
#include "hls-fuzzer/TypeSystem.h"

#include <cstddef>

namespace dynamatic::gen {
/// Type system for the '--resource-sharing' target.
/// Identical to the 'RandomCTypeSystem' except that it additionally conjoins:
/// * The 'SequenceLoopGeneratorTypeSystem', which forces the start value of
///   every structured for loop to be 0 and its end value to be of the form
///   '<variable> & 0x7'.
/// * The 'SharingAffinityTypeSystem', which biases the generator towards
///   reusing operators and types that have already produced a
///   resource-shareable operation, so that '--sharing' has more actual
///   sharing opportunities to find in the generated program.
///   TEMPORARILY DISABLED for the ongoing experiment.
/// * The 'ExactIITypeSystem', which gives every scalar assignment in a loop a
///   loop-carried dependency of one exact latency, drawn anew for each
///   generated program. Programs therefore spread evenly over a range of
///   initiation intervals instead of clustering around the one II that random
///   generation happens to produce.
class ResourceSharingTypeSystem final
    : public ConjunctionTypeSystemBase<
          ResourceSharingTypeSystem, DynamaticTypeSystem, LimitTypeSystem,
          TerminationTypeSystem, SequenceLoopGeneratorTypeSystem,
          /*SharingAffinityTypeSystem,*/ ExactIITypeSystem> {
  /// Inclusive bounds of the uniformly drawn initiation interval every loop of
  /// a generated program is built for.
  constexpr static std::size_t MIN_TARGET_II = 1;
  constexpr static std::size_t MAX_TARGET_II = SpineLatencyModel::MAX_LATENCY;

  /// Maximum expression depth. Deeper than the generator's default as
  /// 'ExactIITypeSystem' spends depth on the operators realizing the target II,
  /// which must never be cut short by this limit. It only ever applies to those
  /// operators: everything else is kept at the generator's usual depth by
  /// 'MAX_OFF_SPINE_EXPRESSION_DEPTH', which is what keeps expressions from
  /// growing exponentially with the target II.
  constexpr static std::size_t MAX_EXPRESSION_DEPTH = 16;

  /// Maximum depth of the expressions hanging off a recurrence. Matches the
  /// generator's default expression depth.
  constexpr static std::size_t MAX_OFF_SPINE_EXPRESSION_DEPTH =
      LimitTypeSystem::Options{}.maxExpressionDepth;

  /// Maximum number of scalar parameters. Higher than the generator's default
  /// since 'ExactIITypeSystem' makes every scalar assignment in a loop
  /// introduce a new variable.
  constexpr static std::size_t MAX_SCALAR_PARAM = 32;

  /// Maximum number of array parameters, raised well above the generator's
  /// default of eight. 'ExactIITypeSystem' partitions arrays into read-only
  /// integer arrays and write-only floating-point arrays, so the two can no
  /// longer share one array and a program needs roughly twice as many. More
  /// importantly, an integer recurrence realizes a one-cycle step with an array
  /// load, whose (read-only, integer) array must be creatable when no existing
  /// one fits; were the budget exhausted at that point, the spine would have no
  /// other one-cycle operator to fall back on and generation would get stuck.
  constexpr static std::size_t MAX_ARRAY_PARAM = 64;

public:
  /// Constructs the type system, drawing the initiation interval its loops are
  /// built for at random. 'latencies' must have been built for the same clock
  /// period the generated program is compiled with (see
  /// 'TARGET_CLOCK_PERIOD_NS').
  explicit ResourceSharingTypeSystem(Randomly &random,
                                     const SpineLatencyModel &latencies)
      : ResourceSharingTypeSystem(
            random, latencies,
            random.getInteger<std::size_t>(MIN_TARGET_II, MAX_TARGET_II)) {}

  /// Returns the initiation interval the loops of the generated program are
  /// built for.
  std::size_t getTargetII() const { return targetII; }

private:
  ResourceSharingTypeSystem(Randomly &random,
                            const SpineLatencyModel &latencies,
                            std::size_t targetII)
      : ConjunctionTypeSystemBase(
            DynamaticTypeSystem(),
            LimitTypeSystem([] {
              LimitTypeSystem::Options options{};
              options.maxExpressionDepth = MAX_EXPRESSION_DEPTH;
              options.maxScalarParam = MAX_SCALAR_PARAM;
              options.maxArrayParam = MAX_ARRAY_PARAM;
              return options;
            }()),
            TerminationTypeSystem(random), SequenceLoopGeneratorTypeSystem(),
            /*SharingAffinityTypeSystem(),*/
            ExactIITypeSystem(random, latencies, targetII,
                              MAX_OFF_SPINE_EXPRESSION_DEPTH,
                              MAX_EXPRESSION_DEPTH)),
        targetII(targetII) {}

  std::size_t targetII;
};
} // namespace dynamatic::gen
#endif
