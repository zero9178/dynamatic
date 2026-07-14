#ifndef DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM
#define DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM

#include "DynamaticTypeSystem.h"
#include "TerminationTypeSystem.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/LimitTypeSystem.h"
#include "hls-fuzzer/SequenceLoopGeneratorTypeSystem.h"
#include "hls-fuzzer/TypeSystem.h"

namespace dynamatic::gen {
/// Type system for the '--resource-sharing' target.
/// Identical to the 'RandomCTypeSystem' except that it additionally conjoins
/// the 'SequenceLoopGeneratorTypeSystem' which forces the start value of every
/// structured for loop to be 0 and its end value to be of the form
/// '<variable> & 0x7'.
class ResourceSharingTypeSystem final
    : public ConjunctionTypeSystemBase<
          ResourceSharingTypeSystem, DynamaticTypeSystem, LimitTypeSystem,
          TerminationTypeSystem, SequenceLoopGeneratorTypeSystem> {
public:
  explicit ResourceSharingTypeSystem(Randomly &random)
      : ConjunctionTypeSystemBase(DynamaticTypeSystem(), LimitTypeSystem(),
                                  TerminationTypeSystem(random),
                                  SequenceLoopGeneratorTypeSystem()) {}
};
} // namespace dynamatic::gen
#endif
