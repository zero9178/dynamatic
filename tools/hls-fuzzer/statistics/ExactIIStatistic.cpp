#include "ExactIIStatistic.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/LineIterator.h"
#include "llvm/Support/MemoryBuffer.h"

#include <optional>

using namespace dynamatic;

/// Marker that 'ResourceSharingWorker::generate' writes the wanted II after,
/// e.g. '// Loops generated for an initiation interval of 5.'. Kept in sync
/// with the sentence there.
static constexpr llvm::StringRef WANTED_II_MARKER =
    "initiation interval of ";

/// Reads the wanted II out of the '// Loops generated for an initiation
/// interval of <N>.' comment in 'sourceFile', or nullopt if the file has no
/// such comment.
static std::optional<std::size_t>
readWantedII(const std::filesystem::path &sourceFile) {
  llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
      llvm::MemoryBuffer::getFile(sourceFile.string());
  if (!buffer)
    return std::nullopt;

  for (llvm::line_iterator it(**buffer, /*SkipBlanks=*/true); !it.is_at_eof();
       ++it) {
    llvm::StringRef ref = *it;
    size_t pos = ref.find(WANTED_II_MARKER);
    if (pos == llvm::StringRef::npos)
      continue;

    llvm::StringRef digits =
        ref.drop_front(pos + WANTED_II_MARKER.size()).take_while([](char c) {
          return c >= '0' && c <= '9';
        });
    std::size_t wanted = 0;
    if (!digits.getAsInteger(10, wanted))
      return wanted;
  }
  return std::nullopt;
}

void ExactIIStatistic::update(const std::filesystem::path &sourceFile,
                              const std::filesystem::path &outputDir) {
  std::optional<std::size_t> wanted = readWantedII(sourceFile);
  if (!wanted)
    return;

  llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
      llvm::MemoryBuffer::getFile((outputDir / "sim" / "report.txt").string());
  if (!buffer)
    return;

  // The 'ii_monitor' reports each measured loop activation window with a line
  // of the form:
  //   'II_INSTRUMENT: loop=<path> drained=<bool> depth=<d>/<m> II=<int|n/a>
  //   IIctrl=<float|n/a> iterations=<int>'
  // where 'II' is measured on the loop's recurrence channels -- the shortest
  // interval each of them was fired at, maximized over them -- and 'depth' is
  // the loop's nesting depth 'd' and the deepest depth 'm' reachable in its
  // nest. An innermost loop is one for which 'd == m'; only those are expected
  // to meet the wanted II (see 'ExactIITypeSystem').
  //
  // A window that fired no recurrence channel twice reports 'II=n/a' and is
  // skipped: a loop that carries nothing from one iteration to the next (which
  // the type system does not attempt to give an II) has no II to compare
  // against, and neither has a window of a single iteration.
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

    // Keep only innermost loops (depth 'd' equal to the deepest depth 'm').
    std::optional<llvm::StringRef> depthField = field("depth=");
    if (!depthField)
      continue;
    auto [depthStr, maxStr] = depthField->split('/');
    unsigned depth = 0, maxDepth = 0;
    if (depthStr.getAsInteger(10, depth) || maxStr.getAsInteger(10, maxDepth) ||
        depth != maxDepth)
      continue;

    // A window the monitor could not see to the end of ('drained=false') is
    // missing however many of its intervals had yet to arrive, so the shortest
    // one it saw may not be the shortest the loop has. Such a window can only
    // report an II that is too large and is dropped.
    std::optional<llvm::StringRef> drainedField = field("drained=");
    if (drainedField && *drainedField != "true")
      continue;

    // 'II=n/a' (no recurrence channel fired twice) fails to parse as a double
    // and is skipped.
    std::optional<llvm::StringRef> iiField = field("II=");
    if (!iiField)
      continue;
    double ii = 0.0;
    if (iiField->getAsDouble(ii))
      continue;

    achievedByWanted[*wanted].add(ii);
    distances.add(ii - static_cast<double>(*wanted));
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
