#ifndef HLS_FUZZER_TARGETS_SPINELATENCYMODEL
#define HLS_FUZZER_TARGETS_SPINELATENCYMODEL

#include "hls-fuzzer/AST.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>

namespace dynamatic::gen {

/// Latency model of the AST nodes that 'ExactIITypeSystem' chains together into
/// a loop-carried recurrence of a wanted latency, backed by the timing models
/// in dynamatic's 'data/components.json'.
///
/// Only nodes that can carry a recurrence are modeled, and only for the
/// operators they lower to when all their operands have one given primitive
/// type. A node is not modeled (i.e., its getter returns none) if it either
/// cannot carry a recurrence of that type at all, or if the operator it lowers
/// to is not characterized in 'components.json'.
///
/// The model only answers per-node latencies: unlike a previous incarnation it
/// makes no attempt to prove which total latencies a chain can hit *exactly*.
/// 'ExactIITypeSystem' merely biases the generator towards a wanted latency and
/// accepts whatever it lands on (see that class), so per-node latencies are all
/// it needs.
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

  /// Returns the latency of the operator a binary expression with 'op' lowers
  /// to when both its operands have type 'type'.
  /// Returns none if such an expression may not carry a recurrence of 'type',
  /// which is the case for comparisons: their result is an 'int' no matter the
  /// operand type, so the operators further up the recurrence would no longer
  /// be the ones this model attributes to 'type'.
  std::optional<std::size_t> getBinaryLatency(ast::BinaryExpression::Op op,
                                              ast::PrimitiveType type) const;

  /// Returns the latency of the load that an array read lowers to, for a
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
  /// 'TimingDatabase::getLatency'). Note that this is stricter than the per-loop
  /// read/write disjointness the type system applies to arrays in general.
  std::optional<std::size_t> getArrayReadLatency(ast::PrimitiveType type) const;

  /// Returns the latency of the select that a conditional expression lowers to,
  /// for a recurrence of 'type' passing through one of its two values.
  std::optional<std::size_t> getSelectLatency(ast::PrimitiveType type) const;

private:
  /// Everything the model knows about one primitive type.
  struct TypeModel {
    /// Latency of each binary operator, indexed by 'ast::BinaryExpression::Op'.
    std::array<std::optional<std::size_t>, ast::BinaryExpression::MAX_VALUE + 1>
        binaryLatencies;
    std::optional<std::size_t> arrayReadLatency;
    std::optional<std::size_t> selectLatency;
  };

  const TypeModel &getTypeModel(ast::PrimitiveType type) const {
    return typeModels[static_cast<std::size_t>(type.getType())];
  }

  std::array<TypeModel, ast::PrimitiveType::MAX_VALUE + 1> typeModels;
};

} // namespace dynamatic::gen

#endif
