#ifndef DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM
#define DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM

#include "DynamaticTypeSystem.h"
#include "HighIITypeSystem.h"
#include "SharingAffinityTypeSystem.h"
#include "TerminationTypeSystem.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/LimitTypeSystem.h"
#include "hls-fuzzer/SequenceLoopGeneratorTypeSystem.h"
#include "hls-fuzzer/TypeSystem.h"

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
/// * The 'HighIITypeSystem', which biases the generator towards assignments
///   that read the variable they write, creating the loop-carried dependencies
///   that force loops to have a high initiation interval.
class ResourceSharingTypeSystem final
    : public ConjunctionTypeSystemBase<
          ResourceSharingTypeSystem, DynamaticTypeSystem, LimitTypeSystem,
          TerminationTypeSystem, SequenceLoopGeneratorTypeSystem,
          SharingAffinityTypeSystem, HighIITypeSystem> {
public:
  explicit ResourceSharingTypeSystem(Randomly &random)
      : ConjunctionTypeSystemBase(
            DynamaticTypeSystem(), LimitTypeSystem(),
            TerminationTypeSystem(random), SequenceLoopGeneratorTypeSystem(),
            SharingAffinityTypeSystem(), HighIITypeSystem()) {}
};
} // namespace dynamatic::gen
#endif
