#ifndef DYNAMATIC_HLS_FUZZER_TARGETS_TARGETUTILS
#define DYNAMATIC_HLS_FUZZER_TARGETS_TARGETUTILS

#include "hls-fuzzer/AbstractWorker.h"

#include "llvm/ADT/Twine.h"

namespace dynamatic {

/// Clock period, in nanoseconds, requested for every dynamatic invocation. The
/// frontend's 4ns default leaves the FPGA'20 buffer placement MILP infeasible
/// for a fair share of generated programs, which fails the flow with 'Failed to
/// place smart buffers' before it ever reaches simulation. Relaxing the period
/// keeps those programs in the corpus instead of losing them to an
/// unsatisfiable timing constraint.
constexpr unsigned TARGET_CLOCK_PERIOD_NS = 8;

/// Returns the root of the dynamatic source tree the dynamatic executable at
/// 'dynamaticPath' was built from, i.e. the directory containing the 'data',
/// 'include' and 'tools' directories.
std::filesystem::path getDynamaticSourceRoot(llvm::StringRef dynamaticPath);

/// Options to use when running dynamatic.
struct DynamaticOptions {
  enum BufferAlgorithm {
    OnMerges,
    FPGA20,
    FPL22,
  };

  std::optional<size_t> timeout = std::nullopt;
  bool instrumentII = false;
  bool instrumentStalls = false;
  bool sharing = false;
  BufferAlgorithm bufferAlgorithm = OnMerges;

  DynamaticOptions &enableII(bool enable = true) {
    this->instrumentII = enable;
    return *this;
  }

  DynamaticOptions &enableStalls(bool enable = true) {
    this->instrumentStalls = enable;
    return *this;
  }

  DynamaticOptions &enableSharing(bool enable = true) {
    this->sharing = enable;
    return *this;
  }

  DynamaticOptions &withTimeout(std::size_t cycles) {
    timeout = cycles;
    return *this;
  }

  DynamaticOptions &withBufferAlgorithm(BufferAlgorithm algorithm) {
    bufferAlgorithm = algorithm;
    return *this;
  }
};

AbstractWorker::VerificationResult writeAndPerformShellScriptForTesting(
    const std::filesystem::path &sourceFile,
    llvm::function_ref<void(llvm::raw_ostream &)> generateShell);

/// Performs differential testing of a C file called 'sourceFile'.
/// The C file needs to adhere to the usual integration test workflow used by
/// dynamatic, i.e., use 'CALL_KERNEL' and pass variables as arguments that are
/// identical to the corresponding parameter names.
/// 'dynamaticPath' should refer to where the dynamatic executable.
/// 'options' contains optional options used when dynamatic is run.
///
/// The directory of 'sourceFile' is assumed to be scratch space used for build
/// artifacts.
AbstractWorker::VerificationResult performDifferentialTesting(
    const std::filesystem::path &sourceFile, llvm::StringRef dynamaticPath,
    const DynamaticOptions &options = DynamaticOptions{});

/// Performs non-functional testing on the compilation of a C file called
/// 'sourceFile'.
/// The source file is compiled to MLIR and the compilation output checked
/// using 'oracleExecutable'.
/// 'oracleExecutable' should return exit code 0 if the output is as expected,
/// any other value otherwise.
/// 'arguments' can be used to supply extra arguments to the 'oracleExecutable'.
/// The invocation of 'oracleExecutable' is in the same working directory as the
/// dynamatic invocation.
///
/// 'dynamaticPath' should refer to where the dynamatic executable.
/// The directory of 'sourceFile' is assumed to be scratch space used for build
/// artifacts.
AbstractWorker::VerificationResult
performNonFunctionalTesting(const std::filesystem::path &sourceFile,
                            llvm::StringRef dynamaticPath,
                            llvm::StringRef oracleExecutable,
                            llvm::ArrayRef<llvm::StringRef> arguments);

/// Outputs a bash commandline to 'os' that invokes dynamatic and executes the
/// given 'script'.
/// 'sourceFile' is the source file to be compiled while 'dynamaticPath' refers
/// to the path to the dynamatic executable.
/// 'script' can assume that the source file and dynamatic home are already
/// set.
void outputDynamaticInvocation(llvm::raw_ostream &os,
                               const std::filesystem::path &sourceFile,
                               llvm::StringRef dynamaticPath,
                               llvm::StringRef script);

/// Executes a given 'bashCommand' in 'workingDirectory' by creating and
/// executing a script in 'workingDirectory'.
/// Normalizes the return code of the bash command to map failures to
/// 'VerificationResult::Bug'.
AbstractWorker::VerificationResult
executeInWorkingDirectory(const std::filesystem::path &workingDirectory,
                          const llvm::Twine &bashCommand);

} // namespace dynamatic

#endif
