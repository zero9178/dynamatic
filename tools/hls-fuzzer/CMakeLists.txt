include(TableGen)

set(LLVM_TARGET_DEFINITIONS Opts.td)
tablegen(LLVM Opts.inc -gen-opt-parser-defs)
add_public_tablegen_target(DynamaticHLSFuzzerOptsTableGen)

set(LLVM_LINK_COMPONENTS
        Support Option
)

add_llvm_library(DynamaticHLSFuzzer
        AST.cpp
        BasicCGenerator.cpp
        Randomly.cpp
        Reproducer.cpp
        TypeSystem.cpp
        PARTIAL_SOURCES_INTENDED
)
llvm_update_compile_flags(DynamaticHLSFuzzer)
target_link_libraries(DynamaticHLSFuzzer PUBLIC MLIRSupport)
target_include_directories(DynamaticHLSFuzzer INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/..>)

add_llvm_executable(hls-fuzzer
        hls-fuzzer.cpp
        AbstractTarget.cpp
        AbstractWorker.cpp
        LimitTypeSystem.cpp
        Options.cpp
        OptionsParser.cpp
        TargetRegistry.cpp
        statistics/ASTStatistic.cpp
        statistics/CFGComplexityStatistic.cpp
        statistics/ExactIIStatistic.cpp
        statistics/IIReport.cpp
        statistics/IIStatistic.cpp
        statistics/SharingStatistic.cpp
        statistics/StallStatistic.cpp
        targets/BitwidthOptimizationsTarget.cpp
        targets/BitwidthTypeSystem.cpp
        targets/DisableTrivialOptTypeSystem.cpp
        targets/DynamaticTypeSystem.cpp
        targets/ExactIITypeSystem.cpp
        targets/LatencyPlan.cpp
        targets/LSQNoDepTypeSystem.cpp
        targets/LSQOptimizationsTarget.cpp
        targets/ResourceSharingTarget.cpp
        targets/RandomCTarget.cpp
        targets/SharingAffinityTypeSystem.cpp
        targets/SpineLatencyModel.cpp
        targets/TerminationTypeSystem.cpp
        targets/TargetUtils.cpp
)
llvm_update_compile_flags(hls-fuzzer)
# 'DynamaticSupport' is linked for 'TimingDatabase', which 'SpineLatencyModel'
# uses to read the very timing models buffer placement is driven by.
target_link_libraries(hls-fuzzer PRIVATE MLIRSupport MLIRParser DynamaticHandshake DynamaticSupport DynamaticHLSFuzzer LLVMCore LLVMAnalysis LLVMIRReader)
target_include_directories(hls-fuzzer PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
# Also keep dynamatic up-to-date such that we are always testing the up-to-date verison.
add_dependencies(hls-fuzzer DynamaticHLSFuzzerOptsTableGen dynamatic)

add_subdirectory(oracles)
