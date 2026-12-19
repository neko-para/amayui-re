#pragma once

// Module 10 (win32-shim), slice 10-S1a: minimal, read-only shim declaration
// model and catalog lookup. Design 10 §4.1/§5.1, design 10-S1a.
//
// Scope: declaration data (export state, LastError policy, call class, ABI
// requirement, profile gate, trap/gap reason, typed-wrapper symbol) plus
// module-key normalization and deterministic catalog lookup. It does NOT
// implement guest-call lowering, synthetic function values, IAT materialization,
// handles, memory, threads or any Win32 behavior. The catalog is immutable;
// unknown imports/exports miss (decl == nullptr) instead of inventing a
// placeholder state. There is deliberately no Unknown export state.
//
// ShimAbiReq is a TEMPORARY input format for module 02 until slice 02-3 lands
// the canonical AbiId/HostTypeSpec: it covers only stdcall with 0..N I32
// arguments and an I32 or void return. It must NOT be extended to express
// u64/float/double/varargs/sret/host-varargs; any such declaration must wait
// for the canonical 02-3 ABI representation and this type is to be replaced
// there. This is a per-declaration requirement, not a second ABI truth source.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace age::engine::win32_shim {

using g32 = std::uint32_t;

// Export availability in one profile. There is no Unknown value.
enum class ExportState : std::uint8_t {
    Implemented,
    PresentUnimplemented,
    AbsentInProfile,
};

// Documented LastError behavior of the API (the wrapper still owns the exact
// threading/mirroring; this is catalog metadata for later slices).
enum class LastErrorPolicy : std::uint8_t {
    Leave,
    ClearOnSuccess,
    SetOnFailure,
    ApiSpecific,
};

enum class CallClass : std::uint8_t {
    Pure,
    CallbackCapable,
    Blocking,
    ServiceBound,
};

enum class ShimCallConv : std::uint8_t {
    Stdcall,
    Cdecl,  // reserved; 10-S1a declarations use Stdcall only
};

// Temporary per-declaration ABI requirement for 02-3 (see header comment).
struct ShimAbiReq {
    ShimCallConv conv = ShimCallConv::Stdcall;
    std::uint8_t fixed_args = 0;
    bool returns_void = false;
};

// Data-driven profile gates. Behavior branches on the gate value, never on the
// symbol name.
enum class ProfileGate : std::uint8_t {
    None,
    FlsExports,
};

// Stored module keys are normalized: lower-case, no path, no ".dll" suffix.
struct ShimSymbolKey {
    std::string_view module;
    std::string_view name;
};

struct ShimDecl {
    std::uint32_t symbol_id = 0;  // build-time stable order; pinned later by 12
    ShimSymbolKey key;
    ShimAbiReq abi_req;
    ExportState state = ExportState::AbsentInProfile;  // when gate is on/None
    LastErrorPolicy last_error = LastErrorPolicy::Leave;
    CallClass call_class = CallClass::Pure;
    ProfileGate gate = ProfileGate::None;
    ExportState state_when_gate_off = ExportState::AbsentInProfile;
    const char* gap_reason = nullptr;      // required non-empty unless Implemented
    const char* wrapper_symbol = nullptr;  // required when Implemented; null otherwise
};

struct ResolvedShim {
    const ShimDecl* decl = nullptr;
    ExportState state = ExportState::AbsentInProfile;
};

namespace shim_detail {

inline char asciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline std::string_view moduleKeyView(std::string_view module) noexcept {
    const std::size_t slash = module.find_last_of("/\\");
    if (slash != std::string_view::npos) module.remove_prefix(slash + 1);
    if (module.size() >= 4) {
        const std::string_view tail = module.substr(module.size() - 4);
        if (tail[0] == '.' && asciiLower(tail[1]) == 'd' &&
            asciiLower(tail[2]) == 'l' && asciiLower(tail[3]) == 'l') {
            module.remove_suffix(4);
        }
    }
    return module;
}

}  // namespace shim_detail

// Returns the normalized module key: basename only, lower-case, no ".dll".
inline std::string normalizeShimModuleKey(std::string_view module) {
    const std::string_view view = shim_detail::moduleKeyView(module);
    std::string result;
    result.reserve(view.size());
    for (char c : view) result.push_back(shim_detail::asciiLower(c));
    return result;
}

// True when a *stored* module key is already normalized (lower-case, no path,
// no ".dll"). Performs no allocation.
inline bool isNormalizedShimModuleKey(std::string_view key) noexcept {
    if (key.empty()) return false;
    for (char c : key) {
        if (c == '/' || c == '\\') return false;
        if (c >= 'A' && c <= 'Z') return false;
    }
    if (key.size() >= 4) {
        const std::string_view tail = key.substr(key.size() - 4);
        if (tail[0] == '.' && shim_detail::asciiLower(tail[1]) == 'd' &&
            shim_detail::asciiLower(tail[2]) == 'l' &&
            shim_detail::asciiLower(tail[3]) == 'l') {
            return false;
        }
    }
    return true;
}

// Case-insensitive comparison of module keys after path/".dll" normalization.
inline bool shimModuleKeysEqual(std::string_view a, std::string_view b) noexcept {
    const std::string_view av = shim_detail::moduleKeyView(a);
    const std::string_view bv = shim_detail::moduleKeyView(b);
    if (av.size() != bv.size()) return false;
    for (std::size_t i = 0; i < av.size(); ++i) {
        if (shim_detail::asciiLower(av[i]) != shim_detail::asciiLower(bv[i])) {
            return false;
        }
    }
    return true;
}

class ShimCatalog {
public:
    constexpr ShimCatalog() noexcept = default;
    explicit constexpr ShimCatalog(std::span<const ShimDecl> declarations) noexcept
        : declarations_(declarations) {}

    ResolvedShim resolve_import(std::string_view module, std::string_view name,
                                bool fls_exports_present) const noexcept {
        return resolve(module, name, fls_exports_present);
    }

    ResolvedShim resolve_dynamic_export(std::string_view module_,
                                        std::string_view name,
                                        bool fls_exports_present) const noexcept {
        return resolve(module_, name, fls_exports_present);
    }

    std::span<const ShimDecl> declarations() const noexcept {
        return declarations_;
    }

private:
    ResolvedShim resolve(std::string_view module, std::string_view name,
                         bool fls_exports_present) const noexcept {
        for (const ShimDecl& decl : declarations_) {
            if (decl.key.name != name) continue;
            if (!shimModuleKeysEqual(module, decl.key.module)) continue;
            ResolvedShim resolved;
            resolved.decl = &decl;
            resolved.state =
                (decl.gate == ProfileGate::FlsExports && !fls_exports_present)
                    ? decl.state_when_gate_off
                    : decl.state;
            return resolved;
        }
        return ResolvedShim{};  // miss: decl == nullptr, no fabricated state
    }

    std::span<const ShimDecl> declarations_{};
};

}  // namespace age::engine::win32_shim
