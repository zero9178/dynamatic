#ifndef HLS_FUZZER_TARGETS_SHARINGAFFINITYTYPESYSTEM
#define HLS_FUZZER_TARGETS_SHARINGAFFINITYTYPESYSTEM

#include "hls-fuzzer/CounterTypeSystem.h"
#include "hls-fuzzer/TypeSystem.h"

namespace dynamatic::gen {

/// Typing context tracking which resource-shareable (operator, primitive
/// type) combinations have already been generated somewhere in the program.
///
/// The context is a pair of bitmasks (over 'ast::BinaryExpression::Op' and
/// 'ast::PrimitiveType::Type' respectively) that only ever grows, making this
/// a valid 'CounterTypeSystem' context: 'merge' is a simple bitwise-or, so the
/// context accumulates every shareable occurrence generated anywhere in the
/// program regardless of the (AST-dependent, not necessarily program) order
/// generation actually happens in.
struct SharingAffinityTypingContext {
  /// Bitmask over 'ast::PrimitiveType::Type', set for every primitive type
  /// that has already appeared as the result type of a resource-shareable
  /// binary operation.
  unsigned seenTypes = 0;
  /// Bitmask over 'ast::BinaryExpression::Op', set for every operator that
  /// has already been generated as a resource-shareable binary operation.
  unsigned seenOps = 0;

  SharingAffinityTypingContext
  merge(const SharingAffinityTypingContext &rhs) const {
    return {seenTypes | rhs.seenTypes, seenOps | rhs.seenOps};
  }

  bool hasType(ast::PrimitiveType::Type type) const {
    return (seenTypes & (1u << static_cast<unsigned>(type))) != 0;
  }

  bool hasOp(ast::BinaryExpression::Op op) const {
    return (seenOps & (1u << static_cast<unsigned>(op))) != 0;
  }

  /// Records that 'op' was generated with result type 'type'.
  void record(ast::BinaryExpression::Op op, ast::PrimitiveType::Type type) {
    seenTypes |= 1u << static_cast<unsigned>(type);
    seenOps |= 1u << static_cast<unsigned>(op);
  }
};

/// Type system whose sole purpose is to increase the amount of resource
/// sharing that 'CreditBasedSharingPass' (the '--sharing' pass, implemented
/// in 'lib/Transforms/ResourceSharing/Crush.cpp') is able to perform on
/// programs generated for the 'resource-sharing' fuzzing target.
///
/// 'CreditBasedSharingPass::getSharingTargets' only ever considers
/// 'handshake::MulFOp', 'AddFOp', 'SubFOp', 'MulIOp', 'DivUIOp', 'DivSIOp' and
/// 'DivFOp' operations for sharing, and 'checkGroupMergable' additionally
/// requires that two candidate operations have both the exact same operation
/// name AND the exact same (bit-for-bit identical) result type before they can
/// be merged into a single shared group. A randomly generated program that
/// happens to contain, say, one 'int' multiplication and one 'float'
/// multiplication offers no sharing opportunity at all, since plain random
/// generation tends to spread operator and type choices thinly and
/// uniformly across a program.
///
/// This type system counteracts that by making the generator "sticky":
/// once a resource-shareable (operator, type) combination has been generated
/// anywhere in the program, both the operator and its exact result type
/// become considerably more likely to be chosen again elsewhere, which
/// directly increases the odds that two independently generated operations
/// end up identical (same op, same type) and are therefore mergeable by
/// 'checkGroupMergable'.
///
/// Two independent mechanisms drive this:
/// * 'getExpressionProbabilityTable' reinforces the *operator* choice: once
///   an operator has appeared in a shareable position, it is weighted much
///   more heavily than the other candidate expression kinds.
/// * 'getScalarTypeProbabilityTable' reinforces the *type* choice: once a
///   primitive type has appeared as the result of a shareable operation, it is
///   weighted much more heavily whenever a fresh type is needed (e.g. for a
///   new scalar parameter, a constant or a cast target). This drastically
///   increases the chance that later shareable operations reuse the same
///   operand/result type.
///
/// Both mechanisms deliberately only ever bias the generator's choice via
/// weights rather than removing candidates outright (e.g. via
/// 'discardScalarType'). Weights retain some program diversity and, more
/// importantly, cannot starve the generator: this type system has no way of
/// knowing which other, unrelated constraints a given position also has to
/// satisfy (e.g. a for-loop bound requiring an integer type via
/// 'DynamaticTypingContext::IntegerRequired' while only floating-point
/// operations happened to be recorded so far). Discarding risks rejecting
/// every remaining candidate in such a position, whereas a non-preferred type
/// merely keeps its default weight.
///
/// Note that 'BinaryExpression' does not currently expose a way to generate
/// division expressions (see the commented-out 'Division' enumerator in
/// 'ast::BinaryExpression::Op'), so despite 'DivUIOp'/'DivSIOp'/'DivFOp' being
/// shareable too, there is nothing for this type system to reinforce for
/// division yet.
class SharingAffinityTypeSystem final
    : public CounterTypeSystem<SharingAffinityTypingContext,
                               SharingAffinityTypeSystem> {
public:
  /// Returns true if a binary 'op' applied to operands of 'type' is
  /// considered for resource sharing by 'CreditBasedSharingPass' (i.e. lowers
  /// to one of 'MulFOp', 'AddFOp', 'SubFOp' or 'MulIOp').
  static bool isResourceShareable(ast::BinaryExpression::Op op,
                                  const ast::ScalarType &type);

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override;

  static ProbabilityTable<ScalarTypeKey>
  getScalarTypeProbabilityTable(const SharingAffinityTypingContext &context);

  static ProbabilityTable<ExpressionKey>
  getExpressionProbabilityTable(const SharingAffinityTypingContext &context);
};

} // namespace dynamatic::gen

#endif
