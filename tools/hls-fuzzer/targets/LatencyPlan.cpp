#include "LatencyPlan.h"

#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <cmath>
#include <tuple>

using namespace dynamatic;
using namespace dynamatic::gen;

/// Returns the number of operators of 'timing' a combinational chain has to
/// contain before buffer placement has to cut it, i.e. before its accumulated
/// delay would no longer meet a clock period of 'targetPeriodNs'. That chain is
/// how an expression covers a cycle with combinational operators, and its
/// length is the expression depth doing so costs.
///
/// Returns none if the operator is not combinational (a pipelined one covers
/// its own latency instead), if it has no delay at all (no chain of it would
/// ever have to be cut) or if a single one of it already exceeds the period (no
/// cut can help such an operator, so it is not modeled rather than modeled as
/// if one buffer sufficed, exactly like in
/// 'ExpressionLatencyTypeSystem::advance').
static std::optional<std::size_t> getCutLength(SpineNodeTiming timing,
                                               double targetPeriodNs) {
  if (timing.latency > 0 || timing.dataDelayNs <= 0.0 ||
      timing.dataDelayNs > targetPeriodNs)
    return std::nullopt;

  // The chain is free as long as it still meets the period; the operator that
  // pushes it over is the one that is cut, and it is part of the chain.
  return static_cast<std::size_t>(
             std::floor(targetPeriodNs / timing.dataDelayNs)) +
         1;
}

LatencyPlanner::LatencyPlanner(const SpineLatencyModel &latencies,
                               double targetPeriodNs, std::size_t maxDepth)
    : maxDepth(maxDepth) {
  assert(targetPeriodNs == latencies.getTargetPeriodNs() &&
         "the period a chain must meet is the period the operators in it were "
         "characterized for");

  for (ast::PrimitiveType::Type typeEnum : ast::PrimitiveType::ALL_PRIMITIVES) {
    ast::PrimitiveType type = typeEnum;
    StepDepths &depths = stepDepths[static_cast<std::size_t>(typeEnum)];

    // Records what one operator of 'timing' could contribute to a plan: a
    // pipelined one covers its own latency at the cost of a single level of
    // expression depth, a combinational one covers the single cycle the buffer
    // cutting its chain adds at the cost of the whole chain's depth.
    //
    // Only the cheapest realization of each latency is kept: it is the one the
    // depth constraint is checked against, so that a plan is never rejected for
    // a depth some other realization of the same latency would have spent (the
    // generator is free to pick that other one, and merely biased away from it,
    // see 'ExpressionLatencyTypeSystem::getExpressionProbabilityTable').
    auto addStep = [&](std::optional<SpineNodeTiming> timing) {
      if (!timing)
        return;

      std::size_t latency = timing->latency;
      std::size_t depth = 1;
      if (latency == 0) {
        std::optional<std::size_t> cut = getCutLength(*timing, targetPeriodNs);
        if (!cut)
          return;

        latency = 1;
        depth = *cut;
      }

      if (latency > LatencyPlan::MAX_STEP_LATENCY)
        return;

      if (!depths[latency] || *depths[latency] > depth)
        depths[latency] = depth;
    };

    for (ast::BinaryExpression::Op op : enumRange<ast::BinaryExpression::Op>())
      addStep(latencies.getBinaryTiming(op, type));
    // An array read carries an expression through its index, which reaches the
    // load through the mask the generator wraps every index in. That mask is
    // synthesized rather than generated, so it costs no expression depth, and
    // it cannot cost a cycle either: it sits behind the (pipelined) load, which
    // starts a combinational path of its own.
    addStep(latencies.getArrayReadTiming(type));
    addStep(latencies.getSelectTiming(type));
  }
}

std::size_t LatencyPlanner::solve(ast::PrimitiveType type, std::size_t latency,
                                  std::vector<std::size_t> &minDepth) const {
  const StepDepths &depths = getStepDepths(type);

  std::size_t maxStep = 0;
  for (std::size_t step = 1; step <= LatencyPlan::MAX_STEP_LATENCY; step++)
    if (depths[step])
      maxStep = step;

  // Overshooting the wanted latency by a whole operator is never better than
  // overshooting it by less, so no total beyond this one can win.
  std::size_t maxSum = latency + maxStep;
  minDepth.assign(maxSum + 1, UNREACHABLE);
  minDepth[0] = 0;
  for (std::size_t sum = 1; sum <= maxSum; sum++)
    for (std::size_t step = 1; step <= std::min(maxStep, sum); step++)
      if (depths[step] && minDepth[sum - step] != UNREACHABLE)
        minDepth[sum] =
            std::min(minDepth[sum], minDepth[sum - step] + *depths[step]);

  // Rank the reachable totals by the objective, breaking its ties in the order
  // below. Note that the empty plan (a total of zero, realized by no operator
  // at all) always takes part, which is what makes this total order non-empty
  // however few operators a type has.
  auto rank = [&](std::size_t sum) {
    std::size_t distance = sum > latency ? sum - latency : latency - sum;
    return std::tuple{
        distance,
        // An expression of no operators at all does not depend on its leaf in
        // any meaningful way, so a plan that does something is preferred over
        // the empty one even where the empty one is just as close.
        sum == 0,
        // Where under- and overshooting are equally far off, undershoot: the
        // cycles the rest of the circuit adds on top of a planned expression
        // can only ever push its latency further up.
        sum > latency,
        // All else being equal, leave the generator as much depth as possible
        // for the expressions hanging off the planned ones.
        minDepth[sum]};
  };

  std::size_t best = 0;
  for (std::size_t sum = 1; sum <= maxSum; sum++)
    if (minDepth[sum] <= maxDepth && rank(sum) < rank(best))
      best = sum;

  return best;
}

std::size_t LatencyPlanner::getRealizableLatency(ast::PrimitiveType type,
                                                 std::size_t latency) const {
  std::vector<std::size_t> minDepth;
  return solve(type, latency, minDepth);
}

LatencyPlan LatencyPlanner::plan(Randomly &random, ast::PrimitiveType type,
                                 std::size_t latency) const {
  const StepDepths &depths = getStepDepths(type);
  std::vector<std::size_t> minDepth;
  std::size_t remaining = solve(type, latency, minDepth);

  LatencyPlan plan;
  std::size_t budget = maxDepth;
  while (remaining > 0) {
    // Every operator that leaves a total the remaining depth still suffices for
    // is a legal next step of the plan; drawing among them is what varies the
    // operators an expression of a given latency ends up containing.
    llvm::SmallVector<std::pair<std::size_t, std::size_t>> candidates;
    std::size_t totalWeight = 0;
    for (std::size_t step = 1; step <= std::min(remaining, depths.size() - 1);
         step++) {
      if (!depths[step] || minDepth[remaining - step] == UNREACHABLE ||
          minDepth[remaining - step] + *depths[step] > budget)
        continue;

      totalWeight +=
          getStepWeight(remaining, *depths[step] + minDepth[remaining - step]);
      candidates.emplace_back(step, totalWeight);
    }

    assert(!candidates.empty() &&
           "the total was reached within the budget, so some step leads on");
    // 'candidates' pairs each step with the running sum of the weights up to
    // and including it, so the first one the draw falls short of is the one it
    // selected.
    std::size_t drawn = random.getInteger<std::size_t>(0, totalWeight - 1);
    std::size_t step = llvm::find_if(candidates, [&](const auto &candidate) {
                         return drawn < candidate.second;
                       })->first;
    plan.add(step);
    budget -= *depths[step];
    remaining -= step;
  }

  return plan;
}

std::size_t LatencyPlanner::getStepWeight(std::size_t remaining,
                                          std::size_t completionDepth) {
  // A step whose completion buys so little per level that the scale rounds it
  // away is still a legal step, and at a depth budget large enough for that to
  // happen it may well be the only one, so it keeps the smallest weight there
  // is rather than none at all.
  return std::max<std::size_t>(1, WEIGHT_SCALE * remaining / completionDepth);
}
