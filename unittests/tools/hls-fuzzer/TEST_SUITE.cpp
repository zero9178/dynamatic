#include <gtest/gtest.h>

#include "hls-fuzzer/BasicCGenerator.h"
#include "hls-fuzzer/LimitTypeSystem.h"
#include "hls-fuzzer/ProbabilityTable.h"
#include "hls-fuzzer/TypeSystem.h"
#include "hls-fuzzer/targets/DisableTrivialOptTypeSystem.h"
#include "hls-fuzzer/statistics/CFGComplexityStatistic.h"
#include "hls-fuzzer/statistics/ExactIIStatistic.h"
#include "hls-fuzzer/statistics/IIStatistic.h"
#include "hls-fuzzer/statistics/StallStatistic.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/JSON.h"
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

/// Returns what 'statistic' prints, which covers every number it reports and so
/// stands in for its full state.
template <typename Statistic>
std::string printed(const Statistic &statistic) {
  std::string out;
  llvm::raw_string_ostream os(out);
  statistic.print(os);
  return out;
}

/// Serializes 'statistic' and parses the result back into a fresh instance,
/// which is returned. Fails the test if parsing rejects what serializing wrote.
template <typename Statistic>
Statistic roundTrip(const Statistic &statistic) {
  llvm::json::Value json = statistic.toJSON();
  llvm::json::Path::Root root;
  Statistic parsed;
  EXPECT_TRUE(parsed.fromJSON(json, llvm::json::Path(root)))
      << llvm::formatv("{0:2}", json).str();
  return parsed;
}

/// Creates a fresh output directory holding a 'sim/report.txt' of 'report', as
/// the II and stall statistics expect to find one. The directory is named after
/// 'name' and must be removed by the caller.
std::filesystem::path writeSimReport(llvm::StringRef name,
                                     llvm::StringRef report) {
  std::string seed =
      std::to_string(::testing::UnitTest::GetInstance()->random_seed());
  std::filesystem::path dir =
      std::filesystem::temp_directory_path() / (name.str() + "-" + seed);
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "sim");
  std::ofstream os(dir / "sim" / "report.txt");
  os << report.str();
  return dir;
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

  // Every worker of a non-'--inplace' run reports through JSON, so a statistic
  // has to survive being written out and read back unchanged.
  EXPECT_EQ(printed(roundTrip(statistic)), out);

  std::filesystem::remove_all(dir);
}

// An empty statistic is what a category that never got a sample serializes as,
// which the fuzzer still writes out and parses back.
TEST(CFGComplexityTest, JSONRoundTripOfEmptyStatistic) {
  CFGComplexityStatistic statistic;
  EXPECT_EQ(printed(roundTrip(statistic)), printed(statistic));
}

// A statistic parsed from JSON has to be mergeable, as that is what the parent
// process does with every report its workers hand back.
TEST(IIStatisticTest, JSONRoundTripPreservesHistogramsAndMerges) {
  // The monitors report one line per iteration, interleaved across loops as the
  // simulator sees them. A loop's II is the median of the intervals within its
  // activations, so 'once' -- which ran a single iteration and thus opened no
  // interval -- contributes to the iteration histogram only. 'depth 1 of 2' is
  // one level out from the innermost loop of its nest, 'depth 2 of 2' is
  // innermost.
  std::filesystem::path dir = writeSimReport("ii-statistic", R"(
# ** Note: II_INSTRUMENT: {"loop": "outer", "depth": 1, "max_depth": 2, "iter": 0, "interval": null}
# ** Note: II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 0, "interval": 2}
# ** Note: II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 1, "interval": 1}
# ** Note: II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 2, "interval": 2}
# ** Note: II_INSTRUMENT: {"loop": "outer", "depth": 1, "max_depth": 2, "iter": 1, "interval": 4}
# ** Note: II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 0, "interval": 3}
# ** Note: II_INSTRUMENT: {"loop": "inner2", "depth": 2, "max_depth": 2, "iter": 0, "interval": null}
# ** Note: II_INSTRUMENT: {"loop": "inner2", "depth": 2, "max_depth": 2, "iter": 1, "interval": 1}
# ** Note: II_INSTRUMENT: {"loop": "inner2", "depth": 2, "max_depth": 2, "iter": 2, "interval": 2}
# ** Note: II_INSTRUMENT: {"loop": "outer", "depth": 1, "max_depth": 2, "iter": 2, "interval": 5}
# ** Note: II_INSTRUMENT: {"loop": "once", "depth": 1, "max_depth": 1, "iter": 0, "interval": null}
)");

  IIStatistic statistic;
  statistic.update(dir);

  IIStatistic parsed = roundTrip(statistic);
  EXPECT_EQ(printed(parsed), printed(statistic));

  // 'inner' and 'inner2' both initiate at 1 and 2 cycles, so both sit at a
  // median of 1.5. Fractional IIs and the per-depth breakdown both have to come
  // back exactly, not rounded to the nearest integer.
  EXPECT_NE(printed(parsed).find("II=1.50: 2 occurrence(s)"), std::string::npos)
      << printed(parsed);
  EXPECT_NE(printed(parsed).find("depth 0 (innermost)"), std::string::npos)
      << printed(parsed);
  // 'outer' initiates at 4 and 5 cycles, one level out from the innermost loop.
  EXPECT_NE(printed(parsed).find("II=4.50: 1 occurrence(s)"), std::string::npos)
      << printed(parsed);
  // Two single-iteration activations ('inner's second and 'once's only one) and
  // three of three iterations each.
  EXPECT_NE(printed(parsed).find("iterations=1: 2 occurrence(s)"),
            std::string::npos)
      << printed(parsed);
  EXPECT_NE(printed(parsed).find("iterations=3: 3 occurrence(s)"),
            std::string::npos)
      << printed(parsed);

  // Merging the parsed statistic must land where merging the original does.
  IIStatistic viaParsed, viaOriginal;
  viaParsed.merge(statistic);
  viaParsed.merge(parsed);
  viaOriginal.merge(statistic);
  viaOriginal.merge(statistic);
  EXPECT_EQ(printed(viaParsed), printed(viaOriginal));

  std::filesystem::remove_all(dir);
}

// How often a loop is activated is a property of the nest around it, not of the
// II system, so a loop has to count once no matter how many iterations the
// monitor reported for it.
TEST(ExactIIStatisticTest, EachLoopContributesTheMedianOfItsIntervals) {
  // 'inner' is activated twice and initiates at 3 cycles throughout, save for
  // the short second activation that never reaches the steady state: its median
  // stays 3. 'outer' is not innermost and 'once' never opened an interval, so
  // both are dropped entirely.
  std::filesystem::path dir = writeSimReport("exact-ii-statistic", R"(
II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 0, "interval": null}
II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 1, "interval": 3}
II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 2, "interval": 3}
II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 3, "interval": 3}
II_INSTRUMENT: {"loop": "outer", "depth": 1, "max_depth": 2, "iter": 0, "interval": 7}
II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 0, "interval": 4}
II_INSTRUMENT: {"loop": "inner", "depth": 2, "max_depth": 2, "iter": 1, "interval": 9}
II_INSTRUMENT: {"loop": "outer", "depth": 1, "max_depth": 2, "iter": 1, "interval": 20}
II_INSTRUMENT: {"loop": "once", "depth": 1, "max_depth": 1, "iter": 0, "interval": 2}
II_INSTRUMENT: {"loop": "other", "depth": 1, "max_depth": 1, "iter": 0, "interval": null}
II_INSTRUMENT: {"loop": "other", "depth": 1, "max_depth": 1, "iter": 1, "interval": 5}
II_INSTRUMENT: {"loop": "other", "depth": 1, "max_depth": 1, "iter": 2, "interval": 5}
)");

  ExactIIStatistic statistic;
  statistic.update(/*wanted=*/3, dir);

  // Two loops, each once: 'inner' at its median of 3 (a perfect hit) and
  // 'other' at 5.
  std::string out = printed(statistic);
  EXPECT_NE(out.find("gathered over 2 loops"), std::string::npos) << out;
  EXPECT_NE(out.find("achieved II=3.00: 1 occurrence(s)"), std::string::npos)
      << out;
  EXPECT_NE(out.find("achieved II=5.00: 1 occurrence(s)"), std::string::npos)
      << out;
  EXPECT_EQ(out.find("achieved II=9.00"), std::string::npos) << out;
  EXPECT_NE(out.find("distance=0.00: 1 occurrence(s)"), std::string::npos)
      << out;
  EXPECT_NE(out.find("distance=2.00: 1 occurrence(s)"), std::string::npos)
      << out;

  EXPECT_EQ(printed(roundTrip(statistic)), out);

  std::filesystem::remove_all(dir);
}

// The stall weights are stored summed and only divided by the program count
// when printed, so serializing the printed shares instead of the raw weights
// would quietly break merging. Pin the raw round trip down.
TEST(StallStatisticTest, JSONRoundTripPreservesWeightsAndMerges) {
  std::filesystem::path dir = writeSimReport("stall-statistic", R"(
STALL_INSTRUMENT: cycle=0 stalled=0/4 backpressured=0/4
STALL_INSTRUMENT: cycle=1 stalled=1/4 backpressured=2/4
STALL_INSTRUMENT: cycle=2 stalled=1/4 backpressured=4/4
STALL_INSTRUMENT: cycle=3 stalled=4/4 backpressured=0/4
)");

  StallStatistic statistic;
  statistic.update(dir);

  StallStatistic parsed = roundTrip(statistic);
  EXPECT_EQ(printed(parsed), printed(statistic));

  // Two of the four cycles sat at 25% stalled, i.e. half of this one program's
  // cycles.
  EXPECT_NE(printed(parsed).find("25.00%: 50.00% of cycles"), std::string::npos)
      << printed(parsed);

  // A parsed statistic merged with the original must weigh the two programs
  // equally, exactly as merging two originals does.
  StallStatistic viaParsed, viaOriginal;
  viaParsed.merge(statistic);
  viaParsed.merge(parsed);
  viaOriginal.merge(statistic);
  viaOriginal.merge(statistic);
  EXPECT_EQ(printed(viaParsed), printed(viaOriginal));

  std::filesystem::remove_all(dir);
}

// A malformed report has to be rejected rather than silently parsed as empty.
TEST(StatisticJSONTest, RejectsMalformedJSON) {
  llvm::json::Path::Root root;
  IIStatistic ii;
  llvm::json::Value notAnObject = "not an object";
  EXPECT_FALSE(ii.fromJSON(notAnObject, llvm::json::Path(root)));

  // 'ii' is present but is not an array of histogram entries.
  llvm::json::Value wrongType = llvm::json::Object{
      {"ii", 5},
      {"iiByDepth", llvm::json::Array{}},
      {"iterations", llvm::json::Array{}},
  };
  EXPECT_FALSE(ii.fromJSON(wrongType, llvm::json::Path(root)));

  // 'stalled' and 'backpressured' are missing entirely.
  StallStatistic stalls;
  llvm::json::Value incomplete = llvm::json::Object{{"numCycles", 3}};
  EXPECT_FALSE(stalls.fromJSON(incomplete, llvm::json::Path(root)));
}

// 'std::map's 'value_type' is a 'std::pair<const Key, std::size_t>', which the
// 'std::pair<Key, std::size_t>' elements of the initializer list only convert
// to element-wise. Class-type keys are what make the distinction observable.
TEST(ProbabilityTableTest, InitializerListWithClassTypeKey) {
  ProbabilityTable<std::string> table{{"a", 20}, {"b", 0}};

  EXPECT_EQ(table.getWeight("a"), 20u);
  EXPECT_EQ(table.getWeight("b"), 0u);
}

// Keys absent from the table keep the fallback weight, leaving them in a
// shuffle rather than removing them from it.
TEST(ProbabilityTableTest, AbsentKeyUsesFallbackWeight) {
  ProbabilityTable<std::string> table{{"a", 20}};

  EXPECT_EQ(table.getWeight("absent"),
            ProbabilityTable<std::string>::FALLBACK_WEIGHT);
}

// Merging multiplies the weights of common keys. A key present in only one of
// the tables is merged against the other's fallback weight.
TEST(ProbabilityTableTest, InplaceMergeMultipliesWeights) {
  ProbabilityTable<std::string> table{{"a", 20}, {"b", 3}};
  table.inplaceMerge(ProbabilityTable<std::string>{{"a", 5}, {"c", 7}});

  EXPECT_EQ(table.getWeight("a"), 100u);
  EXPECT_EQ(table.getWeight("b"), 3u);
  EXPECT_EQ(table.getWeight("c"), 7u);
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
      R"(double test(double var0[32]) {
  return var0[((uint32_t)((0)) & (31u))];
}
)";

  constexpr static auto entryContext = true;
};

} // namespace

using MyTypes = ::testing::Types<PlusOfTwoParamOnlyTypeSystem,
                                 ReturnArrayConstantOnlyTypeSystem>;
#pragma clang diagnostic ignored "-Wvariadic-macro-arguments-omitted"
INSTANTIATE_TYPED_TEST_SUITE_P(All, TypeSystemTest, MyTypes);

namespace {
/// A generator constrained by nothing but the size limits and the
/// trivial-optimization bans, i.e. the freest generator whose multiplications
/// the compiler still cannot rewrite away.
class DisableTrivialOptOnlyTypeSystem final
    : public gen::ConjunctionTypeSystemBase<DisableTrivialOptOnlyTypeSystem,
                                            gen::LimitTypeSystem,
                                            gen::DisableTrivialOptTypeSystem> {
public:
  explicit DisableTrivialOptOnlyTypeSystem(Randomly &random)
      : ConjunctionTypeSystemBase(gen::LimitTypeSystem(random, {}),
                                  gen::DisableTrivialOptTypeSystem()) {}
};

/// Returns whether '--arith-reduce-strength' replaces a multiplication by
/// 'expression' with a tree of shifts and adds, i.e. whether it is a
/// strength-reducible constant or a chain of casts around one (see
/// 'MulStrengthReductionTypeSystem').
bool isStrengthReducibleOperand(const ast::Expression &expression) {
  if (const auto *constant = llvm::dyn_cast<ast::Constant>(expression))
    return gen::detail::MulStrengthReductionTypeSystem::
        isStrengthReducibleMultiplier(*constant);

  if (const auto *cast = llvm::dyn_cast<ast::CastExpression>(expression))
    return isStrengthReducibleOperand(cast->getExpression());

  return false;
}

/// Returns whether 'expression' is one the type system takes to be zero or one,
/// i.e. one a multiplication by which LLVM's instruction combiner may fold into
/// a select (see 'MulSelectFoldTypeSystem').
bool isBooleanValuedOperand(const ast::Expression &expression) {
  if (const auto *binary = llvm::dyn_cast<ast::BinaryExpression>(expression)) {
    if (gen::detail::MulSelectFoldTypeSystem::isComparison(binary->getOp()))
      return true;

    switch (binary->getOp()) {
    case ast::BinaryExpression::BitAnd:
    case ast::BinaryExpression::BitOr:
    case ast::BinaryExpression::BitXor:
      return isBooleanValuedOperand(binary->getLhs()) ||
             isBooleanValuedOperand(binary->getRhs());
    default:
      return false;
    }
  }

  if (const auto *unary = llvm::dyn_cast<ast::UnaryExpression>(expression))
    return unary->getOp() == ast::UnaryExpression::BoolNot;

  if (const auto *cast = llvm::dyn_cast<ast::CastExpression>(expression))
    return isBooleanValuedOperand(cast->getExpression());

  if (const auto *conditional =
          llvm::dyn_cast<ast::ConditionalExpression>(expression))
    return isBooleanValuedOperand(conditional->getTrueVal()) ||
           isBooleanValuedOperand(conditional->getFalseVal());

  return false;
}

/// Checks every multiplication in 'expression' against what
/// 'DisableTrivialOptTypeSystem' promises about its operands, and counts the
/// multiplications seen into 'numMuls' so that a test can tell a promise that
/// was upheld from a program that has no multiplication in it at all.
///
/// Note that the AST is walked here rather than with an 'ASTVisitor', which
/// visits no scalar assignment at all and would thus miss the statement most
/// multiplications sit in.
void checkMuls(const ast::Expression &expression, unsigned &numMuls) {
  if (const auto *binary = llvm::dyn_cast<ast::BinaryExpression>(expression)) {
    if (binary->getOp() == ast::BinaryExpression::Mul) {
      numMuls++;
      for (const ast::Expression *operand :
           {&binary->getLhs(), &binary->getRhs()}) {
        std::string mul;
        llvm::raw_string_ostream os(mul);
        os << *binary;
        EXPECT_FALSE(isStrengthReducibleOperand(*operand)) << mul;
        EXPECT_FALSE(isBooleanValuedOperand(*operand)) << mul;
      }
    }
    checkMuls(binary->getLhs(), numMuls);
    checkMuls(binary->getRhs(), numMuls);
    return;
  }

  if (const auto *unary = llvm::dyn_cast<ast::UnaryExpression>(expression)) {
    checkMuls(unary->getExpression(), numMuls);
    return;
  }

  if (const auto *cast = llvm::dyn_cast<ast::CastExpression>(expression)) {
    checkMuls(cast->getExpression(), numMuls);
    return;
  }

  if (const auto *conditional =
          llvm::dyn_cast<ast::ConditionalExpression>(expression)) {
    checkMuls(conditional->getCondition(), numMuls);
    checkMuls(conditional->getTrueVal(), numMuls);
    checkMuls(conditional->getFalseVal(), numMuls);
    return;
  }

  if (const auto *arrayRead =
          llvm::dyn_cast<ast::ArrayReadExpression>(expression))
    checkMuls(arrayRead->getIndex(), numMuls);
}

void checkMuls(const ast::Statement &statement, unsigned &numMuls) {
  if (const auto *assignment =
          llvm::dyn_cast<ast::ScalarAssignmentStatement>(statement)) {
    checkMuls(assignment->getValueExpression(), numMuls);
    return;
  }

  if (const auto *assignment =
          llvm::dyn_cast<ast::ArrayAssignmentStatement>(statement)) {
    checkMuls(assignment->getIndexingExpression(), numMuls);
    checkMuls(assignment->getValueExpression(), numMuls);
    return;
  }

  const auto &loop = llvm::cast<ast::StructuredForStatement>(statement);
  checkMuls(loop.getStart(), numMuls);
  checkMuls(loop.getEnd(), numMuls);
  checkMuls(loop.getStep(), numMuls);
  for (const ast::Statement &child : loop.getStatements())
    checkMuls(child, numMuls);
}
} // namespace

// Whether the bans reach the operands of *every* multiplication is a property
// of how their flags are threaded through the generator, which is what
// generating whole programs and looking at their multiplications checks.
TEST(DisableTrivialOptTest, NoMultiplicationHasATransparentOperand) {
  unsigned numMuls = 0;
  for (unsigned seed = 0; seed < 25; seed++) {
    Randomly randomly(seed);
    DisableTrivialOptOnlyTypeSystem typeSystem(randomly);
    gen::BasicCGenerator generator(randomly, typeSystem);
    ast::Function function = generator.generateFunction("test");

    for (const ast::Statement &statement : function.statements)
      checkMuls(statement, numMuls);
    if (function.returnStatement)
      checkMuls(function.returnStatement->getReturnValue(), numMuls);
  }

  // A generator emitting no multiplication at all would pass every check above
  // without any of them having been put to the test.
  EXPECT_GT(numMuls, 0u);
}
