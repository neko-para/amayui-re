cmake_minimum_required(VERSION 3.24)

project(age-engine
    VERSION 0.1.0
    DESCRIPTION "AGE engine lift: host-compiled low-level C++ lift engine"
    LANGUAGES CXX)

# C++20, no compiler-specific extensions (design 12 §3.4.2 / B7).
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Build-time decoder dependency (design 03 §1.4, §8.4 S0; design 12 §3.7).
# Zydis is resolved by vcpkg (manifest: vcpkg.json, toolchain: CMakePresets)
# and is linked PRIVATE to the build-time/generation library only. Product
# targets and public headers must not depend on it.
find_package(Zydis CONFIG REQUIRED)

# Module 05 ThreadManager uses std::thread (macOS arm64 only at runtime; other
# platforms compile it to the explicit Unsupported path). Link the host thread
# library explicitly for the C++ thread runtime.
find_package(Threads REQUIRED)

# Real AGE asset for the asset-gated real-AGE probes/tests. Default is the
# in-repo corpus asset; override with -DAGE_ENGINE_REAL_AGE_PATH=<path>. The
# file is read-only input. Asset-gated targets/CTests are only defined when the
# asset exists; a missing asset is reported at configure time and registers no
# test (no silent skip or synthetic fallback).
set(AGE_ENGINE_REAL_AGE_PATH
    "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE"
    CACHE FILEPATH "Read-only real AGE.EXE asset for asset-gated real-AGE probes/tests")
if(EXISTS "${AGE_ENGINE_REAL_AGE_PATH}")
    set(AGE_ENGINE_REAL_AGE_PRESENT TRUE)
else()
    set(AGE_ENGINE_REAL_AGE_PRESENT FALSE)
    message(STATUS "age-engine: real AGE asset not found at ${AGE_ENGINE_REAL_AGE_PATH}; "
                   "skipping asset-gated real-AGE probe/target/CTest targets")
endif()

# Read-only real AGE .lst view for the S6 probe. It is a gitignored local
# corpus extract (not a product input); the S6 CTest is registered only when
# both the PE asset and this view exist.
set(AGE_ENGINE_REAL_AGE_LST_PATH
    "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst"
    CACHE FILEPATH "Read-only real AGE .lst view for the S6 probe")
if(EXISTS "${AGE_ENGINE_REAL_AGE_LST_PATH}")
    set(AGE_ENGINE_REAL_AGE_LST_PRESENT TRUE)
else()
    set(AGE_ENGINE_REAL_AGE_LST_PRESENT FALSE)
    message(STATUS "age-engine: real AGE .lst view not found at "
                   "${AGE_ENGINE_REAL_AGE_LST_PATH}; skipping the S6 "
                   "real-AGE .lst/closure CTest")
endif()

# FP contract (design 12 §3.4.2 / B7): no fast-math, no FMA contraction.
# clang-cl reports CMAKE_CXX_COMPILER_ID=Clang and MSVC=true, so it gets both
# forms below; both mean the same thing (contract off, precise model).
if(MSVC)
    add_compile_options(/fp:precise)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-ffp-contract=off -fno-fast-math)
endif()

# Handwritten shared contracts (plan §1.3; design 02 §4.1, 01 §3.1, 12 §4.1).
# Header-only INTERFACE target: exposes include/ to its consumers.
add_library(age_engine_contracts INTERFACE)
target_include_directories(age_engine_contracts INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

# Module 05 host stack switch: the platform assembly stub is compiled only for
# its target (macOS arm64 AAPCS64, or win64 GNU/AT&T .S via clang-cl). Other
# platforms compile the C++ entry point, which returns an explicit Unsupported
# status (no C++ fake stack switch). The probe gets a test-only assembly helper
# only on the same targets.
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    enable_language(ASM)
    set(AGE_ENGINE_HOST_STACK_SWITCH_ASM src/threads/host_stack_switch_arm64.S)
    set(AGE_ENGINE_HOST_STACK_SWITCH_TEST_ASM tests/host_stack_switch_probe_arm64.S)
elseif(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|amd64|x86_64")
    enable_language(ASM)
    set(AGE_ENGINE_HOST_STACK_SWITCH_ASM src/threads/host_stack_switch_win64.S)
    set(AGE_ENGINE_HOST_STACK_SWITCH_TEST_ASM tests/host_stack_switch_probe_win64.S)
else()
    set(AGE_ENGINE_HOST_STACK_SWITCH_ASM)
    set(AGE_ENGINE_HOST_STACK_SWITCH_TEST_ASM)
endif()

# Internal shared core library. Source lists are explicit (no file(GLOB ...)).
add_library(age_engine_core STATIC
    src/core/version.cpp
    src/loader/pe_image.cpp
    src/loader/module_roots.cpp
    src/loader/image_map.cpp
    src/loader/product_load.cpp
    src/loader/sha256.cpp
    src/loader/entry_invoker.cpp
    src/memory/arena.cpp
    src/memory/va_manager.cpp
    src/threads/stack_desc.cpp
    src/threads/guest_thread_ctx.cpp
    src/threads/host_stack_switch.cpp
    src/threads/run_guest_stack.cpp
    src/threads/thread_manager.cpp
    src/threads/thread_wait.cpp
    ${AGE_ENGINE_HOST_STACK_SWITCH_ASM}
    src/win32-shim/guest_mem.cpp
    src/win32-shim/time_service.cpp
    src/win32-shim/shim_runtime.cpp
    src/win32-shim/kernel32_startup_catalog.cpp
    src/win32-shim/kernel32_startup.cpp
)
target_include_directories(age_engine_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_core
    PUBLIC age_engine_contracts
    PRIVATE Threads::Threads
)
target_compile_definitions(age_engine_core PRIVATE
    AGE_ENGINE_VERSION="${PROJECT_VERSION}"
)

# Build-time/generation static library (plan §1.3 B0). M1b-2 moved the single
# action pipeline (P1/P4/P3/P5/A1/P6/P7, Action IR, helper catalog, terminal
# set and the neutral flags plan) into this library. The runtime product target
# `age-engine` still links only age_engine_core; build-time tools/probes link
# this library, and the test-only observer lives in age_engine_pass. The 01
# L0a/L0b/L1 loader primitives and the product image-load path live in
# age_engine_core; this library consumes them through its PRIVATE link to
# age_engine_core. Explicit source list, no file(GLOB ...).
add_library(age_engine_gen STATIC
    src/abi/function_table.cpp
    src/abi/entry_ownership.cpp
    src/abi/entry_ownership_table.cpp
    src/abi/abi_inference.cpp
    src/abi/abi_lowering.cpp
    src/analysis/function_discovery.cpp
    src/eh/eh_recognition.cpp
    src/eh/eh_metadata.cpp
    src/eh/eh_seh4_scopes.cpp
    src/eh/eh_windows.cpp
    src/eh/eh_plans.cpp
    src/eh/eh_plan_code.cpp
    src/eh/eh_emit_plan.cpp
    src/codegen/ir.cpp
    src/codegen/decode.cpp
    src/codegen/result.cpp
    src/codegen/operand_shape.cpp
    src/codegen/out_writer.cpp
    src/codegen/out_builder.cpp
    src/codegen/call_plan_resolver.cpp
    src/codegen/function_identity.cpp
    src/codegen/function_codegen.cpp
    # M1b-1c: shared entry checks (old generate_function + test-only candidate).
    src/codegen/generation_entry.cpp
    src/codegen/function_validation.cpp
    src/codegen/cfg.cpp
    src/codegen/validator.cpp
    src/codegen/analysis_projection.cpp
    src/codegen/frame_access_bridge.cpp
    src/codegen/generation_validation.cpp
    src/codegen/function_extent.cpp
    src/threads/frame_plan.cpp
    # M1b-2: the single action pipeline now lives in the generation library
    # (gen never depends on age_engine_pass). CfgFlagsPlan/analyze_cfg_flags
    # moved verbatim to neutral flags_plan.{h,cpp}; the old CfgEmitter and its
    # header are deleted.
    src/codegen/flags_plan.cpp
    src/codegen/action_ir.cpp
    src/codegen/action_extract.cpp
    src/codegen/action_analysis.cpp
    src/codegen/action_lowering_flags.cpp
    src/codegen/action_lowering_inputs.cpp
    src/codegen/action_call_resolution.cpp
    src/codegen/action_plan_binding.cpp
    src/codegen/action_effect_validation.cpp
    src/codegen/action_helper_selection.cpp
    src/codegen/action_lowering.cpp
    src/codegen/action_lowering_binding.cpp
    src/codegen/action_cpp_lowering.cpp
    src/codegen/analysis_store.cpp
    src/codegen/module_data_ir.cpp
    src/codegen/barrier_ledger.cpp
    src/codegen/helper_catalog.cpp
    src/codegen/pass_pipeline.cpp
    # M4 test-only P2 IdiomRewrites pass + neutral B3 test profile header.
    src/codegen/action_idiom.cpp
)
target_include_directories(age_engine_gen PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_gen
    PUBLIC age_engine_contracts
    PRIVATE Zydis::Zydis
            age_engine_core
)

# Module 12 build-time glue: 02-product-binding orchestrates 01 roots, 03
# recovered extents, 02 ownership + the 02-0c manifest consumer, 03 EH-frame
# facts and the 02 generic ABI inference into a fresh FunctionTable. Explicit
# source list. Build-time only: product targets must not link this library,
# and age_engine_core / age_engine_gen must not depend on it.
add_library(age_engine_build STATIC
    src/build/product_function_binding.cpp
)
target_include_directories(age_engine_build PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_build
    PUBLIC age_engine_gen
           age_engine_core
)

# Module 03 M1b-2 test-only observer/glue (internal). All product action
# pipeline units moved into age_engine_gen; this library now contains only the
# test/coverage-only observer assembly (m1a_observer.cpp). Product targets
# (age-engine) and age_engine_build must not link this library, and
# age_engine_gen must not depend on it.
add_library(age_engine_pass STATIC
    src/codegen/m1a_observer.cpp
    src/codegen/generation_observer.cpp
    src/codegen/barrier_sidecar.cpp
    # M4 test-only B3 profile implementation (neutral interface is in gen).
    src/codegen/b3_test_profile_impl.cpp
)
target_include_directories(age_engine_pass PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_pass
    PUBLIC age_engine_gen
           age_engine_contracts
)

# Product entry. The CLI only exposes --version / --help; no guest logic.
add_executable(age-engine
    src/entry/main.cpp
)
target_link_libraries(age-engine PRIVATE age_engine_core)
set_target_properties(age-engine PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Compile-time contract probe. Each contracts header also has its own
# standalone translation unit so a missing include inside a header fails the
# build. Explicit source list, no file(GLOB ...).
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

# Module 04 S1 arena probe (design 04 §3.1-§3.3, §8.3 S1). Explicit source
# list, no file(GLOB ...). It asserts design invariants and prints readings.
add_executable(age_engine_arena_e1_probe
    tests/arena_e1_probe.cpp
)
target_link_libraries(age_engine_arena_e1_probe PRIVATE age_engine_core)
set_target_properties(age_engine_arena_e1_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 S1 minimal stack slice probe: 04 reserveStack/StackRegion + 05
# StackDesc/guest-TEB field mapping. Assert design invariants only; no host
# switch/thread/TLS (not implemented), no game/save/corpus data.
add_executable(age_engine_stack_region_probe
    tests/stack_region_probe.cpp
)
target_link_libraries(age_engine_stack_region_probe PRIVATE age_engine_core)
set_target_properties(age_engine_stack_region_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 data slice probe: GuestThreadCtx + guest TEB data object + TLS
# array mirror. Uses 04 reserveStack/reserveRegion/commit through
# age_engine_core; asserts the design 05 §3.9.2/§4.1.2 data invariants only.
# No host stack switch/thread/TLS API/PTD/PEB creation (not implemented).
add_executable(age_engine_guest_thread_ctx_probe
    tests/guest_thread_ctx_probe.cpp
)
target_link_libraries(age_engine_guest_thread_ctx_probe PRIVATE age_engine_core)
set_target_properties(age_engine_guest_thread_ctx_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 third data slice probe: per-thread TLS/FLS truth arrays and the
# TEB+0x2C TLS mirror synchronization. Uses the same 04 reserveStack/
# reserveRegion/commit path through age_engine_core; asserts the design 05
# §3.9.1/§3.9.2/§4.1.2 invariants only. No TLS/FLS shim APIs, index/callback
# tables, FLS callbacks, PTD, threads, host switch, or PEB creation.
add_executable(age_engine_tls_fls_data_probe
    tests/tls_fls_data_probe.cpp
)
target_link_libraries(age_engine_tls_fls_data_probe PRIVATE age_engine_core)
set_target_properties(age_engine_tls_fls_data_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 host stack switch probe (design 05 §3.3; macOS arm64 assembly
# stub). Switches OS stack -> StackDesc.host_top -> host C++ callback -> OS
# stack. Not a guest entry, OS thread, TLS/FLS/PTD, win64 host TEB or
# exception/guard implementation. Explicit source list, no file(GLOB ...).
add_executable(age_engine_host_stack_switch_probe
    tests/host_stack_switch_probe.cpp
    ${AGE_ENGINE_HOST_STACK_SWITCH_TEST_ASM}
)
target_link_libraries(age_engine_host_stack_switch_probe PRIVATE age_engine_core)
set_target_properties(age_engine_host_stack_switch_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 minimal ThreadManager probe (design 05 §3.7/§4.2.1, A16; macOS
# arm64). Real OS threads run a host callback on their own arena stack through
# HostStackSwitch, with independent GuestThreadCtx/TEB/TLS/FLS and join/cleanup
# lifecycle. Not a guest ABI call, Win32 CreateThread/handle/wait, ThreadWait,
# FLS callback/PTD, TLS/FLS shim, host TEB, exception/guard or Windows
# implementation. Explicit source list, no file(GLOB ...).
add_executable(age_engine_thread_manager_probe
    tests/thread_manager_probe.cpp
)
target_link_libraries(age_engine_thread_manager_probe PRIVATE age_engine_core)
set_target_properties(age_engine_thread_manager_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 ThreadWait probe (design 05 §3.7.4/§4.1.3, A16): host-side
# blocking/wake/timeout hook on ThreadControl.wait_state, with real OS waiter/
# waker threads and lifecycle checks (wait vs join/rollback/release). Not a
# MessagePort/message queue, Win32 wait/handle API, guest entry/FLS/PTD/host
# TEB/exception/guard or 10 implementation. Explicit source list, no file(GLOB).
add_executable(age_engine_thread_wait_probe
    tests/thread_wait_probe.cpp
)
target_link_libraries(age_engine_thread_wait_probe PRIVATE age_engine_core)
set_target_properties(age_engine_thread_wait_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 main-thread data/binding probe (design 05 §3.7/§4.2.1): creates
# and binds the main GuestThreadCtx (is_main, tid/pid, StackDesc, TEB/TLS/FLS)
# on the current host thread and releases it. Data/binding only: no OS thread,
# no host stack switch, no guest entry, no Win32 API/shim, FLS callback, PTD,
# host TEB, exception/guard or Windows implementation. Explicit source list.
add_executable(age_engine_main_thread_probe
    tests/main_thread_probe.cpp
)
target_link_libraries(age_engine_main_thread_probe PRIVATE age_engine_core)
set_target_properties(age_engine_main_thread_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 04 S2 VA manager probe (design 04 §3.7, §8.3 S2). Explicit source
# list, no file(GLOB ...). It asserts core VA semantics and query/arena
# consistency and prints readings.
add_executable(age_engine_va_manager_probe
    tests/va_manager_probe.cpp
)
target_link_libraries(age_engine_va_manager_probe PRIVATE age_engine_core)
set_target_properties(age_engine_va_manager_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 04 S5 minimal guest memory helper probe (design 04 §3.4/§4.6;
# plan §2.3). Tests the unchecked base-first
# age::engine::mem::rd8(base, ea)/rd32(base, ea) helpers (base passed by the
# caller; no global base) against a real 04 Arena. Links age_engine_core
# (Arena); no generator/Zydis linkage. Explicit source list, no file(GLOB ...).
add_executable(age_engine_mem_helper_probe
    tests/mem_helper_probe.cpp
)
target_link_libraries(age_engine_mem_helper_probe PRIVATE age_engine_core)
set_target_properties(age_engine_mem_helper_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 01 L0a PE read/metadata probe (design 01 §2.1-§2.4, §8.4 L0).
# Builds its own minimal PE32 fixtures; the optional `--pe <path>` mode is a
# manual read-out, not a CTest input. Explicit source list, no file(GLOB ...).
add_executable(age_engine_pe_probe
    tests/pe_l0a_probe.cpp
)
target_link_libraries(age_engine_pe_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_pe_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 01 L0b PE entry/export roots probe (design 01 §2.4, §3.1, §8.4 L0).
# Builds its own minimal PE32 fixtures; the optional `--pe <path>` mode is a
# manual read-out, not a CTest input. Explicit source list, no file(GLOB ...).
add_executable(age_engine_loader_roots_probe
    tests/module_roots_probe.cpp
)
target_link_libraries(age_engine_loader_roots_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_loader_roots_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 01 L1 fixed-base image mapping probe (design 01 §2.2/§3.2/§8.4 L1;
# design 04 §3.1-§3.3 S1). Builds its own minimal PE32 fixture; asserts the
# Arena region/page state and byte-for-byte headers/sections/BSS, untouched
# import-slot value, and fixed-base overlap failure without an alternate base.
# Explicit source list, no file(GLOB ...).
add_executable(age_engine_image_map_probe
    tests/image_map_probe.cpp
)
target_link_libraries(age_engine_image_map_probe PRIVATE age_engine_gen age_engine_core)
set_target_properties(age_engine_image_map_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 01 L1 real-AGE image mapping probe. Asset-gated: only defined when
# AGE_ENGINE_REAL_AGE_PATH exists at configure time (missing asset => no
# target/CTest, never a silent skip). It maps the real AGE.EXE at 0x400000 into
# the 04 Arena and verifies headers/sections/BSS/import slots byte-for-byte;
# it does not emit functions or claim any lift.
if(AGE_ENGINE_REAL_AGE_PRESENT)
    add_executable(age_engine_image_map_real_probe
        tests/image_map_real_probe.cpp
    )
    target_link_libraries(age_engine_image_map_real_probe
        PRIVATE age_engine_gen age_engine_core
    )
    set_target_properties(age_engine_image_map_real_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Module 01 product image-load probe (read/parse -> fixed-base map ->
    # Entry/Export roots through the product core library only). Asset-gated
    # like the other real-AGE probes; no guest entry/WinMain execution, no 02
    # registration, no 03 codegen, no IAT/AGERC.
    add_executable(age_engine_product_load_probe
        tests/product_load_probe.cpp
    )
    target_link_libraries(age_engine_product_load_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_product_load_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()

# Module 02 slice 02-0 canonical ABI data model / minimal function table
# probe (design 02 §4.1; plan §1.3, §2.2, §3 B1). Synthetic explicit
# ModuleFnDesc/GuestAbi/CodeRange inputs only; no game, saves, or inference.
add_executable(age_engine_abi_table_probe
    tests/abi_table_probe.cpp
)
target_link_libraries(age_engine_abi_table_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_abi_table_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 02 generic ABI inference probe (design 02 §2.4.2/§2.4.3/§4.1).
# Exercises the shared 03 analyze_function + abi_facts_from_analysis projection
# (or hand-built canonical AbiFacts) through abi_evidence_from_facts and the
# generic infer_generic_abi_from_facts / infer_guest_abi shared policy, plus a
# FunctionTable insert read-back. No game/saves/corpus inputs.
add_executable(age_engine_abi_inference_probe
    tests/abi_inference_probe.cpp
)
target_link_libraries(age_engine_abi_inference_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_abi_inference_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 02 slice 02-0b probe: P6 root registration + product table data plane
# (unresolved ABI/extent state, attach, lookup classification, completeness
# gate). Synthetic fixture always runs; the optional argv[1] real-AGE root
# registration is added by the asset-gated CTest below. Explicit source list,
# no file(GLOB ...).
add_executable(age_engine_02_root_registration_probe
    tests/abi_root_registration_probe.cpp
)
target_link_libraries(age_engine_02_root_registration_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_02_root_registration_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 02 slice 02-M1a probe: generic stack-argument geometry from design
# 02 §2.4.3 (real EBP displacements relative to [ebp+8] preserve read-slot
# holes; stack_arg_bytes = max_read_end - arg0_offset; ret_imm cross-check).
# Synthetic AbiFacts/AbiEvidence only; no game/saves/corpus input. Explicit
# source list, no file(GLOB ...).
add_executable(age_engine_02_stack_arg_holes_probe
    tests/abi_stack_arg_holes_probe.cpp
)
target_link_libraries(age_engine_02_stack_arg_holes_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_02_stack_arg_holes_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 02 discovery slice S2 probe: direct call/jmp target root candidates
# (design 02 §2.2.1 S2; §2.3). Build-time probe-only scan over decoded direct
# instructions landing in executable sections; it records per-EA evidence and
# rejected-target reasons. No ABI/registration/FunctionTable/invoker/S3-S8.
# Synthetic PE fixture always runs; an optional asset path adds the real-AGE
# reading and known-root comparison (verification only).
add_executable(age_engine_02_direct_call_roots_probe
    tests/direct_call_roots_probe.cpp
)
target_link_libraries(age_engine_02_direct_call_roots_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_02_direct_call_roots_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 02 discovery slice S3 probe: address-taken code pointer candidates
# (design 02 §2.2.1 S3, §2.2.3). Build-time probe-only scan over decoded code
# immediates/absolute lea values and aligned data words; synthetic fixture
# always runs, the asset-gated CTest adds the real-AGE reading, S2+S3 dedup and
# closure comparison. No ABI/registration/FunctionTable/invoker/S1/S4-S8.
add_executable(age_engine_02_address_taken_roots_probe
    tests/address_taken_roots_probe.cpp
)
target_link_libraries(age_engine_02_address_taken_roots_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_02_address_taken_roots_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 02 discovery slice S6 probe: .lst function candidates / boundary hints
# (design 02 §2.2.1 S6, §2.3, §2.5). Probe-only; `.lst` markers are candidate
# hints re-validated against PE bytes. Synthetic PE/.lst fixture always runs;
# the asset-gated CTest adds the real-AGE .lst + S2/S3/AOT-closure comparison.
# No ABI/registration/FunctionTable/invoker/S1/S4/S5/S7/S8.
add_executable(age_engine_02_lst_candidates_probe
    tests/lst_candidates_probe.cpp
)
target_link_libraries(age_engine_02_lst_candidates_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_02_lst_candidates_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 02 slice 02-entry-ownership (first slice): entry-ownership manifest
# (roots + S2 targets + caller-supplied 03 FunctionExtent inputs -> entries,
# ownership edges, unproven records). Manifest only: no FunctionTable insertion,
# no ABI, no extent recovery, no 06 EH ownership, no .lst ranges. Synthetic
# fixture always runs; the asset-gated CTest adds the real-AGE relationship
# readout (test-provided extent fixtures, not 03 recovery results).
add_executable(age_engine_02_entry_ownership_probe
    tests/entry_ownership_probe.cpp
)
target_link_libraries(age_engine_02_entry_ownership_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_02_entry_ownership_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 02 slice 02-0c probe: non-root FunctionTable registration / generic
# deferred-entry attach + the EntryOwnershipManifest -> FunctionTable consumer
# (preflight -> commit, root_not_declared, failure atomicity). Synthetic fixture
# always runs; the asset-gated CTest adds the real-AGE relationship readout
# using test-provided extent fixtures only. Explicit source list, no
# file(GLOB ...).
add_executable(age_engine_02_entry_ownership_table_probe
    tests/entry_ownership_table_probe.cpp
)
target_link_libraries(age_engine_02_entry_ownership_table_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_02_entry_ownership_table_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 12 build-time glue probe: 02-product-binding. Synthetic PE fixture
# always runs (roots + caller-confirmed extra + S2 direct-call closure + 03
# recovered extents + 02 ownership consumer + 03 EH-frame facts + 02 generic
# ABI + FunctionTable); the asset-gated CTest adds the real load_module /
# WinMain callable relationship branch. The probe links age_engine_build; the
# product target does not.
add_executable(age_engine_02_product_binding_probe
    tests/product_function_binding_probe.cpp
)
target_link_libraries(age_engine_02_product_binding_probe PRIVATE age_engine_build)
set_target_properties(age_engine_02_product_binding_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 06 C++ EH + SEH4 recognition first slice (design 06 §8.4 E1/S0-1
# precursor). Probe-only mechanical pattern recognition over the 01 parsed PE
# and 03 decode: handler-stub shape (FuncInfo magic evidence), C++ EH
# standard/prolog3 prologue shapes, SEH4 prolog4/inline shapes, fs:[0]
# inventory and restore-helper calls. No 02 EH windows/ownership, FuncInfo/
# TryBlockMap parser, FunctionPlan/FunctionEntry/ABI/FunctionTable, lowering,
# runtime or product. Synthetic fixture always runs; the asset-gated CTest adds
# the real-AGE reading.
add_executable(age_engine_06_eh_recognition_probe
    tests/eh_recognition_probe.cpp
)
target_link_libraries(age_engine_06_eh_recognition_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_06_eh_recognition_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 06 C++ EH + SEH4 metadata parsing first slice (design 06 §8.4 E1/S0-1
# precursor). Probe-only parse of FuncInfo/TryBlockMap/HandlerType/UnwindMap
# for the accepted handler stubs from the recognition slice, plus separate
# SEH4 frame counts and candidate owner links. No 02 ownership proof,
# EhFunctionPlan/FunctionEntry/ABI/FunctionTable, Stage 0, lowering, runtime,
# SEH4 scope parsing/T/E6 or product. Synthetic fixture always runs; the
# asset-gated CTest adds the real-AGE reading.
add_executable(age_engine_06_eh_metadata_probe
    tests/eh_metadata_probe.cpp
)
target_link_libraries(age_engine_06_eh_metadata_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_06_eh_metadata_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 06 C++ EH + SEH4 SEH4 scope-table metadata first slice (design 06
# §8.4 E1/S0-1 precursor). Probe-only parse of the scope table header and
# {EnclosingLevel, FilterFunc, HandlerFunc} records for accepted SEH4 frames;
# frames stay separate from C++ EH FuncInfo metadata. No 02 ownership proof,
# EhFunctionPlan/FunctionEntry/ABI/FunctionTable, Stage 0, lowering, SEH4
# T/E6, filter execution, C++ EH runtime or product. Synthetic fixture always
# runs; the asset-gated CTest adds the real-AGE reading.
add_executable(age_engine_06_eh_seh4_scopes_probe
    tests/eh_seh4_scopes_probe.cpp
)
target_link_libraries(age_engine_06_eh_seh4_scopes_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_06_eh_seh4_scopes_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 06 C++ EH + SEH4 EH window / owner candidate manifest first slice
# (design 06 §8.4 E1/S0-1 precursor). Consumes the 01 L0b Entry/Export roots,
# 02 S2/S3/S6 candidate manifests and the 06 recognition/metadata/SEH4-scope
# manifests; maps FuncInfo registration anchors and SEH4 frame anchors to
# candidate starts with an explicit exact/nearest-preceding/missing rule. It is
# not 02 ownership proof, EhFunctionPlan/FunctionPlan, FunctionEntry, ABI,
# FunctionTable, Stage 0, lowering, runtime, SEH4 T/E6, or product. Synthetic
# fixture always runs; the asset-gated CTest adds the real-AGE reading. The 06
# builder never reads `.lst`; the probe only calls the existing 02 S6 API when
# the local `.lst` view exists.
add_executable(age_engine_06_eh_windows_probe
    tests/eh_windows_probe.cpp
)
target_link_libraries(age_engine_06_eh_windows_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_06_eh_windows_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 06 C++ EH + SEH4 06-M1c-1 pure metadata-derived plan data (design 06
# §8.4 E1/S0-1 precursor). Consumes only the recognition / FuncInfo / SEH4
# scope / optional window manifests; derives per-owner EhFunctionPlan,
# funclet plans and per-frame Seh4FramePlan in two separate vectors. It never
# reads PE bytes, `.c`, `.lst`, 02 ownership or 03 extent; no FunctionEntry/
# FunctionTable/ABI/Stage 0/route/lowering/runtime. Synthetic hand-built
# manifests always run; the asset-gated CTest adds the real-AGE reading and
# needs no .lst.
add_executable(age_engine_06_eh_plans_probe
    tests/eh_plans_probe.cpp
)
target_link_libraries(age_engine_06_eh_plans_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_06_eh_plans_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 06 C++ EH + SEH4 06-M1c-2 narrow byte analysis + explicit caller
# inputs (design 06 §2.4/§2.5/§4.1). Applies state-slot derivation / state
# writes / handler continuation / explicit observations on top of the 06-M1c-1
# metadata plan. Product code never includes 03 extent; the probe converts
# extent normal ranges to EhPlanCodeWindow itself. Synthetic in-memory PE +
# hand-built manifests always run; the asset-gated CTest adds the real-AGE
# reading and needs no .lst.
add_executable(age_engine_06_eh_plans_code_probe
    tests/eh_plans_code_probe.cpp
)
target_link_libraries(age_engine_06_eh_plans_code_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_06_eh_plans_code_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 06 C++ EH + SEH4 06-S0-1 Stage 0 emit-plan data (design 06 §2.2/§2.6).
# Consumes an existing 06 plan manifest + explicit entry/window inputs and
# emits separate C++ EH / SEH4 emit plans (data only; no 03 consumption, no
# emitter, no runtime). Product code never includes 03 extent; the probe
# converts extent normal ranges to EhPlanCodeWindow itself. Synthetic cases
# always run; the asset-gated CTest adds the real-AGE reading and needs no
# .lst.
add_executable(age_engine_06_eh_emit_plan_probe
    tests/eh_emit_plan_probe.cpp
)
target_link_libraries(age_engine_06_eh_emit_plan_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_06_eh_emit_plan_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 decode probe (design 03 §1.3/§2.2/§5.1, §8.4 S0). Uses
# hand-written byte sequences only; expected values are derived from the Intel
# SDM, not from the old emulator or corpus listings. R4a-2a removed the former
# V1 closed-table classifier assertions; decode/DecodeError coverage remains.
add_executable(age_engine_codegen_probe
    tests/codegen_decode_probe.cpp
)
target_link_libraries(age_engine_codegen_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_codegen_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# P5 shared-body flag negative fixtures (pure; no asset). Two cases:
#   shift  : cmp ecx,ecx; shr eax,1; jl   -> SF/OF undefined after the shift
#   subesp : cmp ecx,ecx; sub esp,8; jl   -> structural sub esp does not
#            materialize guest flags, so the previous flags cannot cross it
# Both must be rejected by the shared validator/dataflow. Links age_engine_gen.
add_executable(age_engine_v5_shared_semantics_probe
    tests/v5_shared_semantics_probe.cpp
)
target_link_libraries(age_engine_v5_shared_semantics_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_v5_shared_semantics_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 V3 CFG codegen probe. Checks generated source shape, two returns,
# flag liveness, local save/restore, mem helpers, determinism and negative
# cases through the unified analyzer/CfgEmitter path without linking a
# generated TU.
add_executable(age_engine_v3_cfg_codegen_probe
    tests/v3_cfg_codegen_probe.cpp
)
target_link_libraries(age_engine_v3_cfg_codegen_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_v3_cfg_codegen_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 S2a-1 probe: direct-call analysis/IR/dataflow facts (Op::Call,
# PushCallArg/CallDirect/AddEspImm clusters, canonical FunctionFacts.call_sites,
# the fixed I32/EAX call-result assumption and cleared tracked flags). Pure
# synthetic fixtures; no generator/emitter and no AGE asset. Links
# age_engine_gen. Only canonical call_sites are asserted here.
add_executable(age_engine_03_direct_call_facts_probe
    tests/direct_call_facts_probe.cpp
)
target_link_libraries(age_engine_03_direct_call_facts_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_direct_call_facts_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 S2a-2 probe: direct-call codegen shape/negatives (typed host
# call emission, target exact lookup, per-entry target GuestAbi, caller/target
# ABI shape, call-site argument/cleanup checks, ranges and whole-function
# checks). Pure synthetic fixtures; no generator/emitter link into a probe and
# no AGE asset. Links age_engine_gen.
add_executable(age_engine_03_direct_call_codegen_probe
    tests/direct_call_codegen_probe.cpp
)
target_link_libraries(age_engine_03_direct_call_codegen_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_direct_call_codegen_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 general 32-bit guest memory write probe: mov dword [base+disp],
# r32/imm32 for the six non-frame GPR bases through the unified analyzer/ABI
# inference/generator; fail-closed shapes (8-bit/RMW/indexed/absolute/frame/
# arg-slot writes) and the exact-{EAX} target-writes boundary. Pure synthetic
# fixtures; the optional real branch locates 0x4D88B0 by identity only, with no
# aggregate-count pins. Links age_engine_gen.
add_executable(age_engine_03_general_write_probe
    tests/general_write_probe.cpp
)
target_link_libraries(age_engine_03_general_write_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_general_write_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 call-stack hole/surplus probe: direct-call ABI stack layouts with
# holes (stack_off strictly increasing/non-overlapping), in-layout surplus
# push slots ignored by the host call, params-ordered host args, and
# cleanup/ret-imm cross-checks against the layout span L. Pure synthetic
# fixtures; no generator/emitter link into a probe and no AGE asset. Links
# age_engine_gen.
add_executable(age_engine_03_call_stack_hole_surplus_probe
    tests/direct_call_abi_hole_probe.cpp
)
target_link_libraries(age_engine_03_call_stack_hole_surplus_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_call_stack_hole_surplus_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 multi-normal-range probe: synthetic 2/3-range fixtures where gap
# bytes (handler ret / junk) must never reach decoder, classifier, emitter or
# normal_returns, plus range-contract and gap/branch negatives. Pure synthetic
# fixtures (top-level unconditional CTest, no AGE asset). Links age_engine_gen.
add_executable(age_engine_03_multi_range_probe
    tests/multi_range_probe.cpp
)
target_link_libraries(age_engine_03_multi_range_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_multi_range_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 R0 CfgEmitter characterization baseline: full symbol/declaration/
# definition literals for synthetic direct-call, multi-range, arithmetic+flags
# and branch fixtures, plus failure diagnostics and failure atomicity. Pure
# synthetic fixtures (top-level unconditional CTest, no AGE asset). Links
# age_engine_gen.
add_executable(age_engine_03_cfg_emitter_characterization_probe
    tests/cfg_emitter_characterization_probe.cpp
)
target_link_libraries(age_engine_03_cfg_emitter_characterization_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_cfg_emitter_characterization_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 R1.1 output-side C++ syntax model probe: single writer + builder
# foundation (types/literals/precedence/Group/labels/comments/signature
# rendering, HostValueType->Ty and Param/Base mapping, reserved-node
# fail-closed and writer failure atomicity). Pure synthetic fixtures; no AGE
# asset. Links age_engine_gen.
add_executable(age_engine_03_out_model_probe
    tests/out_model_probe.cpp
)
target_link_libraries(age_engine_03_out_model_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_out_model_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 R1.2 CfgEmitter real-output pattern probe: f_of nested mask,
# 8-bit low/high register reads, local_m 32/8-bit writes. Pure synthetic
# fixtures; expected literals are full generated strings captured before the
# R1.2 migration. Links age_engine_gen.
add_executable(age_engine_03_cfg_emitter_output_patterns_probe
    tests/cfg_emitter_output_patterns_probe.cpp
)
target_link_libraries(age_engine_03_cfg_emitter_output_patterns_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_cfg_emitter_output_patterns_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 function extent recovery probe: deterministic worklist over
# decode_instruction + FlowClass (near/far/unsupported control flow, indirect
# jmp, tail separation via explicit other entries, windows, overlap, PE
# vsize/raw_size). Pure synthetic fixtures always run; an optional argv[1]
# real-AGE branch (asset-gated CTest) checks generic structural invariants only
# (no fixed ranges/counts, no .lst). Links age_engine_gen.
add_executable(age_engine_03_function_extent_probe
    tests/function_extent_probe.cpp
)
target_link_libraries(age_engine_03_function_extent_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_function_extent_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 R2 S4 migrated EH-frame probe: the unified analyze_function +
# abi_facts_from_analysis projection on synthetic EH / GS / node setup +
# opaque calls + stack-arg reads + handler gap + epilogue (and ordinary
# standard EBP frames), plus an optional argv[1] real-AGE branch (asset-gated
# CTest) using 03-extent normal ranges and 02 generic ABI inference. Pure
# synthetic coverage has no AGE asset and no 06 dependency. Links
# age_engine_gen.
add_executable(age_engine_03_eh_frame_facts_probe
    tests/eh_frame_facts_probe.cpp
)
target_link_libraries(age_engine_03_eh_frame_facts_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_eh_frame_facts_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 R2 S1a canonical facts/projection/identity/bridge probe: synthetic
# canonical FunctionFacts field-by-field projection, 02 generic inference on
# projected EBP/EH facts, FunctionAnalysis identity/window matching and
# failure atomicity, shared analyzer fixed frame-access facts, and the
# FrameAccessFact bridge (Fixed/ProvenEnvelope pass; dynamic/fail-closed facts
# stay explicitly unresolved). Pure synthetic fixtures; no AGE asset. Links
# age_engine_gen.
add_executable(age_engine_03_facts_projection_probe
    tests/facts_projection_probe.cpp
)
target_link_libraries(age_engine_03_facts_projection_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_facts_projection_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 R2 S1b shared generation-validation probe: flags/local/GPR missing,
# post-restore use, required return_defs, whole-function violation, allowed
# entry live-in, the unified generator's wired local read-before-write rejection
# (failure atomicity), and codegen_writes_from_facts. Pure synthetic fixtures;
# no AGE asset. Links age_engine_gen.
add_executable(age_engine_03_generation_validation_probe
    tests/generation_validation_probe.cpp
)
target_link_libraries(age_engine_03_generation_validation_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_generation_validation_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 R3 S2 generate_function contract probe: the single generation
# entry (plan-only success via analyze+resolver+generate_function, call-plan
# completeness, entry/analysis binding, shared validation inputs, out-null and
# atomicity), the resolver's default-constraint generic target ABI shape, and
# the call-only caller write/return views. Pure synthetic fixtures; no AGE
# asset. Links age_engine_gen.
add_executable(age_engine_03_generate_function_contract_probe
    tests/generate_function_contract_probe.cpp
)
target_link_libraries(age_engine_03_generate_function_contract_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_generate_function_contract_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 R2 S2a unified analyzer probe: union instruction classifier
# acceptance/rejection matrix, single classification payload, standard EBP
# unified dataflow (explicit exit_writes, must-defined return_defs/outputs,
# call_sites all kinds, EBP-relative frame_accesses/lea_facts, prologue local
# seed, CFG join must-defined, body fs0 fail-closed, options windows). Pure
# synthetic fixtures; no AGE asset. Links age_engine_gen.
add_executable(age_engine_03_unified_analyzer_probe
    tests/unified_analyzer_probe.cpp
)
target_link_libraries(age_engine_03_unified_analyzer_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_unified_analyzer_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 F2a frameless/no-stack ECX-this probe: frameless leaf facts and
# facts-auto This ABI, EBP this+stack root, caller/target this+Reg call plans
# (Kind::Reg), call-argument clobber validation (prior call, redefinition,
# entry ABI parameter, CFG join) and unchanged target/caller shape negatives.
# Pure synthetic fixtures always run; the optional argv[1] real-AGE branch
# locates 0x48E600/0x48E630 as identity fixtures and asserts 0x48E730 stays
# abi_failed (facts_ecx_role), with no aggregate-count or WinMain claim.
# Links age_engine_gen.
add_executable(age_engine_03_frameless_this_probe
    tests/frameless_this_probe.cpp
)
target_link_libraries(age_engine_03_frameless_this_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_frameless_this_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 test-only closure-root coverage probe (design-03-coverage-r2):
# read-only measurement over the single main path (analyze_function ->
# abi_facts_from_analysis -> infer_generic_abi_from_facts -> local measurement
# FunctionTable -> resolve_call_plans -> generate_function). Pure synthetic
# --selftest; the real-AGE branch is registered only under the asset gate.
# Links age_engine_gen only (no age_engine_build/product table).
add_executable(age_engine_03_coverage_probe
    tests/coverage_probe.cpp
)
target_link_libraries(age_engine_03_coverage_probe PRIVATE age_engine_gen age_engine_pass)
if(WIN32)
    target_link_libraries(age_engine_03_coverage_probe PRIVATE psapi)
endif()
set_target_properties(age_engine_03_coverage_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 M3a-1 barrier-coverage pure probe (design-03-m3-coverage §6.1):
# BarrierSpec/whitelist, B0/B1 root batch kinds, B6 path/TextRange/writer trace,
# failed-pass declared domain/uncommitted, B2 merge authority, sidecar
# schema/order/determinism and old-JSON static compatibility. Synthetic only,
# no AGE asset, no count/real-EA pins. Links the test-only pass library.
add_executable(age_engine_03_barrier_coverage_probe
    tests/barrier_coverage_probe.cpp
)
target_link_libraries(age_engine_03_barrier_coverage_probe PRIVATE
    age_engine_pass age_engine_gen
)
target_compile_definitions(age_engine_03_barrier_coverage_probe PRIVATE
    AGE_ENGINE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
set_target_properties(age_engine_03_barrier_coverage_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 M1a-1 Action IR / P1 MachineToAction synthetic probe (pure tier;
# no AGE asset, no product generation). Links the internal pass library only.
add_executable(age_engine_03_action_ir_probe
    tests/action_ir_probe.cpp
)
target_link_libraries(age_engine_03_action_ir_probe PRIVATE age_engine_pass)
set_target_properties(age_engine_03_action_ir_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 M1a-2 pure synthetic probes (AnalysisStore/PassManager/A1/ledger/
# ModuleData/HelperCatalog/observer + static source scan). No AGE asset read,
# no product library link, no age_engine_build link.
add_executable(age_engine_03_pass_data_probe
    tests/pass_data_probe.cpp
)
target_link_libraries(age_engine_03_pass_data_probe PRIVATE age_engine_pass)
set_target_properties(age_engine_03_pass_data_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(age_engine_03_pass_ledger_probe
    tests/pass_ledger_probe.cpp
)
target_link_libraries(age_engine_03_pass_ledger_probe PRIVATE age_engine_pass)
set_target_properties(age_engine_03_pass_ledger_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(age_engine_03_fallback_policy_probe
    tests/fallback_policy_probe.cpp
)
target_link_libraries(age_engine_03_fallback_policy_probe PRIVATE age_engine_pass)
set_target_properties(age_engine_03_fallback_policy_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(age_engine_03_m1a_static_probe
    tests/m1a_static_probe.cpp
)
target_link_libraries(age_engine_03_m1a_static_probe PRIVATE age_engine_pass)
target_compile_definitions(age_engine_03_m1a_static_probe PRIVATE
    AGE_ENGINE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
set_target_properties(age_engine_03_m1a_static_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# M1a corrective slice: pure probes for the explicit ActionLoweringFlags view
# (old analyze_cfg_flags projection, A1 gate/failure paths) and NodeId
# sparsity (helpers, optional liveness, manager lookups, historical B2
# outputs). Synthetic fixtures only; no AGE asset, no product link.
add_executable(age_engine_03_m1a_flags_lowering_probe
    tests/m1a_flags_lowering_probe.cpp
)
target_link_libraries(age_engine_03_m1a_flags_lowering_probe PRIVATE
    age_engine_pass age_engine_gen
)
set_target_properties(age_engine_03_m1a_flags_lowering_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(age_engine_03_m1a_sparse_probe
    tests/m1a_sparse_probe.cpp
)
target_link_libraries(age_engine_03_m1a_sparse_probe PRIVATE age_engine_pass)
set_target_properties(age_engine_03_m1a_sparse_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# M1b-1a (second half) pure candidate probe: P4 CallResolution / P3
# PlanBinding / P5 EffectValidation, ActionIrVersion/AbiCall, PlanBundle,
# B4/B5 domains, pass-input snapshot and B3/B6/B7 machine-visible status.
# Synthetic fixtures only; no AGE asset, no product link.
add_executable(age_engine_03_m1b_plan_call_probe
    tests/m1b_plan_call_probe.cpp
)
target_link_libraries(age_engine_03_m1b_plan_call_probe PRIVATE age_engine_pass)
set_target_properties(age_engine_03_m1b_plan_call_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# M1b-1a (second half) static source/link-boundary guard (new shared validator
# interface, P4/P3/P5 whitelist/unique manager, product not linked to pass).
add_executable(age_engine_03_m1b_static_probe
    tests/m1b_static_probe.cpp
)
target_link_libraries(age_engine_03_m1b_static_probe PRIVATE age_engine_pass)
target_compile_definitions(age_engine_03_m1b_static_probe PRIVATE
    AGE_ENGINE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
set_target_properties(age_engine_03_m1b_static_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# M1b-1b pure candidate probe: P6 HelperSelection (helper matrix, support
# gate/H1, Nop drop, terminal v2, ActionLoweringPlan ID=5/stamp, B5 real
# terminal integration). Synthetic fixtures only; no AGE asset, no product link.
add_executable(age_engine_03_m1b_lowering_probe
    tests/m1b_lowering_probe.cpp
)
target_link_libraries(age_engine_03_m1b_lowering_probe PRIVATE age_engine_pass)
set_target_properties(age_engine_03_m1b_lowering_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# M1b-2 current-output regression (converted from the retired M1b-1c
# equivalence oracle): generate_function success/failure diagnostics,
# multi-fault first-failure order, P5 sequence/gate, P7-only gate harness and
# the P7 error-mapping table. Synthetic fixtures only; no AGE asset. Links
# age_engine_gen (the product action pipeline library).
add_executable(age_engine_03_m1b_regression_probe
    tests/m1b_regression_probe.cpp
)
target_link_libraries(age_engine_03_m1b_regression_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_m1b_regression_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 M2 policy/ActionAvailability migration probe (unconditional pure
# tier; synthetic fixtures only, no AGE asset, links the product action
# pipeline library for PassManager/A1/P5).
add_executable(age_engine_03_m2_availability_probe
    tests/m2_availability_probe.cpp
)
target_link_libraries(age_engine_03_m2_availability_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_03_m2_availability_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 M4 test-only P2 IdiomRewrites / Composite ZeroReg / B3 test
# profile/finalizer / initial Action seam / existing helper positive path probe
# (unconditional pure tier; synthetic fixtures only, no AGE asset, no product
# P2/B3 enablement). Links the test-only pass library for the B3 profile impl.
add_executable(age_engine_03_m4_idiom_probe
    tests/m4_idiom_probe.cpp
)
target_link_libraries(age_engine_03_m4_idiom_probe PRIVATE
    age_engine_pass age_engine_gen
)
set_target_properties(age_engine_03_m4_idiom_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 M4 test-only static source/CMake guards (unconditional pure tier).
add_executable(age_engine_03_m4_static_probe
    tests/m4_static_probe.cpp
)
target_link_libraries(age_engine_03_m4_static_probe PRIVATE age_engine_pass)
target_compile_definitions(age_engine_03_m4_static_probe PRIVATE
    AGE_ENGINE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
set_target_properties(age_engine_03_m4_static_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 R0 probe: run_on_guest_stack + win64 HostStackSwitch. Runs the
# tracked hand-written fixture (lift_fn_65535_70001000) as a typed host thunk
# on the 05 arena stack. Links age_engine_core + the tracked fixture source
# only; does not link age_engine_gen/Zydis, depends on no generated files, and
# reads no real AGE asset. Not a WinMain/entry/startup implementation.
add_executable(age_engine_run_on_guest_stack_probe
    tests/run_on_guest_stack_probe.cpp
    tests/run_on_guest_stack_fixture.cpp
)
target_link_libraries(age_engine_run_on_guest_stack_probe PRIVATE age_engine_core)
set_target_properties(age_engine_run_on_guest_stack_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 01-S1 EntryInvoker probe: the 01 product facade over 05
# run_on_guest_stack. Hand-written tracked entry-shaped fixtures and tests-only
# typed adapters (including a WinMain-shaped 3-arg test adapter) are compiled
# only into this target. No generated code, no age_engine_gen/Zydis, no AGE
# asset, no shim/CRT/EH; not WinMain/PE-entry/startup and not a product
# adapter. Links age_engine_core (04 Arena + 05 threads + 01 product facade).
add_executable(age_engine_01_entry_invoker_probe
    tests/entry_invoker_probe.cpp
    tests/entry_invoker_fixture.cpp
    tests/entry_invoker_adapter.cpp
)
target_link_libraries(age_engine_01_entry_invoker_probe PRIVATE age_engine_core)
set_target_properties(age_engine_01_entry_invoker_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 05-FramePlan-1 probe: fixed EBP FramePlan pure build-time data.
# Synthetic facts only; no real AGE asset, no 03 facts/06 EhEmitPlan, no 04
# arena or 05 thread stack, no runtime frame_base/frame_materialize_arg.
# Links age_engine_gen only (the pure data library).
add_executable(age_engine_frame_plan_probe
    tests/frame_plan_probe.cpp
)
target_link_libraries(age_engine_frame_plan_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_frame_plan_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Host-compiled synthetic V3 SAR-ZF probe (R4a-2b2): the 36-byte fixture is
# analyzed/emitted in-process through the unified analyze_function + generic
# ABI inference + CfgEmitter (source-shape checks), and its runtime semantics
# are exercised through the tracked hand-written fixture
# tests/v3_cfg_sar_fixture.{h,cpp}. It does not depend on any generated source.
add_executable(age_engine_v3_cfg_sar_probe
    tests/v3_cfg_sar_probe.cpp
    tests/v3_cfg_sar_fixture.cpp
)
target_link_libraries(age_engine_v3_cfg_sar_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_v3_cfg_sar_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 12 synthetic 03-S2a-2 direct-call probe pipeline (pure, no AGE
# asset). SYNTHETIC fixture; not AGE.EXE; no real AGE bytes/pin/function
# discovery. Build-time generator: hand-built FunctionEntry/GuestAbi records
# in a 02 FunctionTable -> 03 analyze_function -> resolve_call_plans ->
# generate_function -> writes direct_call_leaf.{h,cpp} under
# ${CMAKE_BINARY_DIR}/gen/direct_call.
add_executable(age_engine_03_direct_call_probe_gen
    tools/direct_call_probe_generator.cpp
)
target_link_libraries(age_engine_03_direct_call_probe_gen PRIVATE age_engine_gen)
set_target_properties(age_engine_03_direct_call_probe_gen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

set(AGE_ENGINE_DIRECT_CALL_GEN_DIR "${CMAKE_BINARY_DIR}/gen/direct_call")
set(AGE_ENGINE_DIRECT_CALL_HEADER "${AGE_ENGINE_DIRECT_CALL_GEN_DIR}/direct_call_leaf.h")
set(AGE_ENGINE_DIRECT_CALL_SOURCE "${AGE_ENGINE_DIRECT_CALL_GEN_DIR}/direct_call_leaf.cpp")
add_custom_command(
    OUTPUT "${AGE_ENGINE_DIRECT_CALL_HEADER}" "${AGE_ENGINE_DIRECT_CALL_SOURCE}"
    COMMAND $<TARGET_FILE:age_engine_03_direct_call_probe_gen> "${AGE_ENGINE_DIRECT_CALL_GEN_DIR}"
    DEPENDS age_engine_03_direct_call_probe_gen
    COMMENT "Generating synthetic 03-S2a-2 direct-call probe header/source"
    VERBATIM
)
add_custom_target(age_engine_03_direct_call_probe_gen_files
    DEPENDS "${AGE_ENGINE_DIRECT_CALL_HEADER}" "${AGE_ENGINE_DIRECT_CALL_SOURCE}"
)

# Host-compiled synthetic 03-S2a-2 probe: compiles the generated caller and
# callee and calls lift_fn_1_70001000(nullptr, 10, 3) / (nullptr, 3, 10).
# Links only age_engine_contracts (the include path).
add_executable(age_engine_03_direct_call_run_probe
    tests/direct_call_run_probe.cpp
    "${AGE_ENGINE_DIRECT_CALL_HEADER}"
    "${AGE_ENGINE_DIRECT_CALL_SOURCE}"
)
add_dependencies(age_engine_03_direct_call_run_probe age_engine_03_direct_call_probe_gen_files)
target_include_directories(age_engine_03_direct_call_run_probe PRIVATE
    "${AGE_ENGINE_DIRECT_CALL_GEN_DIR}"
)
target_link_libraries(age_engine_03_direct_call_run_probe PRIVATE age_engine_contracts)
set_target_properties(age_engine_03_direct_call_run_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 10 (win32-shim) 10-S1a: startup-subset catalog probe and typed
# kernel32 startup wrapper probe. Pure synthetic Arena/05 ctx/fixed TimeService
# only; no AGE asset, game, save or corpus input. The catalog probe is
# declaration/trait-only; the wrapper probe uses the real 04 Arena and 05 ctx.
add_executable(age_engine_10_shim_catalog_probe
    tests/shim_catalog_probe.cpp
)
target_link_libraries(age_engine_10_shim_catalog_probe PRIVATE age_engine_core)
set_target_properties(age_engine_10_shim_catalog_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(age_engine_10_kernel32_startup_probe
    tests/kernel32_startup_probe.cpp
)
target_link_libraries(age_engine_10_kernel32_startup_probe PRIVATE age_engine_core)
set_target_properties(age_engine_10_kernel32_startup_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 11-S1 CrtRoute pure build-time data/validation probe: five-value
# CrtRoute{T,R,F,S,Abort} startup-CRT route manifest + resolved table. It
# compiles only the pure data source and links only the header-only contracts
# include target; no product/01/03/05/06/10 runtime, no age_engine_gen/Zydis,
# no AGE asset. It does not run guest code, generate CRT bodies, or implement
# the 11-S2 memory helpers.
add_executable(age_engine_11_crt_route_probe
    tests/crt_route_probe.cpp
    src/crt/crt_route.cpp
)
target_include_directories(age_engine_11_crt_route_probe PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(age_engine_11_crt_route_probe PRIVATE age_engine_contracts)
set_target_properties(age_engine_11_crt_route_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Unconditional top-level CTest registration (pure tier).
enable_testing()
add_test(NAME age-engine-cli-version COMMAND $<TARGET_FILE:age-engine> --version)
set_tests_properties(age-engine-cli-version PROPERTIES
    PASS_REGULAR_EXPRESSION "age-engine ${PROJECT_VERSION}"
)
add_test(NAME age-engine-contracts COMMAND $<TARGET_FILE:age_engine_contracts_probe>)
add_test(NAME age-engine-arena-e1 COMMAND $<TARGET_FILE:age_engine_arena_e1_probe>)
add_test(NAME age-engine-05-stack-region COMMAND $<TARGET_FILE:age_engine_stack_region_probe>)
add_test(NAME age-engine-05-teb-context COMMAND $<TARGET_FILE:age_engine_guest_thread_ctx_probe>)
add_test(NAME age-engine-05-tls-fls-data COMMAND $<TARGET_FILE:age_engine_tls_fls_data_probe>)
add_test(NAME age-engine-05-host-stack-switch COMMAND $<TARGET_FILE:age_engine_host_stack_switch_probe>)
add_test(NAME age-engine-05-run-on-guest-stack COMMAND $<TARGET_FILE:age_engine_run_on_guest_stack_probe>)
# Module 01-S1 EntryInvoker (01 product facade over 05 run_on_guest_stack;
# tracked synthetic entry fixtures + tests-only typed adapter; pure tier).
add_test(NAME age-engine-01-entry-invoker COMMAND $<TARGET_FILE:age_engine_01_entry_invoker_probe>)
# Module 05 05-FramePlan-1 fixed EBP FramePlan pure data (unconditional pure
# tier; synthetic facts only, no asset gate).
add_test(NAME age-engine-05-frameplan-fixed-ebp COMMAND $<TARGET_FILE:age_engine_frame_plan_probe>)
add_test(NAME age-engine-05-thread-manager COMMAND $<TARGET_FILE:age_engine_thread_manager_probe>)
add_test(NAME age-engine-05-main-thread COMMAND $<TARGET_FILE:age_engine_main_thread_probe>)
add_test(NAME age-engine-05-thread-wait COMMAND $<TARGET_FILE:age_engine_thread_wait_probe>)
set_tests_properties(age-engine-05-thread-wait PROPERTIES TIMEOUT 30)
add_test(NAME age-engine-va COMMAND $<TARGET_FILE:age_engine_va_manager_probe>)
add_test(NAME age-engine-mem-helper COMMAND $<TARGET_FILE:age_engine_mem_helper_probe>)
add_test(NAME age-engine-loader-pe COMMAND $<TARGET_FILE:age_engine_pe_probe>)
add_test(NAME age-engine-loader-roots COMMAND $<TARGET_FILE:age_engine_loader_roots_probe>)
add_test(NAME age-engine-image-map COMMAND $<TARGET_FILE:age_engine_image_map_probe>)
add_test(NAME age-engine-abi-table COMMAND $<TARGET_FILE:age_engine_abi_table_probe>)
add_test(NAME age-engine-abi-inference COMMAND $<TARGET_FILE:age_engine_abi_inference_probe>)
add_test(NAME age-engine-02-root-registration COMMAND $<TARGET_FILE:age_engine_02_root_registration_probe>)
add_test(NAME age-engine-02-entry-ownership COMMAND $<TARGET_FILE:age_engine_02_entry_ownership_probe>)
add_test(NAME age-engine-02-entry-ownership-table COMMAND $<TARGET_FILE:age_engine_02_entry_ownership_table_probe>)
# Module 12 build-time glue 02-product-binding (synthetic pure tier).
add_test(NAME age-engine-02-product-binding COMMAND $<TARGET_FILE:age_engine_02_product_binding_probe>)
add_test(NAME age-engine-02-stack-arg-holes COMMAND $<TARGET_FILE:age_engine_02_stack_arg_holes_probe>)
add_test(NAME age-engine-codegen-decode COMMAND $<TARGET_FILE:age_engine_codegen_probe>)
add_test(NAME age-engine-v5-shift-undefined-flags
         COMMAND $<TARGET_FILE:age_engine_v5_shared_semantics_probe> shift)
add_test(NAME age-engine-v5-subesp-undefined-flags
         COMMAND $<TARGET_FILE:age_engine_v5_shared_semantics_probe> subesp)
add_test(NAME age-engine-v3-cfg-codegen COMMAND $<TARGET_FILE:age_engine_v3_cfg_codegen_probe>)
add_test(NAME age-engine-03-direct-call-facts COMMAND $<TARGET_FILE:age_engine_03_direct_call_facts_probe>)
add_test(NAME age-engine-03-direct-call-codegen COMMAND $<TARGET_FILE:age_engine_03_direct_call_codegen_probe>)
# Module 03 general 32-bit guest memory write (synthetic pure tier).
add_test(NAME age-engine-03-general-write COMMAND $<TARGET_FILE:age_engine_03_general_write_probe>)
# Module 03 call-stack holes + in-layout surplus slots (synthetic pure tier).
add_test(NAME age-engine-03-call-stack-hole-surplus COMMAND $<TARGET_FILE:age_engine_03_call_stack_hole_surplus_probe>)
add_test(NAME age-engine-03-multi-range COMMAND $<TARGET_FILE:age_engine_03_multi_range_probe>)
# Module 03 R0 CfgEmitter characterization baseline (synthetic pure tier).
add_test(NAME age-engine-03-cfg-emitter-characterization COMMAND $<TARGET_FILE:age_engine_03_cfg_emitter_characterization_probe>)
# Module 03 R1.1 output model/writer/builder pure unit test (synthetic pure tier).
add_test(NAME age-engine-03-out-model COMMAND $<TARGET_FILE:age_engine_03_out_model_probe>)
# Module 03 R1.2 CfgEmitter real-output pattern regression (synthetic pure tier).
add_test(NAME age-engine-03-cfg-emitter-output-patterns COMMAND $<TARGET_FILE:age_engine_03_cfg_emitter_output_patterns_probe>)
add_test(NAME age-engine-03-direct-call-run COMMAND $<TARGET_FILE:age_engine_03_direct_call_run_probe>)
add_test(NAME age-engine-03-function-extent COMMAND $<TARGET_FILE:age_engine_03_function_extent_probe>)
# Module 03 R2 S4 migrated EH-frame facts (synthetic pure tier; unified
# analyze_function + projection: windows, prologue, opaque calls, handler-gap
# exclusion, return outputs; plain standard EBP frame accepted).
add_test(NAME age-engine-03-eh-frame-facts COMMAND $<TARGET_FILE:age_engine_03_eh_frame_facts_probe>)
# Module 03 R2 S1a canonical facts/projection/identity/bridge (synthetic pure tier).
add_test(NAME age-engine-03-facts-projection COMMAND $<TARGET_FILE:age_engine_03_facts_projection_probe>)
# Module 03 R2 S1b shared generation-input validation (synthetic pure tier).
add_test(NAME age-engine-03-generation-validation COMMAND $<TARGET_FILE:age_engine_03_generation_validation_probe>)
# Module 03 R3 S2 single generation entry contract (synthetic pure tier).
add_test(NAME age-engine-03-generate-function-contract COMMAND $<TARGET_FILE:age_engine_03_generate_function_contract_probe>)
# Module 03 R2 S2a unified analyzer (synthetic pure tier).
add_test(NAME age-engine-03-unified-analyzer COMMAND $<TARGET_FILE:age_engine_03_unified_analyzer_probe>)
# Module 03 F2a frameless/no-stack this + caller/target Reg + call-arg clobber
# (unconditional pure tier; synthetic fixtures only).
add_test(NAME age-engine-03-frameless-this COMMAND $<TARGET_FILE:age_engine_03_frameless_this_probe>)
# Module 03 closure-root coverage probe self-test (pure synthetic tier; no AGE
# asset, no real bytes, no pin of closure/asset counts).
add_test(NAME age-engine-03-coverage-selftest COMMAND $<TARGET_FILE:age_engine_03_coverage_probe> --selftest)
# Module 03 M3a-1 barrier-coverage sidecar/B6/failure-domain pure probe
# (unconditional pure tier; synthetic only, no AGE asset, no count pin).
add_test(NAME age-engine-03-barrier-coverage COMMAND $<TARGET_FILE:age_engine_03_barrier_coverage_probe>)
# Module 03 M1a-1 Action IR / P1 MachineToAction (unconditional pure tier;
# synthetic bytes only, no AGE asset, no real root/EA counts).
add_test(NAME age-engine-03-action-ir COMMAND $<TARGET_FILE:age_engine_03_action_ir_probe>)
# Module 03 M1a-2 pass/data/ledger/fallback/static probes (unconditional pure
# tier; synthetic fixtures only, no AGE asset, no product/age_engine_build).
add_test(NAME age-engine-03-pass-data COMMAND $<TARGET_FILE:age_engine_03_pass_data_probe>)
add_test(NAME age-engine-03-pass-ledger COMMAND $<TARGET_FILE:age_engine_03_pass_ledger_probe>)
add_test(NAME age-engine-03-fallback-policy COMMAND $<TARGET_FILE:age_engine_03_fallback_policy_probe>)
add_test(NAME age-engine-03-m1a-static COMMAND $<TARGET_FILE:age_engine_03_m1a_static_probe>)
# Module 03 M1a corrective slice: ActionLoweringFlags legacy-view equivalence
# and NodeId sparsity (unconditional pure tier; synthetic fixtures only).
add_test(NAME age-engine-03-m1a-flags-lowering COMMAND $<TARGET_FILE:age_engine_03_m1a_flags_lowering_probe>)
add_test(NAME age-engine-03-m1a-sparse COMMAND $<TARGET_FILE:age_engine_03_m1a_sparse_probe>)
# Module 03 M1b-1a (second half) candidate probes (unconditional pure tier;
# synthetic fixtures only, no AGE asset, no product/age_engine_build link).
add_test(NAME age-engine-03-m1b-plan-call COMMAND $<TARGET_FILE:age_engine_03_m1b_plan_call_probe>)
add_test(NAME age-engine-03-m1b-static COMMAND $<TARGET_FILE:age_engine_03_m1b_static_probe>)
# Module 03 M1b-1b P6 HelperSelection candidate probe (unconditional pure tier;
# synthetic fixtures only, no AGE asset, no product/age_engine_build link).
add_test(NAME age-engine-03-m1b-lowering COMMAND $<TARGET_FILE:age_engine_03_m1b_lowering_probe>)
# Module 03 M1b-2 current-output regression (converted from the retired M1b-1c
# equivalence oracle; unconditional pure tier, synthetic only).
add_test(NAME age-engine-03-m1b-regression COMMAND $<TARGET_FILE:age_engine_03_m1b_regression_probe>)
# Module 03 M2 policy/ActionAvailability migration (unconditional pure tier,
# synthetic only): CallerAbi dependency/stamp, A1 availability fields, L-5
# fail-closed P5 rule, H-2 index guard, exposure boundaries and order.
add_test(NAME age-engine-03-m2-availability COMMAND $<TARGET_FILE:age_engine_03_m2_availability_probe>)
# Module 03 M4 test-only P2/Composite/B3-profile/initial-Action probe and static
# guards (unconditional pure tier; synthetic only; product P2/B3 not enabled).
add_test(NAME age-engine-03-m4-idiom COMMAND $<TARGET_FILE:age_engine_03_m4_idiom_probe>)
add_test(NAME age-engine-03-m4-static COMMAND $<TARGET_FILE:age_engine_03_m4_static_probe>)
add_test(NAME age-engine-v3-cfg-sar COMMAND $<TARGET_FILE:age_engine_v3_cfg_sar_probe>)
# Module 06 C++ EH + SEH4 06-M1c-1 pure metadata-derived plan data: synthetic
# hand-built manifests (unconditional pure tier).
add_test(NAME age-engine-06-eh-plans COMMAND $<TARGET_FILE:age_engine_06_eh_plans_probe>)
# Module 06 C++ EH + SEH4 06-M1c-2 narrow byte analysis + explicit inputs:
# synthetic in-memory PE + hand-built manifests (unconditional pure tier).
add_test(NAME age-engine-06-eh-plans-code COMMAND $<TARGET_FILE:age_engine_06_eh_plans_code_probe>)
# Module 06 C++ EH + SEH4 06-S0-1 Stage 0 emit-plan data: synthetic in-memory
# PE + hand-built manifests (unconditional pure tier).
add_test(NAME age-engine-06-eh-emit-plan COMMAND $<TARGET_FILE:age_engine_06_eh_emit_plan_probe>)
# Module 10 (win32-shim) 10-S1a startup catalog / typed kernel32 startup
# wrappers: synthetic Arena/05 ctx/fixed TimeService only (pure tier).
add_test(NAME age-engine-10-shim-catalog COMMAND $<TARGET_FILE:age_engine_10_shim_catalog_probe>)
add_test(NAME age-engine-10-kernel32-startup COMMAND $<TARGET_FILE:age_engine_10_kernel32_startup_probe>)
# Module 11-S1 CrtRoute pure data/validation (synthetic 02 entry/ABI views;
# startup-CRT route manifest + resolved table; no guest execution).
add_test(NAME age-engine-11-crt-route COMMAND $<TARGET_FILE:age_engine_11_crt_route_probe>)
# Asset-gated real-AGE probes (registered only when the real AGE asset exists
# at configure time; a missing asset registers no test).
if(AGE_ENGINE_REAL_AGE_PRESENT)
    add_test(NAME age-engine-image-map-real
             COMMAND $<TARGET_FILE:age_engine_image_map_real_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    add_test(NAME age-engine-01-product-load
             COMMAND $<TARGET_FILE:age_engine_product_load_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 02 P6 root registration over the real AGE Entry/Export roots.
    # Asset-gated like the other real-AGE probes; synthetic coverage lives in
    # the same binary and the EA/name readout is derived from PeImage.
    add_test(NAME age-engine-02-root-registration-real
             COMMAND $<TARGET_FILE:age_engine_02_root_registration_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 02 entry-ownership manifest over the real AGE roots/S2/S3 with
    # explicit test-provided extent fixtures (not 03 recovery results). The
    # synthetic coverage lives in the same binary.
    add_test(NAME age-engine-02-entry-ownership-real
             COMMAND $<TARGET_FILE:age_engine_02_entry_ownership_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 02 02-0c manifest -> FunctionTable consumer over the real AGE
    # roots/S2/S3 with explicit test-provided extent fixtures (not 03 recovery
    # results and not a product claim about real function ranges). The
    # synthetic coverage lives in the same binary.
    add_test(NAME age-engine-02-entry-ownership-table-real
             COMMAND $<TARGET_FILE:age_engine_02_entry_ownership_table_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 03 function extent recovery on the real AGE image (PE-entry
    # derived entry + startup-chain/export probe identities only). Generic
    # structural invariants; no .lst dependency and no fixed range/count.
    add_test(NAME age-engine-03-function-extent-real
             COMMAND $<TARGET_FILE:age_engine_03_function_extent_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 03 R2 S4 migrated EH-frame facts on the real WinMain (0x4BA890
    # is a probe identity locator only): unified analyze_function + projection
    # over 03 extent normal ranges + 02 generic ABI inference; no fixed
    # range/ret/handler/count assertions.
    add_test(NAME age-engine-03-real-winmain-abi
             COMMAND $<TARGET_FILE:age_engine_03_eh_frame_facts_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 03 F2a real frameless this targets: 0x48E600/0x48E630 are
    # identity locators only (analysis/ABI/root generate success); 0x48E730
    # stays abi_failed with facts_ecx_role. No closure/aggregate count, no
    # WinMain generation claim.
    add_test(NAME age-engine-03-real-this-target
             COMMAND $<TARGET_FILE:age_engine_03_frameless_this_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 03 general 32-bit guest memory write on the real AGE image
    # (asset-gated): 0x4D88B0 is an identity locator only; the probe asserts
    # that root's own analyze/ABI/plan/generate and mem::wr32 output. No
    # aggregate coverage count, CTest count or closure bucket is pinned.
    add_test(NAME age-engine-03-general-write-real
             COMMAND $<TARGET_FILE:age_engine_03_general_write_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 03 closure-root coverage measurement (asset-gated; read-only;
    # exit 0 means the measurement completed with structural invariants, not
    # that any coverage bucket is successful). No count/EA pins.
    add_test(NAME age-engine-03-coverage-real
             COMMAND $<TARGET_FILE:age_engine_03_coverage_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}"
                     "${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/aot/closure.txt"
                     --json "${CMAKE_CURRENT_BINARY_DIR}/coverage/closure-coverage.json")
    # Module 12 02-product-binding over the real AGE product load path
    # (loader::load_module -> roots/map/image; S2 discovery in the binding;
    # 0x4EDA71 as the probe-confirmed caller boundary only). Relationship
    # assertions, no asset count/EA-combination pins, no legacy path, no
    # guest execution. Asset-gated like the other real-AGE probes.
    add_test(NAME age-engine-02-winmain-callable
             COMMAND $<TARGET_FILE:age_engine_02_product_binding_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 02 S2 direct call/jmp root discovery (probe-only, linear decode).
    # Asset-gated like the other real-AGE probes; synthetic fixture coverage
    # lives in the same binary.
    add_test(NAME age-engine-02-direct-call-roots
             COMMAND $<TARGET_FILE:age_engine_02_direct_call_roots_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}"
                     "${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/aot/closure.txt")
    # Module 02 S3 address-taken code pointer discovery (probe-only; decoded
    # code immediates/absolute lea + aligned data words). Asset-gated like the
    # other real-AGE probes; synthetic fixture coverage lives in the same
    # binary.
    add_test(NAME age-engine-02-address-taken-roots
             COMMAND $<TARGET_FILE:age_engine_02_address_taken_roots_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}"
                     "${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/aot/closure.txt")
    # Module 02 S6 .lst candidate/boundary-hint discovery (probe-only).
    # Registered only when both the real AGE asset and its local .lst view
    # exist.
    if(AGE_ENGINE_REAL_AGE_LST_PRESENT)
        add_test(NAME age-engine-02-lst-candidates
                 COMMAND $<TARGET_FILE:age_engine_02_lst_candidates_probe>
                         "${AGE_ENGINE_REAL_AGE_PATH}"
                         "${AGE_ENGINE_REAL_AGE_LST_PATH}"
                         "${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/aot/closure.txt")
    endif()
    # Module 06 C++ EH + SEH4 recognition first slice (asset-gated; synthetic
    # coverage lives in the same binary).
    add_test(NAME age-engine-06-eh-recognition
             COMMAND $<TARGET_FILE:age_engine_06_eh_recognition_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 06 C++ EH + SEH4 metadata parsing first slice (asset-gated;
    # synthetic coverage lives in the same binary).
    add_test(NAME age-engine-06-eh-metadata
             COMMAND $<TARGET_FILE:age_engine_06_eh_metadata_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 06 C++ EH + SEH4 scope-table metadata first slice (asset-gated;
    # synthetic coverage lives in the same binary).
    add_test(NAME age-engine-06-seh4-scopes
             COMMAND $<TARGET_FILE:age_engine_06_eh_seh4_scopes_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 06 EH window/owner candidate manifest first slice (asset-gated;
    # synthetic coverage lives in the same binary). The S6 candidate manifest
    # is assembled through the existing 02 API only when the local .lst view
    # exists; the 06 window builder itself never reads .lst.
    if(AGE_ENGINE_REAL_AGE_LST_PRESENT)
        add_test(NAME age-engine-06-eh-windows
                 COMMAND $<TARGET_FILE:age_engine_06_eh_windows_probe>
                         "${AGE_ENGINE_REAL_AGE_PATH}"
                         "${AGE_ENGINE_REAL_AGE_LST_PATH}")
    else()
        add_test(NAME age-engine-06-eh-windows
                 COMMAND $<TARGET_FILE:age_engine_06_eh_windows_probe>
                         "${AGE_ENGINE_REAL_AGE_PATH}")
    endif()
    # Module 06 C++ EH + SEH4 06-M1c-1 pure metadata-derived plan data
    # (asset-gated; synthetic coverage lives in the same binary). The plan
    # builder never reads .lst and takes only the AGE asset path.
    add_test(NAME age-engine-06-eh-plans-real
             COMMAND $<TARGET_FILE:age_engine_06_eh_plans_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 06 06-M1c-2 narrow byte analysis + explicit inputs (asset-gated;
    # synthetic coverage lives in the same binary). The probe-only WinMain
    # window conversion uses 03 extent inside the probe; 06 product code never
    # includes/calls extent. The plan builder never reads .lst.
    add_test(NAME age-engine-06-eh-plans-code-real
             COMMAND $<TARGET_FILE:age_engine_06_eh_plans_code_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 06 06-S0-1 Stage 0 emit-plan data (asset-gated; synthetic coverage
    # lives in the same binary). The probe-only WinMain/tmain window conversion
    # uses 03 extent inside the probe; 06 product code never includes/calls
    # extent. The plan builder never reads .lst.
    add_test(NAME age-engine-06-eh-emit-plan-real
             COMMAND $<TARGET_FILE:age_engine_06_eh_emit_plan_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
endif()
