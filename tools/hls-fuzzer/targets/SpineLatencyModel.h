#ifndef HLS_FUZZER_TARGETS_SPINELATENCYMODEL
#define HLS_FUZZER_TARGETS_SPINELATENCYMODEL

#include "hls-fuzzer/AST.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>

namespace dynamatic::gen {

/// What one operator costs a recurrence that passes through it.
struct SpineNodeTiming {
  /// Number of registers the value crosses inside the operator, in cycles.
  std::size_t latency = 0;
  /// Combinational delay from the operator's inputs to its output, in
  /// nanoseconds.
  ///
  /// Always zero for a pipelined operator (one with a positive 'latency'): such
  /// an operator registers its output, which ends the combinational path
  /// running through it no matter which delay is characterized for it. Buffer
  /// placement makes the same distinction -- it constrains a unit's data delay
  /// only if the unit's latency is zero, see
  /// 'BufferPlacementMILP::addUnitTimingConstraints' -- so the two fields are
  /// an operator's only two, and mutually exclusive, costs.
  double dataDelayNs = 0.0;
};

/// Timing model of the AST nodes that 'ExactIITypeSystem' chains together into
/// a loop-carried recurrence of a wanted latency, backed by the timing models
/// in dynamatic's 'data/components.json'.
///
/// Only nodes that can carry a recurrence are modeled, and only for the
/// operators they lower to when all their operands have one given primitive
/// type. A node is not modeled (i.e., its getter returns none) if it either
/// cannot carry a recurrence of that type at all, or if the operator it lowers
/// to is not characterized in 'components.json' in a way this model can use.
///
/// Both halves of an operator's cost are modeled, because both add cycles to a
/// recurrence: its own latency, and the combinational delay it contributes to
/// the path it sits on. Buffer placement has to cut that path once it no longer
/// meets the clock period, and the buffer it cuts it with costs the recurrence
/// a cycle just like a pipeline register does. Turning a chain of delays into
/// that cycle count is left to the consumer, which is the one that knows how
/// the chain is put together (see 'SpineTypeSystem::advance').
///
/// The model only answers per-node costs: unlike a previous incarnation it
/// makes no attempt to prove which total latencies a chain can hit *exactly*.
/// 'ExactIITypeSystem' merely biases the generator towards a wanted latency and
/// accepts whatever it lands on (see that class), so per-node costs are all it
/// needs.
class SpineLatencyModel {
public:
  /// Builds the model from the timing models in 'componentsJson' (i.e.
  /// dynamatic's 'data/components.json'), as characterized for a clock period
  /// of 'targetPeriodNs' nanoseconds. Reports a fatal error if the file cannot
  /// be read.
  ///
  /// Note that latencies are period-dependent: the deeper an operator is
  /// pipelined, the shorter the period it meets. 'targetPeriodNs' must
  /// therefore be the very period the generated program is later compiled with.
  SpineLatencyModel(const std::filesystem::path &componentsJson,
                    double targetPeriodNs);

  /// Returns the clock period, in nanoseconds, this model was built for.
  double getTargetPeriodNs() const { return targetPeriodNs; }

  /// Returns the timing of the operator a binary expression with 'op' lowers to
  /// when both its operands have type 'type'.
  /// Returns none if such an expression may not carry a recurrence of 'type',
  /// which is the case for comparisons (their result is an 'int' no matter the
  /// operand type, so the operators further up the recurrence would no longer
  /// be the ones this model attributes to 'type') and for shifts (see
  /// 'getBinaryTimingModelKey').
  std::optional<SpineNodeTiming>
  getBinaryTiming(ast::BinaryExpression::Op op, ast::PrimitiveType type) const;

  /// Returns the timing of the load that an array read lowers to, for a
  /// recurrence of 'type' passing through the read's *index*.
  /// Returns none for floating-point types: an index must be an integer
  /// expression, so a floating-point recurrence would need a float-to-int cast
  /// to reach it, which dynamatic cannot compile consistently (see
  /// 'DynamaticTypeSystem').
  ///
  /// The latency assumes the load is served by a memory controller rather than
  /// an LSQ, which is how 'ExactIITypeSystem' arranges things: it keeps a spine
  /// load's array off the write targets of the *entire* program, so that array
  /// is never both read and written and thus never served by an LSQ (whose load
  /// latency is larger, see the '+3' compensation in
  /// 'TimingDatabase::getLatency'). Note that this is stricter than the
  /// per-loop read/write disjointness the type system applies to arrays in
  /// general.
  std::optional<SpineNodeTiming>
  getArrayReadTiming(ast::PrimitiveType type) const;

  /// Returns the timing of the bitwise and that masks an array index into the
  /// array's bounds. The generator wraps every index in a '& (dimension - 1)'
  /// (see 'BasicCGenerator::generateArrayReadExpression'), so a recurrence
  /// reaching an array read's index passes through this operator on its way to
  /// the load and is delayed by it like by any other.
  ///
  /// The mask is applied to an index that has been cast to 'uint32_t', which is
  /// why its timing does not depend on the recurrence's own type.
  SpineNodeTiming getArrayIndexMaskTiming() const { return indexMaskTiming; }

  /// Returns the timing of the select that a conditional expression lowers to,
  /// for a recurrence of 'type' passing through one of its two values.
  std::optional<SpineNodeTiming>
  getSelectTiming(ast::PrimitiveType type) const;

  /// Returns the timing of the multiplexer that a loop-carried value of 'type'
  /// passes through at its loop's header, where it is selected between the
  /// value the loop was entered with and the one the previous iteration
  /// produced. Every recurrence closes through this multiplexer, so its delay
  /// is on the recurrence's path just like that of the operators the type
  /// system chooses itself.
  SpineNodeTiming getLoopMuxTiming(ast::PrimitiveType type) const {
    return getTypeModel(type).loopMuxTiming;
  }

private:
  /// Everything the model knows about one primitive type.
  struct TypeModel {
    /// Timing of each binary operator, indexed by 'ast::BinaryExpression::Op'.
    std::array<std::optional<SpineNodeTiming>,
               ast::BinaryExpression::MAX_VALUE + 1>
        binaryTimings;
    std::optional<SpineNodeTiming> arrayReadTiming;
    std::optional<SpineNodeTiming> selectTiming;
    SpineNodeTiming loopMuxTiming;
  };

  const TypeModel &getTypeModel(ast::PrimitiveType type) const {
    return typeModels[static_cast<std::size_t>(type.getType())];
  }

  double targetPeriodNs;
  SpineNodeTiming indexMaskTiming;
  std::array<TypeModel, ast::PrimitiveType::MAX_VALUE + 1> typeModels;
};

} // namespace dynamatic::gen

#endif
