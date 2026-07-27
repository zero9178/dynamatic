#ifndef DYNAMATIC_HLS_FUZZER_OPTIONALTYPESYSTEM
#define DYNAMATIC_HLS_FUZZER_OPTIONALTYPESYSTEM

#include "TypeSystem.h"
#include <optional>

namespace dynamatic::gen {

/// Wrapper around a 'SubTypeSystem' that allows one to selectively enable
/// the type system as needed.
/// To enable the type system the 'enableTypeSystemFor' function should be
/// used.
/// Otherwise, if the context is an empty optional, and the type system
/// therefore disabled, it acts identical to a 'NoopTypeSystem'.
/// It allows enabling the type system for specific sub-elements of an
/// 'ASTNode' by setting their input contexts to a given entryContext.
///
/// An 'OptionalTypeSystem' is therefore best used within a
/// 'ConjunctionTypeSystem' or similar, where another type systems logic can
/// enable sub-trees.
///
template <typename SubTypeSystem>
class OptionalTypeSystem final
    : public TypeSystem<std::optional<typename SubTypeSystem::Context>,
                        OptionalTypeSystem<SubTypeSystem>> {
public:
  using SubContext = typename SubTypeSystem::Context;
  using Base = TypeSystem<std::optional<SubContext>, OptionalTypeSystem>;
  using Context = typename Base::Context;

  /*implicit*/ OptionalTypeSystem(SubTypeSystem &&subTypeSystem)
      : subTypeSystem(std::move(subTypeSystem)) {}

  /// Enables the sub type system for specific 'subElementsToEnable' of
  /// 'ASTNode'.
  /// The input context given to these sub-elements is 'context'.
  /// It is the users responsibility to make sure that the given 'context'
  /// makes sense for the sub type system.
  template <typename ASTNode, std::size_t... subElementsToEnable>
  static TransferFnArray<ASTNode>
  enableTypeSystemFor(TransferFnArray<ASTNode> transferFnArray,
                      const SubContext &context) {
    // For the given sub-elements that should be enabled, overwrite their
    // transfer functions such that they now return the given 'context'.
    ((std::get<subElementsToEnable>(transferFnArray) =
          typename Base::template TransferFn<ASTNode>(context)),
     ...);
    return transferFnArray;
  }

  TransferFnArray<ast::Function> getFunctionTransferFns() override {
    return wrapTransferFns<ast::Function>(
        subTypeSystem.getFunctionTransferFns());
  }

  TransferFnArray<ast::ReturnStatement>
  getReturnStatementTransferFns() override {
    return wrapTransferFns<ast::ReturnStatement>(
        subTypeSystem.getReturnStatementTransferFns());
  }

  bool discardScalarType(const ast::ScalarType &scalarType,
                         const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardScalarType(scalarType, *context);
  }

  TransferFnArray<ast::ScalarType> getScalarTypeTransferFns() override {
    return wrapTransferFns<ast::ScalarType>(
        subTypeSystem.getScalarTypeTransferFns());
  }

  bool discardReturnType(const ast::ReturnType &returnType,
                         const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardReturnType(returnType, *context);
  }

  TransferFnArray<ast::ReturnType> getReturnTypeTransferFns() override {
    return wrapTransferFns<ast::ReturnType>(
        subTypeSystem.getReturnTypeTransferFns());
  }

  bool discardBinaryExpression(ast::BinaryExpression::Op op,
                               const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardBinaryExpression(op, *context);
  }

  TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op op) override {
    return wrapTransferFns<ast::BinaryExpression>(
        subTypeSystem.getBinaryExpressionTransferFns(op));
  }

  bool discardUnaryExpression(ast::UnaryExpression::Op op,
                              const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardUnaryExpression(op, *context);
  }

  TransferFnArray<ast::UnaryExpression>
  getUnaryExpressionTransferFns(ast::UnaryExpression::Op op) override {
    return wrapTransferFns<ast::UnaryExpression>(
        subTypeSystem.getUnaryExpressionTransferFns(op));
  }

  bool discardVariable(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardVariable(*context);
  }

  TransferFnArray<ast::Variable> getVariableTransferFns() override {
    return wrapTransferFns<ast::Variable>(
        subTypeSystem.getVariableTransferFns());
  }

  bool discardCastExpression(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardCastExpression(*context);
  }

  TransferFnArray<ast::CastExpression> getCastExpressionTransferFns() override {
    return wrapTransferFns<ast::CastExpression>(
        subTypeSystem.getCastExpressionTransferFns());
  }

  bool discardConditionalExpression(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardConditionalExpression(*context);
  }

  TransferFnArray<ast::ConditionalExpression>
  getConditionalExpressionTransferFns() override {
    return wrapTransferFns<ast::ConditionalExpression>(
        subTypeSystem.getConditionalExpressionTransferFns());
  }

  std::optional<ast::Constant> discardConstant(const ast::Constant &constant,
                                               const Context &context) {
    if (!context)
      return constant;
    return subTypeSystem.discardConstant(constant, *context);
  }

  TransferFnArray<ast::Constant> getConstantTransferFns() override {
    return wrapTransferFns<ast::Constant>(
        subTypeSystem.getConstantTransferFns());
  }

  bool discardExistingScalarParameter(const ast::ScalarParameter &parameter,
                                      const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardExistingScalarParameter(parameter, *context);
  }

  TransferFnArray<ast::ExistingScalarParameter>
  getExistingScalarParameterTransferFns() override {
    return wrapTransferFns<ast::ExistingScalarParameter>(
        subTypeSystem.getExistingScalarParameterTransferFns());
  }

  bool discardFreshScalarParameter(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardFreshScalarParameter(*context);
  }

  TransferFnArray<ast::ScalarParameter>
  getFreshScalarParameterTransferFns() override {
    return wrapTransferFns<ast::ScalarParameter>(
        subTypeSystem.getFreshScalarParameterTransferFns());
  }

  bool discardArrayReadExpression(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardArrayReadExpression(*context);
  }

  TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override {
    return wrapTransferFns<ast::ArrayReadExpression>(
        subTypeSystem.getArrayReadExpressionTransferFns());
  }

  bool discardExistingArrayParameter(const ast::ArrayParameter &parameter,
                                     const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardExistingArrayParameter(parameter, *context);
  }

  TransferFnArray<ast::ExistingArrayParameter>
  getExistingArrayParameterTransferFns() override {
    return wrapTransferFns<ast::ExistingArrayParameter>(
        subTypeSystem.getExistingArrayParameterTransferFns());
  }

  bool discardFreshArrayParameter(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardFreshArrayParameter(*context);
  }

  std::optional<std::size_t> discardArrayDimension(std::size_t dimension,
                                                   const Context &context) {
    if (!context)
      return dimension;
    return subTypeSystem.discardArrayDimension(dimension, *context);
  }

  TransferFnArray<ast::ArrayParameter>
  getFreshArrayParameterTransferFns() override {
    return wrapTransferFns<ast::ArrayParameter>(
        subTypeSystem.getFreshArrayParameterTransferFns());
  }

  bool discardArrayAssignmentStatement(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardArrayAssignmentStatement(*context);
  }

  TransferFnArray<ast::ArrayAssignmentStatement>
  getArrayAssignmentStatementTransferFns() override {
    return wrapTransferFns<ast::ArrayAssignmentStatement>(
        subTypeSystem.getArrayAssignmentStatementTransferFns());
  }

  bool discardScalarAssignmentStatement(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardScalarAssignmentStatement(*context);
  }

  TransferFnArray<ast::ScalarAssignmentStatement>
  getScalarAssignmentStatementTransferFns() override {
    return wrapTransferFns<ast::ScalarAssignmentStatement>(
        subTypeSystem.getScalarAssignmentStatementTransferFns());
  }

  bool discardStatementList(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardStatementList(*context);
  }

  TransferFnArray<ast::StatementList> getStatementListTransferFns() override {
    return wrapTransferFns<ast::StatementList>(
        subTypeSystem.getStatementListTransferFns());
  }

  bool discardStructuredForStatement(const Context &context) {
    if (!context)
      return false;
    return subTypeSystem.discardStructuredForStatement(*context);
  }

  TransferFnArray<ast::StructuredForStatement>
  getStructuredForStatementTransferFns() override {
    return wrapTransferFns<ast::StructuredForStatement>(
        subTypeSystem.getStructuredForStatementTransferFns());
  }

  ProbabilityTable<AbstractTypeSystem::ScalarTypeKey>
  getScalarTypeProbabilityTable(const Context &context) {
    if (!context)
      return Base::getScalarTypeProbabilityTable(context);

    return subTypeSystem.getScalarTypeProbabilityTable(*context);
  }

  ProbabilityTable<AbstractTypeSystem::ExpressionKey>
  getExpressionProbabilityTable(const Context &context) {
    if (!context)
      return Base::getExpressionProbabilityTable(context);

    return subTypeSystem.getExpressionProbabilityTable(*context);
  }

  ProbabilityTable<AbstractTypeSystem::StatementKey>
  getStatementProbabilityTable(const Context &context) {
    if (!context)
      return Base::getStatementProbabilityTable(context);
    return subTypeSystem.getStatementProbabilityTable(*context);
  }

  ProbabilityTable<AbstractTypeSystem::ExistingScalarParameterKey>
  getExistingScalarParameterProbabilityTable(const Context &context) {
    if (!context)
      return Base::getExistingScalarParameterProbabilityTable(context);

    return subTypeSystem.getExistingScalarParameterProbabilityTable(*context);
  }

private:
  /// Wraps around the existing transfer functions in 'array' to add the ability
  /// of enabling and disabling the sub type system.
  ///
  /// The sub type system's transfer functions are written against 'SubContext',
  /// so each of them is wrapped in one over 'std::optional<SubContext>' that
  /// projects the enclosing contexts down to it, and that skips it altogether
  /// while the sub type system is disabled (see 'OpaqueTransferFn::wrap').
  template <typename ASTNode>
  static TransferFnArray<ASTNode>
  wrapTransferFns(TransferFnArray<ASTNode> &&array) {
    // Unwraps a context of an enabled subtree into the
    // 'SubTypeSystem::Context' the sub type system accepts.
    auto unwrap = [](const Context &context) -> const SubContext & {
      assert(context.has_value() &&
             "input context being enabled implies the entire sub-tree of "
             "contexts being enabled");
      return context.value();
    };

    // If the input context is enabled, then all transfer functions of the sub
    // type system are enabled. Otherwise, there is nothing to do except forward
    // an empty optional -- and the sub type system's transfer function is not
    // run at all, which is what keeps 'unwrap' from ever being handed a
    // disabled context.
    //
    // Both kinds of transfer function ask for the input context and do the same
    // with it; they differ only in that an output one is handed the AST node
    // before its contexts. The context the sub type system's functions are
    // written against is deduced from 'unwrap'.
    return mapTuples(
        /*mappingFunction=*/
        [&](auto &&element) {
          using T = std::decay_t<decltype(element)>;
          if constexpr (std::is_same_v<T, OpaqueTransferFn<ASTNode>>) {
            return std::move(element).template wrap<Context, INPUT_DEPENDENCY>(
                [](auto &&wrapped, const Context &input) -> Context {
                  if (!input)
                    return std::nullopt;

                  return wrapped();
                },
                unwrap);
          } else {
            return std::move(element).template wrap<Context, INPUT_DEPENDENCY>(
                [](auto &&wrapped, const ASTNode &,
                   const Context &input) -> Context {
                  if (!input)
                    return std::nullopt;

                  return wrapped();
                },
                unwrap);
          }
        },
        /*tuple=*/std::move(array));
  }

  SubTypeSystem subTypeSystem;
};
} // namespace dynamatic::gen
#endif
