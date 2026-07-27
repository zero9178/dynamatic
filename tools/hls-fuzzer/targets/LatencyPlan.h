#ifndef HLS_FUZZER_TARGETS_LATENCYPLAN
#define HLS_FUZZER_TARGETS_LATENCYPLAN

#include "SpineLatencyModel.h"
#include "hls-fuzzer/AST.h"
#include "hls-fuzzer/Randomly.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace dynamatic::gen {

/// The operators an expression of a wanted latency is to be built out of, as a
/// multiset of the latencies they cover: a plan holding one four and two ones
/// asks for an expression whose path from root to leaf passes through one
/// operator of four cycles and two of one cycle, in whatever order and realized
/// by whichever operators the generator draws.
///
/// Nothing here names an operator. Two operators of the same latency are
/// interchangeable as far as the latency an expression realizes is concerned,
/// so leaving the choice among them to the generator is what keeps the programs
/// built from a plan diverse (see 'ExpressionLatencyTypeSystem').
///
/// A step of one cycle is deliberately not the same thing as a *pipelined*
/// one-cycle operator: a chain of combinational operators long enough to no
/// longer meet the clock period is cut by buffer placement, and the buffer it
/// is cut with costs a cycle exactly like a pipeline register does. Which of
/// the two realizes a one-cycle step is, again, none of the plan's business
/// (see 'LatencyPlanner', which does account for how much expression depth each
/// of them costs).
class LatencyPlan {
public:
  /// Largest latency a single step of a plan may cover. Operators of a larger
  /// latency are not planned with at all, which is what bounds a plan to a
  /// fixed-size (and therefore cheaply copied) array of counters. Operators
  /// pipelined deeper than this only appear at clock periods far shorter than
  /// the ones the generated programs are compiled with.
  constexpr static std::size_t MAX_STEP_LATENCY = 31;

  /// Returns whether every step of the plan has been placed, i.e. whether the
  /// expression built from it has realized its full latency and must end.
  bool isEmpty() const { return stepCount == 0; }

  /// Returns the number of operators still to be placed.
  std::size_t getStepCount() const { return stepCount; }

  /// Returns the total latency, in cycles, of the steps still to be placed.
  std::size_t getTotalLatency() const {
    std::size_t total = 0;
    for (std::size_t latency = 0; latency <= MAX_STEP_LATENCY; latency++)
      total += latency * counts[latency];
    return total;
  }

  /// Returns whether the plan still asks for an operator of 'latency' cycles.
  bool contains(std::size_t latency) const {
    return latency <= MAX_STEP_LATENCY && counts[latency] > 0;
  }

  /// Adds a step of 'latency' cycles to the plan.
  void add(std::size_t latency) {
    assert(latency > 0 && latency <= MAX_STEP_LATENCY &&
           "a step covers at least one cycle and at most 'MAX_STEP_LATENCY'");
    assert(counts[latency] < std::numeric_limits<std::uint8_t>::max() &&
           "a plan holds far fewer steps than this");
    counts[latency]++;
    stepCount++;
  }

  /// Returns the plan left over once a step of 'latency' cycles has been
  /// placed. The step must be one the plan still asks for.
  [[nodiscard]] LatencyPlan take(std::size_t latency) const {
    assert(contains(latency) && "the plan does not ask for such an operator");
    LatencyPlan remaining = *this;
    remaining.counts[latency]--;
    remaining.stepCount--;
    return remaining;
  }

private:
  /// Number of steps of each latency still to be placed, indexed by that
  /// latency. Note that index zero is unused: an operator that covers no cycle
  /// at all is not a step (it is merely allowed to appear, see
  /// 'ExpressionLatencyTypeSystem::advance').
  std::array<std::uint8_t, MAX_STEP_LATENCY + 1> counts{};
  /// Sum of 'counts', kept so that the common question -- whether anything is
  /// left to place -- is answered without a scan.
  std::size_t stepCount = 0;
};

/// Decides which operators an expression of a wanted latency should be built
/// out of, for every primitive type the operators may run on.
///
/// This is the pre-planning half of 'ExpressionLatencyTypeSystem': it answers
/// *what* an expression has to contain before a single AST node is generated,
/// leaving the generator with nothing to decide but where in the expression
/// each planned operator goes and which of the equally long operators realizes
/// it. Planning ahead is what makes the latency an expression is *asked* for as
/// close to the wanted one as the modeled operators allow: an expression grown
/// greedily can spend its budget on operators that leave a remainder no
/// operator can cover, whereas a plan is only ever committed to if it is a best
/// one. Whether the generator then manages to place every operator of it is a
/// separate question, and the one 'plan' is careful about (see there).
///
/// The question is an integer program. With one variable per available operator
/// latency 'n'
///
///   x_n := number of operators of 'n' cycles the expression contains
///
/// the plan minimizes the distance to the wanted latency 'L'
///
///   minimize   | L - sum_n n * x_n |
///   subject to sum_n depth_n * x_n <= D,   x_n >= 0 integral
///
/// where 'depth_n' is the expression depth one such operator costs and 'D' the
/// depth the generator's expressions may grow to. The depth constraint is what
/// keeps a plan realizable: a cycle bought with a chain of combinational
/// operators costs as many levels of expression depth as the chain is long (up
/// to eight at the periods and delays the components are characterized with),
/// so a plan made purely of those would ask for an expression deeper than the
/// generator may grow.
///
/// Both the latency and the depth are small, so the program is solved exactly
/// by dynamic programming over the reachable total latencies rather than by an
/// LP solver: 'solve' computes, for every total latency, the least depth an
/// expression realizing it needs, from which both the best reachable total and
/// a decomposition of it follow.
///
/// Which latencies are available at all, and what each of them costs in depth,
/// is read off the timing models in 'SpineLatencyModel', i.e. from the very
/// database buffer placement is driven by.
class LatencyPlanner {
public:
  /// Builds the planner from the timing models in 'latencies'.
  ///
  /// 'targetPeriodNs' is the clock period the generated program is compiled
  /// with, which decides both how deeply an operator is pipelined and how long
  /// a chain of combinational operators grows before it has to be cut. It must
  /// be the period 'latencies' was built for, which the constructor asserts.
  ///
  /// 'maxDepth' is the expression depth the generator may grow an expression
  /// to, i.e. the budget 'D' of the program above.
  LatencyPlanner(const SpineLatencyModel &latencies, double targetPeriodNs,
                 std::size_t maxDepth);

  /// Returns the total latency the best plan for a value of 'type' realizes,
  /// which is the one closest to 'latency' that the operators of that type can
  /// be composed to without growing deeper than the depth budget. Returns zero
  /// if the type has no operator that would bring an expression any closer to
  /// 'latency' than not having one at all, in which case there is no point in
  /// planning for it (see 'ExpressionLatencyTypeSystem::canRealizeLatency').
  std::size_t getRealizableLatency(ast::PrimitiveType type,
                                   std::size_t latency) const;

  /// Returns a plan for a value of 'type' whose steps sum to
  /// 'getRealizableLatency(type, latency)' and which fits the depth budget.
  ///
  /// Which of the equally good decompositions is returned is drawn from
  /// 'random', one step at a time among the ones that still leave a best plan
  /// reachable. Committing to a single decomposition -- the shallowest, say --
  /// would make every expression of a given latency contain the very same
  /// operators, which is the opposite of what a fuzzer's programs should look
  /// like.
  ///
  /// The draw is weighted, though, by how many cycles the plan a step leads to
  /// buys per level of expression depth it costs (see 'getStepWeight'), so that
  /// a plan realizing a given latency is made of few operators rather than
  /// many. Drawing
  /// uniformly instead turns out to be a poor idea in both directions: an
  /// expression of twelve one-cycle steps is a chain of twelve array reads
  /// (each one dragging a freely generated index expression along) where one of
  /// three multiplications would have done, which bloats the programs, and it
  /// leans on the operators that are hardest to place -- an array read needs an
  /// array it is allowed to read, a combinational cut a chain of up to eight
  /// operators -- where a multiplication can always be placed. A plan that
  /// cannot be placed is a plan that is realized short of its latency.
  LatencyPlan plan(Randomly &random, ast::PrimitiveType type,
                   std::size_t latency) const;

private:
  /// Expression depth the cheapest realization of a step of each latency costs,
  /// indexed by that latency, or none where a type has no operator covering it.
  using StepDepths =
      std::array<std::optional<std::size_t>, LatencyPlan::MAX_STEP_LATENCY + 1>;

  /// Solves the integer program above for a value of 'type' and a wanted
  /// 'latency'.
  ///
  /// Fills 'minDepth' with the least expression depth needed to realize each
  /// total latency from zero up to the largest one worth considering, using
  /// 'UNREACHABLE' where no combination of operators sums to it, and returns
  /// the best reachable total (i.e. the objective's minimizer).
  std::size_t solve(ast::PrimitiveType type, std::size_t latency,
                    std::vector<std::size_t> &minDepth) const;

  const StepDepths &getStepDepths(ast::PrimitiveType type) const {
    return stepDepths[static_cast<std::size_t>(type.getType())];
  }

  /// Returns the weight with which a step is drawn into a plan that still has
  /// 'remaining' cycles to cover and whose shallowest completion through that
  /// step is 'completionDepth' levels of expression depth deep: the cycles that
  /// completion buys per level, i.e. the rate at which it spends the one
  /// resource the plan is constrained by.
  ///
  /// Weighing the whole completion rather than the step alone is what keeps the
  /// draw from walking into a corner one step at a time: a seven-cycle
  /// floating-point addition looks like the cheapest way to cover twelve cycles
  /// until one notices that the five it leaves cannot be covered without two
  /// combinational cuts, whereas four multiplications of three cycles cover the
  /// twelve outright.
  ///
  /// The result is a strong preference for the pipelined operators -- a
  /// multiplication of four cycles over an array read of one, and either over a
  /// combinational cut, which spends a whole chain of operators on a single
  /// cycle. That is the same order the generator realizing the plan prefers
  /// (see 'ExpressionLatencyTypeSystem::PIPELINED_WEIGHT'), and it is also the
  /// order of how reliably a step can be placed at all: a multiplication needs
  /// nothing but its operands, an array read an array it is allowed to read,
  /// and a cut enough expression depth for the whole chain. A plan drawn this
  /// way is one the generator is likely to be able to realize.
  static std::size_t getStepWeight(std::size_t remaining,
                                   std::size_t completionDepth);

  /// Scale the integer weights above are computed at, so that a completion
  /// buying less than one cycle per level still gets a weight proportional to
  /// it rather than being rounded down to the smallest one there is.
  constexpr static std::size_t WEIGHT_SCALE = 64;

  /// Depth of a total latency no combination of operators sums to.
  constexpr static std::size_t UNREACHABLE =
      std::numeric_limits<std::size_t>::max();

  std::size_t maxDepth;
  std::array<StepDepths, ast::PrimitiveType::MAX_VALUE + 1> stepDepths;
};

} // namespace dynamatic::gen

#endif
