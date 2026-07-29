#include "ExactIIStatistic.h"
#include "IIReport.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Format.h"

#include <optional>

using namespace dynamatic;

void ExactIIStatistic::update(std::size_t wanted,
                              const std::filesystem::path &outputDir) {
  // The II instrumentation reports one line per loop iteration; 'parseIIReport'
  // gathers those into one entry per loop, whose achieved II is the median of
  // the intervals its iterations were taken in at.
  for (const LoopIIReport &report : parseIIReport(outputDir)) {
    // Only innermost loops are expected to meet the wanted II: an outer loop's
    // II is dominated by its inner loop's execution rather than by any
    // recurrence (see 'ExactIITypeSystem').
    if (!report.isInnermost())
      continue;

    // A loop no activation of which ran two or more iterations has no interval
    // to measure an II from, and nothing to compare against the wanted one.
    // Neither has a loop that carries nothing from one iteration to the next,
    // which the type system does not attempt to give an II and which the
    // monitor reports no interval for.
    std::optional<double> ii = report.achievedII();
    if (!ii)
      continue;

    achievedByWanted[wanted].add(*ii);
    distances.add(*ii - static_cast<double>(wanted));
  }
}

void ExactIIStatistic::merge(const ExactIIStatistic &rhs) {
  for (const auto &[wanted, hist] : rhs.achievedByWanted)
    achievedByWanted[wanted].merge(hist);
  distances.merge(rhs.distances);
}

void ExactIIStatistic::print(llvm::raw_ostream &os) const {
  os << CATEGORY << " (innermost loops, wanted vs achieved II):\n";
  for (const auto &[wanted, hist] : achievedByWanted) {
    os << "  wanted II=" << wanted << " (gathered over " << hist.total()
       << " loops): median achieved II=" << llvm::format("%.2f", hist.median())
       << '\n';
    for (const auto &[ii, count] : hist)
      os << "    achieved II=" << llvm::format("%.2f", ii) << ": " << count
         << " occurrence(s)\n";
  }

  // The residual left over after the type system, buffer placement and the
  // loop's control: zero is a perfect hit.
  os << "  distance (achieved - wanted, gathered over " << distances.total()
     << " loops):\n";
  for (const auto &[distance, count] : distances)
    os << "    distance=" << llvm::format("%.2f", distance) << ": " << count
       << " occurrence(s)\n";
  os << "  median distance: " << llvm::format("%.2f", distances.median())
     << '\n';
}

llvm::json::Value ExactIIStatistic::toJSON() const {
  // An array of '{wanted, achieved}' objects rather than an object keyed by
  // the wanted II, as JSON object keys can only be strings.
  llvm::json::Array byWanted;
  for (const auto &[wanted, hist] : achievedByWanted)
    byWanted.push_back(llvm::json::Object{
        {"wanted", static_cast<int64_t>(wanted)},
        {"achieved", hist},
    });

  return llvm::json::Object{
      {"achievedByWanted", std::move(byWanted)},
      {"distance", distances},
  };
}

bool ExactIIStatistic::fromJSON(const llvm::json::Value &value,
                                llvm::json::Path path) {
  llvm::json::ObjectMapper mapper(value, path);
  if (!mapper || !mapper.map("distance", distances))
    return false;

  const llvm::json::Array *byWanted = nullptr;
  llvm::json::Path byWantedPath = path.field("achievedByWanted");
  if (const llvm::json::Object *object = value.getAsObject())
    byWanted = object->getArray("achievedByWanted");
  if (!byWanted) {
    byWantedPath.report("expected array");
    return false;
  }

  achievedByWanted.clear();
  for (const auto &[index, entry] : llvm::enumerate(*byWanted)) {
    int64_t wanted;
    Histogram<double> hist;
    llvm::json::ObjectMapper entryMapper(entry, byWantedPath.index(index));
    if (!entryMapper || !entryMapper.map("wanted", wanted) ||
        !entryMapper.map("achieved", hist))
      return false;

    achievedByWanted[static_cast<std::size_t>(wanted)].merge(hist);
  }
  return true;
}
