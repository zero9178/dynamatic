#ifndef DYNAMATIC_HLS_FUZZER_STATISTICS_SHARINGSTATISTIC
#define DYNAMATIC_HLS_FUZZER_STATISTICS_SHARINGSTATISTIC

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <filesystem>
#include <map>

namespace dynamatic {

/// Statistic gathering how many operations resource sharing manages to merge
/// onto shared units in each generated program. A single data point is the
/// total number of operations sharing a unit in one program, i.e. the sum over
/// all inserted 'handshake.sharing_wrapper' ops of their 'numSharedOperations'
/// attribute. Programs in which no sharing happened contribute a data point of
/// 0, so the histogram and median reflect the whole population of generated
/// programs rather than only those that shared something.
class SharingStatistic {
public:
  /// Records an additional sample from the resource-sharing compilation.
  /// 'outputDir' should be the output directory used by dynamatic (i.e. the
  /// one holding the 'comp' subdirectory).
  void update(const std::filesystem::path &outputDir);

  /// Merges the samples gathered by 'rhs' into this statistic.
  void merge(const SharingStatistic &rhs);

  void print(llvm::raw_ostream &os) const;

  /// Returns an object holding the number of sampled programs and the histogram
  /// of how many operations each of them shared.
  llvm::json::Value toJSON() const;

  /// Replaces the samples with the ones described by 'value', which must have
  /// been created by 'toJSON'.
  bool fromJSON(const llvm::json::Value &value, llvm::json::Path path);

  constexpr static llvm::StringRef CATEGORY = "Sharing";

private:
  /// Histogram mapping the number of operations shared in a program to the
  /// number of programs that exhibited that count. Ordered so that the median
  /// can be computed directly.
  std::map<std::size_t, std::size_t> sharedCounts;

  /// Number of programs (test cases) folded into 'sharedCounts'.
  std::size_t numPrograms = 0;
};

} // namespace dynamatic
#endif
