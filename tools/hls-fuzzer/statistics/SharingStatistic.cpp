#include "SharingStatistic.h"

#include "Histogram.h"

#include "dynamatic/Dialect/Handshake/HandshakeDialect.h"
#include "dynamatic/Dialect/Handshake/HandshakeOps.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Tools/ParseUtilities.h"

#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"

#include <cstdint>

using namespace mlir;
using namespace dynamatic;

/// Computes the median of the ordered histogram 'counts', which together hold
/// 'total' samples. The median of an even-sized population is the average of
/// its two central samples.
static double computeMedian(const std::map<std::size_t, std::size_t> &counts,
                            std::size_t total) {
  if (total == 0)
    return 0.0;

  double median = 0.0;
  std::size_t seen = 0;
  std::size_t lowerHalf = total / 2;
  for (const auto &[value, count] : counts) {
    // The median sits at index 'lowerHalf' (or, for an even count, between
    // 'lowerHalf - 1' and 'lowerHalf'). Capture both samples as they are
    // crossed.
    if (total % 2 == 0 && seen <= lowerHalf - 1 && seen + count > lowerHalf - 1)
      median += value / 2.0;
    if (seen <= lowerHalf && seen + count > lowerHalf)
      median += total % 2 == 0 ? value / 2.0 : value;

    seen += count;
  }
  return median;
}

void SharingStatistic::update(const std::filesystem::path &outputDir) {
  // Resource sharing runs as part of buffer placement, so its inserted
  // 'handshake.sharing_wrapper' ops end up in the buffered handshake IR.
  llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
      llvm::MemoryBuffer::getFile(
          (outputDir / "comp" / "handshake_buffered.mlir").string());
  if (!buffer)
    return;

  // Parse the IR using the project's own parser rather than scraping the
  // textual form. The buffered handshake IR only contains handshake and arith
  // ops (see e.g. the 'check-no-lsq' oracle).
  auto sourceMgr = std::make_shared<llvm::SourceMgr>();
  sourceMgr->AddNewSourceBuffer(std::move(*buffer), SMLoc());
  DialectRegistry registry;
  registry.insert<handshake::HandshakeDialect, arith::ArithDialect>();
  MLIRContext context(registry);
  // Silence diagnostics: a program that fails to parse is simply skipped
  // rather than polluting the fuzzer's output.
  context.getDiagEngine().registerHandler([](Diagnostic &) {});
  ParserConfig config(&context);
  OwningOpRef<Operation *> module =
      parseSourceFileForTool(sourceMgr, config, /*insertImplicitModule=*/true);
  if (!module)
    return;

  // Each 'handshake.sharing_wrapper' op manages a group of operations that
  // share a single unit; 'getNumSharedOperations()' is the size of that group.
  // Sum them across the whole program to get how many operations were shared.
  std::size_t sharedInProgram = 0;
  module->walk([&](handshake::SharingWrapperOp wrapper) {
    sharedInProgram += wrapper.getNumSharedOperations();
  });

  sharedCounts[sharedInProgram]++;
  numPrograms++;
}

void SharingStatistic::merge(const SharingStatistic &rhs) {
  for (const auto &[value, count] : rhs.sharedCounts)
    sharedCounts[value] += count;
  numPrograms += rhs.numPrograms;
}

void SharingStatistic::print(llvm::raw_ostream &os) const {
  os << CATEGORY << " (gathered over " << numPrograms << " programs):\n";

  // Walk the ordered histogram, reporting the number of programs that shared
  // each observed number of operations.
  for (const auto &[value, count] : sharedCounts)
    os << "  " << value << " operation(s) shared: " << count
       << " program(s)\n";

  os << "  median operations shared per program: "
     << computeMedian(sharedCounts, numPrograms) << '\n';
}

llvm::json::Value SharingStatistic::toJSON() const {
  return llvm::json::Object{
      {"numPrograms", static_cast<uint64_t>(numPrograms)},
      {"sharedCounts", countsToJSON(sharedCounts)},
  };
}

bool SharingStatistic::fromJSON(const llvm::json::Value &value,
                                llvm::json::Path path) {
  llvm::json::ObjectMapper mapper(value, path);
  if (!mapper || !mapper.map("numPrograms", numPrograms))
    return false;

  const llvm::json::Object *object = value.getAsObject();
  const llvm::json::Value *sharedCountsValue = object->get("sharedCounts");
  if (!sharedCountsValue) {
    path.field("sharedCounts").report("missing value");
    return false;
  }

  return countsFromJSON(*sharedCountsValue, sharedCounts,
                        path.field("sharedCounts"));
}
