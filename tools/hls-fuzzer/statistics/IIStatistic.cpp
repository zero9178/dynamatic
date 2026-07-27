#include "IIStatistic.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/LineIterator.h"
#include "llvm/Support/MemoryBuffer.h"

#include <optional>

using namespace dynamatic;

/// Prints the '  II=<x>: <n> occurrence(s)' lines of an II histogram followed
/// by its median, each line prefixed with 'indent'.
static void printIIHistogram(llvm::raw_ostream &os, llvm::StringRef indent,
                             const Histogram<double> &hist) {
  for (const auto &[ii, count] : hist)
    os << indent << "II=" << llvm::format("%.2f", ii) << ": " << count
       << " occurrence(s)\n";
  os << indent << "median loop II: " << llvm::format("%.2f", hist.median())
     << '\n';
}

void IIStatistic::update(const std::filesystem::path &outputDir) {
  llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
      llvm::MemoryBuffer::getFile((outputDir / "sim" / "report.txt").string());
  if (!buffer)
    return;

  // The 'ii_monitor' reports each measured loop activation window with a line
  // of the form:
  //   'II_INSTRUMENT: loop=<path> drained=<bool> depth=<d>/<m> II=<int|n/a>
  //   IIctrl=<float|n/a> iterations=<int>'
  // where 'II' is measured on the loop's recurrence channels -- the shortest
  // interval each of them was fired at, maximized over them (or 'n/a' when the
  // window fired none of them twice) -- 'depth' is the loop's nesting depth 'd'
  // and the deepest depth 'm' reachable in its nest (equal to 'd' for an
  // innermost loop), and 'iterations' the number of iterations observed.
  //
  // 'IIctrl' -- the average interval between the loop's control tokens -- is
  // deliberately ignored: the control network runs ahead of the loop-carried
  // dependency until the buffers coupling it to the data fill up, so it reads
  // far too low on a window of a few iterations (see 'ii_monitor').
  for (llvm::line_iterator it(**buffer, /*SkipBlanks=*/true); !it.is_at_eof();
       ++it) {
    llvm::StringRef ref = *it;
    if (!ref.contains("II_INSTRUMENT:"))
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

    // Reduce 'depth=<d>/<m>' to a depth measured from the innermost loop
    // outwards (0 == innermost). Both a 1-of-2 and a 2-of-3 loop map to 1.
    std::optional<int> depthFromInnermost;
    if (std::optional<llvm::StringRef> depthField = field("depth=")) {
      auto [depthStr, maxStr] = depthField->split('/');
      unsigned depth = 0, maxDepth = 0;
      if (!depthStr.getAsInteger(10, depth) &&
          !maxStr.getAsInteger(10, maxDepth) && maxDepth >= depth)
        depthFromInnermost = static_cast<int>(maxDepth - depth);
    }

    // Every window contributes to the iteration histogram, including
    // single-iteration ones (which report 'II=n/a').
    if (std::optional<llvm::StringRef> itersField = field("iterations=")) {
      unsigned iters = 0;
      if (!itersField->getAsInteger(10, iters))
        iterationCounts.add(iters);
    }

    // 'II=n/a' fails to parse as a double and is skipped here; such windows
    // only contribute to the iteration histogram above. So is a window the
    // monitor could not see to the end of ('drained=false'), which is missing
    // however many of its intervals had yet to arrive and can therefore only
    // report an II that is too large.
    std::optional<llvm::StringRef> drainedField = field("drained=");
    if (drainedField && *drainedField != "true")
      continue;

    if (std::optional<llvm::StringRef> iiField = field("II=")) {
      double ii = 0.0;
      if (!iiField->getAsDouble(ii)) {
        iiCounts.add(ii);
        if (depthFromInnermost)
          iiCountsByDepth[*depthFromInnermost].add(ii);
      }
    }
  }
}

void IIStatistic::merge(const IIStatistic &rhs) {
  iiCounts.merge(rhs.iiCounts);
  for (const auto &[depth, hist] : rhs.iiCountsByDepth)
    iiCountsByDepth[depth].merge(hist);
  iterationCounts.merge(rhs.iterationCounts);
}

void IIStatistic::print(llvm::raw_ostream &os) const {
  // Overall II histogram (across all loops, regardless of depth).
  os << CATEGORY << " (gathered over " << iiCounts.total() << " loops):\n";
  printIIHistogram(os, "  ", iiCounts);

  // Same histogram, split by the loop's depth from the innermost loop.
  os << "  by depth from innermost:\n";
  for (const auto &[depth, hist] : iiCountsByDepth) {
    os << "    depth " << depth << (depth == 0 ? " (innermost)" : "")
       << " (gathered over " << hist.total() << " loops):\n";
    printIIHistogram(os, "      ", hist);
  }

  // Iteration count histogram (across all windows, including single-iteration
  // ones without a measurable II).
  os << "  iteration count (gathered over " << iterationCounts.total()
     << " loops):\n";
  for (const auto &[iters, count] : iterationCounts)
    os << "    iterations=" << iters << ": " << count << " occurrence(s)\n";
  os << "  median iterations: "
     << llvm::format("%.2f", iterationCounts.median()) << '\n';
}

llvm::json::Value IIStatistic::toJSON() const {
  // An array of '{depth, ii}' objects rather than an object keyed by depth, as
  // JSON object keys can only be strings.
  llvm::json::Array byDepth;
  for (const auto &[depth, hist] : iiCountsByDepth)
    byDepth.push_back(llvm::json::Object{
        {"depth", depth},
        {"ii", hist},
    });

  return llvm::json::Object{
      {"ii", iiCounts},
      {"iiByDepth", std::move(byDepth)},
      {"iterations", iterationCounts},
  };
}

bool IIStatistic::fromJSON(const llvm::json::Value &value,
                           llvm::json::Path path) {
  llvm::json::ObjectMapper mapper(value, path);
  if (!mapper || !mapper.map("ii", iiCounts) ||
      !mapper.map("iterations", iterationCounts))
    return false;

  const llvm::json::Array *byDepth = nullptr;
  llvm::json::Path byDepthPath = path.field("iiByDepth");
  if (const llvm::json::Object *object = value.getAsObject())
    byDepth = object->getArray("iiByDepth");
  if (!byDepth) {
    byDepthPath.report("expected array");
    return false;
  }

  iiCountsByDepth.clear();
  for (const auto &[index, entry] : llvm::enumerate(*byDepth)) {
    int depth;
    Histogram<double> hist;
    llvm::json::ObjectMapper entryMapper(entry, byDepthPath.index(index));
    if (!entryMapper || !entryMapper.map("depth", depth) ||
        !entryMapper.map("ii", hist))
      return false;

    iiCountsByDepth[depth].merge(hist);
  }
  return true;
}
