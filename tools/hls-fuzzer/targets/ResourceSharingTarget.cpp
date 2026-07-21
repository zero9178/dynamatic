#include "ResourceSharingTarget.h"

#include "ResourceSharingTypeSystem.h"
#include "TargetUtils.h"
#include "hls-fuzzer/BasicCGenerator.h"
#include "hls-fuzzer/TargetRegistry.h"
#include "hls-fuzzer/statistics/CFGComplexityStatistic.h"
#include "hls-fuzzer/statistics/ExactIIStatistic.h"
#include "hls-fuzzer/statistics/IIStatistic.h"
#include "hls-fuzzer/statistics/SharingStatistic.h"
#include "hls-fuzzer/statistics/StallStatistic.h"

#include "llvm/Support/FormatVariadic.h"

#include <mutex>

REGISTER_TARGET("resource-sharing", dynamatic::ResourceSharingTarget);

using namespace dynamatic;

namespace {
class ResourceSharingWorker : public AbstractWorker {
public:
  using AbstractWorker::AbstractWorker;

  void generate(llvm::raw_ostream &os, llvm::StringRef functionName) override;

  VerificationResult
  verify(const std::filesystem::path &sourceFile) const override;

  std::vector<Statistic> getStatistics() const override {
    std::lock_guard<std::mutex> guard{statisticMutex};
    std::vector<Statistic> stats;
    if (isStatisticEnabled(IIStatistic::CATEGORY))
      stats.emplace_back(IIStatistic::CATEGORY.str(), iiStatistic);
    if (isStatisticEnabled(ExactIIStatistic::CATEGORY))
      stats.emplace_back(ExactIIStatistic::CATEGORY.str(), exactIIStatistic);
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
  mutable IIStatistic iiStatistic;
  mutable ExactIIStatistic exactIIStatistic;
  mutable StallStatistic stallStatistic;
  mutable SharingStatistic sharingStatistic;
  mutable CFGComplexityStatistic cfgComplexityStatistic;
};

/// Returns the latency model backing 'ResourceSharingTypeSystem', built for the
/// clock period every generated program is compiled with.
/// The model is identical for every program and every worker thread, so it is
/// built once rather than re-reading and re-parsing the timing models for each
/// generated program.
const gen::SpineLatencyModel &getSpineLatencyModel(const Options &options) {
  static gen::SpineLatencyModel model(
      getDynamaticSourceRoot(options.dynamaticExecutablePath) / "data" /
          "components.json",
      TARGET_CLOCK_PERIOD_NS);
  return model;
}

} // namespace

std::unique_ptr<AbstractWorker>
ResourceSharingTarget::createWorker(const Options &options,
                                    Randomly randomly) const {
  return std::make_unique<ResourceSharingWorker>(options, std::move(randomly));
}

void ResourceSharingWorker::generate(llvm::raw_ostream &os,
                                     llvm::StringRef functionName) {
  gen::ResourceSharingTypeSystem resourceSharingTypeSystem(
      random, getSpineLatencyModel(options));
  // Record the II the loops were built for: it is drawn anew for every program
  // and is otherwise nowhere to be seen in a reproducer.
  os << "// Loops generated for an initiation interval of "
     << resourceSharingTypeSystem.getTargetII() << ".\n";
  gen::BasicCGenerator generator(random, resourceSharingTypeSystem);
  generator.generate(os, functionName);
}

AbstractWorker::VerificationResult
ResourceSharingWorker::verify(const std::filesystem::path &sourceFile) const {
  // Both II statistics read the II instrumentation's report, so it must run if
  // either is enabled.
  bool instrumentII = isStatisticEnabled(IIStatistic::CATEGORY) ||
                      isStatisticEnabled(ExactIIStatistic::CATEGORY);
  // Stall instrumentation is TEMPORARILY DISABLED for the ongoing experiment.
  bool instrumentStalls = false;
  // bool instrumentStalls = isStatisticEnabled(StallStatistic::CATEGORY);

  // Compile with the exact same flow as the 'random-c' target so that the two
  // targets differ in nothing but the type system driving generation, and the
  // II, Sharing, and CFG statistics gathered here are directly comparable
  // between them.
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
    if (isStatisticEnabled(IIStatistic::CATEGORY))
      iiStatistic.update(outputDir);
    if (isStatisticEnabled(ExactIIStatistic::CATEGORY))
      exactIIStatistic.update(sourceFile, outputDir);
    if (instrumentStalls)
      stallStatistic.update(outputDir);
    if (isStatisticEnabled(SharingStatistic::CATEGORY))
      sharingStatistic.update(outputDir);
    if (isStatisticEnabled(CFGComplexityStatistic::CATEGORY))
      cfgComplexityStatistic.update(outputDir);
  }

  return result;
}

// TEMPORARILY DISABLED for the ongoing experiment: the differential test
// between the baseline and the resource-shared design. Only the resource-shared
// build and simulation are performed above, matching 'random-c'.
#if 0
AbstractWorker::VerificationResult
ResourceSharingWorker::verifyAgainstBaseline(
    const std::filesystem::path &sourceFile) const {
  // Only the shared design's report is read by the stall statistic below, so
  // the baseline is left uninstrumented to keep its report small.
  llvm::StringRef stallFlag = isStatisticEnabled(StallStatistic::CATEGORY)
                                  ? " --instrument-stalls"
                                  : "";

  VerificationResult result = writeAndPerformShellScriptForTesting(
      sourceFile, [&](llvm::raw_ostream &os) {
        // Baseline invocation. The II instrumentation is always enabled so that
        // the per-loop initiation intervals of both designs can be compared.
        outputDynamaticInvocation(os, sourceFile,
                                  options.dynamaticExecutablePath,
                                  llvm::formatv(R"(
set-output-dir out-baseline
compile --buffer-algorithm fpga20 --instrument-ii
write-hdl
simulate --timeout {0}
set-output-dir out-resource-sharing
compile --sharing --buffer-algorithm fpga20 --instrument-ii{1}
write-hdl
simulate --timeout {0}
)",
                                                1'000'000, stallFlag)
                                      .str());

        // Resource sharing must not change any loop's initiation interval, so
        // the per-loop II values reported by both simulations must match
        // exactly. A mismatch is reported as a bug by exiting with a non-zero
        // exit code.
        os << R"sh(
extract_ii() {
  grep -oP 'II_INSTRUMENT: II=\K[0-9.]+' "$1/sim/report.txt" | sort
}
if [ "$(extract_ii out-baseline)" != "$(extract_ii out-resource-sharing)" ]; then
  echo "II mismatch between baseline and resource sharing"
  exit 1
fi
)sh";
      });

  // The simulation artifacts only exist if the flow ran to completion (i.e. no
  // bug was found and the simulation produced a report).
  if (result == Success) {
    std::filesystem::path sharingOutputDir =
        sourceFile.parent_path() / "out-resource-sharing";
    std::lock_guard<std::mutex> guard{statisticMutex};
    if (isStatisticEnabled(IIStatistic::CATEGORY))
      iiStatistic.update(sharingOutputDir);
    if (isStatisticEnabled(StallStatistic::CATEGORY))
      stallStatistic.update(sharingOutputDir);
    if (isStatisticEnabled(SharingStatistic::CATEGORY))
      sharingStatistic.update(sharingOutputDir);
    if (isStatisticEnabled(CFGComplexityStatistic::CATEGORY))
      cfgComplexityStatistic.update(sharingOutputDir);
  }

  return result;
}
#endif
