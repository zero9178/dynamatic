#ifndef DYNAMATIC_HLS_FUZZER_STATISTICS_STALLSTATISTIC
#define DYNAMATIC_HLS_FUZZER_STATISTICS_STALLSTATISTIC

#include "Histogram.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <filesystem>
#include <map>

namespace dynamatic {

/// Distribution of a per-cycle percentage in which every program carries the
/// same weight, no matter how long it ran. Each program contributes a total
/// weight of one, spread over the percentages its cycles hit, so the result
/// describes the cycles of an average program rather than the cycles of the
/// corpus.
///
/// Weighting programs equally is what makes the numbers say anything about the
/// generator that produced them. Pooling raw cycles instead would weigh each
/// program by its length: a program running to the simulation timeout covers
/// four to five orders of magnitude more cycles than a short one, and would
/// alone decide the shape of the distribution.
class NormalizedHistogram {
public:
  /// Folds in one program, whose 'cycles' map each observed percentage to the
  /// number of cycles that hit it. Programs without cycles are ignored.
  void addProgram(const Histogram<double> &cycles);

  /// Merges the programs of 'rhs' into this histogram.
  void merge(const NormalizedHistogram &rhs);

  /// Number of programs folded in.
  std::size_t programs() const { return numPrograms; }

  bool empty() const { return weights.empty(); }

  /// The share of an average program's cycles spent at 'weight', in percent.
  /// Shares across the whole histogram add up to 100.
  double share(double weight) const;

  /// Ordered iteration over '{percentage, weight}' pairs, for rendering. Pass a
  /// weight through 'share' to turn it into a share of a program's cycles.
  auto begin() const { return weights.begin(); }
  auto end() const { return weights.end(); }

  /// Returns an object holding the number of folded-in programs and the raw
  /// per-percentage weights.
  ///
  /// The weights are written as summed by 'addProgram' rather than as the
  /// shares 'share' derives from them, as only the raw pair of weight and
  /// program count can be merged into another histogram.
  llvm::json::Value toJSON() const;

  /// Replaces the weights with the ones described by 'value', which must have
  /// been created by 'toJSON'.
  bool fromJSON(const llvm::json::Value &value, llvm::json::Path path);

private:
  /// Summed per-program weights, each program having contributed a total of
  /// one across all its percentages.
  std::map<double, double> weights;
  std::size_t numPrograms = 0;
};

/// Free-function forms of 'NormalizedHistogram::toJSON' and
/// 'NormalizedHistogram::fromJSON', so that a histogram nested in another
/// object can be (de)serialized by 'llvm::json', which reaches them through
/// argument-dependent lookup rather than as members.
inline llvm::json::Value toJSON(const NormalizedHistogram &histogram) {
  return histogram.toJSON();
}

inline bool fromJSON(const llvm::json::Value &value,
                     NormalizedHistogram &histogram, llvm::json::Path path) {
  return histogram.fromJSON(value, path);
}

/// Statistic gathering how much of a circuit is stalled or backpressured over
/// time, as measured by the stall instrumentation. Requires the flow to have
/// been compiled with '--instrument-stalls'.
///
/// The instrumentation reports the absolute number of stalled and
/// backpressured channels of one simulated cycle per line, which is not
/// comparable across designs of different sizes. Both are therefore normalized
/// to the percentage of the design's channels they cover before being recorded,
/// turning the per-cycle stream into a distribution over a program's cycles:
/// how many of them were 0% stalled, how many 50%, and so on. Programs are then
/// folded together with equal weight (see 'NormalizedHistogram').
class StallStatistic {
public:
  /// Records the cycles of an additional simulation. 'outputDir' should be the
  /// output directory used by dynamatic.
  void update(const std::filesystem::path &outputDir);

  /// Merges the samples gathered by 'rhs' into this statistic.
  void merge(const StallStatistic &rhs);

  void print(llvm::raw_ostream &os) const;

  /// Returns an object holding the stalled and backpressured distributions
  /// along with the total number of cycles behind them.
  llvm::json::Value toJSON() const;

  /// Replaces the samples with the ones described by 'value', which must have
  /// been created by 'toJSON'.
  bool fromJSON(const llvm::json::Value &value, llvm::json::Path path);

  constexpr static llvm::StringRef CATEGORY = "Stalls";

private:
  /// Distribution of the percentage of a design's channels that were stalled
  /// (i.e. waiting for a token) during a cycle. Percentages are kept exact
  /// rather than bucketed: a design only ever produces as many distinct
  /// percentages as it has channels, so the 0% and 100% entries mean precisely
  /// no and all channels stalled.
  NormalizedHistogram stalledPercentages;

  /// Same as 'stalledPercentages', but for the channels that were
  /// backpressured (i.e. holding a token the consumer is not accepting).
  NormalizedHistogram backpressuredPercentages;

  /// Total number of cycles folded in, reported as context for the weights.
  std::size_t numCycles = 0;
};

} // namespace dynamatic
#endif
