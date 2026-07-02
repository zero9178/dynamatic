#ifndef DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM
#define DYNAMATIC_HLS_FUZZER_TARGET_RESOURCESHARINGTYPESYSTEM

#include "BitwidthTypeSystem.h"
#include "DynamaticTypeSystem.h"
#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/LimitTypeSystem.h"
#include "hls-fuzzer/OptionalTypeSystem.h"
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
          OptionalTypeSystem<BitwidthTypeSystem>,
          SequenceLoopGeneratorTypeSystem> {
public:
  explicit ResourceSharingTypeSystem(Randomly &random)
      : ConjunctionTypeSystemBase(DynamaticTypeSystem(), LimitTypeSystem(),
                                  // Upper bound on what bitwidth can be
                                  // generated in unrestricted contexts.
                                  BitwidthTypeSystem(64, random),
                                  SequenceLoopGeneratorTypeSystem()) {}

  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override;
};
} // namespace dynamatic::gen
#endif
