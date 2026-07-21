#include "RandomCTarget.h"

#include "RandomCTypeSystem.h"
#include "TargetUtils.h"
#include "hls-fuzzer/BasicCGenerator.h"
#include "hls-fuzzer/TargetRegistry.h"
#include "hls-fuzzer/statistics/ASTStatistic.h"
#include "hls-fuzzer/statistics/CFGComplexityStatistic.h"
#include "hls-fuzzer/statistics/IIStatistic.h"
#include "hls-fuzzer/statistics/SharingStatistic.h"
#include "hls-fuzzer/statistics/StallStatistic.h"

#include <mutex>

REGISTER_TARGET("random-c", dynamatic::RandomCTarget);

using namespace dynamatic;

namespace {
class RandomCWorker : public AbstractWorker {
public:
  explicit RandomCWorker(const Options &options, Randomly &&random)
      : AbstractWorker(options, std::move(random)) {}

  void generate(llvm::raw_ostream &os, llvm::StringRef functionName) override;

  VerificationResult
  verify(const std::filesystem::path &sourceFile) const override;

  std::vector<Statistic> getStatistics() const override {
    std::lock_guard<std::mutex> guard{statisticMutex};
    std::vector<Statistic> stats;
    if (isStatisticEnabled(ASTStatistic::CATEGORY))
      stats.emplace_back(ASTStatistic::CATEGORY.str(), astStatistic);
    if (isStatisticEnabled(IIStatistic::CATEGORY))
      stats.emplace_back(IIStatistic::CATEGORY.str(), iiStatistic);
    if (isStatisticEnabled(StallStatistic::CATEGORY))
      stats.emplace_back(StallStatistic::CATEGORY.str(), stallStatistic);
    if (isStatisticEnabled(SharingStatistic::CATEGORY))
      stats.emplace_back(SharingStatistic::CATEGORY.str(), sharingStatistic);
    if (isStatisticEnabled(CFGComplexityStatistic::CATEGORY))
      stats.emplace_back(CFGComplexityStatistic::CATEGORY.str(),
                         cfgComplexityStatistic);
    return stats;
  }

private:
  mutable std::mutex statisticMutex;
  ASTStatistic astStatistic;
  mutable IIStatistic iiStatistic;
  mutable StallStatistic stallStatistic;
  mutable SharingStatistic sharingStatistic;
  mutable CFGComplexityStatistic cfgComplexityStatistic;
};

} // namespace

std::unique_ptr<AbstractWorker>
RandomCTarget::createWorker(const Options &options, Randomly randomly) const {
  return std::make_unique<RandomCWorker>(options, std::move(randomly));
}

void RandomCWorker::generate(llvm::raw_ostream &os,
                             llvm::StringRef functionName) {
  gen::RandomCTypeSystem dynamaticTypeSystem(random);
  gen::BasicCGenerator generator(random, dynamaticTypeSystem);
  ast::Function function = generator.generate(os, functionName);

  if (isStatisticEnabled(ASTStatistic::CATEGORY)) {
    std::lock_guard<std::mutex> guard{statisticMutex};
    astStatistic.update(function);
  }
}

AbstractWorker::VerificationResult
RandomCWorker::verify(const std::filesystem::path &sourceFile) const {
  bool instrumentII = isStatisticEnabled(IIStatistic::CATEGORY);
  // Stall instrumentation is TEMPORARILY DISABLED for the ongoing experiment.
  bool instrumentStalls = false;
  // bool instrumentStalls = isStatisticEnabled(StallStatistic::CATEGORY);
  // Compile with the same flow as the 'resource-sharing' target (FPGA'20 buffer
  // placement plus credit-based sharing) so that the II, Sharing, and CFG
  // statistics gathered here are directly comparable between the two targets.
  VerificationResult result = performDifferentialTesting(
      sourceFile, options.dynamaticExecutablePath,
      DynamaticOptions()
          .withTimeout(300000)
          .enableII(instrumentII)
          .enableStalls(instrumentStalls)
          .withBufferAlgorithm(DynamaticOptions::FPGA20)
          .enableSharing());

  // The compilation and simulation artifacts only exist if the flow ran to
  // completion (i.e. no bug was found and the simulation produced a report).
  if (result == Success) {
    std::filesystem::path outputDir = sourceFile.parent_path() / "out";
    std::lock_guard<std::mutex> guard{statisticMutex};
    if (instrumentII)
      iiStatistic.update(outputDir);
    if (instrumentStalls)
      stallStatistic.update(outputDir);
    if (isStatisticEnabled(SharingStatistic::CATEGORY))
      sharingStatistic.update(outputDir);
    if (isStatisticEnabled(CFGComplexityStatistic::CATEGORY))
      cfgComplexityStatistic.update(outputDir);
  }

  return result;
}
