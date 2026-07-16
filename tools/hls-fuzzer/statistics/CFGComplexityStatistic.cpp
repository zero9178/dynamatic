#include "CFGComplexityStatistic.h"

#include "Histogram.h"

#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/SourceMgr.h"

#include <algorithm>
#include <cstdint>
#include <memory>

using namespace dynamatic;

namespace {
/// The label each metric is reported and serialized under. Shared by 'print',
/// 'toJSON' and 'fromJSON' so that the three cannot drift apart: 'fromJSON'
/// only recognizes what 'toJSON' wrote.
constexpr llvm::StringLiteral LOOPS_LABEL = "loops";
constexpr llvm::StringLiteral MAX_LOOP_DEPTH_LABEL = "max loop nesting depth";
constexpr llvm::StringLiteral BACK_EDGES_LABEL = "back edges";
constexpr llvm::StringLiteral MAX_FAN_IN_LABEL = "max fan-in (in-degree)";
constexpr llvm::StringLiteral MAX_PHI_ARITY_LABEL = "max phi arity";
} // namespace

CFGMetrics dynamatic::computeCFGMetrics(llvm::Module &module) {
  CFGMetrics metrics;
  for (llvm::Function &function : module) {
    if (function.isDeclaration())
      continue;

    llvm::DominatorTree domTree(function);
    llvm::LoopInfo loopInfo(domTree);

    // Loops and nesting: a top-level loop has depth 1, a loop nested inside it
    // depth 2, and so on. 'getLoopsInPreorder' enumerates nested loops too.
    for (const llvm::Loop *loop : loopInfo.getLoopsInPreorder()) {
      metrics.numLoops++;
      metrics.maxLoopDepth =
          std::max<std::size_t>(metrics.maxLoopDepth, loop->getLoopDepth());
    }

    for (llvm::BasicBlock &block : function) {
      // Fan-in: the number of incoming control-flow edges to this block.
      metrics.maxFanIn =
          std::max<std::size_t>(metrics.maxFanIn, llvm::pred_size(&block));

      // Cycles: an edge whose target dominates its source is a back edge and
      // therefore closes a cycle. This catches every natural loop's back edge.
      for (const llvm::BasicBlock *succ : llvm::successors(&block))
        if (domTree.dominates(succ, &block))
          metrics.numBackEdges++;

      // Reconvergence: the widest phi is the point where the most control-flow
      // paths join while carrying distinct values.
      for (const llvm::PHINode &phi : block.phis())
        metrics.maxPhiArity = std::max<std::size_t>(metrics.maxPhiArity,
                                                    phi.getNumIncomingValues());
    }
  }
  return metrics;
}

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

void CFGComplexityStatistic::Histogram::merge(const Histogram &rhs) {
  for (const auto &[value, count] : rhs.counts)
    counts[value] += count;
}

void CFGComplexityStatistic::Histogram::print(llvm::raw_ostream &os,
                                              llvm::StringRef label,
                                              std::size_t total) const {
  os << "  " << label << ":\n";
  for (const auto &[value, count] : counts)
    os << "    " << value << ": " << count << " program(s)\n";
  os << "    median: " << llvm::format("%.2f", computeMedian(counts, total))
     << '\n';
}

void CFGComplexityStatistic::update(const std::filesystem::path &outputDir) {
  // The frontend emits the optimized LLVM IR (after inlining, mem2reg,
  // simplifycfg, loop-rotate, lowerswitch, ...) here; this is the canonicalized
  // CFG that the rest of the flow lowers to hardware.
  std::filesystem::path irFile = outputDir / "comp" / "clang.opt.ll";

  llvm::LLVMContext context;
  llvm::SMDiagnostic err;
  // A program whose IR is missing or fails to parse is simply skipped rather
  // than polluting the fuzzer's output.
  std::unique_ptr<llvm::Module> module =
      llvm::parseIRFile(irFile.string(), err, context);
  if (!module)
    return;

  CFGMetrics metrics = computeCFGMetrics(*module);
  loops.record(metrics.numLoops);
  maxLoopDepth.record(metrics.maxLoopDepth);
  backEdges.record(metrics.numBackEdges);
  maxFanIn.record(metrics.maxFanIn);
  maxPhiArity.record(metrics.maxPhiArity);
  numPrograms++;
}

void CFGComplexityStatistic::merge(const CFGComplexityStatistic &rhs) {
  numPrograms += rhs.numPrograms;
  loops.merge(rhs.loops);
  maxLoopDepth.merge(rhs.maxLoopDepth);
  backEdges.merge(rhs.backEdges);
  maxFanIn.merge(rhs.maxFanIn);
  maxPhiArity.merge(rhs.maxPhiArity);
}

void CFGComplexityStatistic::print(llvm::raw_ostream &os) const {
  os << CATEGORY << " (gathered over " << numPrograms << " programs):\n";
  loops.print(os, LOOPS_LABEL, numPrograms);
  maxLoopDepth.print(os, MAX_LOOP_DEPTH_LABEL, numPrograms);
  backEdges.print(os, BACK_EDGES_LABEL, numPrograms);
  maxFanIn.print(os, MAX_FAN_IN_LABEL, numPrograms);
  maxPhiArity.print(os, MAX_PHI_ARITY_LABEL, numPrograms);
}

llvm::json::Value CFGComplexityStatistic::toJSON() const {
  // One histogram per metric, keyed by the same label 'print' reports it under.
  return llvm::json::Object{
      {"numPrograms", static_cast<uint64_t>(numPrograms)},
      {"metrics",
       llvm::json::Object{
           {LOOPS_LABEL, countsToJSON(loops.counts)},
           {MAX_LOOP_DEPTH_LABEL, countsToJSON(maxLoopDepth.counts)},
           {BACK_EDGES_LABEL, countsToJSON(backEdges.counts)},
           {MAX_FAN_IN_LABEL, countsToJSON(maxFanIn.counts)},
           {MAX_PHI_ARITY_LABEL, countsToJSON(maxPhiArity.counts)},
       }},
  };
}

bool CFGComplexityStatistic::fromJSON(const llvm::json::Value &value,
                                      llvm::json::Path path) {
  llvm::json::ObjectMapper mapper(value, path);
  if (!mapper || !mapper.map("numPrograms", numPrograms))
    return false;

  llvm::json::Path metricsPath = path.field("metrics");
  const llvm::json::Object *metrics = value.getAsObject()->getObject("metrics");
  if (!metrics) {
    metricsPath.report("expected object");
    return false;
  }

  // Parses the histogram stored under 'label' into 'histogram'.
  auto parse = [&](llvm::StringLiteral label, Histogram &histogram) {
    const llvm::json::Value *metric = metrics->get(label);
    if (!metric) {
      metricsPath.field(label).report("missing value");
      return false;
    }
    return countsFromJSON(*metric, histogram.counts, metricsPath.field(label));
  };

  return parse(LOOPS_LABEL, loops) &&
         parse(MAX_LOOP_DEPTH_LABEL, maxLoopDepth) &&
         parse(BACK_EDGES_LABEL, backEdges) &&
         parse(MAX_FAN_IN_LABEL, maxFanIn) &&
         parse(MAX_PHI_ARITY_LABEL, maxPhiArity);
}
