#ifndef DYNAMATIC_HLS_FUZZER_STATISTICS_CFGCOMPLEXITYSTATISTIC
#define DYNAMATIC_HLS_FUZZER_STATISTICS_CFGCOMPLEXITYSTATISTIC

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <filesystem>
#include <map>

namespace llvm {
class Module;
} // namespace llvm

namespace dynamatic {

/// Structural complexity metrics of a program's control-flow graph, aggregated
/// over every defined function of an LLVM module. Each field isolates one
/// phenomenon rather than folding everything into a single scalar, so the
/// generated population can be characterized along independent axes:
/// how much it loops, how cyclic it is, and how much control reconverges.
struct CFGMetrics {
  /// Number of natural loops, counting nested loops individually.
  std::size_t numLoops = 0;
  /// Depth of the deepest loop nest (a top-level loop has depth 1; a loop-free
  /// function has depth 0).
  std::size_t maxLoopDepth = 0;
  /// Number of back edges, i.e. edges whose target dominates their source.
  /// Each one closes a cycle.
  std::size_t numBackEdges = 0;
  /// Largest basic-block in-degree, i.e. the highest control-flow fan-in.
  std::size_t maxFanIn = 0;
  /// Widest phi node, i.e. the most control-flow paths reconverging with
  /// distinct values at a single point.
  std::size_t maxPhiArity = 0;
};

/// Computes the structural CFG metrics of 'module' (see 'CFGMetrics'). Per-loop
/// and per-phi metrics are maxed across the module, while loop and back-edge
/// counts are summed, so the result describes the whole program.
CFGMetrics computeCFGMetrics(llvm::Module &module);

/// Statistic characterizing the control-flow-graph complexity of each generated
/// program, as measured on the optimized LLVM IR produced by the dynamatic
/// frontend. A separate histogram is kept for each metric of 'CFGMetrics', with
/// one data point contributed per program.
class CFGComplexityStatistic {
public:
  /// Records an additional sample from a program's compilation. 'outputDir'
  /// should be the output directory used by dynamatic (i.e. the one holding the
  /// 'comp' subdirectory).
  void update(const std::filesystem::path &outputDir);

  /// Merges the samples gathered by 'rhs' into this statistic.
  void merge(const CFGComplexityStatistic &rhs);

  void print(llvm::raw_ostream &os) const;

  /// Returns an object holding the number of sampled programs and one histogram
  /// per metric of 'CFGMetrics'.
  llvm::json::Value toJSON() const;

  /// Replaces the samples with the ones described by 'value', which must have
  /// been created by 'toJSON'.
  bool fromJSON(const llvm::json::Value &value, llvm::json::Path path);

  constexpr static llvm::StringRef CATEGORY = "CFG Complexity";

private:
  /// Histogram of one integer-valued metric across all sampled programs,
  /// ordered so that the median can be read off directly.
  struct Histogram {
    std::map<std::size_t, std::size_t> counts;

    void record(std::size_t value) { counts[value]++; }
    void merge(const Histogram &rhs);
    /// Prints the histogram under 'label', reporting the median over 'total'
    /// samples.
    void print(llvm::raw_ostream &os, llvm::StringRef label,
               std::size_t total) const;
  };

  /// Number of programs (test cases) folded into the histograms below.
  std::size_t numPrograms = 0;

  Histogram loops;
  Histogram maxLoopDepth;
  Histogram backEdges;
  Histogram maxFanIn;
  Histogram maxPhiArity;
};

} // namespace dynamatic
#endif
