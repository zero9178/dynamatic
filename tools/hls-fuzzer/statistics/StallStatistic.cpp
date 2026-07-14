#include "StallStatistic.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/LineIterator.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <optional>

using namespace dynamatic;

void NormalizedHistogram::addProgram(const Histogram<double> &cycles) {
  std::size_t total = cycles.total();
  if (total == 0)
    return;

  ++numPrograms;
  for (const auto &[percentage, count] : cycles)
    weights[percentage] +=
        static_cast<double>(count) / static_cast<double>(total);
}

void NormalizedHistogram::merge(const NormalizedHistogram &rhs) {
  for (const auto &[percentage, weight] : rhs.weights)
    weights[percentage] += weight;
  numPrograms += rhs.numPrograms;
}

double NormalizedHistogram::share(double weight) const {
  if (numPrograms == 0)
    return 0.0;
  return 100.0 * weight / static_cast<double>(numPrograms);
}

/// Prints the '  <p>%: <s>% of cycles' lines of a normalized histogram, each
/// prefixed with 'indent'.
static void printNormalizedHistogram(llvm::raw_ostream &os,
                                     llvm::StringRef indent,
                                     const NormalizedHistogram &hist) {
  for (const auto &[percentage, weight] : hist)
    os << indent << llvm::format("%.2f", percentage) << "%: "
       << llvm::format("%.2f", hist.share(weight)) << "% of cycles\n";
}

void StallStatistic::update(const std::filesystem::path &outputDir) {
  llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
      llvm::MemoryBuffer::getFile((outputDir / "sim" / "report.txt").string());
  if (!buffer)
    return;

  // Gathered per program first, then folded in with a weight of one, so that a
  // long-running program does not outweigh a short one.
  Histogram<double> stalledCycles, backpressuredCycles;

  // The 'stall_reporter' reports every simulated cycle with a line of the form:
  //   'STALL_INSTRUMENT: cycle=<c> stalled=<n>/<total>
  //   backpressured=<m>/<total>'
  // where 'total' is the number of channels in the design, 'n' how many of them
  // were stalled during cycle 'c' and 'm' how many were backpressured.
  for (llvm::line_iterator it(**buffer, /*SkipBlanks=*/true); !it.is_at_eof();
       ++it) {
    llvm::StringRef ref = *it;
    if (!ref.contains("STALL_INSTRUMENT:"))
      continue;

    // Returns the whitespace-delimited value following 'key=' (with 'key='
    // included in the argument), or nullopt if 'key=' does not appear.
    auto field = [&](llvm::StringRef key) -> std::optional<llvm::StringRef> {
      size_t pos = ref.find(key);
      if (pos == llvm::StringRef::npos)
        return std::nullopt;
      return ref.drop_front(pos + key.size()).take_until([](char c) {
        return c == ' ';
      });
    };

    // Reduces a '<count>/<total>' field to the percentage of channels it
    // covers. A design without channels has no meaningful percentage and is
    // skipped.
    auto percentage = [&](llvm::StringRef key) -> std::optional<double> {
      std::optional<llvm::StringRef> ratioField = field(key);
      if (!ratioField)
        return std::nullopt;

      auto [countStr, totalStr] = ratioField->split('/');
      uint64_t count = 0, total = 0;
      if (countStr.getAsInteger(10, count) ||
          totalStr.getAsInteger(10, total) || total == 0)
        return std::nullopt;
      return 100.0 * static_cast<double>(count) / static_cast<double>(total);
    };

    if (std::optional<double> stalled = percentage("stalled="))
      stalledCycles.add(*stalled);
    if (std::optional<double> backpressured = percentage("backpressured="))
      backpressuredCycles.add(*backpressured);
  }

  numCycles += stalledCycles.total();
  stalledPercentages.addProgram(stalledCycles);
  backpressuredPercentages.addProgram(backpressuredCycles);
}

void StallStatistic::merge(const StallStatistic &rhs) {
  stalledPercentages.merge(rhs.stalledPercentages);
  backpressuredPercentages.merge(rhs.backpressuredPercentages);
  numCycles += rhs.numCycles;
}

void StallStatistic::print(llvm::raw_ostream &os) const {
  os << CATEGORY << " (gathered over " << stalledPercentages.programs()
     << " programs, " << numCycles << " cycles):\n";
  os << "  stalled channels:\n";
  printNormalizedHistogram(os, "    ", stalledPercentages);
  os << "  backpressured channels:\n";
  printNormalizedHistogram(os, "    ", backpressuredPercentages);
}
