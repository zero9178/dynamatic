#ifndef DYNAMATIC_HLS_FUZZER_TARGETS_LSQSIZINGTARGET
#define DYNAMATIC_HLS_FUZZER_TARGETS_LSQSIZINGTARGET

#include "../AbstractTarget.h"

namespace dynamatic {

class ResourceSharingTarget : public AbstractTarget {
public:
  std::unique_ptr<AbstractWorker>
  createWorker(const Options &options, Randomly randomly) const override;
};

} // namespace dynamatic

#endif
