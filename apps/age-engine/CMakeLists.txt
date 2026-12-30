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

option(AGE_ENGINE_ENABLE_THIN_LTO "Enable ThinLTO (-flto=thin) for Clang/AppleClang" OFF)
if(AGE_ENGINE_ENABLE_THIN_LTO)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(-flto=thin)
        add_link_options(-flto=thin)
        message(STATUS "age-engine: ThinLTO enabled (-flto=thin)")
    else()
        message(WARNING "age-engine: AGE_ENGINE_ENABLE_THIN_LTO is only supported on Clang/AppleClang")
    endif()
endif()

# Build-time decoder dependency only. Zydis is linked PRIVATE to the analysis
# library; public headers and the product entry never expose Zydis types.
find_package(Zydis CONFIG REQUIRED)

# PNG decoding for D3DXCreateTextureFromFileInMemory is always enabled; libpng
# is a required vcpkg manifest dependency (zlib comes with it).  BMP/DDS decode
# paths remain dependency-free.
find_package(PNG REQUIRED)
find_package(ZLIB REQUIRED)

# SDL3 host layer: window / event pump / live input state.  SDL >= 3.4 is
# required (the vcpkg baseline pins 3.4.18).  sdl_host.{h,cpp} keeps SDL types
# out of public headers; the static runtime/shims targets still carry the link
# dependency so every consumer of the runtime resolves SDL3::SDL3.
find_package(SDL3 3.4 CONFIG REQUIRED)
# FreeType host font rasterizer (GDI/GetGlyphOutlineA real glyphs).  Linked
# only into age_engine_runtime; public headers keep FreeType types out.
find_package(Freetype REQUIRED)

# Default host font (Amayui CN).  The file is a read-only in-repo corpus asset;
# when it is missing the runtime FontEngine reports unavailable and the GDI
# shim keeps its deterministic fallback metrics.
set(AGE_ENGINE_HOST_FONT_PATH
    "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/fonts/Amayui-CN_cnjp.ttf"
    CACHE FILEPATH "Default host font for the GDI FreeType backend")
file(TO_CMAKE_PATH "${AGE_ENGINE_HOST_FONT_PATH}" AGE_ENGINE_HOST_FONT_PATH_CMAKE)
if(EXISTS "${AGE_ENGINE_HOST_FONT_PATH}")
    set(AGE_ENGINE_HOST_FONT_PRESENT TRUE)
    message(STATUS "age-engine: host font ${AGE_ENGINE_HOST_FONT_PATH}")
else()
    set(AGE_ENGINE_HOST_FONT_PRESENT FALSE)
    message(STATUS
        "age-engine: host font not found at ${AGE_ENGINE_HOST_FONT_PATH}; "
        "GDI GetGlyphOutlineA keeps the deterministic fallback metrics")
endif()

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
    # Source comments / strings contain CJK text.
    add_compile_options(/utf-8)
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

# Retained build-time x86 analysis library:
#   - decoder + normalized instruction IR (Zydis-backed decode.cpp only)
#   - function discovery/extent, CFG, validator, unified analyzer and AbiFacts
#     projection (uses header-only abi/abi_model.h; zero dependency on src/abi/*.cpp)
add_library(age_engine_analysis STATIC
    src/analysis/function_discovery.cpp
    src/analysis/thunk_classification.cpp
    src/analysis/analysis_projection.cpp
    src/analysis/cfg.cpp
    src/analysis/decode.cpp
    src/analysis/function_extent.cpp
    src/analysis/ir.cpp
    src/analysis/result.cpp
    src/analysis/validator.cpp
)
target_include_directories(age_engine_analysis PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_analysis
    PUBLIC age_engine_contracts
    PRIVATE Zydis::Zydis
            age_engine_core
)

# Layer 3 ABI inference library:
#   - canonical ABI model, FunctionTable data table, generic ABI inference,
#     body ABI extraction, and GPR liveness dataflow
add_library(age_engine_abi STATIC
    src/abi/abi_inference.cpp
    src/abi/body_abi.cpp
    src/abi/function_table.cpp
    src/abi/gpr_liveness.cpp
)
target_include_directories(age_engine_abi PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_abi
    PUBLIC age_engine_analysis
           age_engine_core
           age_engine_contracts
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
    age_engine_abi
    age_engine_analysis
    age_engine_core
)
set_target_properties(age_engine_abi_prototype PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# ABI-only liveness/RD guard: synthetic bytes only, no asset dependency.
add_executable(age_engine_abi_liveness_guard
    tests/abi_liveness_guard.cpp
)
target_link_libraries(age_engine_abi_liveness_guard PRIVATE
    age_engine_abi
    age_engine_analysis
    age_engine_core
)
set_target_properties(age_engine_abi_liveness_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Function skeleton generator driver (not a CTest; not part of the age-engine
# CLI). Input is a TSV function list; outputs skeleton.cpp/manifest.tsv/
# unsupported.txt into a caller-specified directory.
add_executable(age_engine_function_skeleton_gen
    tests/function_skeleton_gen.cpp
)
target_link_libraries(age_engine_function_skeleton_gen PRIVATE
    age_engine_abi
    age_engine_analysis
    age_engine_core
)
set_target_properties(age_engine_function_skeleton_gen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Simplified body-ABI skeleton generator: body extraction + optional manual
# group override, same output file set in a caller-specified directory.
add_executable(age_engine_body_skeleton_gen
    tests/body_skeleton_gen.cpp
)
target_link_libraries(age_engine_body_skeleton_gen PRIVATE
    age_engine_abi
    age_engine_analysis
    age_engine_core
)
set_target_properties(age_engine_body_skeleton_gen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Synthetic body-ABI guard (no corpus asset).
add_executable(age_engine_body_abi_guard
    tests/body_abi_guard.cpp
)
target_link_libraries(age_engine_body_abi_guard PRIVATE
    age_engine_abi
    age_engine_analysis
    age_engine_core
)
set_target_properties(age_engine_body_abi_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Synthetic GPR liveness dataflow guard (no corpus asset).
add_executable(age_engine_gpr_liveness_guard
    tests/gpr_liveness_guard.cpp
)
target_link_libraries(age_engine_gpr_liveness_guard PRIVATE
    age_engine_abi
    age_engine_analysis
    age_engine_core
)
set_target_properties(age_engine_gpr_liveness_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Frozen 5,550-group denominator guard (tracked group table and RANGE/INSN
# sidecar under apps/age-engine/abi). The target is built and its CTest
# registered only when those files are present.
set(AGE_ENGINE_GROUP_TABLE
    "${CMAKE_CURRENT_SOURCE_DIR}/abi/groups.tsv")
set(AGE_ENGINE_GROUP_RANGES
    "${CMAKE_CURRENT_SOURCE_DIR}/abi/group-ranges.tsv")
if(EXISTS "${AGE_ENGINE_GROUP_TABLE}" AND EXISTS "${AGE_ENGINE_GROUP_RANGES}")
    add_executable(age_engine_group_corpus_guard
        tests/group_corpus_guard.cpp
    )
    target_link_libraries(age_engine_group_corpus_guard PRIVATE
        age_engine_emit
    )
    set_target_properties(age_engine_group_corpus_guard PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()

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
add_test(NAME age-engine-abi-liveness
         COMMAND $<TARGET_FILE:age_engine_abi_liveness_guard>)
add_test(NAME age-engine-body-abi
         COMMAND $<TARGET_FILE:age_engine_body_abi_guard>)
add_test(NAME age-engine-gpr-liveness
         COMMAND $<TARGET_FILE:age_engine_gpr_liveness_guard>)

if(EXISTS "${AGE_ENGINE_GROUP_TABLE}" AND EXISTS "${AGE_ENGINE_GROUP_RANGES}")
    add_test(NAME age-engine-group-corpus
             COMMAND $<TARGET_FILE:age_engine_group_corpus_guard>
                     "${AGE_ENGINE_GROUP_TABLE}" "${AGE_ENGINE_GROUP_RANGES}"
                     "${CMAKE_CURRENT_SOURCE_DIR}/abi/eh-runtime.tsv"
                     "${CMAKE_CURRENT_SOURCE_DIR}/abi/host-overrides.tsv"
                     "${CMAKE_CURRENT_SOURCE_DIR}/abi/manual-overrides.tsv")
endif()

# ABI-only prototype over the real AGE asset (asset-gated; needs the read-only
# corpus PE). The seed is WinMain@16 (0x004BA890), depth-1 direct callees.
if(AGE_ENGINE_REAL_AGE_PRESENT)
    add_test(NAME age-engine-abi-prototype
             COMMAND $<TARGET_FILE:age_engine_abi_prototype>
                     "${AGE_ENGINE_REAL_AGE_PATH}"
                     "0x004BA890")
endif()

# Body C++ emitter (S1a): mechanical per-instruction lowering of a decoded
# function body. Public API in src/emit/emit.h.
add_library(age_engine_emit STATIC
    src/emit/codegen_ir_data.cpp
    src/emit/eh_runtime.cpp
    src/emit/emit.cpp
    src/emit/host_overrides.cpp
    src/emit/lower_emit.cpp
    src/emit/lower_flags.cpp
    src/emit/lower_frame_cfg.cpp
    src/emit/lower_helpers.cpp
    src/emit/lower_indirect.cpp
    src/emit/lower_memory.cpp
    src/emit/lower_pending.cpp
    src/emit/lower_stack.cpp
    src/emit/lower_x87_mmx.cpp
    src/emit/render.cpp
    src/emit/tables.cpp
)
target_link_libraries(age_engine_emit PUBLIC age_engine_abi age_engine_analysis age_engine_core)

# Body emitter driver over the frozen group table (not a CTest).
add_executable(age_engine_body_emit_gen
    tests/body_emit_gen.cpp
)
target_link_libraries(age_engine_body_emit_gen PRIVATE age_engine_emit)
set_target_properties(age_engine_body_emit_gen PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Synthetic body-emitter guard (no corpus asset). Top-level unconditional
# CTest registration: pure tier.
add_executable(age_engine_body_emit_guard
    tests/body_emit_guard.cpp
)
target_link_libraries(age_engine_body_emit_guard PRIVATE age_engine_emit)
set_target_properties(age_engine_body_emit_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_test(NAME age-engine-body-emit
         COMMAND $<TARGET_FILE:age_engine_body_emit_guard>)

# Synthetic codegen IR data guard (no corpus asset). Top-level unconditional
# CTest registration: pure tier.
add_executable(age_engine_codegen_ir_data_guard
    tests/codegen_ir_data_guard.cpp
)
target_link_libraries(age_engine_codegen_ir_data_guard PRIVATE age_engine_emit)
set_target_properties(age_engine_codegen_ir_data_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_test(NAME age-engine-codegen-ir-data
         COMMAND $<TARGET_FILE:age_engine_codegen_ir_data_guard>)

# Layer 2: Indirect dataflow library and CLI driver.
add_library(age_engine_dataflow STATIC
    src/dataflow/fn_dataflow.cpp
    src/dataflow/indirect_dataflow.cpp
    src/dataflow/type_lattice.cpp
)
target_include_directories(age_engine_dataflow PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(age_engine_dataflow PUBLIC age_engine_emit)

add_executable(age_engine_dataflow_run
    tests/dataflow_run_main.cpp
)
target_link_libraries(age_engine_dataflow_run PRIVATE age_engine_dataflow)
set_target_properties(age_engine_dataflow_run PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(age_engine_dataflow_lattice_guard
    tests/dataflow_lattice_guard.cpp
)
target_link_libraries(age_engine_dataflow_lattice_guard PRIVATE age_engine_dataflow)
set_target_properties(age_engine_dataflow_lattice_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
add_test(NAME age-engine-dataflow-lattice
         COMMAND $<TARGET_FILE:age_engine_dataflow_lattice_guard>)

add_executable(age_engine_dataflow_cfg_guard
    tests/dataflow_cfg_guard.cpp
)
target_link_libraries(age_engine_dataflow_cfg_guard PRIVATE age_engine_dataflow)
set_target_properties(age_engine_dataflow_cfg_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
add_test(NAME age-engine-dataflow-cfg
         COMMAND $<TARGET_FILE:age_engine_dataflow_cfg_guard>)

add_executable(age_engine_dataflow_probe
    tests/dataflow_probe_main.cpp
)
target_link_libraries(age_engine_dataflow_probe PRIVATE age_engine_dataflow)
set_target_properties(age_engine_dataflow_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# Shared guest runtime (platform-independent, no windows.h).
find_package(Threads REQUIRED)
add_library(age_engine_runtime STATIC
    src/runtime/os_state.cpp
    src/runtime/guest_heap.cpp
    src/runtime/handle_table.cpp
    src/runtime/memory_arena.cpp
    src/runtime/vfs.cpp
    src/runtime/frame_scope.cpp
    src/runtime/arena_stack.cpp
    src/runtime/shim_profile.cpp
    src/runtime/com.cpp
    src/runtime/pe_resource.cpp
    src/runtime/sdl_host.cpp
    src/runtime/sdl_gpu_raster.cpp
    src/runtime/critical_sections.cpp
    src/runtime/audio.cpp
    src/runtime/winmm_timers.cpp
    src/runtime/font_engine.cpp
    src/runtime/clipboard.cpp
)
target_include_directories(age_engine_runtime PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_link_libraries(age_engine_runtime
    PUBLIC Threads::Threads
    PRIVATE SDL3::SDL3
            Freetype::Freetype
)
if(AGE_ENGINE_HOST_FONT_PRESENT)
    target_compile_definitions(age_engine_runtime PRIVATE
        "AGE_ENGINE_HOST_FONT_PATH=\"${AGE_ENGINE_HOST_FONT_PATH_CMAKE}\"")
else()
    target_compile_definitions(age_engine_runtime PRIVATE
        "AGE_ENGINE_HOST_FONT_PATH=\"\"")
endif()
if(WIN32)
    target_link_libraries(age_engine_runtime PRIVATE d3dcompiler)
endif()

# Win32 shim semantic implementations and the checked-in generated dispatch
# tables.  These do not depend on the local generated body partitions, so the
# pure COM guard below can register unconditionally (CTest pure tier).
add_library(age_engine_win32_shims_stub STATIC
    shim/generated/win32_shim_stubs.cpp
)
target_include_directories(age_engine_win32_shims_stub PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(age_engine_win32_shims_stub PUBLIC age_engine_runtime)

add_library(age_engine_win32_shims STATIC
    src/runtime/win32/advapi32.cpp
    src/runtime/win32/kernel32.cpp
    src/runtime/win32/agerc.cpp
    src/runtime/win32/misc_dlls.cpp
    src/runtime/win32/ole32.cpp
    src/runtime/win32/quartz_dshow.cpp
    src/runtime/win32/dshow/graph.cpp
    src/runtime/win32/dshow/media_type.cpp
    src/runtime/win32/dshow/objects.cpp
    src/runtime/win32/dshow/decoder_feed.cpp
    src/runtime/win32/dshow/audio_render.cpp
    src/runtime/video/mpeg1_layer1.cpp
    src/runtime/video/movie_decoder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/third_party/pl_mpeg/pl_mpeg_impl.cpp
    src/runtime/win32/media_foundation.cpp
    src/runtime/win32/winmm.cpp
    src/runtime/win32/ddraw.cpp
    src/runtime/win32/gdi32.cpp
    src/runtime/win32/kernel32_fs_sys.cpp
    src/runtime/win32/kernel32_sync_mem.cpp
    src/runtime/win32/kernel32_locale_misc.cpp
    src/runtime/win32/kernel32_thread_slist.cpp
    src/runtime/win32/user32_msg_input.cpp
    src/runtime/win32/user32_window.cpp
    src/runtime/win32/d3dx9_math.cpp
    src/runtime/win32/d3dx9_com.cpp
    src/runtime/win32/d3dx9_effect.cpp
    src/runtime/win32/d3dx9_mesh.cpp
    src/runtime/win32/d3d9.cpp
    src/runtime/win32/d3d9_com.cpp
    src/runtime/win32/d3d9_pipeline.cpp
    src/runtime/win32/d3dx9_sprite.cpp
    src/runtime/win32/dsound.cpp
    src/runtime/d3dx9_x.cpp
    src/runtime/dynamic_dispatch.cpp
    shim/generated/win32_dynamic_exports.cpp
    shim/generated/win32_com_thunks.cpp
)
target_include_directories(age_engine_win32_shims PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/shim/generated"
)
target_include_directories(age_engine_win32_shims PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../emulator-lift/third_party/pl_mpeg"
)
target_link_libraries(age_engine_win32_shims PUBLIC age_engine_runtime)
target_link_libraries(age_engine_win32_shims PRIVATE PNG::PNG ZLIB::ZLIB SDL3::SDL3)

add_executable(age_engine_d3d9_com_guard
    tests/d3d9_com_guard.cpp
)
target_link_libraries(age_engine_d3d9_com_guard PRIVATE
    age_engine_win32_shims
    age_engine_runtime
)
set_target_properties(age_engine_d3d9_com_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
add_test(NAME age-engine-d3d9-com
         COMMAND $<TARGET_FILE:age_engine_d3d9_com_guard>)

# Pure Win32 semantics guard: DirectDraw COM/dynamic-export surface state,
# user32 window message / timer pump, and the winmm timer callback service
# (synthetic guest callbacks; no generated guest body).
add_executable(age_engine_win32_semantics_guard
    tests/win32_semantics_guard.cpp
)
target_link_libraries(age_engine_win32_semantics_guard PRIVATE
    age_engine_win32_shims
    age_engine_runtime
    SDL3::SDL3
)
set_target_properties(age_engine_win32_semantics_guard PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
add_test(NAME age-engine-win32-semantics
         COMMAND $<TARGET_FILE:age_engine_win32_semantics_guard>)

# Generated body partition + L0 leaf runtime guard.  Generated/ is local
# (not tracked), so these targets exist only after scripts/regenerate.sh has
# produced the 16 partitions (assets tier: the CTest lives inside this if()).
set(AGE_ENGINE_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated")
if(EXISTS "${AGE_ENGINE_GENERATED_DIR}/functions_00.cpp"
   AND EXISTS "${AGE_ENGINE_GENERATED_DIR}/functions_15.cpp")
    set(AGE_ENGINE_GENERATED_SOURCES
        "${AGE_ENGINE_GENERATED_DIR}/functions_00.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_01.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_02.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_03.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_04.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_05.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_06.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_07.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_08.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_09.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_10.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_11.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_12.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_13.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_14.cpp"
        "${AGE_ENGINE_GENERATED_DIR}/functions_15.cpp"
    )

    add_library(age_engine_generated STATIC ${AGE_ENGINE_GENERATED_SOURCES})
    target_include_directories(age_engine_generated PUBLIC
        "${AGE_ENGINE_GENERATED_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/shim/generated"
    )
    target_compile_definitions(age_engine_generated PRIVATE AGE_ENGINE_USE_RUNTIME=1)
    # Windows x64 host-stack workaround: emitted [ebp-d] promoted locals are
    # separate C++ scalars whose host layout is not guest-contiguous (documented
    # limitation; see boot-runtime-design.md section 3.1).  Guest code addressing
    # adjacent guest slots through rt::addr32(&local_xx) can therefore cross a
    # host compiler-inserted /GS stack cookie (observed in
    # __security_init_cookie).  Disable host /GS for generated bodies only;
    # guest stack-cookie semantics (global dword 0x00559A68) are unaffected.
    if(MSVC)
        target_compile_options(age_engine_generated PRIVATE /GS-)
    endif()
    target_link_libraries(age_engine_generated PUBLIC
        age_engine_runtime
        age_engine_win32_shims_stub
        age_engine_win32_shims
    )
    # Hand-written host_override bodies (abi/host-overrides.tsv). Explicit
    # sources: no file(GLOB), and a missing definition must fail at link time.
    target_sources(age_engine_generated PRIVATE
        src/runtime/host_fns/crt_memory.cpp
        src/runtime/host_fns/crt_string.cpp
        src/runtime/host_fns/crt_conv.cpp
        src/runtime/host_fns/crt_math.cpp
        src/runtime/host_fns/crt_locale.cpp
        src/runtime/host_fns/crt_image.cpp
    )
    # The anchor is an INTERFACE source so every executable that links
    # age_engine_generated compiles it directly and its address-of references
    # force the host_override symbols into the link (undefined symbol on a
    # missing hand-written definition).
    if(EXISTS "${AGE_ENGINE_GENERATED_DIR}/host_link_anchor.cpp")
        target_sources(age_engine_generated INTERFACE
            "${AGE_ENGINE_GENERATED_DIR}/host_link_anchor.cpp"
        )
    else()
        message(STATUS
            "age-engine: ${AGE_ENGINE_GENERATED_DIR}/host_link_anchor.cpp "
            "is missing; run scripts/regenerate.sh (the host_override "
            "link-time anchor is not compiled until it exists)")
    endif()

    add_executable(age_engine_host_fns_guard
        tests/host_fns_guard.cpp
    )
    target_link_libraries(age_engine_host_fns_guard PRIVATE
        age_engine_generated
    )
    set_target_properties(age_engine_host_fns_guard PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    add_test(NAME age-engine-host-fns
             COMMAND $<TARGET_FILE:age_engine_host_fns_guard>)

    add_executable(age_engine_runtime_l0_guard
        tests/runtime_l0_guard.cpp
        src/runtime/boot_loader.cpp
    )
    target_link_libraries(age_engine_runtime_l0_guard PRIVATE
        age_engine_generated
    )
    set_target_properties(age_engine_runtime_l0_guard PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    add_test(NAME age-engine-runtime-l0
             COMMAND $<TARGET_FILE:age_engine_runtime_l0_guard>)

    # M0 boot driver: standard CRT entry (PE entry 0x004EDBDE) on the
    # arena-backed host stack with the mapped PE and minimal guest TEB/PEB.
    add_executable(age_engine_boot
        src/entry/boot_main.cpp
        src/runtime/boot_loader.cpp
    )
    target_link_libraries(age_engine_boot PRIVATE
        age_engine_generated
        age_engine_core
    )
    set_target_properties(age_engine_boot PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
else()
    message(STATUS "age-engine: generated body sources not found at "
                   "${AGE_ENGINE_GENERATED_DIR}; skip age_engine_generated / "
                   "age-engine-runtime-l0 (run scripts/regenerate.sh first)")
endif()

# The static guest function table lives with the generated body partitions;
# the dispatch unit and dynamic/COM tables live with the Win32 shims.
if(TARGET age_engine_generated)
    target_sources(age_engine_generated PRIVATE
        "${AGE_ENGINE_GENERATED_DIR}/guest_dispatch_table.cpp"
        src/runtime/guest_fn_lookup.cpp
    )
endif()

if(TARGET age_engine_generated)
  get_filename_component(AGE_ENGINE_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
  file(TO_CMAKE_PATH "${AGE_ENGINE_REPO_ROOT}" AGE_ENGINE_REPO_ROOT_FOR_CODE)

  add_executable(age_engine_cli
      src/cli/main.cpp
      src/runtime/boot_loader.cpp
  )
  target_link_libraries(age_engine_cli PRIVATE
      age_engine_generated
      age_engine_core
  )
  target_compile_definitions(age_engine_cli PRIVATE
      "AGE_ENGINE_REPO_ROOT=\"${AGE_ENGINE_REPO_ROOT_FOR_CODE}\"")
  set_target_properties(age_engine_cli PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endif()
