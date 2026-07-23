#include "SpineLatencyModel.h"

#include "dynamatic/Support/TimingModels.h"

#include "llvm/ADT/SmallSet.h"
#include "llvm/Support/ErrorHandling.h"

using namespace dynamatic;
using namespace dynamatic::gen;

/// Suffix of the timing model keys of floating-point operators, which are
/// characterized once per generator that may implement them.
/// The fuzzer never issues a 'set-fp-units-generator' command, so every
/// generated program is compiled with the frontend's default generator.
constexpr static llvm::StringRef DEFAULT_FPU_GENERATOR = ".flopoco";

/// Returns the key of the timing model of the handshake operator that a binary
/// expression with 'op' and operands of type 'type' lowers to, or none if such
/// an expression cannot carry a recurrence of 'type'.
static std::optional<std::string>
getBinaryTimingModelKey(ast::BinaryExpression::Op op, ast::PrimitiveType type) {
  bool isInteger = type.isInteger();
  auto floatingPoint = [&](llvm::StringRef name) {
    return (name + DEFAULT_FPU_GENERATOR).str();
  };

  switch (op) {
  case ast::BinaryExpression::Plus:
    return isInteger ? "handshake.addi" : floatingPoint("handshake.addf");
  case ast::BinaryExpression::Minus:
    return isInteger ? "handshake.subi" : floatingPoint("handshake.subf");
  case ast::BinaryExpression::Mul:
    return isInteger ? "handshake.muli" : floatingPoint("handshake.mulf");
  case ast::BinaryExpression::BitAnd:
  case ast::BinaryExpression::BitOr:
  case ast::BinaryExpression::BitXor:
  case ast::BinaryExpression::ShiftLeft:
  case ast::BinaryExpression::ShiftRight:
    // Bitwise operators do not exist for floating-point operands and are
    // rejected by 'BinaryExpression::isLegalOperandType' in that case.
    if (!isInteger)
      return std::nullopt;
    switch (op) {
    case ast::BinaryExpression::BitAnd:
      return "handshake.andi";
    case ast::BinaryExpression::BitOr:
      return "handshake.ori";
    case ast::BinaryExpression::BitXor:
      return "handshake.xori";
    case ast::BinaryExpression::ShiftLeft:
      return "handshake.shli";
    default:
      return type.isSigned() ? "handshake.shrsi" : "handshake.shrui";
    }
  case ast::BinaryExpression::Greater:
  case ast::BinaryExpression::GreaterEqual:
  case ast::BinaryExpression::Less:
  case ast::BinaryExpression::LessEqual:
  case ast::BinaryExpression::Equal:
  case ast::BinaryExpression::NotEqual:
    // A comparison yields an 'int' regardless of its operand type, so a
    // recurrence passing through one would continue with operators of a
    // different type than the one it started with.
    return std::nullopt;
  }
  llvm_unreachable("all enum cases handled");
}

/// Returns the latency of the operator whose timing model is stored under 'key'
/// when operating on 'bitwidth' bits at a clock period of 'targetPeriodNs'.
/// Returns none if the operator is not characterized for that bitwidth or
/// period.
static std::optional<std::size_t> lookupLatency(const TimingDatabase &timingDB,
                                                llvm::StringRef key,
                                                unsigned bitwidth,
                                                double targetPeriodNs) {
  const TimingModel *model = timingDB.getModel(key);
  if (!model)
    return std::nullopt;

  // Walk inward through the retiming path -> bitwidth -> clock period nesting
  // of the timing model, exactly like 'TimingDatabase::getLatency' does. The
  // operators expressions lower to all have a single retiming path.
  FailureOr<std::reference_wrapper<const BitwidthDepMetric<DelayDepMetric>>>
      byBitwidth = model->latAndMaxFreqByPath.select(/*pathId=*/0);
  if (failed(byBitwidth))
    return std::nullopt;

  FailureOr<std::reference_wrapper<const DelayDepMetric>> byPeriod =
      byBitwidth->get().select(bitwidth);
  if (failed(byPeriod))
    return std::nullopt;

  FailureOr<double> latency = byPeriod->get().selectLatency(targetPeriodNs);
  if (failed(latency))
    return std::nullopt;

  return static_cast<std::size_t>(*latency);
}

SpineLatencyModel::SpineLatencyModel(
    const std::filesystem::path &componentsJson, double targetPeriodNs) {
  TimingDatabase timingDB;
  std::string path = componentsJson.string();
  if (failed(TimingDatabase::readFromJSON(path, timingDB)))
    llvm::report_fatal_error(
        llvm::Twine("failed to read timing models from '") + path + "'");

  for (ast::PrimitiveType::Type typeEnum : ast::PrimitiveType::ALL_PRIMITIVES) {
    ast::PrimitiveType type = typeEnum;
    TypeModel &typeModel = typeModels[static_cast<std::size_t>(typeEnum)];
    unsigned bitwidth = type.getBitwidth();

    for (ast::BinaryExpression::Op op :
         enumRange<ast::BinaryExpression::Op>()) {
      std::optional<std::string> key = getBinaryTimingModelKey(op, type);
      if (!key)
        continue;

      typeModel.binaryLatencies[static_cast<std::size_t>(op)] =
          lookupLatency(timingDB, *key, bitwidth, targetPeriodNs);
    }

    if (type.isInteger())
      typeModel.arrayReadLatency =
          lookupLatency(timingDB, "handshake.load", bitwidth, targetPeriodNs);

    typeModel.selectLatency =
        lookupLatency(timingDB, "handshake.select", bitwidth, targetPeriodNs);

    // Determine which latencies a chain of the modeled nodes adds up to
    // exactly, and how many nodes the shortest such chain consists of. Only
    // nodes that contribute latency are of interest here: a zero-latency node
    // lengthens a chain without ever bringing it closer to its goal.
    llvm::SmallSet<std::size_t, 8> latencies;
    for (const std::optional<std::size_t> &latency : typeModel.binaryLatencies)
      if (latency && *latency > 0)
        latencies.insert(*latency);
    if (typeModel.arrayReadLatency && *typeModel.arrayReadLatency > 0)
      latencies.insert(*typeModel.arrayReadLatency);
    if (typeModel.selectLatency && *typeModel.selectLatency > 0)
      latencies.insert(*typeModel.selectLatency);

    // The empty chain realizes a latency of zero.
    typeModel.minNodeCounts[0] = 0;
    for (std::size_t goal = 1; goal <= MAX_LATENCY; goal++)
      for (std::size_t latency : latencies) {
        if (latency > goal)
          continue;

        std::optional<std::size_t> rest =
            typeModel.minNodeCounts[goal - latency];
        if (!rest)
          continue;

        std::optional<std::size_t> &best = typeModel.minNodeCounts[goal];
        best = std::min(best.value_or(*rest + 1), *rest + 1);
      }
  }
}

std::optional<std::size_t>
SpineLatencyModel::getBinaryLatency(ast::BinaryExpression::Op op,
                                    ast::PrimitiveType type) const {
  return getTypeModel(type).binaryLatencies[static_cast<std::size_t>(op)];
}

std::optional<std::size_t>
SpineLatencyModel::getArrayReadLatency(ast::PrimitiveType type) const {
  return getTypeModel(type).arrayReadLatency;
}

std::optional<std::size_t>
SpineLatencyModel::getSelectLatency(ast::PrimitiveType type) const {
  return getTypeModel(type).selectLatency;
}

bool SpineLatencyModel::isRealizable(ast::PrimitiveType type,
                                     std::size_t latency) const {
  assert(latency <= MAX_LATENCY && "latency out of range of the model");
  return getTypeModel(type).minNodeCounts[latency].has_value();
}

std::size_t SpineLatencyModel::getMinNodeCount(ast::PrimitiveType type,
                                               std::size_t latency) const {
  assert(isRealizable(type, latency) && "latency must be realizable");
  return *getTypeModel(type).minNodeCounts[latency];
}
