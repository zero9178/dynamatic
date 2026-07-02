#include "CFGComplexityStatistic.h"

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
#include <memory>

using namespace dynamatic;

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
  loops.print(os, "loops", numPrograms);
  maxLoopDepth.print(os, "max loop nesting depth", numPrograms);
  backEdges.print(os, "back edges", numPrograms);
  maxFanIn.print(os, "max fan-in (in-degree)", numPrograms);
  maxPhiArity.print(os, "max phi arity", numPrograms);
}
