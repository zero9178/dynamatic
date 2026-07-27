#include "SpineLatencyModel.h"

#include "dynamatic/Support/TimingModels.h"

#include "llvm/Support/ErrorHandling.h"

using namespace dynamatic;
using namespace dynamatic::gen;

/// Suffix of the timing model keys of floating-point operators, which are
/// characterized once per generator that may implement them.
/// The fuzzer never issues a 'set-fp-units-generator' command, so every
/// generated program is compiled with the frontend's default generator.
constexpr static llvm::StringRef DEFAULT_FPU_GENERATOR = ".flopoco";

/// Timing model key of the multiplexer a loop-carried value passes through at
/// its loop's header.
constexpr static llvm::StringRef LOOP_MUX_KEY = "handshake.mux";

/// Timing model key of the bitwise and an array index is masked with, and the
/// bitwidth it is applied at (the generator casts every index to 'uint32_t'
/// before masking it, see 'BasicCGenerator::generateArrayReadExpression').
constexpr static llvm::StringRef INDEX_MASK_KEY = "handshake.andi";
constexpr static unsigned INDEX_MASK_BITWIDTH = 32;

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
    // Bitwise operators do not exist for floating-point operands and are
    // rejected by 'BinaryExpression::isLegalOperandType' in that case.
    if (!isInteger)
      return std::nullopt;
    switch (op) {
    case ast::BinaryExpression::BitAnd:
      return "handshake.andi";
    case ast::BinaryExpression::BitOr:
      return "handshake.ori";
    default:
      return "handshake.xori";
    }
  case ast::BinaryExpression::ShiftLeft:
  case ast::BinaryExpression::ShiftRight:
    // A shift is combinational, so what it costs a recurrence is entirely
    // decided by its data delay -- and that delay is one of two very different
    // values depending on something this model cannot see. Buffer placement
    // zeroes the delay of a shift by a *constant* amount (see
    // 'BufferPlacementMILP::addUnitTimingConstraints'), which makes an
    // arbitrarily long chain of such shifts free, while a shift by a computed
    // amount is the costliest integer operator there is. Whether the shift
    // amount ends up constant is decided by the expression generated for the
    // operand the recurrence does *not* pass through, and by whatever the
    // frontend's optimizer folds it into, neither of which is known here. Not
    // modeling shifts at all keeps them off recurrences and is the only way to
    // avoid attributing a cost to them that may be wrong by the whole clock
    // period.
    return std::nullopt;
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

/// Returns the timing of the operator whose timing model is stored under 'key'
/// when operating on 'bitwidth' bits at a clock period of 'targetPeriodNs'.
/// Returns none if the operator is not characterized for that bitwidth or
/// period, or if it is combinational but has no characterized data delay: its
/// cost to a recurrence would then be modeled as nothing at all, which an
/// arbitrarily long chain of it would accumulate none of.
static std::optional<SpineNodeTiming>
lookupTiming(const TimingDatabase &timingDB, llvm::StringRef key,
             unsigned bitwidth, double targetPeriodNs) {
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

  SpineNodeTiming timing;
  timing.latency = static_cast<std::size_t>(*latency);
  if (timing.latency > 0)
    // A pipelined operator registers its output, which ends the combinational
    // path through it (see 'SpineNodeTiming::dataDelayNs').
    return timing;

  if (failed(model->getTotalDataDelay(bitwidth, timing.dataDelayNs)))
    return std::nullopt;

  return timing;
}

/// Returns the timing of the operator under 'key' like 'lookupTiming', but
/// reports a fatal error rather than returning none. For the operators the
/// generator inserts on its own there is no alternative to fall back on: they
/// are on a recurrence's path whether or not they are characterized, so failing
/// loudly beats silently modeling them as free.
static SpineNodeTiming lookupRequiredTiming(const TimingDatabase &timingDB,
                                            llvm::StringRef key,
                                            unsigned bitwidth,
                                            double targetPeriodNs) {
  std::optional<SpineNodeTiming> timing =
      lookupTiming(timingDB, key, bitwidth, targetPeriodNs);
  if (!timing)
    llvm::report_fatal_error(llvm::Twine("no usable timing model for '") + key +
                             "' at " + std::to_string(bitwidth) + " bits");

  return *timing;
}

SpineLatencyModel::SpineLatencyModel(
    const std::filesystem::path &componentsJson, double targetPeriodNs)
    : targetPeriodNs(targetPeriodNs) {
  TimingDatabase timingDB;
  std::string path = componentsJson.string();
  if (failed(TimingDatabase::readFromJSON(path, timingDB)))
    llvm::report_fatal_error(
        llvm::Twine("failed to read timing models from '") + path + "'");

  indexMaskTiming = lookupRequiredTiming(timingDB, INDEX_MASK_KEY,
                                         INDEX_MASK_BITWIDTH, targetPeriodNs);

  for (ast::PrimitiveType::Type typeEnum : ast::PrimitiveType::ALL_PRIMITIVES) {
    ast::PrimitiveType type = typeEnum;
    TypeModel &typeModel = typeModels[static_cast<std::size_t>(typeEnum)];
    unsigned bitwidth = type.getBitwidth();

    for (ast::BinaryExpression::Op op :
         enumRange<ast::BinaryExpression::Op>()) {
      std::optional<std::string> key = getBinaryTimingModelKey(op, type);
      if (!key)
        continue;

      typeModel.binaryTimings[static_cast<std::size_t>(op)] =
          lookupTiming(timingDB, *key, bitwidth, targetPeriodNs);
    }

    if (type.isInteger())
      typeModel.arrayReadTiming =
          lookupTiming(timingDB, "handshake.load", bitwidth, targetPeriodNs);

    typeModel.selectTiming =
        lookupTiming(timingDB, "handshake.select", bitwidth, targetPeriodNs);
    typeModel.loopMuxTiming =
        lookupRequiredTiming(timingDB, LOOP_MUX_KEY, bitwidth, targetPeriodNs);
  }
}

std::optional<SpineNodeTiming>
SpineLatencyModel::getBinaryTiming(ast::BinaryExpression::Op op,
                                   ast::PrimitiveType type) const {
  return getTypeModel(type).binaryTimings[static_cast<std::size_t>(op)];
}

std::optional<SpineNodeTiming>
SpineLatencyModel::getArrayReadTiming(ast::PrimitiveType type) const {
  return getTypeModel(type).arrayReadTiming;
}

std::optional<SpineNodeTiming>
SpineLatencyModel::getSelectTiming(ast::PrimitiveType type) const {
  return getTypeModel(type).selectTiming;
}
