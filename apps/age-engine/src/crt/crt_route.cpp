#include "crt/crt_route.h"

#include <algorithm>
#include <map>
#include <string_view>
#include <tuple>
#include <utility>

namespace age::engine::crt {
namespace {

// Pinned AGE baseline from the module 11 design (PE32 x86;
// corpus/assets/age/AGE.EXE__dumped.sectfix.EXE). The manifest is pin data,
// not a runtime check; 12 validates the manifest against the current image.
constexpr std::array<std::uint8_t, 32> kAgeSha256 = {
    0x19, 0x37, 0xf0, 0x86, 0x28, 0xef, 0xce, 0xbb,
    0xf4, 0xcd, 0xcf, 0x8f, 0xbb, 0x0c, 0x06, 0x6a,
    0x83, 0xb4, 0xc5, 0x79, 0xcd, 0x99, 0x25, 0xca,
    0x7b, 0x44, 0x1d, 0xe3, 0x43, 0xd3, 0xb1, 0x34,
};

bool is_all_zero(const std::array<std::uint8_t, 32>& bytes) noexcept {
    for (const std::uint8_t byte : bytes) {
        if (byte != 0) {
            return false;
        }
    }
    return true;
}

bool is_varargs_abi(CrtAbi abi) noexcept {
    return abi == CrtAbi::VarargsGuest || abi == CrtAbi::HostVarargs;
}

bool owner_allowed(CrtRoute route, CrtOwner owner) noexcept {
    switch (route) {
        case CrtRoute::Translate:
            // T entries may name a supporting owner (11/01/03/05/07/08/09/10...);
            // any known owner is accepted.
            return true;
        case CrtRoute::Replace:
            // 11 design 3.1: R owner is 11 (memory kernel), 06/07 (EH/exception
            // runtime), 08 (RTTI/exception_ptr), 09 (math/conversion/fenv).
            return owner == CrtOwner::Crt11 || owner == CrtOwner::Eh06 ||
                   owner == CrtOwner::Fault07 || owner == CrtOwner::Rtti08 ||
                   owner == CrtOwner::Fp09;
        case CrtRoute::Forward:
            // 11 design 3.1: F owner is 09/11 (host libm/libc).
            return owner == CrtOwner::Crt11 || owner == CrtOwner::Fp09;
        case CrtRoute::Shim:
            // 11 design 3.5/3.11: S is owned by 10's shim.
            return owner == CrtOwner::Win3210;
        case CrtRoute::Abort:
            // 11 design 3.1: Abort enters the 06/07 termination stub.
            return owner == CrtOwner::Eh06 || owner == CrtOwner::Fault07;
    }
    return false;
}

bool stage0_allowed(CrtRoute route, CrtStage0 stage0) noexcept {
    // NormalExitSpecial is a projection alias for a future CrtCallOverride
    // (06 NormalExitSpecialOverride), never a function-level Stage 0 value.
    if (stage0 == CrtStage0::NormalExitSpecial) {
        return false;
    }
    switch (route) {
        case CrtRoute::Translate:
            // Stage 0 still translates (Translate), or a full-set-only T route
            // may be absent/terminating in Stage 0 (TerminateIfReached/Unreachable).
            return stage0 == CrtStage0::Translate ||
                   stage0 == CrtStage0::TerminateIfReached ||
                   stage0 == CrtStage0::Unreachable;
        case CrtRoute::Replace:
        case CrtRoute::Forward:
        case CrtRoute::Shim:
            // Host-side route in Stage 0 (Replace), or absent/terminating.
            return stage0 == CrtStage0::Replace ||
                   stage0 == CrtStage0::TerminateIfReached ||
                   stage0 == CrtStage0::Unreachable;
        case CrtRoute::Abort:
            return stage0 == CrtStage0::TerminateIfReached ||
                   stage0 == CrtStage0::Unreachable;
    }
    return false;
}

bool abi_allowed(CrtRoute route, CrtAbi abi) noexcept {
    switch (route) {
        case CrtRoute::Translate:
            // T may use special guest ABIs (ST0/va_list/guest varargs/helper
            // flags), but host-varargs and Win32 shim ABIs are host-owned
            // exceptions, not T guest ABIs. T never carries a host_symbol, so
            // HostVarargs is rejected here.
            return abi != CrtAbi::Win32Shim && abi != CrtAbi::HostVarargs;
        case CrtRoute::Replace:
            // R may use Normal/special host entries, including the A7/A24
            // host-varargs exception; Win32Shim is S-only.
            return abi != CrtAbi::Win32Shim;
        case CrtRoute::Forward:
            // F forwards only numeric host library entries.
            return abi == CrtAbi::Normal || abi == CrtAbi::St0ToSt0 ||
                   abi == CrtAbi::St0ToI32 || abi == CrtAbi::St0ToI64;
        case CrtRoute::Shim:
            // S is either a normal Win32 shim call or the wsprintfA-style
            // host-varargs exception (A7); it is never a guest ABI.
            return abi == CrtAbi::Win32Shim || abi == CrtAbi::HostVarargs;
        case CrtRoute::Abort:
            return abi == CrtAbi::Normal || abi == CrtAbi::St0ToSt0 ||
                   abi == CrtAbi::St0ToI32 || abi == CrtAbi::St0ToI64;
    }
    return false;
}

void add_error(std::vector<CrtRouteError>& errors,
               const char* code,
               std::string_view module,
               std::uint32_t ea,
               std::string_view symbol,
               std::string detail) {
    CrtRouteError error;
    error.code = code;
    error.module = std::string(module);
    error.ea = ea;
    error.symbol = std::string(symbol);
    error.detail = std::move(detail);
    errors.push_back(std::move(error));
}

void sort_errors(std::vector<CrtRouteError>& errors) {
    std::sort(errors.begin(), errors.end(),
              [](const CrtRouteError& lhs, const CrtRouteError& rhs) {
                  return std::tie(lhs.module, lhs.ea, lhs.code, lhs.symbol, lhs.detail,
                                  lhs.call_ea, lhs.caller_ea) <
                         std::tie(rhs.module, rhs.ea, rhs.code, rhs.symbol, rhs.detail,
                                  rhs.call_ea, rhs.caller_ea);
              });
}

void validate_entry(const CrtManifest& manifest,
                    const CrtEntry& entry,
                    std::vector<CrtRouteError>& errors) {
    const std::string_view module(entry.module);
    const std::string_view symbol(entry.symbol);

    if (entry.module.empty() || entry.module != manifest.module) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "entry.module does not match manifest.module");
    }
    if (entry.pe_sha256 != manifest.pe_sha256) {
        add_error(errors, "crt_manifest_sha_mismatch", module, entry.ea, symbol,
                  "entry.pe_sha256 does not match manifest.pe_sha256");
    }
    if (entry.ea == 0) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "entry.ea is zero");
    }
    if (entry.evidence.empty()) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "entry.evidence is missing (review evidence is required)");
    }

    const bool route_known = is_known(entry.route);
    const bool class_known = is_known(entry.cls);
    const bool owner_known = is_known(entry.owner);
    const bool abi_known = is_known(entry.abi);
    const bool stage0_known = is_known(entry.stage0);

    if (!route_known) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "unknown/reserved CrtRoute value " +
                      std::to_string(static_cast<unsigned>(entry.route)));
    }
    if (!class_known) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "unknown/reserved CrtClass value " +
                      std::to_string(static_cast<unsigned>(entry.cls)));
    }
    if (!owner_known) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "unknown/reserved CrtOwner value " +
                      std::to_string(static_cast<unsigned>(entry.owner)));
    }
    if (!abi_known) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "unknown/reserved CrtAbi value " +
                      std::to_string(static_cast<unsigned>(entry.abi)));
    }
    if (!stage0_known) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "unknown/reserved CrtStage0 value " +
                      std::to_string(static_cast<unsigned>(entry.stage0)));
    }

    if (entry.stage0 == CrtStage0::NormalExitSpecial) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "NormalExitSpecial is a call-site override alias, not a function-level stage0");
    }

    if (route_known && owner_known && !owner_allowed(entry.route, entry.owner)) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  std::string("owner ") + crt_owner_name(entry.owner) +
                      " is not valid for route " + crt_route_name(entry.route));
    }
    if (route_known && stage0_known && !stage0_allowed(entry.route, entry.stage0)) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  std::string("stage0 ") + crt_stage0_name(entry.stage0) +
                      " is not valid for route " + crt_route_name(entry.route));
    }
    if (route_known && abi_known && !abi_allowed(entry.route, entry.abi)) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  std::string("abi ") + crt_abi_name(entry.abi) +
                      " is not valid for route " + crt_route_name(entry.route));
    }

    if (abi_known && entry.is_variadic != is_varargs_abi(entry.abi)) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "is_variadic must be true exactly for VarargsGuest/HostVarargs ABIs");
    }
    if (abi_known && entry.abi != CrtAbi::Normal && entry.address_taken_ok) {
        add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                  "address_taken_ok must be false for a non-Normal ABI");
    }

    if (!route_known) {
        return;
    }

    switch (entry.route) {
        case CrtRoute::Translate:
            if (!entry.host_symbol.empty() || !entry.host_signature.empty()) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "a T entry must not carry host_symbol/host_signature");
            }
            break;
        case CrtRoute::Replace:
        case CrtRoute::Forward:
            if (entry.host_symbol.empty()) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "a non-T entry requires host_symbol");
            }
            if (entry.host_signature.empty()) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "a non-T entry requires host_signature");
            }
            if (entry.abi_id == 0) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "a non-T entry requires a nonzero 02 abi_id");
            }
            if (entry.needs_guest_ptd || entry.needs_guest_heap) {
                add_error(errors, "crt_r_forbidden_state", module, entry.ea, symbol,
                          "an R/F entry must not require guest PTD or guest heap");
            }
            break;
        case CrtRoute::Shim:
            if (entry.host_symbol.empty()) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "an S entry requires host_symbol");
            }
            if (entry.host_signature.empty()) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "an S entry requires host_signature");
            }
            if (entry.abi_id == 0) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "an S entry requires a nonzero 02 abi_id");
            }
            break;
        case CrtRoute::Abort:
            if (entry.host_symbol.empty()) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "an Abort entry requires host_symbol");
            }
            if (entry.abi_id == 0) {
                add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                          "an Abort entry requires a nonzero 02 abi_id");
            }
            // 11 design 3.1.1 lists Abort as CrtEntry{route,stage0,host_symbol};
            // host_signature is not required for Abort.
            break;
    }

    // 11 design 5.3.3: a Stage 0 host override (e.g. __CxxThrowException's
    // eh::stage0::terminate) is a machine-readable host entry for stage0 ==
    // Replace, only on a host route. It must not be note-only or half-filled.
    const bool stage0_host_present =
        !entry.stage0_host.host_symbol.empty() ||
        !entry.stage0_host.host_signature.empty() ||
        entry.stage0_host.abi_id != 0 ||
        entry.stage0_host.abi != CrtAbi::Normal ||
        entry.stage0_host.abi_id_placeholder ||
        entry.stage0_host.host_metadata_placeholder;
    if (stage0_host_present) {
        if (entry.route == CrtRoute::Translate || entry.route == CrtRoute::Abort) {
            add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                      "stage0_host is only valid on an R/F/S entry");
        }
        if (entry.stage0 != CrtStage0::Replace) {
            add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                      "stage0_host requires stage0=Replace");
        }
        if (entry.stage0_host.host_symbol.empty()) {
            add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                      "stage0_host requires host_symbol");
        }
        if (entry.stage0_host.host_signature.empty()) {
            add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                      "stage0_host requires host_signature");
        }
        if (entry.stage0_host.abi_id == 0) {
            add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                      "stage0_host requires a nonzero Stage 0 host abi_id");
        }
        if (!is_known(entry.stage0_host.abi)) {
            add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                      "unknown/reserved stage0_host.abi value " +
                          std::to_string(static_cast<unsigned>(entry.stage0_host.abi)));
        } else if (!abi_allowed(entry.route, entry.stage0_host.abi)) {
            add_error(errors, "crt_entry_invalid", module, entry.ea, symbol,
                      std::string("stage0_host.abi ") + crt_abi_name(entry.stage0_host.abi) +
                          " is not valid for route " + crt_route_name(entry.route));
        }
    }
}

// Builders for the bundled startup route data. All entries share the same
// module/sha; fields not explicitly set retain fail-closed defaults. The
// synthetic abi_id values below stand in for 02's canonical AbiId until 02/12
// integration (A31); they are not a second ABI table.
constexpr const char* kEvStartup = "11 design 3.2 A (startup/exit); design-03 3.4";
constexpr const char* kEvStartupException = "11 design 3.2 A / 3.8.1 (startup ExceptionPtr, Keep)";
constexpr const char* kEvInitializer = "11 design 3.2 A (C/C++ initializer route)";
constexpr const char* kEvTlsPtd = "11 design 3.2 A / 3.2.4 E (PTD/TLS/FLS)";
constexpr const char* kEvSecurity = "11 design 3.2 A (security cookie)";
constexpr const char* kEvAlloc = "11 design 3.2.1 B (allocation T)";
constexpr const char* kEvStore = "11 design 3.2 A / 3.2.4 E (process state)";
constexpr const char* kEvMemory = "11 design 3.2.1 B / 3.3.4; design-03 3.4";
constexpr const char* kEvFenv = "11 design 3.2 A / 3.7.2 / 4.7; 09 M1 model";
constexpr const char* kEvEh = "11 design 3.2 C / 3.10; 06 4.3";
constexpr const char* kEvTypeMatch = "11 design 3.2 C / 3.10; A6; 06 4.6";
constexpr const char* kEvExceptionPtr =
    "11 design 3.2 C / 3.6.2 / 5.3.2 (R(08) default N gate); 08 design 3.6 / 4.3";

CrtEntry make_entry(std::uint32_t ea,
                    const char* symbol,
                    CrtRoute route,
                    CrtClass cls,
                    CrtOwner owner,
                    CrtStage0 stage0,
                    const char* evidence,
                    const char* note) {
    CrtEntry entry;
    entry.module = "AGE";
    entry.pe_sha256 = kAgeSha256;
    entry.ea = ea;
    entry.symbol = symbol != nullptr ? symbol : "";
    entry.route = route;
    entry.cls = cls;
    entry.owner = owner;
    entry.stage0 = stage0;
    entry.evidence = evidence != nullptr ? evidence : "";
    entry.note = note != nullptr ? note : "";
    return entry;
}

CrtEntry make_t(std::uint32_t ea,
                const char* symbol,
                CrtClass cls,
                const char* evidence,
                const char* note = "") {
    CrtEntry entry = make_entry(ea, symbol, CrtRoute::Translate, cls, CrtOwner::Crt11,
                                CrtStage0::Translate, evidence, note);
    entry.abi = CrtAbi::Normal;
    entry.abi_id = 0;
    entry.address_taken_ok = true;
    return entry;
}

CrtEntry make_r(std::uint32_t ea,
                const char* symbol,
                CrtOwner owner,
                CrtClass cls,
                CrtAbi abi,
                std::uint32_t abi_id,
                const char* host_symbol,
                const char* host_signature,
                bool address_taken_ok,
                CrtStage0 stage0,
                const char* evidence,
                const char* note = "") {
    CrtEntry entry = make_entry(ea, symbol, CrtRoute::Replace, cls, owner, stage0,
                                evidence, note);
    entry.abi = abi;
    entry.abi_id = abi_id;
    entry.host_symbol = host_symbol != nullptr ? host_symbol : "";
    entry.host_signature = host_signature != nullptr ? host_signature : "";
    entry.address_taken_ok = address_taken_ok;
    // 11-S1: abi_id and host metadata are synthetic placeholders until 02/12
    // (and the owner modules) integrate. Machine-readable so consumers cannot
    // mistake them for canonical AbiId/HostTypeSpec.
    entry.abi_id_placeholder = true;
    entry.host_metadata_placeholder = true;
    return entry;
}

const CrtManifest& build_startup_manifest() {
    static const CrtManifest manifest = [] {
        CrtManifest m;
        m.schema_version = kCrtManifestSchemaVersion;
        m.module = "AGE";
        m.pe_sha256 = kAgeSha256;
        m.startup_exception_ptr = StartupExceptionPtrRoute::Keep;
        m.coverage = CrtManifestCoverage::StartupSubset;
        std::vector<CrtEntry>& e = m.entries;

        // ---- Startup/exit T routes (11 design 3.2 A; design-03 3.4) ----
        // The PE entry 'start' is an 01 root; its body is a T guest function.
        e.push_back(make_t(0x4EDBDEu, "start", CrtClass::Startup, kEvStartup,
                           "PE entry; T body; 01 root"));
        e.push_back(make_t(0x4EDA71u, "___tmainCRTStartup", CrtClass::Startup, kEvStartup,
                           "T body; SEH4 frame is 06's; 01 root (design 11 3.2 A)"));
        e.push_back(make_t(0x4EE154u, "__cinit", CrtClass::Startup, kEvStartup));
        e.push_back(make_t(0x4EE130u, "__initterm_e", CrtClass::Startup, kEvStartup,
                           "keeps guest non-zero early-stop semantics"));
        e.push_back(make_t(0x504233u, "__ioinit", CrtClass::Startup, kEvStartup));
        e.push_back(make_t(0x5040E1u, "__setargv", CrtClass::Startup, kEvStartup));
        e.push_back(make_t(0x503E6Bu, "__setenvp", CrtClass::Startup, kEvStartup));
        e.push_back(make_t(0x503E0Cu, "__wincmdln", CrtClass::Startup, kEvStartup));
        e.push_back(make_t(0x50419Cu, "___crtGetEnvironmentStringsA", CrtClass::Startup,
                           kEvStartup));
        e.push_back(make_t(0x5044C4u, "__security_init_cookie", CrtClass::Startup,
                           kEvSecurity));
        e.push_back(make_t(0x4E73EBu, "__security_check_cookie", CrtClass::Runtime,
                           kEvSecurity,
                           "guest cookie check; failure -> 07 termination"));
        e.push_back(make_t(0x4F0F4Fu, "___report_gsfailure", CrtClass::Runtime,
                           kEvSecurity));
        e.push_back(make_t(0x4F142Eu, "__call_reportfault", CrtClass::Runtime,
                           kEvSecurity));

        // ---- Allocation (T; guest CRT code + 04/10) ----
        e.push_back(make_t(0x4FA2D4u, "__heap_init", CrtClass::Alloc, kEvAlloc,
                           "guest heap init; T; HeapCreate is S(10)"));
        e.push_back(make_t(0x4EA519u, "_malloc", CrtClass::Alloc, kEvAlloc,
                           "T guest allocation; not R"));
        e.push_back(make_t(0x4EA462u, "_free", CrtClass::Alloc, kEvAlloc,
                           "T guest allocation; not R"));
        e.push_back(make_t(0x4E7D0Du, "operator new", CrtClass::Alloc, kEvAlloc,
                           "T guest allocation; failure path uses guest new_handler"));

        // ---- PTD / TLS / FLS / thread-startup state (T) ----
        e.push_back(make_t(0x4F0CE5u, "__mtinit", CrtClass::ThreadCrt, kEvTlsPtd,
                           "FLS/TLS/PTD; default profile Present"));
        e.push_back(make_t(0x4F09C4u, "__mtterm", CrtClass::ThreadCrt, kEvTlsPtd,
                           "failure path only; normal exit does not call it"));
        e.push_back(make_t(0x4F0B2Eu, "__getptd", CrtClass::ThreadCrt, kEvTlsPtd));
        e.push_back(make_t(0x4F0AB5u, "__getptd_noexit", CrtClass::ThreadCrt, kEvTlsPtd));
        e.push_back(make_t(0x4F0A01u, "__initptd", CrtClass::ThreadCrt, kEvTlsPtd));
        e.push_back(make_t(0x4F0C77u, "__freeptd", CrtClass::ThreadCrt, kEvTlsPtd));
        e.push_back(make_t(0x4F0B48u, "_freefls", CrtClass::ThreadCrt, kEvTlsPtd,
                           "FLS callback; design also spells 0x4F0B48 __freefls"));

        // ---- atexit / exit / process state (T) ----
        e.push_back(make_t(0x4E873Du, "_atexit", CrtClass::Runtime, kEvStartup));
        e.push_back(make_t(0x4E86D0u, "__onexitinit", CrtClass::Runtime, kEvStartup));
        e.push_back(make_t(0x4EE1EBu, "doexit", CrtClass::Runtime, kEvStartup,
                           "SEH4 frame is 06's; ExitProcess is S(10)"));
        e.push_back(make_t(0x4EE32Bu, "_exit", CrtClass::Runtime, kEvStartup));
        e.push_back(make_t(0x4EE341u, "__exit", CrtClass::Runtime, kEvStartup));
        e.push_back(make_t(0x4EE357u, "__cexit", CrtClass::Runtime, kEvStartup));
        e.push_back(make_t(0x4EE366u, "__c_exit", CrtClass::Runtime, kEvStartup));
        e.push_back(make_t(0x4E8C80u, "_set_se_translator", CrtClass::Runtime, kEvStore,
                           "T; writes guest PTD +0x80 via 11 accessor; A/07"));
        e.push_back(make_t(0x4E8C21u, "_set_new_handler", CrtClass::Runtime, kEvStore,
                           "T; Encode/DecodePointer are S(10)"));
        e.push_back(make_t(0x503DBCu, "__CxxUnhandledExceptionFilter", CrtClass::Runtime,
                           "11 design 3.2 C (T); 07/10 UEF callback",
                           "T; Stage 0 does not call guest UEF"));
        {
            // 11 design 3.2.2/3.7.2/5.3.2 (A17): T in the full set, Stage 0
            // filter is dropped (not generated). It is a T route with a
            // non-Translate Stage 0 disposition, not default T.
            CrtEntry xcpt = make_t(0x4FA18Au, "__XcptFilter", CrtClass::Runtime,
                                   "11 design 3.2 C / 3.7.2 / 5.3.2 (T full; Stage0 filter dropped; A17)",
                                   "T full-set; Stage 0 filter dropped; 09 FpExceptionMap / 06 call");
            xcpt.stage0 = CrtStage0::TerminateIfReached;
            e.push_back(std::move(xcpt));
        }

        // ---- C/C++ initializer functions ----
        e.push_back(make_t(0x4F110Fu, "sub_4F110F", CrtClass::Startup, kEvInitializer));
        e.push_back(make_t(0x4F1644u, "sub_4F1644", CrtClass::Startup, kEvInitializer));
        e.push_back(make_t(0x503DFEu, "sub_503DFE", CrtClass::Startup, kEvInitializer,
                           "C initializer #7; SetUnhandledExceptionFilter is S(10)"));
        e.push_back(make_t(0x51C2A9u, "sub_51C2A9", CrtClass::Startup, kEvInitializer,
                           "C++ initializer #16; startup __ExceptionPtr route"));

        // ---- Startup __ExceptionPtr object model (Keep default; T) ----
        e.push_back(make_t(0x50CBB1u, "_InitBadAllocException", CrtClass::Rtti,
                           kEvStartupException));
        e.push_back(make_t(0x50CA1Fu, "_CopyException", CrtClass::Rtti,
                           kEvStartupException));
        e.push_back(make_t(0x50C332u, "__ExceptionPtr", CrtClass::Rtti,
                           kEvStartupException,
                           "constructor at this EA; independent 0x54-byte guest object"));
        e.push_back(make_t(0x50C2BAu, "_CallCopyCtor", CrtClass::Rtti,
                           kEvStartupException));

        // ---- R(09) startup fenv model entries (M1 no-op/model) ----
        e.push_back(make_r(0x4E7F38u, "__fpmath", CrtOwner::Fp09, CrtClass::FpFenv,
                           CrtAbi::Normal, 3u, "crt_math::clear_fp_status",
                           "void crt_math::clear_fp_status()", false,
                           CrtStage0::Replace, kEvFenv,
                           "M1 no-op/fnclex; host name from 11 4.7 example; 09/12 may finalize"));
        e.push_back(make_r(0x4F2525u, "__setdefaultprecision", CrtOwner::Fp09,
                           CrtClass::FpFenv, CrtAbi::Normal, 4u,
                           "crt_math::set_default_precision",
                           "void crt_math::set_default_precision()", false,
                           CrtStage0::Replace, kEvFenv,
                           "M1 model constant PC=53; host name from 11 4.7 example; 09/12 may finalize"));

        // ---- R(11) memory-kernel routes (11-S2 implements; route data only) ----
        e.push_back(make_r(0x4E74B0u, "_memcpy", CrtOwner::Crt11, CrtClass::MemKernel,
                           CrtAbi::Normal, 1u, "crt_memcpy",
                           "g32 crt_memcpy(g32 dst, g32 src, u32 n)", true,
                           CrtStage0::Replace, kEvMemory,
                           "11-S2 memory helper not implemented in 11-S1; overlap defaults to copy/UB"));
        e.push_back(make_r(0x4E78E0u, "_memcpy_0", CrtOwner::Crt11, CrtClass::MemKernel,
                           CrtAbi::Normal, 1u, "crt_memcpy",
                           "g32 crt_memcpy(g32 dst, g32 src, u32 n)", true,
                           CrtStage0::Replace, kEvMemory,
                           "same host entry/alias as _memcpy; distinct EA 0x4E78E0; 11-S2 helper not implemented"));
        e.push_back(make_r(0x4E7400u, "_memset", CrtOwner::Crt11, CrtClass::MemKernel,
                           CrtAbi::Normal, 2u, "crt_memset",
                           "g32 crt_memset(g32 dst, u8 v, u32 n)", true,
                           CrtStage0::Replace, kEvMemory,
                           "11-S2 memory helper not implemented in 11-S1; SSE2 chunks are not entries"));

        // ---- EH runtime: __CxxThrowException is function-level R(06) ----
        {
            CrtEntry thrower = make_r(
                0x4E8A6Eu, "__CxxThrowException", CrtOwner::Eh06, CrtClass::EhRuntime,
                CrtAbi::Normal, 5u, "eh::throw_cxx", "void eh::throw_cxx(g32 obj, g32 ti)",
                true, CrtStage0::Replace, kEvEh,
                "function-level R(06) covers 374 calls; full host entry is eh::throw_cxx; "
                "Stage 0 host entry is the machine-readable stage0_host override");
            // 11 design 5.3.3: Stage 0 CrtEntry host_symbol is 06's Stage 0
            // terminate entry, not the full-set host throw. The stage0_host
            // override makes this mechanically readable (not note-only).
            thrower.stage0_host.host_symbol = "eh::stage0::terminate";
            thrower.stage0_host.host_signature =
                "void eh::stage0::terminate(EhAbortKind, const EhAbortSite&)";
            thrower.stage0_host.abi = CrtAbi::Normal;
            thrower.stage0_host.abi_id = thrower.abi_id;
            thrower.stage0_host.abi_id_placeholder = true;
            thrower.stage0_host.host_metadata_placeholder = true;
            e.push_back(std::move(thrower));
        }
        e.push_back(make_r(0x4E7094u, "___CxxFrameHandler3", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 6u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "handler stubs are not entries; 06 host EH owns the implementation"));
        e.push_back(make_r(0x4F04C9u, "FindHandler", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 7u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh));
        e.push_back(make_r(0x4F03C2u, "FindHandlerForForeignException", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 8u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "uses 07 guest_dispatch_search/record"));
        e.push_back(make_r(0x4EFFA1u, "CallCatchBlock", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 9u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh));
        e.push_back(make_r(0x4EFD3Fu, "___FrameUnwindToState", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 10u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh));
        e.push_back(make_r(0x4F02C9u, "___BuildCatchObject", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 11u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "design lists two EAs under ___BuildCatchObject*; exact names to be confirmed by 02"));
        e.push_back(make_r(0x4F014Au, "___BuildCatchObject", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 12u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "design lists two EAs under ___BuildCatchObject*; exact names to be confirmed by 02"));
        e.push_back(make_r(0x4EFE59u, "___DestructExceptionObject", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 13u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "host lifetime owned by 06 (A22)"));
        e.push_back(make_r(0x4E70FDu, "_CallSETranslator", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 14u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "uses 07 guest_dispatch_search/record"));
        e.push_back(make_r(0x505240u, "__IsNonwritableInCurrentImage", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 15u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "only caller is R(06) 0x4F1290; host check by 06"));
        e.push_back(make_r(0x4F1290u, "SEH4_handler@0x4F1290", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 16u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "design gives no symbol; EA is the identity; SEH4 handler runtime, not generated"));
        e.push_back(make_r(0x506032u, "_EH4_CallFilterFunc", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 17u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh));
        e.push_back(make_r(0x506049u, "_EH4_TransferToHandler", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 18u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh));
        e.push_back(make_r(0x506062u, "_EH4_GlobalUnwind2", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 19u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh));
        e.push_back(make_r(0x50607Bu, "_EH4_LocalUnwind", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 20u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh));
        // 11 design 3.2.2: PTD +0x98 exception-object chain, R(06)/not generated
        // (host EH takes over; no T default).
        e.push_back(make_r(0x4E72E6u, "__CreateFrameInfo", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 29u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "guest EH runtime object chain; R(06), not generated"));
        e.push_back(make_r(0x4E7312u, "__IsExceptionObjectToBeDestroyed", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 30u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "guest EH runtime object chain; R(06), not generated"));
        e.push_back(make_r(0x4E7339u, "__FindAndUnlinkFrame", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 31u, "eh_runtime",
                           "06 eh_runtime entry (HostTypeSpec pending 06/12)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "guest EH runtime object chain; R(06), not generated"));
        e.push_back(make_r(0x4F0E60u, "terminate", CrtOwner::Eh06, CrtClass::EhRuntime,
                           CrtAbi::Normal, 21u, "eh::terminate",
                           "void eh::terminate(EhAbortKind, const EhAbortSite&)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "06 host termination; guest body not generated"));
        e.push_back(make_r(0x4F0EACu, "_inconsistency", CrtOwner::Eh06,
                           CrtClass::EhRuntime, CrtAbi::Normal, 22u, "eh::terminate",
                           "void eh::terminate(EhAbortKind, const EhAbortSite&)", false,
                           CrtStage0::TerminateIfReached, kEvEh,
                           "06 host termination; guest body not generated"));
        e.push_back(make_r(0x4EFC8Au, "___TypeMatch", CrtOwner::Rtti08, CrtClass::Rtti,
                           CrtAbi::Normal, 23u, "rtti::type_match",
                           "bool rtti::type_match(g32 ht, g32 ct, g32 ti)", false,
                           CrtStage0::Replace, kEvTypeMatch,
                           "R(08) canonical helper; not 06's runtime"));

        // ---- R(08) current_exception/rethrow gate entries (11 design 3.2.2/
        // 3.6.2): default N gate -> 08 rtti::unsupported_current_exception;
        // not T (would read stale PTD +0x88/+0x90). Stage 0 TerminateIfReached. ----
        e.push_back(make_r(0x4FE7B9u, "std::current_exception", CrtOwner::Rtti08,
                           CrtClass::Rtti, CrtAbi::Normal, 24u,
                           "rtti::unsupported_current_exception",
                           "[[noreturn]] void rtti::unsupported_current_exception(g32 site_ea)",
                           false, CrtStage0::TerminateIfReached, kEvExceptionPtr,
                           "default N gate; G/H only; normal MPG path does not enter"));
        e.push_back(make_r(0x50C912u, "_CurrentException", CrtOwner::Rtti08,
                           CrtClass::Rtti, CrtAbi::Normal, 25u,
                           "rtti::unsupported_current_exception",
                           "[[noreturn]] void rtti::unsupported_current_exception(g32 site_ea)",
                           false, CrtStage0::TerminateIfReached, kEvExceptionPtr,
                           "__ExceptionPtr::_CurrentException; default N gate; reads PTD +0x88/+0x90 if T (not T)"));
        e.push_back(make_r(0x50CB73u, "__ExceptionPtrCurrentException", CrtOwner::Rtti08,
                           CrtClass::Rtti, CrtAbi::Normal, 26u,
                           "rtti::unsupported_current_exception",
                           "[[noreturn]] void rtti::unsupported_current_exception(g32 site_ea)",
                           false, CrtStage0::TerminateIfReached, kEvExceptionPtr,
                           "default N gate; G/H only; does not default to T"));
        e.push_back(make_r(0x50C4D0u, "_RethrowException", CrtOwner::Rtti08,
                           CrtClass::Rtti, CrtAbi::Normal, 27u,
                           "rtti::unsupported_current_exception",
                           "[[noreturn]] void rtti::unsupported_current_exception(g32 site_ea)",
                           false, CrtStage0::TerminateIfReached, kEvExceptionPtr,
                           "EA 0x50C4D0 per 08 design/rtti-exception; default N gate; G/H uses 06 raise_cxx_from_record"));
        e.push_back(make_r(0x4FE7D1u, "rethrow_wrapper@0x4FE7D1", CrtOwner::Rtti08,
                           CrtClass::Rtti, CrtAbi::Normal, 28u,
                           "rtti::unsupported_current_exception",
                           "[[noreturn]] void rtti::unsupported_current_exception(g32 site_ea)",
                           false, CrtStage0::TerminateIfReached, kEvExceptionPtr,
                           "design gives 0x4FE7D1 as rethrow wrapper with no symbol; diagnostic label; default N gate"));

        std::sort(e.begin(), e.end(), [](const CrtEntry& lhs, const CrtEntry& rhs) {
            return lhs.ea < rhs.ea;
        });
        return m;
    }();
    return manifest;
}

const std::vector<CrtRouteReservation>& build_reservations() {
    static const std::vector<CrtRouteReservation> reservations = [] {
        std::vector<CrtRouteReservation> r;
        CrtRouteReservation memmove;
        memmove.symbol = "_memmove";
        memmove.route = CrtRoute::Replace;
        memmove.cls = CrtClass::MemKernel;
        memmove.owner = CrtOwner::Crt11;
        memmove.abi = CrtAbi::Normal;
        memmove.address_taken_ok = true;
        memmove.stage0 = CrtStage0::Replace;
        memmove.host_symbol = "crt_memmove";
        memmove.host_signature = "g32 crt_memmove(g32 dst, g32 src, u32 n)";
        memmove.evidence = "11 design 3.2.1 B / 3.3.4; design-03 3.4";
        memmove.note =
            "design gives no fixed EA (0x4EE?); exact entry must come from 02; "
            "11-S2 helper not implemented in this slice";
        r.push_back(std::move(memmove));
        return r;
    }();
    return reservations;
}

}  // namespace

bool is_known(CrtRoute route) noexcept {
    return static_cast<std::uint8_t>(route) <= static_cast<std::uint8_t>(CrtRoute::Abort);
}
bool is_known(CrtClass cls) noexcept {
    return static_cast<std::uint8_t>(cls) <= static_cast<std::uint8_t>(CrtClass::Unknown);
}
bool is_known(CrtOwner owner) noexcept {
    return static_cast<std::uint8_t>(owner) <= static_cast<std::uint8_t>(CrtOwner::Build12);
}
bool is_known(CrtAbi abi) noexcept {
    return static_cast<std::uint8_t>(abi) <= static_cast<std::uint8_t>(CrtAbi::Win32Shim);
}
bool is_known(CrtStage0 stage0) noexcept {
    return static_cast<std::uint8_t>(stage0) <= static_cast<std::uint8_t>(CrtStage0::NormalExitSpecial);
}
bool is_known(StartupExceptionPtrRoute route) noexcept {
    return static_cast<std::uint8_t>(route) <= static_cast<std::uint8_t>(StartupExceptionPtrRoute::Stub);
}
bool is_known(CrtManifestCoverage coverage) noexcept {
    return static_cast<std::uint8_t>(coverage) <=
           static_cast<std::uint8_t>(CrtManifestCoverage::CompleteRouteTable);
}

const char* crt_route_name(CrtRoute route) noexcept {
    switch (route) {
        case CrtRoute::Translate:
            return "T";
        case CrtRoute::Replace:
            return "R";
        case CrtRoute::Forward:
            return "F";
        case CrtRoute::Shim:
            return "S";
        case CrtRoute::Abort:
            return "Abort";
    }
    return "<unknown>";
}

const char* crt_class_name(CrtClass cls) noexcept {
    switch (cls) {
        case CrtClass::Startup:
            return "Startup";
        case CrtClass::Runtime:
            return "Runtime";
        case CrtClass::Stdlib:
            return "Stdlib";
        case CrtClass::Stl:
            return "Stl";
        case CrtClass::EhRuntime:
            return "EhRuntime";
        case CrtClass::Rtti:
            return "Rtti";
        case CrtClass::FpMath:
            return "FpMath";
        case CrtClass::FpFenv:
            return "FpFenv";
        case CrtClass::MemKernel:
            return "MemKernel";
        case CrtClass::Format:
            return "Format";
        case CrtClass::Alloc:
            return "Alloc";
        case CrtClass::ThreadCrt:
            return "ThreadCrt";
        case CrtClass::Win32Import:
            return "Win32Import";
        case CrtClass::Unknown:
            return "Unknown";
    }
    return "<unknown>";
}

const char* crt_owner_name(CrtOwner owner) noexcept {
    switch (owner) {
        case CrtOwner::Crt11:
            return "11";
        case CrtOwner::Loader01:
            return "01";
        case CrtOwner::Abi02:
            return "02";
        case CrtOwner::Codegen03:
            return "03";
        case CrtOwner::Memory04:
            return "04";
        case CrtOwner::Threads05:
            return "05";
        case CrtOwner::Eh06:
            return "06";
        case CrtOwner::Fault07:
            return "07";
        case CrtOwner::Rtti08:
            return "08";
        case CrtOwner::Fp09:
            return "09";
        case CrtOwner::Win3210:
            return "10";
        case CrtOwner::Build12:
            return "12";
    }
    return "<unknown>";
}

const char* crt_abi_name(CrtAbi abi) noexcept {
    switch (abi) {
        case CrtAbi::Normal:
            return "Normal";
        case CrtAbi::St0ToSt0:
            return "St0ToSt0";
        case CrtAbi::St0ToI32:
            return "St0ToI32";
        case CrtAbi::St0ToI64:
            return "St0ToI64";
        case CrtAbi::VaListPtr:
            return "VaListPtr";
        case CrtAbi::VarargsGuest:
            return "VarargsGuest";
        case CrtAbi::HostVarargs:
            return "HostVarargs";
        case CrtAbi::FlagsOut:
            return "FlagsOut";
        case CrtAbi::Win32Shim:
            return "Win32Shim";
    }
    return "<unknown>";
}

const char* crt_stage0_name(CrtStage0 stage0) noexcept {
    switch (stage0) {
        case CrtStage0::Translate:
            return "Translate";
        case CrtStage0::Replace:
            return "Replace";
        case CrtStage0::TerminateIfReached:
            return "TerminateIfReached";
        case CrtStage0::Unreachable:
            return "Unreachable";
        case CrtStage0::NormalExitSpecial:
            return "NormalExitSpecial";
    }
    return "<unknown>";
}

const char* crt_manifest_coverage_name(CrtManifestCoverage coverage) noexcept {
    switch (coverage) {
        case CrtManifestCoverage::StartupSubset:
            return "StartupSubset";
        case CrtManifestCoverage::CompleteRouteTable:
            return "CompleteRouteTable";
    }
    return "<unknown>";
}

std::vector<CrtRouteError> validate_crt_manifest(const CrtManifest& manifest) {
    std::vector<CrtRouteError> errors;

    if (manifest.schema_version != kCrtManifestSchemaVersion) {
        add_error(errors, "crt_entry_invalid", manifest.module, 0, "",
                  "unsupported CrtManifest schema_version " +
                      std::to_string(manifest.schema_version));
    }
    if (!is_known(manifest.coverage)) {
        add_error(errors, "crt_entry_invalid", manifest.module, 0, "",
                  "unknown CrtManifestCoverage value " +
                      std::to_string(static_cast<unsigned>(manifest.coverage)));
    }
    if (!is_known(manifest.startup_exception_ptr)) {
        add_error(errors, "crt_entry_invalid", manifest.module, 0, "",
                  "unknown StartupExceptionPtrRoute value " +
                      std::to_string(static_cast<unsigned>(manifest.startup_exception_ptr)));
    } else if (manifest.startup_exception_ptr == StartupExceptionPtrRoute::Stub) {
        // 11 design 4.1/A13: Stub requires an 08/11 equivalence; this slice has
        // no equivalence, so it fails closed instead of silently ignoring the
        // startup exception_ptr object.
        add_error(errors, "ExceptionPtrStubUnproven", manifest.module, 0, "",
                  "StartupExceptionPtrRoute::Stub requires 08/11 equivalence; default is Keep");
    }
    if (manifest.module.empty()) {
        add_error(errors, "crt_entry_invalid", manifest.module, 0, "",
                  "manifest.module is empty");
    }
    if (is_all_zero(manifest.pe_sha256)) {
        add_error(errors, "crt_entry_invalid", manifest.module, 0, "",
                  "manifest.pe_sha256 is all zero");
    }

    std::map<std::uint32_t, std::size_t> seen;
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        const CrtEntry& entry = manifest.entries[i];
        validate_entry(manifest, entry, errors);
        if (entry.ea != 0) {
            const auto [it, inserted] = seen.emplace(entry.ea, i);
            (void)it;
            if (!inserted) {
                add_error(errors, "crt_route_conflict", entry.module, entry.ea, entry.symbol,
                          "duplicate (module, pe_sha256, ea) manifest entry");
            }
        }
    }

    sort_errors(errors);
    return errors;
}

std::vector<CrtRouteError> validate_crt_route_reservation(
    const CrtRouteReservation& reservation) {
    std::vector<CrtRouteError> errors;
    const std::string_view symbol(reservation.symbol);

    if (reservation.symbol.empty()) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "reservation.symbol is empty");
    }
    if (reservation.evidence.empty()) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "reservation.evidence is missing");
    }

    const bool route_known = is_known(reservation.route);
    const bool class_known = is_known(reservation.cls);
    const bool owner_known = is_known(reservation.owner);
    const bool abi_known = is_known(reservation.abi);
    const bool stage0_known = is_known(reservation.stage0);

    if (!route_known) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "unknown/reserved CrtRoute value " +
                      std::to_string(static_cast<unsigned>(reservation.route)));
    }
    if (!class_known) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "unknown/reserved CrtClass value " +
                      std::to_string(static_cast<unsigned>(reservation.cls)));
    }
    if (!owner_known) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "unknown/reserved CrtOwner value " +
                      std::to_string(static_cast<unsigned>(reservation.owner)));
    }
    if (!abi_known) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "unknown/reserved CrtAbi value " +
                      std::to_string(static_cast<unsigned>(reservation.abi)));
    }
    if (!stage0_known) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "unknown/reserved CrtStage0 value " +
                      std::to_string(static_cast<unsigned>(reservation.stage0)));
    }
    if (reservation.stage0 == CrtStage0::NormalExitSpecial) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "NormalExitSpecial is a call-site override alias, not a function-level stage0");
    }
    if (!route_known) {
        sort_errors(errors);
        return errors;
    }
    if (owner_known && !owner_allowed(reservation.route, reservation.owner)) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  std::string("owner ") + crt_owner_name(reservation.owner) +
                      " is not valid for route " + crt_route_name(reservation.route));
    }
    if (stage0_known && !stage0_allowed(reservation.route, reservation.stage0)) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  std::string("stage0 ") + crt_stage0_name(reservation.stage0) +
                      " is not valid for route " + crt_route_name(reservation.route));
    }
    if (abi_known && !abi_allowed(reservation.route, reservation.abi)) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  std::string("abi ") + crt_abi_name(reservation.abi) +
                      " is not valid for route " + crt_route_name(reservation.route));
    }
    if (abi_known && reservation.is_variadic != is_varargs_abi(reservation.abi)) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "is_variadic must be true exactly for VarargsGuest/HostVarargs ABIs");
    }
    if (abi_known && reservation.abi != CrtAbi::Normal && reservation.address_taken_ok) {
        add_error(errors, "crt_entry_invalid", "", 0, symbol,
                  "address_taken_ok must be false for a non-Normal ABI");
    }

    switch (reservation.route) {
        case CrtRoute::Translate:
            if (!reservation.host_symbol.empty() || !reservation.host_signature.empty()) {
                add_error(errors, "crt_entry_invalid", "", 0, symbol,
                          "a T reservation must not carry host_symbol/host_signature");
            }
            break;
        case CrtRoute::Replace:
        case CrtRoute::Forward:
            if (reservation.host_symbol.empty()) {
                add_error(errors, "crt_entry_invalid", "", 0, symbol,
                          "a non-T reservation requires host_symbol");
            }
            if (reservation.host_signature.empty()) {
                add_error(errors, "crt_entry_invalid", "", 0, symbol,
                          "a non-T reservation requires host_signature");
            }
            if (reservation.needs_guest_ptd || reservation.needs_guest_heap) {
                add_error(errors, "crt_r_forbidden_state", "", 0, symbol,
                          "an R/F reservation must not require guest PTD or guest heap");
            }
            break;
        case CrtRoute::Shim:
            if (reservation.host_symbol.empty()) {
                add_error(errors, "crt_entry_invalid", "", 0, symbol,
                          "an S reservation requires host_symbol");
            }
            if (reservation.host_signature.empty()) {
                add_error(errors, "crt_entry_invalid", "", 0, symbol,
                          "an S reservation requires host_signature");
            }
            break;
        case CrtRoute::Abort:
            if (reservation.host_symbol.empty()) {
                add_error(errors, "crt_entry_invalid", "", 0, symbol,
                          "an Abort reservation requires host_symbol");
            }
            break;
    }

    sort_errors(errors);
    return errors;
}

bool resolve_crt_table(const CrtManifest& manifest,
                       const std::vector<CrtFunctionEntryView>& function_entries,
                       CrtResolvedTable& out,
                       std::vector<CrtRouteError>& errors) {
    errors.clear();

    std::vector<CrtRouteError> local_errors = validate_crt_manifest(manifest);
    if (!local_errors.empty()) {
        errors = std::move(local_errors);
        return false;
    }

    std::map<std::uint32_t, std::size_t> manifest_by_ea;
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        manifest_by_ea.emplace(manifest.entries[i].ea, i);
    }

    std::map<std::uint32_t, const CrtFunctionEntryView*> views_by_ea;
    for (const CrtFunctionEntryView& view : function_entries) {
        if (view.module != manifest.module) {
            add_error(local_errors, "crt_entry_invalid", view.module, view.ea, view.symbol,
                      "function-entry view module does not match manifest.module");
        }
        if (view.pe_sha256 != manifest.pe_sha256) {
            add_error(local_errors, "crt_manifest_sha_mismatch", view.module, view.ea,
                      view.symbol,
                      "function-entry view pe_sha256 does not match manifest.pe_sha256");
        }
        if (view.ea == 0) {
            add_error(local_errors, "crt_entry_invalid", view.module, view.ea, view.symbol,
                      "function-entry view ea is zero");
        }
        const auto inserted = views_by_ea.emplace(view.ea, &view);
        if (!inserted.second) {
            add_error(local_errors, "crt_route_conflict", view.module, view.ea, view.symbol,
                      "duplicate function entry in 02 function-entry view");
        }

        const auto mit = manifest_by_ea.find(view.ea);
        if (mit == manifest_by_ea.end()) {
            if (manifest.coverage != CrtManifestCoverage::CompleteRouteTable) {
                // 11-S1 M1 guard: a startup/subset manifest is not the complete
                // 11 route table. Never materialize an undeclared function as
                // default T; fail closed and require a CompleteRouteTable
                // manifest (or add the design entry).
                add_error(local_errors, "crt_manifest_incomplete", view.module, view.ea,
                          view.symbol,
                          "undeclared 02 function entry with a StartupSubset manifest; "
                          "refusing to default to T (use a CompleteRouteTable manifest)");
            }
            if (view.helper_shape_unclassified) {
                add_error(local_errors, "crt_helper_unclassified", view.module, view.ea,
                          view.symbol,
                          "unclassified helper shape is not in the manifest (must not default to T)");
            }
            if (view.is_import) {
                add_error(local_errors, "crt_entry_target_invalid", view.module, view.ea,
                          view.symbol,
                          "import function entry has no 11 route; imports are S(10) catalog targets");
            }
            continue;
        }

        const CrtEntry& entry = manifest.entries[mit->second];
        if (view.is_import && entry.route != CrtRoute::Shim) {
            add_error(local_errors, "crt_entry_target_invalid", view.module, view.ea,
                      view.symbol,
                      "import function entry must be S(10), not route " +
                          std::string(crt_route_name(entry.route)));
        }
        if (!view.is_import && entry.route == CrtRoute::Shim) {
            add_error(local_errors, "crt_entry_target_invalid", view.module, view.ea,
                      view.symbol,
                      "S entry requires an import or 10 catalog answer (not modeled in 11-S1)");
        }
        if (entry.route != CrtRoute::Translate) {
            if (view.abi_id == 0) {
                add_error(local_errors, "crt_entry_invalid", view.module, view.ea,
                          view.symbol,
                          "non-T entry requires a nonzero 02 abi_id in the function-entry view");
            } else if (view.abi_id != entry.abi_id) {
                add_error(local_errors, "crt_entry_invalid", view.module, view.ea,
                          view.symbol,
                          "02 abi_id differs from the manifest abi_id");
            }
        } else if (entry.abi_id != 0 && view.abi_id != 0 &&
                   entry.abi_id != view.abi_id) {
            add_error(local_errors, "crt_entry_invalid", view.module, view.ea, view.symbol,
                      "02 abi_id differs from the manifest T-entry abi_id");
        }
        if (view.address_taken && entry.route != CrtRoute::Translate) {
            if (!entry.address_taken_ok || entry.abi != CrtAbi::Normal) {
                add_error(local_errors, "crt_address_taken_unsupported", view.module,
                          view.ea, view.symbol,
                          "non-T entry is address-taken but not allowed to be address-taken");
            }
        }
    }

    for (const CrtEntry& entry : manifest.entries) {
        if (views_by_ea.find(entry.ea) == views_by_ea.end()) {
            add_error(local_errors, "crt_entry_target_invalid", entry.module, entry.ea,
                      entry.symbol,
                      "manifest entry target is absent from the 02 function-entry view");
        }
    }

    if (!local_errors.empty()) {
        sort_errors(local_errors);
        errors = std::move(local_errors);
        return false;
    }

    std::vector<CrtEntryResolved> resolved;
    resolved.reserve(views_by_ea.size());
    for (const auto& [ea, view_ptr] : views_by_ea) {
        const CrtFunctionEntryView& view = *view_ptr;
        CrtEntryResolved result;
        const auto mit = manifest_by_ea.find(ea);
        if (mit != manifest_by_ea.end()) {
            result.entry = manifest.entries[mit->second];
            result.is_default_t = false;
            result.resolved_route = result.entry.route;
            if (result.entry.symbol.empty()) {
                result.entry.symbol = view.symbol;
            }
            if (result.entry.abi_id == 0 && view.abi_id != 0) {
                result.entry.abi_id = view.abi_id;
            }
        } else {
            result.entry.module = manifest.module;
            result.entry.pe_sha256 = manifest.pe_sha256;
            result.entry.ea = view.ea;
            result.entry.symbol = view.symbol;
            result.entry.route = CrtRoute::Translate;
            result.entry.cls = CrtClass::Unknown;
            result.entry.owner = CrtOwner::Crt11;
            result.entry.abi = CrtAbi::Normal;
            result.entry.abi_id = view.abi_id;
            result.entry.address_taken_ok = true;
            result.entry.stage0 = CrtStage0::Translate;
            result.entry.note = "default T: not listed in the manifest";
            result.is_default_t = true;
            result.resolved_route = CrtRoute::Translate;
        }
        resolved.push_back(std::move(result));
    }

    out.entries = std::move(resolved);
    out.errors.clear();
    errors.clear();
    return true;
}

const CrtManifest& startup_crt_manifest() noexcept {
    return build_startup_manifest();
}

const std::vector<CrtRouteReservation>& startup_crt_route_reservations() noexcept {
    return build_reservations();
}

}  // namespace age::engine::crt
