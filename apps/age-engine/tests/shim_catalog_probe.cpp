// Module 10 (win32-shim), slice 10-S1a: declaration/catalog contract probe.
//
// Verifies the startup-subset catalog structure only (design 10 §4.1/§5.1,
// design 10-S1a): every expected startup-subset name appears exactly once,
// module-key variants (case/path/.dll) resolve, unknown names miss, export
// states are one of the three declared states (no Unknown), Implemented <->
// typed-wrapper binding is reciprocal, non-Implemented entries have a gap
// reason and no wrapper, the Fls* profile gate is homogeneous for both profile
// values, symbol_id is the stable declaration order, and every implemented
// wrapper's function_traits match its ShimAbiReq (stdcall, fixed u32 argument
// count, I32/void return). Names/behavior are checked from the public
// Microsoft Win32 surface; no game/save/corpus input is used.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <string_view>

#include "win32-shim/kernel32_startup.h"
#include "win32-shim/kernel32_startup_catalog.h"
#include "win32-shim/shim_model.h"

namespace k32 = age::engine::win32_shim::kernel32;
using age::engine::win32_shim::ExportState;
using age::engine::win32_shim::ProfileGate;
using age::engine::win32_shim::ResolvedShim;
using age::engine::win32_shim::ShimCallConv;
using age::engine::win32_shim::ShimCatalog;
using age::engine::win32_shim::ShimDecl;
using age::engine::win32_shim::kernel32_startup_catalog;
using age::engine::win32_shim::isNormalizedShimModuleKey;
using age::engine::win32_shim::normalizeShimModuleKey;
using age::engine::win32_shim::shimModuleKeysEqual;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

template <typename T>
struct function_traits;

template <typename R, typename... Args>
struct function_traits<R (*)(Args...)> {
    static constexpr std::size_t arity = sizeof...(Args);
    using return_type = R;
    static constexpr bool args_are_u32 =
        (std::is_same_v<Args, std::uint32_t> && ...);
};

template <auto Fn>
bool wrapper_matches(const ShimDecl& decl) {
    using Traits = function_traits<decltype(Fn)>;
    using R = typename Traits::return_type;
    if constexpr (std::is_void_v<R>) {
        return decl.abi_req.conv == ShimCallConv::Stdcall &&
               decl.abi_req.fixed_args == Traits::arity &&
               decl.abi_req.returns_void && Traits::args_are_u32;
    } else {
        return decl.abi_req.conv == ShimCallConv::Stdcall &&
               decl.abi_req.fixed_args == Traits::arity &&
               !decl.abi_req.returns_void && std::is_integral_v<R> &&
               sizeof(R) == 4 && Traits::args_are_u32;
    }
}

struct WrapperBinding {
    const char* symbol;
    bool (*matches)(const ShimDecl&);
};

const WrapperBinding kBindings[] = {
    {"age::engine::win32_shim::kernel32::GetTickCount",
     &wrapper_matches<&k32::GetTickCount>},
    {"age::engine::win32_shim::kernel32::GetSystemTimeAsFileTime",
     &wrapper_matches<&k32::GetSystemTimeAsFileTime>},
    {"age::engine::win32_shim::kernel32::QueryPerformanceCounter",
     &wrapper_matches<&k32::QueryPerformanceCounter>},
    {"age::engine::win32_shim::kernel32::QueryPerformanceFrequency",
     &wrapper_matches<&k32::QueryPerformanceFrequency>},
    {"age::engine::win32_shim::kernel32::GetCurrentProcessId",
     &wrapper_matches<&k32::GetCurrentProcessId>},
    {"age::engine::win32_shim::kernel32::GetCurrentThreadId",
     &wrapper_matches<&k32::GetCurrentThreadId>},
    {"age::engine::win32_shim::kernel32::GetCurrentProcess",
     &wrapper_matches<&k32::GetCurrentProcess>},
    {"age::engine::win32_shim::kernel32::GetCurrentThread",
     &wrapper_matches<&k32::GetCurrentThread>},
    {"age::engine::win32_shim::kernel32::GetLastError",
     &wrapper_matches<&k32::GetLastError>},
    {"age::engine::win32_shim::kernel32::SetLastError",
     &wrapper_matches<&k32::SetLastError>},
    {"age::engine::win32_shim::kernel32::EncodePointer",
     &wrapper_matches<&k32::EncodePointer>},
    {"age::engine::win32_shim::kernel32::DecodePointer",
     &wrapper_matches<&k32::DecodePointer>},
    {"age::engine::win32_shim::kernel32::EncodeSystemPointer",
     &wrapper_matches<&k32::EncodeSystemPointer>},
    {"age::engine::win32_shim::kernel32::DecodeSystemPointer",
     &wrapper_matches<&k32::DecodeSystemPointer>},
    {"age::engine::win32_shim::kernel32::SetUnhandledExceptionFilter",
     &wrapper_matches<&k32::SetUnhandledExceptionFilter>},
};

const char* const kExpectedStartupNames[] = {
    // Group A (Implemented in S1a).
    "GetTickCount",
    "GetSystemTimeAsFileTime",
    "QueryPerformanceCounter",
    "QueryPerformanceFrequency",
    "GetCurrentProcessId",
    "GetCurrentThreadId",
    "GetCurrentProcess",
    "GetCurrentThread",
    "GetLastError",
    "SetLastError",
    "EncodePointer",
    "DecodePointer",
    "EncodeSystemPointer",
    "DecodeSystemPointer",
    "SetUnhandledExceptionFilter",
    // Group B (PresentUnimplemented -> trap in S1a).
    "GetCommandLineA",
    "GetCommandLineW",
    "GetEnvironmentStringsA",
    "GetEnvironmentStringsW",
    "FreeEnvironmentStringsA",
    "FreeEnvironmentStringsW",
    "GetStartupInfoA",
    "GetStartupInfoW",
    "GetModuleHandleA",
    "GetModuleHandleW",
    "GetProcAddress",
    "TlsAlloc",
    "TlsFree",
    "TlsGetValue",
    "TlsSetValue",
    "FlsAlloc",
    "FlsFree",
    "FlsGetValue",
    "FlsSetValue",
    "IsProcessorFeaturePresent",
    "HeapSetInformation",
    "HeapCreate",
    "HeapAlloc",
    "HeapFree",
    "HeapReAlloc",
    "HeapSize",
    "GetProcessHeap",
    "VirtualAlloc",
    "VirtualFree",
    "VirtualProtect",
    "GetStdHandle",
    "SetStdHandle",
    "GetFileType",
    "SetHandleCount",
    "GetConsoleMode",
    "GetACP",
    "GetOEMCP",
    "GetCPInfo",
    "IsValidCodePage",
    "MultiByteToWideChar",
    "WideCharToMultiByte",
    "LCMapStringA",
    "LCMapStringW",
    "GetLocaleInfoA",
    "GetLocaleInfoW",
    "GetUserDefaultLCID",
    "GetSystemDefaultLCID",
    "ExitProcess",
    "TerminateProcess",
    "GetModuleFileNameA",
    "GetModuleFileNameW",
    "LoadLibraryA",
    "LoadLibraryW",
    "FreeLibrary",
    "DisableThreadLibraryCalls",
    "UnhandledExceptionFilter",
    "RaiseException",
    "RtlUnwind",
    // Parent ruling for S1a: GetThreadTimes is listed as an explicit trap.
    "GetThreadTimes",
};

const char* const kModuleVariants[] = {
    "KERNEL32.DLL",
    "kernel32",
    "KERNEL32",
    "Kernel32.Dll",
    "C:\\Windows\\System32\\KERNEL32.DLL",
    "c:/windows/system32/kernel32.dll",
};

bool state_valid(ExportState state) {
    return state == ExportState::Implemented ||
           state == ExportState::PresentUnimplemented ||
           state == ExportState::AbsentInProfile;
}

bool name_in_expected(std::string_view name) {
    for (const char* expected : kExpectedStartupNames) {
        if (name == expected) return true;
    }
    return false;
}

const ShimDecl* find_name(const ShimCatalog& catalog, std::string_view name) {
    const ShimDecl* found = nullptr;
    for (const ShimDecl& decl : catalog.declarations()) {
        if (decl.key.name != name) continue;
        if (found != nullptr) return nullptr;  // duplicate is a failure
        found = &decl;
    }
    return found;
}

ExportState expected_state(const ShimDecl& decl, bool fls_present) {
    return (decl.gate == ProfileGate::FlsExports && !fls_present)
               ? decl.state_when_gate_off
               : decl.state;
}

}  // namespace

int main() {
    const ShimCatalog& catalog = kernel32_startup_catalog();
    const auto declarations = catalog.declarations();
    CHECK(!declarations.empty());

    // ---- every expected startup-subset name appears exactly once ----
    for (const char* name : kExpectedStartupNames) {
        std::size_t hits = 0;
        for (const ShimDecl& decl : declarations) {
            if (decl.key.name == name) ++hits;
        }
        CHECK(hits == 1);
        CHECK(find_name(catalog, name) != nullptr);
    }

    // Every table entry stays inside the declared startup subset and the
    // kernel32 module; no group-C symbol leaks in.
    for (const ShimDecl& decl : declarations) {
        CHECK(name_in_expected(decl.key.name));
        CHECK(decl.key.module == "kernel32");
        CHECK(isNormalizedShimModuleKey(decl.key.module));
        CHECK(state_valid(decl.state));
        CHECK(state_valid(decl.state_when_gate_off));
        CHECK(!decl.key.name.empty());
        CHECK(decl.abi_req.conv == ShimCallConv::Stdcall);
        if (decl.state == ExportState::Implemented) {
            CHECK(decl.wrapper_symbol != nullptr);
            CHECK(decl.wrapper_symbol != nullptr &&
                  decl.wrapper_symbol[0] != '\0');
        } else {
            CHECK(decl.gap_reason != nullptr);
            CHECK(decl.gap_reason != nullptr && decl.gap_reason[0] != '\0');
            CHECK(decl.wrapper_symbol == nullptr);
        }
    }
    // Group C sample names are not in the startup subset.
    for (const char* absent : {"CreateThread", "GetSystemInfo", "Sleep",
                               "ExitThread", "GetVersion", "SleepEx"}) {
        CHECK(find_name(catalog, absent) == nullptr);
    }

    // Stable symbol_id = declaration order; unique (module, name).
    for (std::size_t i = 0; i < declarations.size(); ++i) {
        CHECK(declarations[i].symbol_id == i);
        for (std::size_t j = i + 1; j < declarations.size(); ++j) {
            const bool same_name =
                declarations[i].key.name == declarations[j].key.name;
            CHECK(!same_name);
            CHECK(!(shimModuleKeysEqual(declarations[i].key.module,
                                        declarations[j].key.module) &&
                    same_name));
        }
    }

    // ---- module key normalization and unknown misses ----
    CHECK(normalizeShimModuleKey("KERNEL32.DLL") == "kernel32");
    CHECK(normalizeShimModuleKey("C:\\Windows\\System32\\KERNEL32.DLL") ==
          "kernel32");
    CHECK(normalizeShimModuleKey("c:/windows/system32/kernel32.dll") ==
          "kernel32");
    CHECK(normalizeShimModuleKey("Kernel32") == "kernel32");
    CHECK(shimModuleKeysEqual("KERNEL32.DLL", "kernel32"));
    CHECK(shimModuleKeysEqual("C:\\x\\KERNEL32.DLL", "kernel32.dll"));
    CHECK(!shimModuleKeysEqual("user32.dll", "kernel32"));
    CHECK(isNormalizedShimModuleKey("kernel32"));
    CHECK(!isNormalizedShimModuleKey("KERNEL32"));
    CHECK(!isNormalizedShimModuleKey("kernel32.dll"));
    CHECK(!isNormalizedShimModuleKey("c:\\windows\\kernel32"));

    for (const ShimDecl& decl : declarations) {
        for (const char* module : kModuleVariants) {
            for (const bool fls_present : {true, false}) {
                const ResolvedShim resolved = catalog.resolve_import(
                    module, decl.key.name, fls_present);
                CHECK(resolved.decl == &decl);
                if (resolved.decl != nullptr) {
                    CHECK(resolved.state == expected_state(decl, fls_present));
                }
                const ResolvedShim dynamic = catalog.resolve_dynamic_export(
                    module, decl.key.name, fls_present);
                CHECK(dynamic.decl == &decl);
                if (dynamic.decl != nullptr) {
                    CHECK(dynamic.state == expected_state(decl, fls_present));
                }
            }
        }
        const ResolvedShim dynamic =
            catalog.resolve_dynamic_export("KERNEL32.DLL", decl.key.name, true);
        CHECK(dynamic.decl == &decl);
        if (dynamic.decl != nullptr) {
            CHECK(dynamic.state == expected_state(decl, true));
        }
    }

    const ResolvedShim unknown_name = catalog.resolve_import(
        "KERNEL32.DLL", "NotAStartupExport", true);
    CHECK(unknown_name.decl == nullptr);
    CHECK(unknown_name.state != ExportState::Implemented);
    CHECK(catalog.resolve_import("KERNEL32.DLL", "NotAStartupExport", false)
              .decl == nullptr);
    CHECK(catalog.resolve_dynamic_export("KERNEL32.DLL", "NotAStartupExport",
                                         true)
              .decl == nullptr);
    const ResolvedShim unknown_module =
        catalog.resolve_import("user32.dll", "GetTickCount", true);
    CHECK(unknown_module.decl == nullptr);
    CHECK(unknown_module.state != ExportState::Implemented);
    CHECK(catalog.resolve_import("", "GetTickCount", true).decl == nullptr);
    CHECK(catalog.resolve_import("KERNEL32.DLL", "", true).decl == nullptr);
    CHECK(catalog.resolve_dynamic_export("user32.dll", "GetTickCount", true)
              .decl == nullptr);

    // ---- Fls* profile gate: homogeneous for both profile values ----
    bool saw_fls_alloc = false;
    bool saw_fls_free = false;
    bool saw_fls_get = false;
    bool saw_fls_set = false;
    for (const ShimDecl& decl : declarations) {
        const bool is_fls_name =
            decl.key.name == "FlsAlloc" || decl.key.name == "FlsFree" ||
            decl.key.name == "FlsGetValue" ||
            decl.key.name == "FlsSetValue";
        if (is_fls_name) {
            CHECK(decl.gate == ProfileGate::FlsExports);
            saw_fls_alloc |= decl.key.name == "FlsAlloc";
            saw_fls_free |= decl.key.name == "FlsFree";
            saw_fls_get |= decl.key.name == "FlsGetValue";
            saw_fls_set |= decl.key.name == "FlsSetValue";
        }
        if (decl.gate != ProfileGate::FlsExports) continue;
        CHECK(decl.state == ExportState::PresentUnimplemented);
        CHECK(decl.state_when_gate_off == ExportState::AbsentInProfile);
        CHECK(decl.wrapper_symbol == nullptr);
        const ResolvedShim present =
            catalog.resolve_import("KERNEL32.DLL", decl.key.name, true);
        CHECK(present.decl == &decl);
        CHECK(present.state == ExportState::PresentUnimplemented);
        CHECK(present.state != ExportState::Implemented);
        CHECK(present.state != ExportState::AbsentInProfile);
        const ResolvedShim absent =
            catalog.resolve_import("KERNEL32.DLL", decl.key.name, false);
        CHECK(absent.decl == &decl);
        CHECK(absent.state == ExportState::AbsentInProfile);
    }
    CHECK(saw_fls_alloc && saw_fls_free && saw_fls_get && saw_fls_set);
    // No Fls* entry is Implemented in S1a, and no non-Fls* entry uses the gate.
    for (const ShimDecl& decl : declarations) {
        if (decl.gate == ProfileGate::FlsExports) {
            CHECK(decl.key.name == "FlsAlloc" || decl.key.name == "FlsFree" ||
                  decl.key.name == "FlsGetValue" ||
                  decl.key.name == "FlsSetValue");
        }
    }

    // ---- Implemented <-> typed wrapper binding is reciprocal ----
    for (const ShimDecl& decl : declarations) {
        if (decl.state != ExportState::Implemented) continue;
        bool matched = false;
        for (const WrapperBinding& binding : kBindings) {
            if (decl.wrapper_symbol == nullptr ||
                std::strcmp(decl.wrapper_symbol, binding.symbol) != 0) {
                continue;
            }
            matched = true;
            CHECK(binding.matches(decl));
        }
        CHECK(matched);
    }
    for (const WrapperBinding& binding : kBindings) {
        std::size_t hits = 0;
        for (const ShimDecl& decl : declarations) {
            if (decl.state == ExportState::Implemented &&
                decl.wrapper_symbol != nullptr &&
                std::strcmp(decl.wrapper_symbol, binding.symbol) == 0) {
                ++hits;
            }
        }
        CHECK(hits == 1);
    }

    // symbol_id constants exposed by the catalog header agree with lookup.
    {
        const ResolvedShim tick =
            catalog.resolve_import("KERNEL32.DLL", "GetTickCount", true);
        CHECK(tick.decl != nullptr);
        if (tick.decl != nullptr) {
            CHECK(tick.decl->symbol_id ==
                  age::engine::win32_shim::kernel32_startup_ids::GetTickCount);
        }
        const ResolvedShim uef = catalog.resolve_import(
            "KERNEL32.DLL", "SetUnhandledExceptionFilter", true);
        CHECK(uef.decl != nullptr);
        if (uef.decl != nullptr) {
            CHECK(uef.decl->symbol_id ==
                  age::engine::win32_shim::kernel32_startup_ids::
                      SetUnhandledExceptionFilter);
        }
        const ResolvedShim fls =
            catalog.resolve_import("KERNEL32.DLL", "FlsAlloc", true);
        CHECK(fls.decl != nullptr);
        if (fls.decl != nullptr) {
            CHECK(fls.decl->symbol_id ==
                  age::engine::win32_shim::kernel32_startup_ids::FlsAlloc);
        }
    }

    std::printf("[shim-catalog] startup entries: %zu\n", declarations.size());
    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-10-shim-catalog: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-10-shim-catalog: PASS\n");
    return 0;
}
