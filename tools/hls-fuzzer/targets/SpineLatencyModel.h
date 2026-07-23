#ifndef HLS_FUZZER_TARGETS_SPINELATENCYMODEL
#define HLS_FUZZER_TARGETS_SPINELATENCYMODEL

#include "hls-fuzzer/AST.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>

namespace dynamatic::gen {

/// Latency model of the AST nodes that 'ExactIITypeSystem' chains together to
/// build a recurrence of an exact latency, backed by the timing models in
/// dynamatic's 'data/components.json'.
///
/// Only nodes that can carry a recurrence are modeled, and only for the
/// operators they lower to when all their operands have one given primitive
/// type. A node is not modeled (i.e., its getter returns none) if it either
/// cannot carry a recurrence of that type at all, or if the operator it lowers
/// to is not characterized in 'components.json'.
///
/// On top of the per-node latencies, the model answers which latencies a chain
/// of such nodes can add up to *exactly* (see 'isRealizable'), which is what
/// makes it possible to commit to a chain without ever getting stuck with a
/// leftover latency that no combination of nodes can cover.
class SpineLatencyModel {
public:
  /// Largest latency, in cycles, that the model answers 'isRealizable' and
  /// 'getMinNodeCount' for.
  constexpr static std::size_t MAX_LATENCY = 16;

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
  /// an LSQ, which holds as long as no array is ever written to (see
  /// 'ExactIITypeSystem::discardArrayAssignmentStatement').
  std::optional<std::size_t> getArrayReadLatency(ast::PrimitiveType type) const;

  /// Returns the latency of the select that a conditional expression lowers to,
  /// for a recurrence of 'type' passing through one of its two values.
  std::optional<std::size_t> getSelectLatency(ast::PrimitiveType type) const;

  /// Returns the latency of a cast expression, which is always zero: within a
  /// recurrence every scalar has the same type (see
  /// 'ExactIITypeSystem::discardScalarType'), so the cast is either a no-op or
  /// a mere integer extension/truncation.
  static std::size_t getCastLatency() { return 0; }

  /// Returns true if 'latency' is exactly realizable, i.e. if some chain of
  /// modeled nodes of type 'type' has latencies adding up to exactly 'latency'.
  /// 'latency' must not exceed 'MAX_LATENCY'.
  bool isRealizable(ast::PrimitiveType type, std::size_t latency) const;

  /// Returns the smallest number of nodes any chain realizing 'latency' for
  /// 'type' consists of. 'latency' must be realizable.
  std::size_t getMinNodeCount(ast::PrimitiveType type,
                              std::size_t latency) const;

private:
  /// Everything the model knows about one primitive type.
  struct TypeModel {
    /// Latency of each binary operator, indexed by 'ast::BinaryExpression::Op'.
    std::array<std::optional<std::size_t>, ast::BinaryExpression::MAX_VALUE + 1>
        binaryLatencies;
    std::optional<std::size_t> arrayReadLatency;
    std::optional<std::size_t> selectLatency;
    /// For every latency up to 'MAX_LATENCY', the smallest number of nodes
    /// realizing it exactly, or none if it is not realizable at all.
    std::array<std::optional<std::size_t>, MAX_LATENCY + 1> minNodeCounts;
  };

  const TypeModel &getTypeModel(ast::PrimitiveType type) const {
    return typeModels[static_cast<std::size_t>(type.getType())];
  }

  std::array<TypeModel, ast::PrimitiveType::MAX_VALUE + 1> typeModels;
};

} // namespace dynamatic::gen

#endif
