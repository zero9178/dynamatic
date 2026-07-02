#include <gtest/gtest.h>

#include "hls-fuzzer/BasicCGenerator.h"
#include "hls-fuzzer/TypeSystem.h"
#include "hls-fuzzer/statistics/CFGComplexityStatistic.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <filesystem>
#include <fstream>

using namespace dynamatic;

namespace {
/// Parses the textual LLVM IR in 'ir' and returns the structural CFG metrics of
/// the resulting module (see 'computeCFGMetrics'). Fails the test if the IR
/// does not parse.
CFGMetrics metricsOf(llvm::LLVMContext &context, llvm::StringRef ir) {
  llvm::SMDiagnostic err;
  std::unique_ptr<llvm::Module> module =
      llvm::parseIR(llvm::MemoryBufferRef(ir, "test.ll"), err, context);
  EXPECT_TRUE(module) << err.getMessage().str();
  return module ? computeCFGMetrics(*module) : CFGMetrics{};
}
} // namespace

// A branchless single-block function has no loops, cycles, or reconvergence.
TEST(CFGComplexityTest, StraightLineIsTrivial) {
  llvm::LLVMContext context;
  CFGMetrics m = metricsOf(context, R"(
define void @f() {
  ret void
}
)");
  EXPECT_EQ(m.numLoops, 0u);
  EXPECT_EQ(m.maxLoopDepth, 0u);
  EXPECT_EQ(m.numBackEdges, 0u);
  EXPECT_EQ(m.maxPhiArity, 0u);
}

// Two nested loops: the inner one also self-loops. Loop count and nesting depth
// track the loops; each back edge (inner->inner and inner->outer) closes a
// cycle; the outer header has fan-in 2 (entry edge + back edge).
TEST(CFGComplexityTest, NestedLoops) {
  llvm::LLVMContext context;
  CFGMetrics m = metricsOf(context, R"(
define void @f(i1 %c) {
entry:
  br label %outer
outer:
  br i1 %c, label %inner, label %exit
inner:
  br i1 %c, label %inner, label %outer
exit:
  ret void
}
)");
  EXPECT_EQ(m.numLoops, 2u);
  EXPECT_EQ(m.maxLoopDepth, 2u);
  EXPECT_EQ(m.numBackEdges, 2u);
  EXPECT_EQ(m.maxFanIn, 2u);
}

// Three paths reconverge at a single merge block, giving a fan-in of three and
// a three-way phi, with no loops or cycles.
TEST(CFGComplexityTest, HighFanInReconvergence) {
  llvm::LLVMContext context;
  CFGMetrics m = metricsOf(context, R"(
define i32 @g(i1 %a, i1 %b) {
entry:
  br i1 %a, label %p1, label %sw
sw:
  br i1 %b, label %p2, label %p3
p1:
  br label %merge
p2:
  br label %merge
p3:
  br label %merge
merge:
  %r = phi i32 [ 1, %p1 ], [ 2, %p2 ], [ 3, %p3 ]
  ret i32 %r
}
)");
  EXPECT_EQ(m.numLoops, 0u);
  EXPECT_EQ(m.numBackEdges, 0u);
  EXPECT_EQ(m.maxFanIn, 3u);
  EXPECT_EQ(m.maxPhiArity, 3u);
}

// Drives the full 'update()' + 'print()' path the fuzzer uses: it reads
// 'comp/clang.opt.ll' from an output directory and folds the program's metrics
// into the per-metric histograms.
TEST(CFGComplexityTest, UpdateReadsCompiledIRAndPrints) {
  std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      ("cfg-complexity-" +
       std::to_string(::testing::UnitTest::GetInstance()->random_seed()));
  std::filesystem::create_directories(dir / "comp");
  {
    std::ofstream os(dir / "comp" / "clang.opt.ll");
    os << R"(
define void @f(i1 %c) {
entry:
  br label %loop
loop:
  br i1 %c, label %loop, label %exit
exit:
  ret void
}
)";
  }

  CFGComplexityStatistic statistic;
  statistic.update(dir);
  statistic.update(dir);

  std::string out;
  llvm::raw_string_ostream os(out);
  statistic.print(os);

  EXPECT_NE(out.find("CFG Complexity (gathered over 2 programs)"),
            std::string::npos)
      << out;
  EXPECT_NE(out.find("back edges:"), std::string::npos) << out;
  EXPECT_NE(out.find("max loop nesting depth:"), std::string::npos) << out;

  std::filesystem::remove_all(dir);
}

template <typename TypeSystem>
class TypeSystemTest : public testing::Test {};

TYPED_TEST_SUITE_P(TypeSystemTest);

TYPED_TEST_P(TypeSystemTest, OutputCheck) {
  Randomly randomly(/*seed=*/42);
  TypeParam typeSystem;
  gen::BasicCGenerator generator(randomly, typeSystem,
                                 /*entryContext=*/typeSystem.entryContext);
  std::string s;
  llvm::raw_string_ostream os(s);
  os << generator.generateFunction("test");

  ASSERT_EQ(s, typeSystem.result);
}

REGISTER_TYPED_TEST_SUITE_P(TypeSystemTest, OutputCheck);

namespace {

enum class PlusOfTwoState {
  PlusNeeded,
  FreshParamNeeded,
  ExistingParamNeeded,
};

class PlusOfTwoParamOnlyTypeSystem final
    : public gen::DisallowByDefaultTypeSystem<PlusOfTwoState,
                                              PlusOfTwoParamOnlyTypeSystem> {
public:
  using DisallowByDefaultTypeSystem::DisallowByDefaultTypeSystem;

  static bool discardBinaryExpression(ast::BinaryExpression::Op op,
                                      PlusOfTwoState state) {
    return op != ast::BinaryExpression::Plus ||
           state != PlusOfTwoState::PlusNeeded;
  }

  gen::TransferFnArray<ast::BinaryExpression>
  getBinaryExpressionTransferFns(ast::BinaryExpression::Op) override {
    return {
        /*lhs=*/TransferFn<ast::BinaryExpression>(
            PlusOfTwoState::FreshParamNeeded),
        /*rhs=*/
        TransferFn<ast::BinaryExpression, ast::BinaryExpression::LHS>(
            PlusOfTwoState::ExistingParamNeeded),
        /*output=*/copyInputToOutput<ast::BinaryExpression>(),
    };
  }

  static bool discardFreshScalarParameter(PlusOfTwoState state) {
    return state != PlusOfTwoState::FreshParamNeeded;
  }

  static bool discardExistingScalarParameter(const ast::ScalarParameter &,
                                             PlusOfTwoState state) {
    return false;
  }

  static bool discardVariable(PlusOfTwoState state) {
    return state == PlusOfTwoState::PlusNeeded;
  }

  static bool discardScalarType(const ast::ScalarType &scalarType,
                                PlusOfTwoState) {
    return scalarType != ast::PrimitiveType::Double;
  }

  bool discardReturnType(const ast::ReturnType &returnType,
                         PlusOfTwoState state) {
    if (llvm::isa<ast::VoidType>(returnType))
      return true;

    return TypeSystem::discardReturnType(returnType, state);
  }

  constexpr static std::string_view result =
      R"(double test(double var0) {
  return (var0 + var0);
}
)";

  constexpr static auto entryContext = PlusOfTwoState::PlusNeeded;
};

// Bool representing whether an array read expression is required.
// Otherwise, a 0 constant must be generated.
class ReturnArrayConstantOnlyTypeSystem final
    : public gen::DisallowByDefaultTypeSystem<
          /*createArrayRead=*/bool, ReturnArrayConstantOnlyTypeSystem> {
public:
  using DisallowByDefaultTypeSystem::DisallowByDefaultTypeSystem;

  static bool discardArrayReadExpression(bool createArrayRead) {
    return !createArrayRead;
  }

  gen::TransferFnArray<ast::ArrayReadExpression>
  getArrayReadExpressionTransferFns() override {
    return {
        /*array parameter=*/TransferFn<ast::ArrayReadExpression>(false),
        /*index=*/TransferFn<ast::ArrayReadExpression>(false),
        /*output=*/copyInputToOutput<ast::ArrayReadExpression>(),
    };
  }

  static bool discardFreshArrayParameter(bool createArrayRead) { return false; }

  static bool discardScalarType(const ast::ScalarType &scalarType,
                                bool /*createArrayRead*/) {
    return scalarType != ast::PrimitiveType::Double;
  }

  bool discardReturnType(const ast::ReturnType &returnType, bool state) {
    if (returnType == ast::VoidType{})
      return true;

    return TypeSystem::discardReturnType(returnType, state);
  }

  static std::optional<ast::Constant> discardConstant(const ast::Constant &,
                                                      bool createArrayRead) {
    if (createArrayRead)
      return std::nullopt;

    return ast::Constant{0};
  }

  constexpr static std::string_view result =
      R"(double test(double var0[8]) {
  return var0[((uint32_t)((0)) & (7u))];
}
)";

  constexpr static auto entryContext = true;
};

} // namespace

using MyTypes = ::testing::Types<PlusOfTwoParamOnlyTypeSystem,
                                 ReturnArrayConstantOnlyTypeSystem>;
#pragma clang diagnostic ignored "-Wvariadic-macro-arguments-omitted"
INSTANTIATE_TYPED_TEST_SUITE_P(All, TypeSystemTest, MyTypes);
