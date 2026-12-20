cmake_minimum_required(VERSION 3.24)

project(age-engine
    VERSION 0.1.0
    DESCRIPTION "AGE engine x86 to true C++ semantics (ABI-only baseline)"
    LANGUAGES CXX)

# C++20, no compiler-specific extensions.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Build-time decoder dependency only. Zydis is linked PRIVATE to the analysis
# library; public headers and the product entry never expose Zydis types.
find_package(Zydis CONFIG REQUIRED)

# Real AGE asset for the asset-gated ABI-only prototype. Default is the
# read-only in-repo corpus asset; override with -DAGE_ENGINE_REAL_AGE_PATH.
set(AGE_ENGINE_REAL_AGE_PATH
    "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE"
    CACHE FILEPATH "Read-only real AGE.EXE asset for the ABI-only prototype")
if(EXISTS "${AGE_ENGINE_REAL_AGE_PATH}")
    set(AGE_ENGINE_REAL_AGE_PRESENT TRUE)
else()
    set(AGE_ENGINE_REAL_AGE_PRESENT FALSE)
    message(STATUS "age-engine: real AGE asset not found at ${AGE_ENGINE_REAL_AGE_PATH}; "
                   "the ABI-only prototype executable is built but its asset-gated CTest is not registered")
endif()

# FP contract: no fast-math, no FMA contraction.
if(MSVC)
    add_compile_options(/fp:precise)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-ffp-contract=off -fno-fast-math)
endif()

# Handwritten shared contracts. Header-only INTERFACE target.
add_library(age_engine_contracts INTERFACE)
target_include_directories(age_engine_contracts INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

# Minimal shared core: version and read-only PE32 metadata parsing. No arena,
# thread, EH, shim, CRT or guest-execution runtime is retained.
add_library(age_engine_core STATIC
    src/core/version.cpp
    src/loader/pe_image.cpp
    src/loader/sha256.cpp
)
target_include_directories(age_engine_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_core PUBLIC age_engine_contracts)
target_compile_definitions(age_engine_core PRIVATE
    AGE_ENGINE_VERSION="${PROJECT_VERSION}"
)

# Retained build-time analysis/ABI library:
#   - decoder + normalized instruction IR (Zydis-backed decode.cpp only)
#   - function discovery/extent, unified analyzer and AbiFacts projection
#   - canonical ABI model, FunctionTable data table and generic ABI inference
# No code generator, Action IR, call-plan resolver, output model, EH planner
# or host lowering is retained.
add_library(age_engine_analysis STATIC
    src/abi/abi_inference.cpp
    src/abi/function_table.cpp
    src/analysis/function_discovery.cpp
    src/analysis/thunk_classification.cpp
    src/codegen/analysis_projection.cpp
    src/codegen/cfg.cpp
    src/codegen/decode.cpp
    src/codegen/function_extent.cpp
    src/codegen/ir.cpp
    src/codegen/result.cpp
    src/codegen/validator.cpp
)
target_include_directories(age_engine_analysis PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_analysis
    PUBLIC age_engine_contracts
    PRIVATE Zydis::Zydis
            age_engine_core
)

# Minimal product entry: --version / --help only.
add_executable(age-engine
    src/entry/main.cpp
)
target_link_libraries(age-engine PRIVATE age_engine_core)
set_target_properties(age-engine PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# ABI-only prototype: function discovery -> decode/instruction facts -> ABI
# detection -> typed signature/ABI facts report. It emits metadata only and
# contains no internal code generation.
add_executable(age_engine_abi_prototype
    tests/abi_only_prototype.cpp
)
target_link_libraries(age_engine_abi_prototype PRIVATE
    age_engine_analysis
    age_engine_core
)
set_target_properties(age_engine_abi_prototype PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Compile-time contract probe (header-only shared contracts).
add_executable(age_engine_contracts_probe
    tests/contracts_compile.cpp
    tests/contracts_types_include.cpp
    tests/contracts_mode_include.cpp
    tests/contracts_diagnostic_include.cpp
    tests/contracts_module_include.cpp
)
target_link_libraries(age_engine_contracts_probe PRIVATE age_engine_contracts)
set_target_properties(age_engine_contracts_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

enable_testing()
add_test(NAME age-engine-cli-version COMMAND $<TARGET_FILE:age-engine> --version)
add_test(NAME age-engine-contracts COMMAND $<TARGET_FILE:age_engine_contracts_probe>)

# ABI-only prototype over the real AGE asset (asset-gated; needs the read-only
# corpus PE). The seed is WinMain@16 (0x004BA890), depth-1 direct callees.
if(AGE_ENGINE_REAL_AGE_PRESENT)
    add_test(NAME age-engine-abi-prototype
             COMMAND $<TARGET_FILE:age_engine_abi_prototype>
                     "${AGE_ENGINE_REAL_AGE_PATH}"
                     "0x004BA890")
endif()
