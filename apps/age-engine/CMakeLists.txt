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

# Real AGE asset for the probe-only real-leaf slice. Default is the in-repo
# corpus asset; override with -DAGE_ENGINE_REAL_AGE_PATH=<path>. The file is
# read-only input. The real generator/target/CTest are only defined when the
# asset exists; a missing asset is reported at configure time and registers no
# test (no silent skip or synthetic fallback).
set(AGE_ENGINE_REAL_AGE_PATH
    "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE"
    CACHE FILEPATH "Read-only real AGE.EXE asset for the probe-only real-leaf probes")
if(EXISTS "${AGE_ENGINE_REAL_AGE_PATH}")
    set(AGE_ENGINE_REAL_AGE_PRESENT TRUE)
else()
    set(AGE_ENGINE_REAL_AGE_PRESENT FALSE)
    message(STATUS "age-engine: real AGE asset not found at ${AGE_ENGINE_REAL_AGE_PATH}; "
                   "skipping the probe-only real V1/V2/V2-memory/V2-getter/"
                   "V3-compare/V2-flag-compare/V2-I64/V2-shift/V2-FP/"
                   "V2-write/V2-stdcall/V2-thiscall/V2-fastcall/V2-bitlength/"
                   "P5-thiscall-search "
                   "generator/target/CTest targets and the real-AGE image-map "
                   "probe/"
                   "target/CTest")
endif()

# Read-only real AGE .lst view for the S6 probe. It is a gitignored local
# corpus extract (not a product input); the S6 CTest is registered only when
# both the PE asset and this view exist. Old CTest names/gates are unchanged.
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

# Build-time/generation static library (plan §1.3 B0). Product targets must not
# link this library; it is for analysis/read-out phases and probes only. The
# 01 L0a/L0b/L1 loader primitives and the product image-load path now live in
# age_engine_core (the product still links only age_engine_core); this library
# consumes them through its PRIVATE link to age_engine_core. Explicit source
# list, no file(GLOB ...).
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
    src/codegen/classify.cpp
    src/codegen/abi_facts.cpp
    src/codegen/leaf_codegen.cpp
    src/codegen/straight_line_emitter.cpp
    src/codegen/cfg_emitter.cpp
    src/codegen/out_writer.cpp
    src/codegen/out_builder.cpp
    src/codegen/direct_call_codegen.cpp
    src/codegen/call_plan_resolver.cpp
    src/codegen/function_identity.cpp
    src/codegen/function_codegen.cpp
    src/codegen/cfg.cpp
    src/codegen/validator.cpp
    src/codegen/analysis_projection.cpp
    src/codegen/frame_access_bridge.cpp
    src/codegen/generation_validation.cpp
    src/codegen/v2_fastcall_cfg.cpp
    src/codegen/v3_cfg.cpp
    src/codegen/function_extent.cpp
    src/threads/frame_plan.cpp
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
# plan §2.3). Tests the probe-only unchecked base-first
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

# Module 02 slice 02-1 minimal leaf ABI inference probe (first vertical slice;
# design 02 §2.4.2/§2.4.3/§4.1; design 03 S1b AbiFacts). Uses 03 analyze_leaf_facts on hand-written
# guest bytes, then 02 infer_leaf_abi_from_facts, plus hand-built negative facts and
# an optional FunctionTable insert read-back. No game/saves/corpus inputs.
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
# the real-AGE reading. Old CTest names/gates are unchanged.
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
# asset-gated CTest adds the real-AGE reading. Old CTest names/gates unchanged.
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
# runs; the asset-gated CTest adds the real-AGE reading. Old CTest names/gates
# unchanged.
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
# the local `.lst` view exists. Old CTest names/gates are unchanged.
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
# needs no .lst. Old CTest names/gates are unchanged.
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
# reading and needs no .lst. Old CTest names/gates are unchanged.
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
# .lst. Old CTest names/gates are unchanged.
add_executable(age_engine_06_eh_emit_plan_probe
    tests/eh_emit_plan_probe.cpp
)
target_link_libraries(age_engine_06_eh_emit_plan_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_06_eh_emit_plan_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 S0a codegen decode/classify probe (design 03 §1.3/§2.2/§5.1,
# §8.4 S0). Uses hand-written byte sequences only; expected values are derived
# from the Intel SDM, not from the old emulator or corpus listings.
add_executable(age_engine_codegen_probe
    tests/codegen_decode_probe.cpp
)
target_link_libraries(age_engine_codegen_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_codegen_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 S1b V1 straight-line leaf AbiFacts machine-fact probe (design 03
# §4.1/§5/§8.4 S1, design 02 §2.4.2). Hand-written guest bytes only; expected
# facts come from the Intel SDM and the V1 closed table.
add_executable(age_engine_codegen_facts_probe
    tests/abi_facts_probe.cpp
)
target_link_libraries(age_engine_codegen_facts_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_codegen_facts_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 S1a V1 leaf function codegen probe (design 03 §3.1/§3.2/§5.1,
# §8.4 S1). Explicit ABI + FunctionEntry + hand-written guest bytes only;
# expected values come from the Intel SDM and the V1 closed table.
add_executable(age_engine_leaf_codegen_probe
    tests/leaf_codegen_probe.cpp
)
target_link_libraries(age_engine_leaf_codegen_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_leaf_codegen_probe PROPERTIES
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

# Module 03/02 V3 CFG facts + ABI inference probe. Hand-embedded V3 closed
# shape (the real compare body as a fixture) and small negative fixtures; no
# game/saves/corpus input. Links age_engine_gen.
add_executable(age_engine_v3_cfg_facts_probe
    tests/v3_cfg_facts_probe.cpp
)
target_link_libraries(age_engine_v3_cfg_facts_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_v3_cfg_facts_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 V3 CFG codegen probe. Checks generated source shape, two returns,
# flag liveness, local save/restore, mem helpers, determinism and negative
# cases without linking a generated TU (the real probe does compile/call it).
add_executable(age_engine_v3_cfg_codegen_probe
    tests/v3_cfg_codegen_probe.cpp
)
target_link_libraries(age_engine_v3_cfg_codegen_probe PRIVATE age_engine_gen)
set_target_properties(age_engine_v3_cfg_codegen_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 03 S2a-1 probe: direct-call analysis/IR/dataflow facts (Op::Call,
# PushCallArg/CallDirect/AddEspImm clusters, FunctionFacts.direct_calls, the
# fixed I32/EAX call-result assumption and cleared tracked flags). Pure
# synthetic fixtures; no generator/emitter and no AGE asset. Links
# age_engine_gen.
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
# entry live-in, the legacy adapter's wired local read-before-write rejection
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

# Module 12 V1 probe-only generation pipeline (design 12 §3.1/§3.4.3,
# §5; plan §2.3/§3 B1). SYNTHETIC probe fixture (not AGE.EXE; no real AGE
# bytes/pin/function discovery). Build-time generator executable: in-memory
# synthetic PE32 x86 (module id/owner 65535, image base 0x70000000, entry EA
# 0x70001000) -> 01 parse/roots -> 03 analyze_leaf_facts -> 02
# infer_leaf_abi_from_facts/FunctionTable -> 03 leaf snippets. It writes only
# under ${CMAKE_BINARY_DIR}/gen/v1 and is not linked by product targets. Not a
# general generator (no ABI-by-hand path, no function discovery/pin/image
# mapping/runtime table/manifest).
add_executable(age_engine_v1_probe_gen
    tools/v1_probe_generator.cpp
)
target_link_libraries(age_engine_v1_probe_gen PRIVATE age_engine_gen)
set_target_properties(age_engine_v1_probe_gen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Probe-only real-AGE leaf generator (design 12 §3.1/§3.4.3; plan §2.1).
# Reads the real AGE PE read-only, scans non-executable sections for 4-byte
# aligned address-taken 32-bit absolute values, and selects the lowest V1 zero-return
# straight-line leaf through 03 facts -> 02 ABI inference -> FunctionTable ->
# 03 codegen. This is not product function discovery/root classification; the
# probe root uses module id/owner 1 as a probe-only AGE main-module assignment.
# It writes only v1_real_leaf.{h,cpp} under ${CMAKE_BINARY_DIR}/gen/v1_real.
if(AGE_ENGINE_REAL_AGE_PRESENT)
    add_executable(age_engine_v1_real_probe_gen
        tools/v1_real_probe_generator.cpp
    )
    target_link_libraries(age_engine_v1_real_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v1_real_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V1_REAL_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v1_real")
    set(AGE_ENGINE_V1_REAL_HEADER "${AGE_ENGINE_V1_REAL_GEN_DIR}/v1_real_leaf.h")
    set(AGE_ENGINE_V1_REAL_SOURCE "${AGE_ENGINE_V1_REAL_GEN_DIR}/v1_real_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V1_REAL_HEADER}" "${AGE_ENGINE_V1_REAL_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v1_real_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V1_REAL_GEN_DIR}"
        DEPENDS age_engine_v1_real_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V1 leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v1_real_probe_gen_files
        DEPENDS "${AGE_ENGINE_V1_REAL_HEADER}" "${AGE_ENGINE_V1_REAL_SOURCE}"
    )

    # Host-compiled real-AGE V1 probe: compiles the generated source and calls
    # the selected symbol. Links only age_engine_contracts (include path); it
    # does not link age_engine_gen, Zydis, or age_engine_core.
    add_executable(age_engine_v1_real_leaf_probe
        tests/v1_real_leaf_probe.cpp
        "${AGE_ENGINE_V1_REAL_HEADER}"
        "${AGE_ENGINE_V1_REAL_SOURCE}"
    )
    add_dependencies(age_engine_v1_real_leaf_probe age_engine_v1_real_probe_gen_files)
    target_include_directories(age_engine_v1_real_leaf_probe PRIVATE
        "${AGE_ENGINE_V1_REAL_GEN_DIR}"
    )
    target_link_libraries(age_engine_v1_real_leaf_probe PRIVATE age_engine_contracts)
    set_target_properties(age_engine_v1_real_leaf_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 simple-frame generator. Unlike the V1 real
    # generator (which scans address-taken candidates), this targets the
    # parent-selected real function EA 0x4CC2D0 through a probe-only root
    # seed: 03 V2 facts -> 02 V2 ABI inference -> FunctionTable -> 03 V2
    # codegen. It writes only v2_real_leaf.{h,cpp} under
    # ${CMAKE_BINARY_DIR}/gen/v2_real. The generated host function is
    # base-first mutable: std::uint8_t* base (unused by this memory-free leaf),
    # then two u32 stack parameters (not guest stack). It uses the header-only
    # div helper src/core/div_helper.h, and does not link the
    # generator/decoder into the host probe.
    add_executable(age_engine_v2_real_probe_gen
        tools/v2_real_arith_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_REAL_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_real")
    set(AGE_ENGINE_V2_REAL_HEADER "${AGE_ENGINE_V2_REAL_GEN_DIR}/v2_real_leaf.h")
    set(AGE_ENGINE_V2_REAL_SOURCE "${AGE_ENGINE_V2_REAL_GEN_DIR}/v2_real_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_REAL_HEADER}" "${AGE_ENGINE_V2_REAL_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_REAL_GEN_DIR}"
        DEPENDS age_engine_v2_real_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 simple-frame leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_REAL_HEADER}" "${AGE_ENGINE_V2_REAL_SOURCE}"
    )

    # Host-compiled real-AGE V2 probe: compiles the generated source and calls
    # base-first lift_fn_1_004cc2d0(nullptr, 0x120,3)/ (nullptr, 0x100,7)
    # (base unused; no guest memory read). Links only age_engine_contracts
    # plus the src include path for the header-only div helper; it does not
    # link age_engine_gen, Zydis, or age_engine_core.
    add_executable(age_engine_v2_real_leaf_probe
        tests/v2_real_arith_probe.cpp
        "${AGE_ENGINE_V2_REAL_HEADER}"
        "${AGE_ENGINE_V2_REAL_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_leaf_probe age_engine_v2_real_probe_gen_files)
    target_include_directories(age_engine_v2_real_leaf_probe PRIVATE
        "${AGE_ENGINE_V2_REAL_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_leaf_probe PRIVATE age_engine_contracts)
    set_target_properties(age_engine_v2_real_leaf_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 memory simple-frame generator. Targets the
    # parent-selected real function EA 0x4E4BD0 through the same kind of
    # probe-only root seed (module/owner 1, OtherAddressTaken backed by the
    # push-offset address-taken evidence at .text:0x4E4CAF): 03 V2 memory
    # facts -> 02 V2 memory ABI inference -> FunctionTable -> 03 V2 memory
    # codegen. It writes only v2_mem_leaf.{h,cpp} under
    # ${CMAKE_BINARY_DIR}/gen/v2_mem. The generated host function is
    # base-first mutable: std::uint8_t* base (host pointer, not a guest
    # parameter), then two u32 stack parameters (not guest stack). It reads
    # general 32-bit guest memory via the header-only base-first mem helper
    # src/core/mem_helper.h, and does not link the generator/decoder into the
    # host probe.
    add_executable(age_engine_v2_real_memory_probe_gen
        tools/v2_real_memory_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_memory_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_memory_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_MEM_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_mem")
    set(AGE_ENGINE_V2_MEM_HEADER "${AGE_ENGINE_V2_MEM_GEN_DIR}/v2_mem_leaf.h")
    set(AGE_ENGINE_V2_MEM_SOURCE "${AGE_ENGINE_V2_MEM_GEN_DIR}/v2_mem_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_MEM_HEADER}" "${AGE_ENGINE_V2_MEM_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_memory_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_MEM_GEN_DIR}"
        DEPENDS age_engine_v2_real_memory_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 memory simple-frame leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_memory_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_MEM_HEADER}" "${AGE_ENGINE_V2_MEM_SOURCE}"
    )

    # Host-compiled real-AGE V2 memory probe: compiles the generated source,
    # initializes the 04 Arena, commits real guest pages, caches the arena
    # base locally and passes it to the generated function, prepares the
    # two-level pointer data and calls the generated function. Unlike the
    # V1/V2 arithmetic probes it links age_engine_core (for Arena); it still
    # does not link age_engine_gen or Zydis.
    add_executable(age_engine_v2_real_memory_probe
        tests/v2_real_memory_probe.cpp
        "${AGE_ENGINE_V2_MEM_HEADER}"
        "${AGE_ENGINE_V2_MEM_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_memory_probe age_engine_v2_real_memory_probe_gen_files)
    target_include_directories(age_engine_v2_real_memory_probe PRIVATE
        "${AGE_ENGINE_V2_MEM_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_memory_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v2_real_memory_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 memory getter generator. Targets the parent-
    # selected real function EA 0x4D7090 through a probe-only root seed
    # (module/owner 1, OtherAddressTaken as a placeholder only; the target has
    # direct-call evidence at .text:0x4D7650 and is NOT address-taken): 03 V2
    # memory facts -> 02 V2 memory ABI inference (1xI32 stack param) -> 03 V2
    # memory codegen. It writes only v2_getter_leaf.{h,cpp} under
    # ${CMAKE_BINARY_DIR}/gen/v2_getter. The generated host function is
    # base-first mutable: std::uint8_t* base (host pointer, not a guest
    # parameter), then one u32 stack parameter. It reads the 32-bit pointer via
    # rd32(base, ea) and the movzx byte via rd8(base, ea) from header-only
    # src/core/mem_helper.h, and does not link the generator/decoder into the
    # host probe.
    add_executable(age_engine_v2_real_getter_probe_gen
        tools/v2_real_getter_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_getter_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_getter_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_GETTER_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_getter")
    set(AGE_ENGINE_V2_GETTER_HEADER "${AGE_ENGINE_V2_GETTER_GEN_DIR}/v2_getter_leaf.h")
    set(AGE_ENGINE_V2_GETTER_SOURCE "${AGE_ENGINE_V2_GETTER_GEN_DIR}/v2_getter_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_GETTER_HEADER}" "${AGE_ENGINE_V2_GETTER_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_getter_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_GETTER_GEN_DIR}"
        DEPENDS age_engine_v2_real_getter_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 memory getter probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_getter_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_GETTER_HEADER}" "${AGE_ENGINE_V2_GETTER_SOURCE}"
    )

    # Host-compiled real-AGE V2 memory getter probe: compiles the generated
    # source, initializes the 04 Arena, commits a real guest page, caches the
    # arena base locally and passes it to the generated function, prepares
    # a0 -> [a0] -> block and the block+4 byte, then calls
    # lift_fn_1_004d7090(base, a0). It links age_engine_core (Arena); it does
    # not link age_engine_gen or Zydis.
    add_executable(age_engine_v2_real_getter_probe
        tests/v2_real_getter_probe.cpp
        "${AGE_ENGINE_V2_GETTER_HEADER}"
        "${AGE_ENGINE_V2_GETTER_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_getter_probe age_engine_v2_real_getter_probe_gen_files)
    target_include_directories(age_engine_v2_real_getter_probe PRIVATE
        "${AGE_ENGINE_V2_GETTER_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_getter_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v2_real_getter_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V3 CFG compare generator. Targets the parent-selected
    # real function EA 0x401000 (length-limited signed comparator at .text
    # start, NOT memcpy/Entry) through a probe-only root seed (direct call
    # evidence at .text:0x401584; OtherAddressTaken is a placeholder only):
    # 03 V3 CFG facts -> 02 V3 ABI inference -> FunctionTable -> 03 V3 CFG
    # codegen. It writes only v3_compare_leaf.{h,cpp} under
    # ${CMAKE_BINARY_DIR}/gen/v3_compare.
    add_executable(age_engine_v3_real_compare_probe_gen
        tools/v3_real_compare_probe_generator.cpp
    )
    target_link_libraries(age_engine_v3_real_compare_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v3_real_compare_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V3_COMPARE_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v3_compare")
    set(AGE_ENGINE_V3_COMPARE_HEADER "${AGE_ENGINE_V3_COMPARE_GEN_DIR}/v3_compare_leaf.h")
    set(AGE_ENGINE_V3_COMPARE_SOURCE "${AGE_ENGINE_V3_COMPARE_GEN_DIR}/v3_compare_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V3_COMPARE_HEADER}" "${AGE_ENGINE_V3_COMPARE_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v3_real_compare_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V3_COMPARE_GEN_DIR}"
        DEPENDS age_engine_v3_real_compare_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V3 CFG compare probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v3_real_compare_probe_gen_files
        DEPENDS "${AGE_ENGINE_V3_COMPARE_HEADER}" "${AGE_ENGINE_V3_COMPARE_SOURCE}"
    )

    # Host-compiled real-AGE V3 compare probe: compiles the generated source,
    # initializes the 04 Arena, commits a real guest page, caches the arena
    # base locally and passes it to the generated function, prepares arrays
    # and calls lift_fn_1_00401000(base, a0, a1, a2). It links age_engine_core
    # (Arena); it does not link age_engine_gen or Zydis.
    add_executable(age_engine_v3_real_compare_probe
        tests/v3_real_compare_probe.cpp
        "${AGE_ENGINE_V3_COMPARE_HEADER}"
        "${AGE_ENGINE_V3_COMPARE_SOURCE}"
    )
    add_dependencies(age_engine_v3_real_compare_probe age_engine_v3_real_compare_probe_gen_files)
    target_include_directories(age_engine_v3_real_compare_probe PRIVATE
        "${AGE_ENGINE_V3_COMPARE_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v3_real_compare_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v3_real_compare_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 flag straight-line generator. Targets the
    # parent-selected real function EA 0x4D9AA0 (27-byte body; not Entry/Export,
    # no direct call) through a probe-only root seed (module/owner 1,
    # OtherAddressTaken backed by the address-taken evidence at
    # .text:0x4D9B85 push 0x004D9AA0): 03 analyze_v2_flag_facts -> 02
    # infer_v2_flag_abi_from_facts -> FunctionTable -> 03
    # generate_v2_flag_function. It writes only v2_flag_compare_leaf.{h,cpp}
    # under ${CMAKE_BINARY_DIR}/gen/v2_flag_compare. The generated host
    # function is base-first mutable: std::uint8_t* base (host pointer, not a
    # guest parameter), then two u32 stack parameters. Read-only 32-bit guest
    # memory uses the header-only base-first mem helper; CF is materialized
    # only for the sbb consumer; lea is arithmetic.
    add_executable(age_engine_v2_real_flag_compare_probe_gen
        tools/v2_real_flag_compare_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_flag_compare_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_flag_compare_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_FLAG_COMPARE_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_flag_compare")
    set(AGE_ENGINE_V2_FLAG_COMPARE_HEADER "${AGE_ENGINE_V2_FLAG_COMPARE_GEN_DIR}/v2_flag_compare_leaf.h")
    set(AGE_ENGINE_V2_FLAG_COMPARE_SOURCE "${AGE_ENGINE_V2_FLAG_COMPARE_GEN_DIR}/v2_flag_compare_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_FLAG_COMPARE_HEADER}" "${AGE_ENGINE_V2_FLAG_COMPARE_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_flag_compare_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_FLAG_COMPARE_GEN_DIR}"
        DEPENDS age_engine_v2_real_flag_compare_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 flag straight-line leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_flag_compare_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_FLAG_COMPARE_HEADER}" "${AGE_ENGINE_V2_FLAG_COMPARE_SOURCE}"
    )

    # Host-compiled real-AGE V2 flag probe: compiles the generated source,
    # initializes the 04 Arena, commits a real guest page, caches the arena
    # base locally and passes it as the first host argument, prepares two-level
    # pointer data and calls lift_fn_1_004d9aa0(base, a0, a1). It links
    # age_engine_core (Arena) + header-only mem helper include path; it does
    # not link age_engine_gen or Zydis.
    add_executable(age_engine_v2_real_flag_compare_probe
        tests/v2_real_flag_compare_probe.cpp
        "${AGE_ENGINE_V2_FLAG_COMPARE_HEADER}"
        "${AGE_ENGINE_V2_FLAG_COMPARE_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_flag_compare_probe age_engine_v2_real_flag_compare_probe_gen_files)
    target_include_directories(age_engine_v2_real_flag_compare_probe PRIVATE
        "${AGE_ENGINE_V2_FLAG_COMPARE_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_flag_compare_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v2_real_flag_compare_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 I64 straight-line generator. Targets the
    # parent-selected real function EA 0x4D7100 (actual body 135 = 0x87 bytes;
    # parent text said ~0x86 = 134, but the ret is at 0x4D7186; not
    # Entry/Export) through a probe-only root seed (module/owner 1,
    # OtherAddressTaken is a PLACEHOLDER only, not an address-taken fact):
    # 03 analyze_v2_i64_facts -> 02 infer_v2_i64_abi_from_facts ->
    # FunctionTable -> 03 generate_v2_i64_function. It writes only
    # v2_i64_leaf.{h,cpp} under ${CMAKE_BINARY_DIR}/gen/v2_i64. The generated
    # host function is base-first and returns the guest EDX:EAX pair as host
    # u64: u64 lift_fn_...(std::uint8_t* base, u32 a0). It also verifies
    # the direct-caller bytes at .text:0x4D7674/0x4D767A/0x4D767D as
    # return-value evidence (EAX and EDX are both stored by the caller).
    add_executable(age_engine_v2_real_i64_probe_gen
        tools/v2_real_i64_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_i64_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_i64_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_I64_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_i64")
    set(AGE_ENGINE_V2_I64_HEADER "${AGE_ENGINE_V2_I64_GEN_DIR}/v2_i64_leaf.h")
    set(AGE_ENGINE_V2_I64_SOURCE "${AGE_ENGINE_V2_I64_GEN_DIR}/v2_i64_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_I64_HEADER}" "${AGE_ENGINE_V2_I64_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_i64_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_I64_GEN_DIR}"
        DEPENDS age_engine_v2_real_i64_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 I64 straight-line leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_i64_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_I64_HEADER}" "${AGE_ENGINE_V2_I64_SOURCE}"
    )

    # Host-compiled real-AGE V2 I64 probe: compiles the generated source,
    # initializes the 04 Arena, commits a real guest page, caches the arena
    # base locally and passes it as the first host argument, prepares two-level
    # pointer data and calls lift_fn_1_004d7100(base, a0), asserting hand-
    # computed EDX:EAX/I64 results. It links age_engine_core (Arena) + the
    # header-only mem helper include path; it does not link age_engine_gen or
    # Zydis.
    add_executable(age_engine_v2_real_i64_probe
        tests/v2_real_i64_probe.cpp
        "${AGE_ENGINE_V2_I64_HEADER}"
        "${AGE_ENGINE_V2_I64_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_i64_probe age_engine_v2_real_i64_probe_gen_files)
    target_include_directories(age_engine_v2_real_i64_probe PRIVATE
        "${AGE_ENGINE_V2_I64_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_i64_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v2_real_i64_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 memory+shift straight-line generator. Targets the
    # parent-selected real function EA 0x4D7190 (41-byte body; not Entry/Export)
    # through a probe-only root seed (module/owner 1, OtherAddressTaken is a
    # PLACEHOLDER only, not an address-taken fact). The direct call at
    # .text:0x4D7680 is seed/identity evidence only: 03
    # analyze_v2_shift_facts -> 02 infer_v2_shift_abi_from_facts ->
    # FunctionTable -> 03 generate_v2_shift_function. It writes only
    # v2_shift_leaf.{h,cpp} under ${CMAKE_BINARY_DIR}/gen/v2_shift. The
    # generated host function is base-first and returns I32/EAX:
    # u32 lift_fn_...(std::uint8_t* base, u32 a0). shl r32,imm8 uses the
    # x86 count mask; flags are facts only; read-only 32/8-bit guest memory
    # uses the header-only base-first mem helper.
    add_executable(age_engine_v2_real_shift_probe_gen
        tools/v2_real_shift_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_shift_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_shift_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_SHIFT_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_shift")
    set(AGE_ENGINE_V2_SHIFT_HEADER "${AGE_ENGINE_V2_SHIFT_GEN_DIR}/v2_shift_leaf.h")
    set(AGE_ENGINE_V2_SHIFT_SOURCE "${AGE_ENGINE_V2_SHIFT_GEN_DIR}/v2_shift_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_SHIFT_HEADER}" "${AGE_ENGINE_V2_SHIFT_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_shift_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_SHIFT_GEN_DIR}"
        DEPENDS age_engine_v2_real_shift_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 memory+shift straight-line leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_shift_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_SHIFT_HEADER}" "${AGE_ENGINE_V2_SHIFT_SOURCE}"
    )

    # Host-compiled real-AGE V2 memory+shift probe: compiles the generated
    # source, initializes the 04 Arena, commits a real guest page, caches the
    # arena base locally and passes it as the first host argument, prepares
    # two-level pointer data and calls lift_fn_1_004d7190(base, a0), asserting
    # hand-computed I32/EAX results. It links age_engine_core (Arena) + the
    # header-only mem helper include path; it does not link age_engine_gen or
    # Zydis.
    add_executable(age_engine_v2_real_shift_probe
        tests/v2_real_shift_probe.cpp
        "${AGE_ENGINE_V2_SHIFT_HEADER}"
        "${AGE_ENGINE_V2_SHIFT_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_shift_probe age_engine_v2_real_shift_probe_gen_files)
    target_include_directories(age_engine_v2_real_shift_probe PRIVATE
        "${AGE_ENGINE_V2_SHIFT_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_shift_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v2_real_shift_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 FP leaf generator (module 09 first probe slice).
    # Targets the parent-selected real function EA 0x4D9E30 (24-byte body,
    # range [0x4D9E30,0x4D9E48), ret at 0x4D9E47; not Entry/Export) through a
    # probe-only root seed (module/owner 1, OtherAddressTaken is a PLACEHOLDER
    # only, not an address-taken fact). The real bytes contain `and eax,
    # 0xBF800000` (25 00 00 80 BF), not the `.c` misprint 0x80000000, and
    # `fld dword [ebp+8]`; the direct calls at .text:0x4DD56D/0x4DD937 are
    # seed/identity evidence only. The pipeline is 03 analyze_v2_fp_facts ->
    # 02 infer_v2_fp_abi_from_facts -> FunctionTable -> 03
    # generate_v2_fp_function; it writes only v2_fp_leaf.{h,cpp} under
    # ${CMAKE_BINARY_DIR}/gen/v2_fp. The generated host function is base-first
    # and returns host double: double lift_fn_...(std::uint8_t* base,
    # u32 a0); guest ST0 is mapped to host double, the arg-slot write is a
    # local, and no guest memory/helper/fenv/07 fault bridge is used.
    add_executable(age_engine_v2_real_fp_probe_gen
        tools/v2_real_fp_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_fp_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_fp_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_FP_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_fp")
    set(AGE_ENGINE_V2_FP_HEADER "${AGE_ENGINE_V2_FP_GEN_DIR}/v2_fp_leaf.h")
    set(AGE_ENGINE_V2_FP_SOURCE "${AGE_ENGINE_V2_FP_GEN_DIR}/v2_fp_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_FP_HEADER}" "${AGE_ENGINE_V2_FP_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_fp_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_FP_GEN_DIR}"
        DEPENDS age_engine_v2_real_fp_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 FP leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_fp_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_FP_HEADER}" "${AGE_ENGINE_V2_FP_SOURCE}"
    )

    # Host-compiled real-AGE V2 FP probe: compiles the generated source and
    # calls lift_fn_1_004d9e30(nullptr, a0), asserting hand-computed host
    # double results. The target reads no guest memory; links only
    # age_engine_contracts plus the generated source and its include dir. It
    # does not link age_engine_gen, Zydis, or age_engine_core.
    add_executable(age_engine_v2_real_fp_probe
        tests/v2_real_fp_probe.cpp
        "${AGE_ENGINE_V2_FP_HEADER}"
        "${AGE_ENGINE_V2_FP_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_fp_probe age_engine_v2_real_fp_probe_gen_files)
    target_include_directories(age_engine_v2_real_fp_probe PRIVATE
        "${AGE_ENGINE_V2_FP_GEN_DIR}"
    )
    target_link_libraries(age_engine_v2_real_fp_probe PRIVATE age_engine_contracts)
    set_target_properties(age_engine_v2_real_fp_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 write/zeroing leaf generator. Targets the
    # parent-selected real function EA 0x4D88B0 (21-byte body; not Entry/
    # Export, no address-taken evidence) through a probe-only root seed
    # (module/owner 1, OtherAddressTaken is a PLACEHOLDER only): the direct
    # calls at .text:0x48CA3D and .text:0x48D09A are seed/identity evidence
    # only. Pipeline: 03 analyze_v2_write_facts -> 02
    # infer_v2_write_abi_from_facts -> FunctionTable -> 03
    # generate_v2_write_function. It writes only v2_write_leaf.{h,cpp} under
    # ${CMAKE_BINARY_DIR}/gen/v2_write. The generated host function is
    # base-first with a mutable base: u32 lift_fn_...(std::uint8_t* base, u32
    # a0); it zeroes 16 bytes at a0 through age::engine::mem::wr32 and returns
    # EAX=0. It does not link the generator/decoder into the host probe.
    add_executable(age_engine_v2_real_write_probe_gen
        tools/v2_real_write_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_write_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_write_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_WRITE_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_write")
    set(AGE_ENGINE_V2_WRITE_HEADER "${AGE_ENGINE_V2_WRITE_GEN_DIR}/v2_write_leaf.h")
    set(AGE_ENGINE_V2_WRITE_SOURCE "${AGE_ENGINE_V2_WRITE_GEN_DIR}/v2_write_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_WRITE_HEADER}" "${AGE_ENGINE_V2_WRITE_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_write_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_WRITE_GEN_DIR}"
        DEPENDS age_engine_v2_real_write_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 write/zeroing leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_write_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_WRITE_HEADER}" "${AGE_ENGINE_V2_WRITE_SOURCE}"
    )

    # Host-compiled real-AGE V2 write probe: compiles the generated source,
    # initializes the 04 Arena, commits a real guest page, caches the mutable
    # arena base locally, pre-fills guest memory with non-zero patterns and
    # calls lift_fn_1_004d88b0(base, a0) for two groups (interior and
    # page-end boundary), asserting return 0 and the 16 zeroed bytes. It links
    # age_engine_core (Arena) + the header-only mem helper include; it does
    # not link age_engine_gen or Zydis.
    add_executable(age_engine_v2_real_write_probe
        tests/v2_real_write_probe.cpp
        "${AGE_ENGINE_V2_WRITE_HEADER}"
        "${AGE_ENGINE_V2_WRITE_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_write_probe age_engine_v2_real_write_probe_gen_files)
    target_include_directories(age_engine_v2_real_write_probe PRIVATE
        "${AGE_ENGINE_V2_WRITE_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_write_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v2_real_write_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 write/read (stdcall copy) leaf generator. Targets
    # the parent-selected real function EA 0x4D1820 (20-byte body; retn 8 at
    # 0x4D1831; not Entry/Export) through a probe-only root seed (module/owner
    # 1). The target has verified data address-taken evidence .data:0x52F318
    # (RVA 0x12F318) = dd offset 0x4D1820; OtherAddressTaken is still only a
    # probe-only seed, not a final root classification or product discovery.
    # Pipeline: 03 analyze_v2_write_read_facts -> 02
    # infer_v2_write_read_abi_from_facts -> FunctionTable -> 03
    # generate_v2_write_read_function. It writes only
    # v2_stdcall_leaf.{h,cpp} under ${CMAKE_BINARY_DIR}/gen/v2_stdcall. The
    # generated host function is base-first with a mutable base and two guest
    # args: u32 lift_fn_...(std::uint8_t* base, u32 a0, u32 a1); it reads
    # *(u32*)(a0+0x0C) through age::engine::mem::rd32, writes it through
    # age::engine::mem::wr32 to a1, and returns EAX=0. The inferred ABI has
    # CleanupOwner::Callee / ret_imm_bytes 8 (stdcall) as guest ABI/function
    # table metadata only; no guest stack operation is generated (no 05 stack).
    add_executable(age_engine_v2_real_stdcall_probe_gen
        tools/v2_real_stdcall_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_stdcall_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_stdcall_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_STDCALL_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_stdcall")
    set(AGE_ENGINE_V2_STDCALL_HEADER "${AGE_ENGINE_V2_STDCALL_GEN_DIR}/v2_stdcall_leaf.h")
    set(AGE_ENGINE_V2_STDCALL_SOURCE "${AGE_ENGINE_V2_STDCALL_GEN_DIR}/v2_stdcall_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_STDCALL_HEADER}" "${AGE_ENGINE_V2_STDCALL_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_stdcall_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_STDCALL_GEN_DIR}"
        DEPENDS age_engine_v2_real_stdcall_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 write-read stdcall copy leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_stdcall_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_STDCALL_HEADER}" "${AGE_ENGINE_V2_STDCALL_SOURCE}"
    )

    # Host-compiled real-AGE V2 write/read (stdcall copy) probe: compiles the
    # generated source, initializes the 04 Arena, commits a real guest page,
    # caches the mutable arena base locally, prepares a0+0x0C source values and
    # a1 destinations, and calls lift_fn_1_004d1820(base, a0, a1) for two
    # groups (0x11223344 interior, 0xFFFFFFFF with a0+0x0C at the page end),
    # asserting return 0 and the destination u32. It links age_engine_core
    # (Arena) + the header-only mem helper include; it does not link
    # age_engine_gen or Zydis.
    add_executable(age_engine_v2_real_stdcall_probe
        tests/v2_real_stdcall_probe.cpp
        "${AGE_ENGINE_V2_STDCALL_HEADER}"
        "${AGE_ENGINE_V2_STDCALL_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_stdcall_probe age_engine_v2_real_stdcall_probe_gen_files)
    target_include_directories(age_engine_v2_real_stdcall_probe PRIVATE
        "${AGE_ENGINE_V2_STDCALL_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_stdcall_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v2_real_stdcall_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 thiscall straight-line leaf generator. Targets
    # the parent-selected real function EA 0x4D49E0 (25-byte body; retn 8 at
    # 0x4D49F6; not Entry/Export) through a probe-only root seed (module/owner
    # 1, OtherAddressTaken placeholder). The target has verified direct call
    # evidence .text:0x4D5061 and .text:0x4D518A (E8 rel32 -> 0x4D49E0); this
    # is seed/identity evidence only, not a final root classification or
    # product discovery. Pipeline: 03 analyze_v2_this_facts -> 02
    # infer_v2_this_abi_from_facts -> FunctionTable -> 03
    # generate_v2_this_function. It writes only v2_thiscall_leaf.{h,cpp} under
    # ${CMAKE_BINARY_DIR}/gen/v2_thiscall. The generated host function is
    # base-first with a mutable base, the guest ECX this pointer as the next
    # host parameter, and two guest stack args: u32
    # lift_fn_...(std::uint8_t* base, u32 this_ptr, u32 a0, u32 a1); it writes
    # a0/a1 to this+0x150/this+0x154 through age::engine::mem::wr32 and returns
    # EAX=a0. The inferred ABI has this_loc=Register ECX (this_unused=false),
    # CleanupOwner::Callee / ret_imm_bytes 8 (thiscall) as guest ABI/function-
    # table metadata only; no guest stack operation is generated (no 05 stack).
    add_executable(age_engine_v2_real_thiscall_probe_gen
        tools/v2_real_thiscall_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_thiscall_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_thiscall_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_THISCALL_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_thiscall")
    set(AGE_ENGINE_V2_THISCALL_HEADER "${AGE_ENGINE_V2_THISCALL_GEN_DIR}/v2_thiscall_leaf.h")
    set(AGE_ENGINE_V2_THISCALL_SOURCE "${AGE_ENGINE_V2_THISCALL_GEN_DIR}/v2_thiscall_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_THISCALL_HEADER}" "${AGE_ENGINE_V2_THISCALL_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_thiscall_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_THISCALL_GEN_DIR}"
        DEPENDS age_engine_v2_real_thiscall_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 thiscall setter leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_thiscall_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_THISCALL_HEADER}" "${AGE_ENGINE_V2_THISCALL_SOURCE}"
    )

    # Host-compiled real-AGE V2 thiscall probe: compiles the generated source,
    # initializes the 04 Arena, commits a real guest page, caches the mutable
    # arena base locally, prepares a guest this object, and calls
    # lift_fn_1_004d49e0(base, this_ptr, a0, a1) for two groups (0x11223344 /
    # 0x55667788 interior, 0xFFFFFFFF / 0x80000000 with this+0x154 at the page
    # end), asserting the fields and return a0. It links age_engine_core
    # (Arena) + the header-only mem helper include; it does not link
    # age_engine_gen or Zydis.
    add_executable(age_engine_v2_real_thiscall_probe
        tests/v2_real_thiscall_probe.cpp
        "${AGE_ENGINE_V2_THISCALL_HEADER}"
        "${AGE_ENGINE_V2_THISCALL_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_thiscall_probe age_engine_v2_real_thiscall_probe_gen_files)
    target_include_directories(age_engine_v2_real_thiscall_probe PRIVATE
        "${AGE_ENGINE_V2_THISCALL_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v2_real_thiscall_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v2_real_thiscall_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 fastcall frameless CFG leaf generator. Targets
    # the parent-selected real function EA 0x4E2FD0 (18-byte body; plain ret at
    # 0x4E2FE1; not Entry/Export) through a probe-only root seed (module/owner
    # 1, OtherAddressTaken placeholder). Direct call evidence .text:0x4E3092
    # and .text:0x4E3184 (E8 rel32 -> 0x4E2FD0) is seed/identity evidence
    # only, not a final root classification or product discovery. Pipeline:
    # 03 analyze_v2_fastcall_facts -> 02 infer_v2_fastcall_abi_from_facts ->
    # FunctionTable -> 03 generate_v2_fastcall_function. It writes only
    # v2_fastcall_leaf.{h,cpp} under ${CMAKE_BINARY_DIR}/gen/v2_fastcall. The
    # inferred ABI is one I32 ECX fastcall register parameter (is_this=false,
    # this_unused=true, no this_loc), Caller/0, I32/EAX; the target is
    # frameless (no EBP frame/stack) with a popcount loop and ZF flags.
    add_executable(age_engine_v2_real_fastcall_probe_gen
        tools/v2_real_fastcall_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_fastcall_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_fastcall_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_FASTCALL_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_fastcall")
    set(AGE_ENGINE_V2_FASTCALL_HEADER "${AGE_ENGINE_V2_FASTCALL_GEN_DIR}/v2_fastcall_leaf.h")
    set(AGE_ENGINE_V2_FASTCALL_SOURCE "${AGE_ENGINE_V2_FASTCALL_GEN_DIR}/v2_fastcall_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_FASTCALL_HEADER}" "${AGE_ENGINE_V2_FASTCALL_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_fastcall_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_FASTCALL_GEN_DIR}"
        DEPENDS age_engine_v2_real_fastcall_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 fastcall frameless CFG leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_fastcall_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_FASTCALL_HEADER}" "${AGE_ENGINE_V2_FASTCALL_SOURCE}"
    )

    # Host-compiled real-AGE V2 fastcall probe: compiles the generated source
    # and calls lift_fn_1_004e2fd0(nullptr, a0) (no memory target; base is
    # unused) for hand-computed popcount values. It links only
    # age_engine_contracts plus the generated source and its include dir; it
    # does not link age_engine_gen, Zydis, or age_engine_core.
    add_executable(age_engine_v2_real_fastcall_probe
        tests/v2_real_fastcall_probe.cpp
        "${AGE_ENGINE_V2_FASTCALL_HEADER}"
        "${AGE_ENGINE_V2_FASTCALL_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_fastcall_probe age_engine_v2_real_fastcall_probe_gen_files)
    target_include_directories(age_engine_v2_real_fastcall_probe PRIVATE
        "${AGE_ENGINE_V2_FASTCALL_GEN_DIR}"
    )
    target_link_libraries(age_engine_v2_real_fastcall_probe PRIVATE age_engine_contracts)
    set_target_properties(age_engine_v2_real_fastcall_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # Probe-only real-AGE V2 bit-length frameless CFG leaf generator. Targets
    # the parent-selected real function EA 0x4E4810 (12-byte body; plain ret at
    # 0x4E481B; not Entry/Export) through a probe-only root seed (module/owner
    # 1, OtherAddressTaken placeholder). Direct call evidence .text:0x4E3054,
    # 0x4E3287, 0x4E5E24, 0x4E5E47, 0x4E623E and 0x4E6256 (E8 rel32 ->
    # 0x4E4810) is seed/identity evidence only, not a final root classification
    # or product discovery. Pipeline: 03 analyze_v2_fastcall_facts -> 02
    # infer_v2_fastcall_abi_from_facts -> FunctionTable -> 03
    # generate_v2_fastcall_function. It writes only v2_bitlength_leaf.{h,cpp}
    # under ${CMAKE_BINARY_DIR}/gen/v2_bitlength. It reuses the single-ECX
    # frameless CFG scope and adds `inc r32` (u32 + 1; INC writes ZF but leaves
    # CF unchanged). The inferred ABI is one I32 ECX fastcall register
    # parameter (is_this=false, this_unused=false, no this_loc), Caller/0,
    # I32/EAX, writes EAX+ECX.
    add_executable(age_engine_v2_real_bitlength_probe_gen
        tools/v2_real_bitlength_probe_generator.cpp
    )
    target_link_libraries(age_engine_v2_real_bitlength_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v2_real_bitlength_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V2_BITLENGTH_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v2_bitlength")
    set(AGE_ENGINE_V2_BITLENGTH_HEADER "${AGE_ENGINE_V2_BITLENGTH_GEN_DIR}/v2_bitlength_leaf.h")
    set(AGE_ENGINE_V2_BITLENGTH_SOURCE "${AGE_ENGINE_V2_BITLENGTH_GEN_DIR}/v2_bitlength_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V2_BITLENGTH_HEADER}" "${AGE_ENGINE_V2_BITLENGTH_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v2_real_bitlength_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V2_BITLENGTH_GEN_DIR}"
        DEPENDS age_engine_v2_real_bitlength_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE V2 bit-length frameless CFG leaf probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v2_real_bitlength_probe_gen_files
        DEPENDS "${AGE_ENGINE_V2_BITLENGTH_HEADER}" "${AGE_ENGINE_V2_BITLENGTH_SOURCE}"
    )

    # Host-compiled real-AGE V2 bit-length probe: compiles the generated source
    # and calls lift_fn_1_004e4810(nullptr, a0) (no memory target; base is
    # unused) for hand-computed bit-length values. It links only
    # age_engine_contracts plus the generated source and its include dir; it
    # does not link age_engine_gen, Zydis, or age_engine_core.
    add_executable(age_engine_v2_real_bitlength_probe
        tests/v2_real_bitlength_probe.cpp
        "${AGE_ENGINE_V2_BITLENGTH_HEADER}"
        "${AGE_ENGINE_V2_BITLENGTH_SOURCE}"
    )
    add_dependencies(age_engine_v2_real_bitlength_probe age_engine_v2_real_bitlength_probe_gen_files)
    target_include_directories(age_engine_v2_real_bitlength_probe PRIVATE
        "${AGE_ENGINE_V2_BITLENGTH_GEN_DIR}"
    )
    target_link_libraries(age_engine_v2_real_bitlength_probe PRIVATE age_engine_contracts)
    set_target_properties(age_engine_v2_real_bitlength_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    # P5 real-AGE thiscall string-search probe: targets the parent-selected
    # real function EA 0x476970 (not Entry/Export; thunk 0x4769F0 is seed
    # evidence only). The pipeline uses the shared P5 body/ABI layer:
    # analyze_function -> AbiEvidence + make_shared_cfg_abi_policy ->
    # infer_guest_abi -> FunctionTable -> lower_guest_abi -> CfgEmitter. It
    # writes only v5_thiscall_search_leaf.{h,cpp} under
    # ${CMAKE_BINARY_DIR}/gen/v5_thiscall_search. The host signature is
    # u32 lift_fn_1_00476970(std::uint8_t* base, u32 this_ptr, u32 a0).
    add_executable(age_engine_v5_real_thiscall_search_probe_gen
        tools/v5_real_thiscall_search_probe_generator.cpp
    )
    target_link_libraries(age_engine_v5_real_thiscall_search_probe_gen PRIVATE age_engine_gen)
    set_target_properties(age_engine_v5_real_thiscall_search_probe_gen PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(AGE_ENGINE_V5_THISCALL_SEARCH_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v5_thiscall_search")
    set(AGE_ENGINE_V5_THISCALL_SEARCH_HEADER "${AGE_ENGINE_V5_THISCALL_SEARCH_GEN_DIR}/v5_thiscall_search_leaf.h")
    set(AGE_ENGINE_V5_THISCALL_SEARCH_SOURCE "${AGE_ENGINE_V5_THISCALL_SEARCH_GEN_DIR}/v5_thiscall_search_leaf.cpp")
    add_custom_command(
        OUTPUT "${AGE_ENGINE_V5_THISCALL_SEARCH_HEADER}" "${AGE_ENGINE_V5_THISCALL_SEARCH_SOURCE}"
        COMMAND $<TARGET_FILE:age_engine_v5_real_thiscall_search_probe_gen>
                "${AGE_ENGINE_REAL_AGE_PATH}" "${AGE_ENGINE_V5_THISCALL_SEARCH_GEN_DIR}"
        DEPENDS age_engine_v5_real_thiscall_search_probe_gen "${AGE_ENGINE_REAL_AGE_PATH}"
        COMMENT "Generating real-AGE P5 thiscall string-search probe header/source"
        VERBATIM
    )
    add_custom_target(age_engine_v5_real_thiscall_search_probe_gen_files
        DEPENDS "${AGE_ENGINE_V5_THISCALL_SEARCH_HEADER}" "${AGE_ENGINE_V5_THISCALL_SEARCH_SOURCE}"
    )

    # Host-compiled real-AGE P5 probe: compiles the generated source,
    # initializes the 04 Arena, commits a real guest page, caches the mutable
    # arena base locally, prepares object/table/string data (host test setup
    # only) and calls lift_fn_1_00476970(base, this_ptr, a0). It links
    # age_engine_core (Arena); it does not link age_engine_gen or Zydis.
    add_executable(age_engine_v5_real_thiscall_search_probe
        tests/v5_real_thiscall_search_probe.cpp
        "${AGE_ENGINE_V5_THISCALL_SEARCH_HEADER}"
        "${AGE_ENGINE_V5_THISCALL_SEARCH_SOURCE}"
    )
    add_dependencies(age_engine_v5_real_thiscall_search_probe age_engine_v5_real_thiscall_search_probe_gen_files)
    target_include_directories(age_engine_v5_real_thiscall_search_probe PRIVATE
        "${AGE_ENGINE_V5_THISCALL_SEARCH_GEN_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(age_engine_v5_real_thiscall_search_probe PRIVATE age_engine_core)
    set_target_properties(age_engine_v5_real_thiscall_search_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()

set(AGE_ENGINE_V1_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v1")
set(AGE_ENGINE_V1_HEADER "${AGE_ENGINE_V1_GEN_DIR}/v1_leaf.h")
set(AGE_ENGINE_V1_SOURCE "${AGE_ENGINE_V1_GEN_DIR}/v1_leaf.cpp")
add_custom_command(
    OUTPUT "${AGE_ENGINE_V1_HEADER}" "${AGE_ENGINE_V1_SOURCE}"
    COMMAND $<TARGET_FILE:age_engine_v1_probe_gen> "${AGE_ENGINE_V1_GEN_DIR}"
    DEPENDS age_engine_v1_probe_gen
    COMMENT "Generating V1 leaf probe header/source"
    VERBATIM
)
add_custom_target(age_engine_v1_probe_gen_files
    DEPENDS "${AGE_ENGINE_V1_HEADER}" "${AGE_ENGINE_V1_SOURCE}"
)

# Host-compiled V1 probe: compiles the generated source and calls the
# generated function. Links only age_engine_contracts (include path); it does
# not link age_engine_gen, Zydis, or age_engine_core.
add_executable(age_engine_v1_leaf_probe
    tests/v1_leaf_probe.cpp
    "${AGE_ENGINE_V1_HEADER}"
    "${AGE_ENGINE_V1_SOURCE}"
)
add_dependencies(age_engine_v1_leaf_probe age_engine_v1_probe_gen_files)
target_include_directories(age_engine_v1_leaf_probe PRIVATE
    "${AGE_ENGINE_V1_GEN_DIR}"
)
target_link_libraries(age_engine_v1_leaf_probe PRIVATE age_engine_contracts)
set_target_properties(age_engine_v1_leaf_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 05 R0 probe: run_on_guest_stack + win64 HostStackSwitch. Runs the
# synthetic V1 generated function (lift_fn_65535_70001000) as a typed host
# thunk on the 05 arena stack. Links age_engine_core + the existing synthetic
# V1 generated source only; does not link age_engine_gen/Zydis and reads no
# real AGE asset. Not a WinMain/entry/startup implementation.
add_executable(age_engine_run_on_guest_stack_probe
    tests/run_on_guest_stack_probe.cpp
    "${AGE_ENGINE_V1_HEADER}"
    "${AGE_ENGINE_V1_SOURCE}"
)
add_dependencies(age_engine_run_on_guest_stack_probe age_engine_v1_probe_gen_files)
target_include_directories(age_engine_run_on_guest_stack_probe PRIVATE
    "${AGE_ENGINE_V1_GEN_DIR}"
)
target_link_libraries(age_engine_run_on_guest_stack_probe PRIVATE age_engine_core)
set_target_properties(age_engine_run_on_guest_stack_probe PROPERTIES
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

# Module 12 synthetic V3 CFG SAR-ZF probe pipeline (design 03 V3 closed
# scope). SYNTHETIC fixture; not AGE.EXE; unrelated to any real AGE function;
# no real AGE bytes/pin/function discovery. Build-time generator: in-memory
# fixture bytes -> 03 analyze_v3_cfg_facts -> 02 infer_v3_cfg_abi_from_facts
# -> FunctionTable -> 03 generate_v3_cfg_function. It writes only
# v3_sar_leaf.{h,cpp} under ${CMAKE_BINARY_DIR}/gen/v3_sar.
add_executable(age_engine_v3_cfg_sar_probe_gen
    tools/v3_cfg_sar_probe_generator.cpp
)
target_link_libraries(age_engine_v3_cfg_sar_probe_gen PRIVATE age_engine_gen)
set_target_properties(age_engine_v3_cfg_sar_probe_gen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

set(AGE_ENGINE_V3_SAR_GEN_DIR "${CMAKE_BINARY_DIR}/gen/v3_sar")
set(AGE_ENGINE_V3_SAR_HEADER "${AGE_ENGINE_V3_SAR_GEN_DIR}/v3_sar_leaf.h")
set(AGE_ENGINE_V3_SAR_SOURCE "${AGE_ENGINE_V3_SAR_GEN_DIR}/v3_sar_leaf.cpp")
add_custom_command(
    OUTPUT "${AGE_ENGINE_V3_SAR_HEADER}" "${AGE_ENGINE_V3_SAR_SOURCE}"
    COMMAND $<TARGET_FILE:age_engine_v3_cfg_sar_probe_gen> "${AGE_ENGINE_V3_SAR_GEN_DIR}"
    DEPENDS age_engine_v3_cfg_sar_probe_gen
    COMMENT "Generating synthetic V3 CFG SAR-ZF probe header/source"
    VERBATIM
)
add_custom_target(age_engine_v3_cfg_sar_probe_gen_files
    DEPENDS "${AGE_ENGINE_V3_SAR_HEADER}" "${AGE_ENGINE_V3_SAR_SOURCE}"
)

# Host-compiled synthetic V3 SAR-ZF probe: compiles the generated fixture
# source and calls base-first lift_fn_65535_70002000(nullptr, x, ecx, unused)
# (base unused; the fixture has no guest memory read) for x=5/0/
# 0x7fffffff/0x80000000/0xffffffff. Links only age_engine_contracts plus the
# src include path for the generated source's mem_helper include; no
# generator/Zydis/core linkage.
add_executable(age_engine_v3_cfg_sar_probe
    tests/v3_cfg_sar_probe.cpp
    "${AGE_ENGINE_V3_SAR_HEADER}"
    "${AGE_ENGINE_V3_SAR_SOURCE}"
)
add_dependencies(age_engine_v3_cfg_sar_probe age_engine_v3_cfg_sar_probe_gen_files)
target_include_directories(age_engine_v3_cfg_sar_probe PRIVATE
    "${AGE_ENGINE_V3_SAR_GEN_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(age_engine_v3_cfg_sar_probe PRIVATE age_engine_contracts)
set_target_properties(age_engine_v3_cfg_sar_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Module 12 synthetic 03-S2a-2 direct-call probe pipeline (pure, no AGE
# asset). SYNTHETIC fixture; not AGE.EXE; no real AGE bytes/pin/function
# discovery. Build-time generator: hand-built FunctionEntry/GuestAbi records
# in a 02 FunctionTable -> 03 analyze_function (S2a-1 DirectCallFact) ->
# generate_direct_call_function -> writes direct_call_leaf.{h,cpp} under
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
add_test(NAME age-engine-codegen-facts COMMAND $<TARGET_FILE:age_engine_codegen_facts_probe>)
add_test(NAME age-engine-leaf-codegen COMMAND $<TARGET_FILE:age_engine_leaf_codegen_probe>)
add_test(NAME age-engine-v5-shift-undefined-flags
         COMMAND $<TARGET_FILE:age_engine_v5_shared_semantics_probe> shift)
add_test(NAME age-engine-v5-subesp-undefined-flags
         COMMAND $<TARGET_FILE:age_engine_v5_shared_semantics_probe> subesp)
add_test(NAME age-engine-v3-cfg-facts COMMAND $<TARGET_FILE:age_engine_v3_cfg_facts_probe>)
add_test(NAME age-engine-v3-cfg-codegen COMMAND $<TARGET_FILE:age_engine_v3_cfg_codegen_probe>)
add_test(NAME age-engine-03-direct-call-facts COMMAND $<TARGET_FILE:age_engine_03_direct_call_facts_probe>)
add_test(NAME age-engine-03-direct-call-codegen COMMAND $<TARGET_FILE:age_engine_03_direct_call_codegen_probe>)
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
add_test(NAME age-engine-v3-cfg-sar COMMAND $<TARGET_FILE:age_engine_v3_cfg_sar_probe>)
add_test(NAME age-engine-v1-leaf COMMAND $<TARGET_FILE:age_engine_v1_leaf_probe>)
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
# Probe-only real-AGE V1 leaf probe. Registered only when the real AGE asset
# exists at configure time (asset-gated; missing asset registers no test).
if(AGE_ENGINE_REAL_AGE_PRESENT)
    add_test(NAME age-engine-v1-real-leaf COMMAND $<TARGET_FILE:age_engine_v1_real_leaf_probe>)
    add_test(NAME age-engine-v2-real-leaf COMMAND $<TARGET_FILE:age_engine_v2_real_leaf_probe>)
    add_test(NAME age-engine-v2-real-memory COMMAND $<TARGET_FILE:age_engine_v2_real_memory_probe>)
    add_test(NAME age-engine-v2-real-getter COMMAND $<TARGET_FILE:age_engine_v2_real_getter_probe>)
    add_test(NAME age-engine-v3-real-compare COMMAND $<TARGET_FILE:age_engine_v3_real_compare_probe>)
    add_test(NAME age-engine-v2-real-flag-compare COMMAND $<TARGET_FILE:age_engine_v2_real_flag_compare_probe>)
    add_test(NAME age-engine-v2-real-i64 COMMAND $<TARGET_FILE:age_engine_v2_real_i64_probe>)
    add_test(NAME age-engine-v2-real-shift COMMAND $<TARGET_FILE:age_engine_v2_real_shift_probe>)
    add_test(NAME age-engine-v2-real-fp COMMAND $<TARGET_FILE:age_engine_v2_real_fp_probe>)
    add_test(NAME age-engine-v2-real-write COMMAND $<TARGET_FILE:age_engine_v2_real_write_probe>)
    add_test(NAME age-engine-v2-real-stdcall COMMAND $<TARGET_FILE:age_engine_v2_real_stdcall_probe>)
    add_test(NAME age-engine-v2-real-thiscall COMMAND $<TARGET_FILE:age_engine_v2_real_thiscall_probe>)
    add_test(NAME age-engine-v2-real-fastcall COMMAND $<TARGET_FILE:age_engine_v2_real_fastcall_probe>)
    add_test(NAME age-engine-v2-real-bitlength COMMAND $<TARGET_FILE:age_engine_v2_real_bitlength_probe>)
    add_test(NAME age-engine-v5-real-thiscall-search COMMAND $<TARGET_FILE:age_engine_v5_real_thiscall_search_probe>)
    add_test(NAME age-engine-image-map-real
             COMMAND $<TARGET_FILE:age_engine_image_map_real_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    add_test(NAME age-engine-01-product-load
             COMMAND $<TARGET_FILE:age_engine_product_load_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 02 P6 root registration over the real AGE Entry/Export roots.
    # Asset-gated like the other real-AGE probes; synthetic coverage lives in
    # the same binary and the EA/name readout is derived from PeImage. Old
    # CTest names/gates are unchanged.
    add_test(NAME age-engine-02-root-registration-real
             COMMAND $<TARGET_FILE:age_engine_02_root_registration_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 02 entry-ownership manifest over the real AGE roots/S2/S3 with
    # explicit test-provided extent fixtures (not 03 recovery results). The
    # synthetic coverage lives in the same binary. Old CTest names/gates are
    # unchanged.
    add_test(NAME age-engine-02-entry-ownership-real
             COMMAND $<TARGET_FILE:age_engine_02_entry_ownership_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 02 02-0c manifest -> FunctionTable consumer over the real AGE
    # roots/S2/S3 with explicit test-provided extent fixtures (not 03 recovery
    # results and not a product claim about real function ranges). The
    # synthetic coverage lives in the same binary. Old CTest names/gates are
    # unchanged.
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
    # Module 12 02-product-binding over the real AGE product load path
    # (loader::load_module -> roots/map/image; S2 discovery in the binding;
    # 0x4EDA71 as the probe-confirmed caller boundary only). Relationship
    # assertions, no asset count/EA-combination pins, no legacy insert, no
    # guest execution. Asset-gated like the other real-AGE probes.
    add_test(NAME age-engine-02-winmain-callable
             COMMAND $<TARGET_FILE:age_engine_02_product_binding_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 02 S2 direct call/jmp root discovery (probe-only, linear decode).
    # Asset-gated like the other real-AGE probes; synthetic fixture coverage
    # lives in the same binary. Old CTest names/gates are unchanged.
    add_test(NAME age-engine-02-direct-call-roots
             COMMAND $<TARGET_FILE:age_engine_02_direct_call_roots_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}"
                     "${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/aot/closure.txt")
    # Module 02 S3 address-taken code pointer discovery (probe-only; decoded
    # code immediates/absolute lea + aligned data words). Asset-gated like the
    # other real-AGE probes; synthetic fixture coverage lives in the same
    # binary. Old CTest names/gates are unchanged.
    add_test(NAME age-engine-02-address-taken-roots
             COMMAND $<TARGET_FILE:age_engine_02_address_taken_roots_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}"
                     "${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/aot/closure.txt")
    # Module 02 S6 .lst candidate/boundary-hint discovery (probe-only).
    # Registered only when both the real AGE asset and its local .lst view
    # exist. Old CTest names/gates are unchanged.
    if(AGE_ENGINE_REAL_AGE_LST_PRESENT)
        add_test(NAME age-engine-02-lst-candidates
                 COMMAND $<TARGET_FILE:age_engine_02_lst_candidates_probe>
                         "${AGE_ENGINE_REAL_AGE_PATH}"
                         "${AGE_ENGINE_REAL_AGE_LST_PATH}"
                         "${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/aot/closure.txt")
    endif()
    # Module 06 C++ EH + SEH4 recognition first slice (asset-gated; synthetic
    # coverage lives in the same binary). Old CTest names/gates are unchanged.
    add_test(NAME age-engine-06-eh-recognition
             COMMAND $<TARGET_FILE:age_engine_06_eh_recognition_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 06 C++ EH + SEH4 metadata parsing first slice (asset-gated;
    # synthetic coverage lives in the same binary). Old CTest names/gates are
    # unchanged.
    add_test(NAME age-engine-06-eh-metadata
             COMMAND $<TARGET_FILE:age_engine_06_eh_metadata_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 06 C++ EH + SEH4 scope-table metadata first slice (asset-gated;
    # synthetic coverage lives in the same binary). Old CTest names/gates are
    # unchanged.
    add_test(NAME age-engine-06-seh4-scopes
             COMMAND $<TARGET_FILE:age_engine_06_eh_seh4_scopes_probe>
                     "${AGE_ENGINE_REAL_AGE_PATH}")
    # Module 06 EH window/owner candidate manifest first slice (asset-gated;
    # synthetic coverage lives in the same binary). The S6 candidate manifest
    # is assembled through the existing 02 API only when the local .lst view
    # exists; the 06 window builder itself never reads .lst. Old CTest
    # names/gates are unchanged.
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
    # builder never reads .lst and takes only the AGE asset path. Old CTest
    # names/gates are unchanged.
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
