#ifndef DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM
#define DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM

#include "DynamaticTypeSystem.h"
#include "ExactIITypeSystem.h"
#include "RandomCTypeSystem.h"
#include "SharingAffinityTypeSystem.h"
#include "SpineLatencyModel.h"
#include "TargetUtils.h"
#include "TerminationTypeSystem.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/LimitTypeSystem.h"
#include "hls-fuzzer/Randomly.h"
#include "hls-fuzzer/SequenceLoopGeneratorTypeSystem.h"
#include "hls-fuzzer/TypeSystem.h"

#include <cstddef>

namespace dynamatic::gen {
/// Type system for the '--resource-sharing' target.
/// Generates with the same limits as the 'RandomCTypeSystem' -- save for the
/// expression depth a recurrence spine needs, see 'MAX_EXPRESSION_DEPTH' --
/// except that it additionally conjoins:
/// * The 'SequenceLoopGeneratorTypeSystem', which forces the start value of
///   every structured for loop to be 0 and its end value to be of the form
///   '<variable> & 0x7'.
/// * The 'SharingAffinityTypeSystem', which biases the generator towards
///   reusing operators and types that have already produced a
///   resource-shareable operation, so that '--sharing' has more actual
///   sharing opportunities to find in the generated program.
///   TEMPORARILY DISABLED for the ongoing experiment.
/// * The 'ExactIITypeSystem', which turns every scalar assignment in an
///   innermost loop into a loop-carried recurrence of about one target latency,
///   drawn anew for each generated program. Programs therefore spread over a
///   range of initiation intervals instead of clustering around the one II that
///   random generation happens to produce.
class ResourceSharingTypeSystem final
    : public ConjunctionTypeSystemBase<
          ResourceSharingTypeSystem, DynamaticTypeSystem, LimitTypeSystem,
          TerminationTypeSystem, SequenceLoopGeneratorTypeSystem,
          /*SharingAffinityTypeSystem,*/ ExactIITypeSystem> {
  /// Inclusive bounds of the uniformly drawn initiation interval every
  /// innermost loop of a generated program is built for.
  constexpr static std::size_t MIN_TARGET_II = 1;
  constexpr static std::size_t MAX_TARGET_II = 12;

  /// Maximum expression depth. Deeper than the shared limit as a spine spends
  /// depth on the operators realizing the target II, which this limit must
  /// comfortably exceed so it never cuts a spine short. A pipelined operator
  /// costs one level per cycle it covers (an integer load chain being the
  /// deepest at one level per cycle), but a *combinational* one has to be
  /// repeated until its accumulated delay no longer meets the clock period,
  /// which takes up to eight levels per cycle at the periods and delays the
  /// components are characterized with. Such a run is only ever needed for the
  /// cycles no pipelined operator can cover -- at most two, the largest gap a
  /// floating-point multiplication's latency leaves -- so a spine needs about
  /// 'MAX_TARGET_II + 16' levels in the worst case it is expected to reach, and
  /// this leaves some slack on top.
  ///
  /// Everything hanging off a spine is kept at the shared depth by
  /// 'MAX_OFF_SPINE_EXPRESSION_DEPTH', which is what keeps expressions from
  /// growing exponentially with the II.
  constexpr static std::size_t MAX_EXPRESSION_DEPTH = MAX_TARGET_II + 24;

  /// Maximum depth of the expressions hanging off a recurrence. Matches the
  /// expression depth the '--random-c' target generates with, so that ordinary
  /// expressions are bounded identically in both targets.
  constexpr static std::size_t MAX_OFF_SPINE_EXPRESSION_DEPTH =
      RandomCTypeSystem::getLimitOptions().maxExpressionDepth;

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
            LimitTypeSystem(random, [] {
              // Every limit but the expression depth is the one '--random-c'
              // generates with, so that the two generators are directly
              // comparable; see 'RandomCTypeSystem::getLimitOptions'.
              LimitTypeSystem::Options options =
                  RandomCTypeSystem::getLimitOptions();
              options.maxExpressionDepth = MAX_EXPRESSION_DEPTH;
              return options;
            }()),
            TerminationTypeSystem(random), SequenceLoopGeneratorTypeSystem(),
            /*SharingAffinityTypeSystem(),*/
            ExactIITypeSystem(random, latencies, TARGET_CLOCK_PERIOD_NS,
                              targetII, MAX_OFF_SPINE_EXPRESSION_DEPTH)),
        targetII(targetII) {}

  std::size_t targetII;
};
} // namespace dynamatic::gen
#endif
