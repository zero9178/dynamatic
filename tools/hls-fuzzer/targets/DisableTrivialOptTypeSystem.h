#ifndef HLS_FUZZER_TARGETS_DISABLETRIVIALOPTTYPESYSTEM
#define HLS_FUZZER_TARGETS_DISABLETRIVIALOPTTYPESYSTEM

#include "hls-fuzzer/ConjunctionTypeSystem.h"
#include "hls-fuzzer/TypeSystem.h"

#include "llvm/ADT/bit.h"
#include "llvm/Support/MathExtras.h"

namespace dynamatic::gen {

/// Implementation details of 'DisableTrivialOptTypeSystem' that are not part of
/// its public interface.
namespace detail {

/// Typing context of 'MulStrengthReductionTypeSystem'.
struct MulOperandTypingContext {
  /// True iff the AST node about to be generated is an operand of a
  /// multiplication, or a cast on one. Note that this is about the operand
  /// itself rather than about the expression tree below it: everything else
  /// clears the flag again.
  bool isMulOperand = false;
};

/// Sub type system that keeps '--arith-reduce-strength' from replacing a
/// generated multiplication with a tree of shifts and adds.
///
/// Its 'MulReduceStrength' pattern (in
/// 'lib/Transforms/ArithReduceStrength.cpp') rewrites 'x * C', for a strictly
/// positive constant 'C', into the sum of 'x' shifted left by every set bit
/// position of 'C'. It only does so as long as the resulting adder tree stays
/// shallow, i.e. as long as
///
///   ceil(log2(popcount(C))) <= max-adder-depth-mul
///
/// which, for the depth of 3 that 'tools/dynamatic/scripts/compile.sh' runs the
/// pass with, is every constant with at most 8 set bits: *every* positive
/// constant representable in 8 bits, and most small ones beyond. What is left
/// afterwards is an adder tree, which '--handshake-tree-height-reduction' then
/// rebalances -- so a program written to contain a multiplication ends up
/// containing neither the operator nor the latency it was generated for, which
/// is what collapses a planned recurrence to an II of one.
///
/// The type system therefore rejects such a constant as the operand of a
/// multiplication, and, because a cast of one is folded away long before the
/// pass runs, below any chain of casts on such an operand. It does nothing
/// else: an operand the compiler computes into a constant some other way -- the
/// '2 + 1' of 'x * (2 + 1)', or a variable it propagates a literal into -- is
/// still strength-reduced. Ruling those out would mean deciding whether a
/// subtree ends up constant while generating its very first node, which is a
/// good deal more machinery than the pattern this is meant to disable.
class MulStrengthReductionTypeSystem final
    : public TypeSystem<MulOperandTypingContext,
                        MulStrengthReductionTypeSystem> {
public:
  /// Maximum adder tree depth 'compile.sh' runs '--arith-reduce-strength'
  /// with, i.e. the value it passes for the pass' 'max-adder-depth-mul' option.
  static constexpr unsigned MAX_ADDER_DEPTH_MUL = 3;

  /// Returns true if 'MulReduceStrength' would replace a multiplication by
  /// 'constant' with a tree of shifts and adds.
  static bool isStrengthReducibleMultiplier(const ast::Constant &constant) {
    return std::visit(
        [](auto &&value) {
          using T = std::decay_t<decltype(value)>;
          // Only 'arith::MulIOp' is matched by the pattern, floating point
          // multiplications are left alone.
          if constexpr (!std::is_integral_v<T>) {
            return false;
          } else {
            // Neither is a negative constant ('getPosConstantOperand' requires
            // a strictly positive one) nor a zero, which the canonicalizer
            // folds away long before the pattern gets to see it.
            if (value <= 0)
              return false;

            // One shift per set bit, summed up by a balanced adder tree, is
            // what the multiplication is replaced with -- if that tree is
            // shallow enough.
            int setBits = llvm::popcount(static_cast<std::uint64_t>(value));
            return llvm::Log2_64_Ceil(setBits) <= MAX_ADDER_DEPTH_MUL;
          }
        },
        constant.value);
  }

  std::optional<ast::Constant>
  discardConstant(const ast::Constant &constant,
                  const MulOperandTypingContext &context) {
    if (context.isMulOperand && isStrengthReducibleMultiplier(constant))
      return std::nullopt;

    return Super::discardConstant(constant, context);
  }

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override {
    bool isMul = op == ast::BinaryExpression::Mul;
    return {
        /*lhs=*/mulOperand<ast::BinaryExpression>(isMul),
        /*rhs=*/mulOperand<ast::BinaryExpression>(isMul),
        /*output=*/copyInputToOutput<ast::BinaryExpression>(),
    };
  }

  // The remaining expressions are the ones that may appear as the operand of a
  // multiplication and have operands of their own. Their subelements are no
  // longer that operand, so all they do is clear the flag again -- if they
  // inherited it instead, the ban would apply to the entire tree below a
  // multiplication rather than to its operands. The one exception is the
  // operand of a cast, which the constant folder turns into the operand the
  // pass sees.

  TransferFnArray<ast::UnaryExpression>
  getUnaryExpressionTransferFns(ast::UnaryExpression::Op) override {
    return {
        /*operand=*/mulOperand<ast::UnaryExpression>(false),
        /*output=*/copyInputToOutput<ast::UnaryExpression>(),
    };
  }

  TransferFnArray<ast::CastExpression> getCastExpressionTransferFns() override {
    return {
        /*target type=*/mulOperand<ast::CastExpression>(false),
        // A cast of a constant is folded to a constant before the pass runs, so
        // the operand of one is as much the multiplication's operand as the
        // cast itself is.
        /*operand=*/copyFromInput<ast::CastExpression>(),
        /*output=*/copyInputToOutput<ast::CastExpression>(),
    };
  }

  TransferFnArray<ast::ConditionalExpression>
  getConditionalExpressionTransferFns() override {
    return {
        /*condition=*/mulOperand<ast::ConditionalExpression>(false),
        /*true value=*/mulOperand<ast::ConditionalExpression>(false),
        /*false value=*/mulOperand<ast::ConditionalExpression>(false),
        /*output=*/copyInputToOutput<ast::ConditionalExpression>(),
    };
  }

  TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override {
    return {
        /*array parameter=*/mulOperand<ast::ArrayReadExpression>(false),
        /*index=*/mulOperand<ast::ArrayReadExpression>(false),
        /*output=*/copyInputToOutput<ast::ArrayReadExpression>(),
    };
  }

private:
  /// Returns a transfer function stating that a subelement is, or is not, the
  /// operand of a multiplication.
  ///
  /// Note that the default implementations of all *statement* transfer
  /// functions are deliberately left alone: the flag is only ever set on the
  /// operands of a multiplication, and everything below such an operand is an
  /// expression, so a statement never gets to see it set in the first place.
  template <typename ASTNode>
  static TransferFn<ASTNode, INPUT_DEPENDENCY> mulOperand(bool isMulOperand) {
    return TransferFn<ASTNode, INPUT_DEPENDENCY>(
        [isMulOperand](MulOperandTypingContext context) {
          context.isMulOperand = isMulOperand;
          return context;
        });
  }
};

/// Typing context of 'MulSelectFoldTypeSystem'.
struct BooleanMulOperandTypingContext {
  /// True iff the value of the AST node about to be generated is the value of
  /// an operand of a multiplication, i.e. iff the node is such an operand or
  /// sits below one with nothing but 0/1-preserving operators in between (see
  /// 'MulSelectFoldTypeSystem').
  bool isMulOperandValue = false;
};

/// Sub type system that keeps LLVM's instruction combiner from replacing a
/// generated multiplication with a select.
///
/// Its fold rewrites 'x * zext(c)', for a one-bit 'c', into 'c ? x : 0': a
/// multiplication one of whose operands is zero or one is a mask, and a mask is
/// a select. Where such a multiplication is on a recurrence, the four cycles
/// the operator would have cost turn into the zero the select costs, which is
/// what makes the loop run at an II far below the one it was planned for.
///
/// C spells one-bit values as 'int' but produces them all the same: every
/// comparison and every '!' yields zero or one and is emitted as an 'i1' the
/// operand's type extends. The generator draws comparisons freely -- six of its
/// binary operators are comparisons -- so an operand hanging off a
/// multiplication is one about as often as it is anything else, which is what
/// makes this fold, rather than the strength reduction above, the one that
/// costs a program most of its multipliers.
///
/// A comparison and a '!' are therefore rejected as the operand of a
/// multiplication, as is anything reached from such an operand through the
/// operators that hand a 0/1 value on unchanged: a cast (which merely widens
/// it), the two values of a conditional expression (one of which the result
/// is), and the operands of a bitwise and, or, or xor (whose result is 0/1
/// whenever both of them are). The last of these is where the type system is
/// deliberately stricter than the fold: 'x * (a & (b < c))' keeps its
/// multiplier -- the compiler cannot know 'a' is 0/1 -- but ruling it out too
/// is what lets each operand be judged on its own, rather than against a
/// sibling that may not have been generated yet.
///
/// The other operators are left alone precisely because they do *not* preserve
/// the range, which was measured against the frontend's optimization pipeline
/// rather than assumed: 'x * ((a < b) + (b < a))' (three values), '-(a < b)',
/// '~(a < b)' and '(a < b) << k' all keep their multiplication.
///
/// The ban applies to a floating-point multiplication as well, where the fold
/// does not: the type an operand is generated for is not known where the
/// operand is rejected, and a comparison is as replaceable an operand of an
/// 'x * (float)(a < b)' as it is of any other expression.
class MulSelectFoldTypeSystem final
    : public TypeSystem<BooleanMulOperandTypingContext,
                        MulSelectFoldTypeSystem> {
public:
  /// Returns true if 'op' yields zero or one, i.e. whether it is one of the
  /// comparisons.
  static bool isComparison(ast::BinaryExpression::Op op) {
    switch (op) {
    case ast::BinaryExpression::Greater:
    case ast::BinaryExpression::GreaterEqual:
    case ast::BinaryExpression::Less:
    case ast::BinaryExpression::LessEqual:
    case ast::BinaryExpression::Equal:
    case ast::BinaryExpression::NotEqual:
      return true;
    default:
      return false;
    }
  }

  static bool
  discardBinaryExpression(ast::BinaryExpression::Op op,
                          const BooleanMulOperandTypingContext &context) {
    return context.isMulOperandValue && isComparison(op);
  }

  static bool
  discardUnaryExpression(ast::UnaryExpression::Op op,
                         const BooleanMulOperandTypingContext &context) {
    return context.isMulOperandValue && op == ast::UnaryExpression::BoolNot;
  }

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override {
    // A bitwise operator hands the 0/1 range of its operands on, so an operand
    // of one below a multiplication is still one of the multiplication's; every
    // other operator (bar the multiplication itself, which starts the whole
    // thing) widens the range and thereby ends it.
    auto operand = [&] {
      switch (op) {
      case ast::BinaryExpression::Mul:
        return mulOperandValue<ast::BinaryExpression>(true);
      case ast::BinaryExpression::BitAnd:
      case ast::BinaryExpression::BitOr:
      case ast::BinaryExpression::BitXor:
        return copyFromInput<ast::BinaryExpression>();
      default:
        return mulOperandValue<ast::BinaryExpression>(false);
      }
    };

    return {
        /*lhs=*/operand(),
        /*rhs=*/operand(),
        /*output=*/copyInputToOutput<ast::BinaryExpression>(),
    };
  }

  TransferFnArray<ast::UnaryExpression>
  getUnaryExpressionTransferFns(ast::UnaryExpression::Op) override {
    return {
        /*operand=*/mulOperandValue<ast::UnaryExpression>(false),
        /*output=*/copyInputToOutput<ast::UnaryExpression>(),
    };
  }

  TransferFnArray<ast::CastExpression> getCastExpressionTransferFns() override {
    return {
        /*target type=*/mulOperandValue<ast::CastExpression>(false),
        // A cast only widens the value, so a comparison below it is one the
        // multiplication still sees.
        /*operand=*/copyFromInput<ast::CastExpression>(),
        /*output=*/copyInputToOutput<ast::CastExpression>(),
    };
  }

  TransferFnArray<ast::ConditionalExpression>
  getConditionalExpressionTransferFns() override {
    return {
        // The condition is not the expression's value, the two values are.
        /*condition=*/mulOperandValue<ast::ConditionalExpression>(false),
        /*true value=*/copyFromInput<ast::ConditionalExpression>(),
        /*false value=*/copyFromInput<ast::ConditionalExpression>(),
        /*output=*/copyInputToOutput<ast::ConditionalExpression>(),
    };
  }

  TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override {
    return {
        /*array parameter=*/mulOperandValue<ast::ArrayReadExpression>(false),
        /*index=*/mulOperandValue<ast::ArrayReadExpression>(false),
        /*output=*/copyInputToOutput<ast::ArrayReadExpression>(),
    };
  }

private:
  /// Returns a transfer function stating that a subelement's value is, or is
  /// not, the value of a multiplication's operand.
  ///
  /// The default implementations of all *statement* transfer functions are
  /// deliberately left alone for the same reason as in
  /// 'MulStrengthReductionTypeSystem': everything the flag is threaded through
  /// is an expression, so a statement never sees it set.
  template <typename ASTNode>
  static TransferFn<ASTNode, INPUT_DEPENDENCY>
  mulOperandValue(bool isMulOperandValue) {
    return TransferFn<ASTNode, INPUT_DEPENDENCY>(
        [isMulOperandValue](BooleanMulOperandTypingContext context) {
          context.isMulOperandValue = isMulOperandValue;
          return context;
        });
  }
};

} // namespace detail

/// Type system that keeps the generator from emitting constructs which the
/// compiler trivially optimizes away again.
///
/// A fuzzing target generally cares about what it *told* the generator to
/// produce: an operator with a known latency, a recurrence of a planned length,
/// a multiplication that can be shared with another one. An optimization that
/// rewrites the construct into a cheaper but equivalent one leaves the program
/// correct, and therefore keeps every oracle comparing against a reference
/// output happy, while quietly invalidating whatever the target expected to
/// find in the circuit.
///
/// This type system is the conjunction of one sub type system per such
/// optimization, each of which knows exactly one pattern and constrains the
/// generator just enough for that pattern not to match. Splitting them up this
/// way keeps every single one small enough to be read against the pass it
/// mirrors, and lets a target that only cares about some of them conjoin those
/// directly instead.
class DisableTrivialOptTypeSystem final
    : public ConjunctionTypeSystemBase<DisableTrivialOptTypeSystem,
                                       detail::MulStrengthReductionTypeSystem,
                                       detail::MulSelectFoldTypeSystem> {
public:
  using ConjunctionTypeSystemBase::ConjunctionTypeSystemBase;

  ~DisableTrivialOptTypeSystem() override;
};

} // namespace dynamatic::gen

#endif
