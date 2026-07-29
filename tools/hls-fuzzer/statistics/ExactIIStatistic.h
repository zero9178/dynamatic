#ifndef DYNAMATIC_HLS_FUZZER_STATISTICS_EXACTIISTATISTIC
#define DYNAMATIC_HLS_FUZZER_STATISTICS_EXACTIISTATISTIC

#include "Histogram.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <filesystem>
#include <map>

namespace dynamatic {

/// Statistic evaluating how exactly the 'ExactIITypeSystem' hits the initiation
/// interval it builds a program for. It is specific to the 'resource-sharing'
/// target: only there is every program generated for one prescribed II (drawn
/// anew per program, which the target hands to 'update'), and only innermost
/// loops are expected to meet that II exactly (an outer loop's II is dominated
/// by its inner loop's execution rather than by any recurrence, see
/// 'ExactIITypeSystem').
///
/// For every innermost loop of every program it therefore records a pair of
/// the program's *wanted* II (the prescribed target) and the loop's *achieved*
/// II (as measured by the II instrumentation), from which the *distance*
/// achieved - wanted follows: the residual the type system, buffer placement,
/// and the loop's control together leave. A distance of zero is a perfect hit,
/// and its distribution is the accuracy of the II system. A positive distance
/// is latency buffer placement or control added on top of the recurrence; a
/// negative one shows up too, since a loop that runs only a few iterations need
/// not reach the steady-state II its recurrence bounds it to from below, and
/// the median is over intervals that include such an activation's.
///
/// A loop contributes exactly one sample, the median of the intervals its
/// iterations were taken in at, however often it was activated. The number of
/// activations is a property of the loop nest around it, not of the II system,
/// so counting each activation separately would weight a program's loops by
/// their enclosing trip counts and make the histograms a measure of the
/// generated nesting as much as of the achieved II. The median rather than the
/// mean because it is the interval the loop typically initiates at, unmoved by
/// the outliers a real run produces (an activation's warm-up, an iteration held
/// up by memory contention or a shared unit).
///
/// Requires the flow to have been compiled with '--instrument-ii', which
/// produces the achieved II.
class ExactIIStatistic {
public:
  /// Records the innermost loops of one program. 'wanted' is the II the program
  /// was generated for, which the caller knows from the type system that
  /// generated it; 'outputDir' is the output directory dynamatic used, read for
  /// the II instrumentation's report. A program whose report is missing
  /// contributes nothing.
  void update(std::size_t wanted, const std::filesystem::path &outputDir);

  /// Merges the samples gathered by 'rhs' into this statistic.
  void merge(const ExactIIStatistic &rhs);

  void print(llvm::raw_ostream &os) const;

  /// Returns an object holding, per wanted II, the histogram of achieved IIs,
  /// plus the overall distance histogram.
  llvm::json::Value toJSON() const;

  /// Replaces the samples with the ones described by 'value', which must have
  /// been created by 'toJSON'.
  bool fromJSON(const llvm::json::Value &value, llvm::json::Path path);

  constexpr static llvm::StringRef CATEGORY = "Exact II";

private:
  /// Per-wanted-II histograms of the achieved II of the innermost loops that
  /// were built for that wanted II. Keeps the two related so a plot can lay the
  /// achieved II out against the wanted one and against the ideal 'achieved ==
  /// wanted' line.
  std::map<std::size_t, Histogram<double>> achievedByWanted;

  /// Histogram of the distance 'achieved - wanted' across all innermost loops,
  /// regardless of which wanted II they were built for. This is the headline
  /// accuracy of the II system: a spike at zero means the prescribed II is hit
  /// exactly.
  Histogram<double> distances;
};

} // namespace dynamatic
#endif
