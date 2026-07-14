#ifndef DYNAMATIC_HLS_FUZZER_SEQUENCELOOPGENERATORTYPESYSTEM
#define DYNAMATIC_HLS_FUZZER_SEQUENCELOOPGENERATORTYPESYSTEM

#include "AST.h"
#include "TypeSystem.h"

#include "llvm/Support/ErrorHandling.h"

#include <cstdint>
#include <optional>
#include <set>
#include <variant>

namespace dynamatic::gen {

/// Typing context used by the 'SequenceLoopGeneratorTypeSystem'.
/// The 'kind' selects which shape, if any, the currently generated expression
/// is required to take:
/// * 'ForceZero' forces the expression to be the constant 0. Used for the
///   start value of a structured for loop.
/// * 'ForceMaskExpression' forces the expression to be exactly
///   '<some variable> & 0x7'. Used for the end value of a structured for
///   loop. 'ForceMaskOperand' and 'ForceMaskConstant' are the contexts
///   derived for that expression's left- and right-hand side, respectively.
enum class SequenceLoopGeneratorKind {
  Default,
  ForceZero,
  ForceMaskExpression,
  ForceMaskOperand,
  ForceMaskConstant,
};

struct SequenceLoopGeneratorContext {
  SequenceLoopGeneratorKind kind = SequenceLoopGeneratorKind::Default;
};

/// Support type system which forces the start value of every structured for
/// loop to be the constant 0 and the end value to be of the form
/// '<variable> & 0x7', turning loops into "sequence" loops that always count
/// up from 0 to at most 7.
///
/// This is achieved by deriving contexts for the start/end expressions that
/// require them to take on that shape: every expression not matching the
/// required shape is discarded via 'getExpressionProbabilityTable', and any
/// generated constant is rewritten to the value required by the shape (0 or
/// 0x7).
class SequenceLoopGeneratorTypeSystem final
    : public TypeSystem<SequenceLoopGeneratorContext,
                        SequenceLoopGeneratorTypeSystem> {
  using Kind = SequenceLoopGeneratorKind;

  /// Value masked into the end expression, i.e. the '7' of '<variable> &
  /// 0x7'.
  constexpr static std::int64_t MASK_CONSTANT = 0x7;

  /// Returns a probability table that disables every expression kind other
  /// than 'onlyAllowed'. Weights merge multiplicatively in a conjunction, so
  /// a weight of 0 guarantees the expression is never picked, while leaving
  /// 'onlyAllowed' at its default (non-zero) weight.
  ///
  /// Uses a 'std::set' (rather than e.g. 'llvm::is_contained') to check
  /// membership since 'ExpressionKey's alternatives only support 'operator<',
  /// not 'operator=='.
  static ProbabilityTable<ExpressionKey>
  onlyAllow(std::initializer_list<ExpressionKey> onlyAllowedList) {
    std::set<ExpressionKey> onlyAllowed(onlyAllowedList);
    auto isAllowed = [&](const ExpressionKey &key) {
      return onlyAllowed.count(key) != 0;
    };

    std::vector<std::pair<ExpressionKey, std::size_t>> probs;
    for (ExpressionKey key :
        {ExpressionKey{ast::Constant::Tag{}}, ExpressionKey{ast::Variable::Tag{}},
         ExpressionKey{ast::ConditionalExpression::Tag{}},
         ExpressionKey{ast::CastExpression::Tag{}},
         ExpressionKey{ast::ArrayReadExpression::Tag{}}})
      if (!isAllowed(key))
        probs.emplace_back(key, 0);

    for (auto op : enumRange<ast::BinaryExpression::Op>())
      if (!isAllowed(op))
        probs.emplace_back(op, 0);

    for (auto op : enumRange<ast::UnaryExpression::Op>())
      if (!isAllowed(op))
        probs.emplace_back(op, 0);

    return ProbabilityTable<ExpressionKey>(std::move(probs));
  }

public:
  std::optional<ast::Constant>
  discardConstant(const ast::Constant &constant,
                  const SequenceLoopGeneratorContext &ctx) const {
    std::optional<std::int64_t> forcedValue;
    if (ctx.kind == Kind::ForceZero)
      forcedValue = 0;
    else if (ctx.kind == Kind::ForceMaskConstant)
      forcedValue = MASK_CONSTANT;

    if (!forcedValue)
      return constant;

    // Rewrite the constant to the forced value while preserving its type.
    return std::visit(
        [&](auto &&value) -> ast::Constant {
          using T = std::decay_t<decltype(value)>;
          return ast::Constant{static_cast<T>(*forcedValue)};
        },
        constant.value);
  }

  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override {
    return {
        /*iteration variable=*/copyFromInput<ast::StructuredForStatement>(),
        /*start=*/TransferFn<ast::StructuredForStatement>(
            SequenceLoopGeneratorContext{Kind::ForceZero}),
        /*end=*/
        TransferFn<ast::StructuredForStatement>(
            SequenceLoopGeneratorContext{Kind::ForceMaskExpression}),
        /*step=*/
        TransferFn<ast::StructuredForStatement>(SequenceLoopGeneratorContext{}),
        /*statements=*/
        TransferFn<ast::StructuredForStatement>(SequenceLoopGeneratorContext{}),
        /*output=*/copyInputToOutput<ast::StructuredForStatement>(),
    };
  }

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override {
    if (op != ast::BinaryExpression::BitAnd)
      return Super::getBinaryExpressionTransferFns(op);

    // Only the 'end' value derives a 'ForceMaskExpression' context for a
    // '&'-expression; every other context simply flows through unchanged, as
    // in the default implementation, so that '&'-expressions elsewhere in the
    // generated program remain unaffected.
    return {
        /*lhs=*/TransferFn<ast::BinaryExpression, INPUT_DEPENDENCY>(
            [](const SequenceLoopGeneratorContext &input) {
              if (input.kind == Kind::ForceMaskExpression)
                return SequenceLoopGeneratorContext{Kind::ForceMaskOperand};
              return input;
            }),
        /*rhs=*/TransferFn<ast::BinaryExpression, INPUT_DEPENDENCY>(
            [](const SequenceLoopGeneratorContext &input) {
              if (input.kind == Kind::ForceMaskExpression)
                return SequenceLoopGeneratorContext{Kind::ForceMaskConstant};
              return input;
            }),
        /*output=*/copyInputToOutput<ast::BinaryExpression>(),
    };
  }

  static ProbabilityTable<ExpressionKey>
  getExpressionProbabilityTable(const SequenceLoopGeneratorContext &ctx) {
    switch (ctx.kind) {
    case Kind::Default:
      return {};
    case Kind::ForceZero:
    case Kind::ForceMaskConstant:
      // Only a constant may be generated.
      return onlyAllow({ast::Constant::Tag{}});
    case Kind::ForceMaskOperand:
      // Only a variable read may be generated.
      return onlyAllow({ast::Variable::Tag{}});
    case Kind::ForceMaskExpression:
      // Only a bitwise-and expression may be generated.
      return onlyAllow({ExpressionKey{ast::BinaryExpression::BitAnd}});
    }
    llvm_unreachable("all enum values handled");
  }
};

} // namespace dynamatic::gen

#endif
