// Module 11-S1 CrtRoute probe (pure synthetic data; no AGE asset).
//
// Exercises age::engine::crt's build-time five-value route data and
// validation: CrtRoute{T,R,F,S,Abort}, owner/stage0/full, host_symbol/
// abi_id/host_signature/address_taken_ok and the variadic/PTD/heap flags. It
// checks the startup-CRT route manifest, the R(11) memory routes (helpers are
// 11-S2 and are not implemented here), the R(06) EH runtime routes, the R(08)
// type_match route, and the R(09) startup fenv routes.
//
// This probe does not run guest code, does not generate or execute a CRT,
// does not link age_engine_gen/Zydis or the product/03/10/01/05/06 runtime,
// and does not load AGE. The 02 function-entry view is synthetic: real AbiId/
// HostTypeSpec/FunctionEntry data does not exist yet, and the abi_id values
// are placeholders for that future 02/12 integration.

#include "crt/crt_route.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

using age::engine::crt::CrtAbi;
using age::engine::crt::CrtClass;
using age::engine::crt::CrtEntry;
using age::engine::crt::CrtEntryResolved;
using age::engine::crt::CrtFunctionEntryView;
using age::engine::crt::CrtManifest;
using age::engine::crt::CrtManifestCoverage;
using age::engine::crt::CrtOwner;
using age::engine::crt::CrtResolvedTable;
using age::engine::crt::CrtRoute;
using age::engine::crt::CrtRouteError;
using age::engine::crt::CrtRouteReservation;
using age::engine::crt::CrtStage0;
using age::engine::crt::StartupExceptionPtrRoute;
using age::engine::crt::is_known;
using age::engine::crt::resolve_crt_table;
using age::engine::crt::startup_crt_manifest;
using age::engine::crt::startup_crt_route_reservations;
using age::engine::crt::validate_crt_manifest;
using age::engine::crt::validate_crt_route_reservation;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

bool contains_code(const std::vector<CrtRouteError>& errors, std::string_view code) {
    for (const CrtRouteError& error : errors) {
        if (error.code == code) {
            return true;
        }
    }
    return false;
}

bool errors_sorted(const std::vector<CrtRouteError>& errors) {
    for (std::size_t i = 1; i < errors.size(); ++i) {
        const CrtRouteError& a = errors[i - 1];
        const CrtRouteError& b = errors[i];
        const auto ka = std::tie(a.module, a.ea, a.code, a.symbol, a.detail, a.call_ea, a.caller_ea);
        const auto kb = std::tie(b.module, b.ea, b.code, b.symbol, b.detail, b.call_ea, b.caller_ea);
        if (kb < ka) {
            return false;
        }
    }
    return true;
}

const CrtEntry* find_symbol(const CrtManifest& manifest, std::string_view symbol) {
    for (const CrtEntry& entry : manifest.entries) {
        if (std::string_view(entry.symbol) == symbol) {
            return &entry;
        }
    }
    return nullptr;
}

CrtEntry* find_symbol_mut(CrtManifest& manifest, std::string_view symbol) {
    for (CrtEntry& entry : manifest.entries) {
        if (std::string_view(entry.symbol) == symbol) {
            return &entry;
        }
    }
    return nullptr;
}

const CrtEntry* find_ea(const CrtManifest& manifest, std::uint32_t ea) {
    for (const CrtEntry& entry : manifest.entries) {
        if (entry.ea == ea) {
            return &entry;
        }
    }
    return nullptr;
}

const CrtEntryResolved* find_resolved(const CrtResolvedTable& table, std::uint32_t ea) {
    for (const CrtEntryResolved& entry : table.entries) {
        if (entry.entry.ea == ea) {
            return &entry;
        }
    }
    return nullptr;
}

bool same_entry(const CrtEntryResolved& lhs, const CrtEntryResolved& rhs) {
    return lhs.entry.module == rhs.entry.module &&
           lhs.entry.pe_sha256 == rhs.entry.pe_sha256 &&
           lhs.entry.ea == rhs.entry.ea &&
           lhs.entry.symbol == rhs.entry.symbol &&
           lhs.entry.route == rhs.entry.route &&
           lhs.entry.cls == rhs.entry.cls &&
           lhs.entry.owner == rhs.entry.owner &&
           lhs.entry.abi == rhs.entry.abi &&
           lhs.entry.abi_id == rhs.entry.abi_id &&
           lhs.entry.host_symbol == rhs.entry.host_symbol &&
           lhs.entry.host_signature == rhs.entry.host_signature &&
           lhs.entry.address_taken_ok == rhs.entry.address_taken_ok &&
           lhs.entry.is_variadic == rhs.entry.is_variadic &&
           lhs.entry.needs_guest_ptd == rhs.entry.needs_guest_ptd &&
           lhs.entry.needs_guest_heap == rhs.entry.needs_guest_heap &&
           lhs.entry.stage0 == rhs.entry.stage0 &&
           lhs.entry.stage0_host.host_symbol == rhs.entry.stage0_host.host_symbol &&
           lhs.entry.stage0_host.host_signature == rhs.entry.stage0_host.host_signature &&
           lhs.entry.stage0_host.abi == rhs.entry.stage0_host.abi &&
           lhs.entry.stage0_host.abi_id == rhs.entry.stage0_host.abi_id &&
           lhs.entry.stage0_host.abi_id_placeholder ==
               rhs.entry.stage0_host.abi_id_placeholder &&
           lhs.entry.stage0_host.host_metadata_placeholder ==
               rhs.entry.stage0_host.host_metadata_placeholder &&
           lhs.entry.evidence == rhs.entry.evidence &&
           lhs.entry.note == rhs.entry.note &&
           lhs.entry.abi_id_placeholder == rhs.entry.abi_id_placeholder &&
           lhs.entry.host_metadata_placeholder == rhs.entry.host_metadata_placeholder &&
           lhs.is_default_t == rhs.is_default_t &&
           lhs.resolved_route == rhs.resolved_route;
}

constexpr std::array<std::uint8_t, 32> kSynSha = {
    0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a,
    0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a,
    0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a,
    0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a,
};

CrtManifest make_syn_manifest() {
    CrtManifest manifest;
    manifest.schema_version = 1;
    manifest.module = "SYN";
    manifest.pe_sha256 = kSynSha;
    manifest.startup_exception_ptr = StartupExceptionPtrRoute::Keep;
    // Synthetic mixed manifests describe a complete test route table so that
    // the design-default T path (unlisted view entry) is exercised.
    manifest.coverage = CrtManifestCoverage::CompleteRouteTable;
    return manifest;
}

CrtEntry syn_entry(std::uint32_t ea,
                   CrtRoute route,
                   CrtOwner owner,
                   CrtClass cls,
                   CrtAbi abi,
                   std::uint32_t abi_id,
                   std::string host_symbol,
                   std::string host_signature,
                   bool address_taken_ok,
                   CrtStage0 stage0,
                   bool is_variadic = false) {
    CrtEntry entry;
    entry.module = "SYN";
    entry.pe_sha256 = kSynSha;
    entry.ea = ea;
    entry.symbol = "syn_" + std::to_string(ea);
    entry.route = route;
    entry.cls = cls;
    entry.owner = owner;
    entry.abi = abi;
    entry.abi_id = abi_id;
    entry.host_symbol = std::move(host_symbol);
    entry.host_signature = std::move(host_signature);
    entry.address_taken_ok = address_taken_ok;
    entry.is_variadic = is_variadic;
    entry.stage0 = stage0;
    entry.evidence = "synthetic 11-S1 test evidence";
    return entry;
}

CrtEntry syn_t(std::uint32_t ea, CrtAbi abi = CrtAbi::Normal, bool is_variadic = false) {
    // Non-Normal ABIs must be address_taken_ok=false (validation invariant).
    return syn_entry(ea, CrtRoute::Translate, CrtOwner::Crt11, CrtClass::Startup, abi,
                     0, "", "", abi == CrtAbi::Normal, CrtStage0::Translate, is_variadic);
}

CrtFunctionEntryView syn_view(std::uint32_t ea,
                              std::uint32_t abi_id,
                              bool is_import = false,
                              bool helper_shape_unclassified = false,
                              bool address_taken = false) {
    CrtFunctionEntryView view;
    view.module = "SYN";
    view.pe_sha256 = kSynSha;
    view.ea = ea;
    view.symbol = "syn_" + std::to_string(ea);
    view.abi_id = abi_id;
    view.is_import = is_import;
    view.helper_shape_unclassified = helper_shape_unclassified;
    view.address_taken = address_taken;
    return view;
}

// Mixed T/R/F/S/Abort manifest used to prove the five routes and their fields
// are preserved through validation/resolution.
CrtManifest make_mixed_manifest() {
    CrtManifest manifest = make_syn_manifest();
    manifest.entries.push_back(syn_entry(
        0x1000u, CrtRoute::Forward, CrtOwner::Fp09, CrtClass::FpMath, CrtAbi::St0ToSt0,
        100u, "crt_sqrt", "double crt_sqrt(double)", false, CrtStage0::Replace));
    manifest.entries.push_back(syn_entry(
        0x1001u, CrtRoute::Replace, CrtOwner::Crt11, CrtClass::MemKernel, CrtAbi::Normal,
        110u, "crt_memcpy_alias_a", "g32 crt_memcpy_alias_a(g32, g32, u32)", true,
        CrtStage0::Replace));
    manifest.entries.push_back(syn_entry(
        0x1002u, CrtRoute::Replace, CrtOwner::Crt11, CrtClass::MemKernel, CrtAbi::Normal,
        111u, "crt_memcpy_alias_b", "g32 crt_memcpy_alias_b(g32, g32, u32)", false,
        CrtStage0::Replace));
    manifest.entries.push_back(syn_entry(
        0x2000u, CrtRoute::Shim, CrtOwner::Win3210, CrtClass::Win32Import, CrtAbi::Win32Shim,
        101u, "kernel32_test", "u32 kernel32_test()", false, CrtStage0::Replace));
    manifest.entries.push_back(syn_entry(
        0x2100u, CrtRoute::Shim, CrtOwner::Win3210, CrtClass::Win32Import,
        CrtAbi::HostVarargs, 103u, "wsprintfA", "int wsprintfA(g32, g32, ...)", false,
        CrtStage0::Replace, true));
    manifest.entries.push_back(syn_entry(
        0x3000u, CrtRoute::Abort, CrtOwner::Eh06, CrtClass::EhRuntime, CrtAbi::Normal,
        102u, "eh::abort_stub", "void eh::abort_stub()", false,
        CrtStage0::TerminateIfReached));
    manifest.entries.push_back(syn_t(0x4000u));
    manifest.entries.push_back(syn_t(0x4100u, CrtAbi::VarargsGuest, true));
    return manifest;
}

std::vector<CrtFunctionEntryView> mixed_views() {
    std::vector<CrtFunctionEntryView> views;
    views.push_back(syn_view(0x1000u, 100u));
    views.push_back(syn_view(0x1001u, 110u));
    views.push_back(syn_view(0x1002u, 111u));
    views.push_back(syn_view(0x2000u, 101u, true));
    views.push_back(syn_view(0x2100u, 103u, true));
    views.push_back(syn_view(0x3000u, 102u));
    views.push_back(syn_view(0x4000u, 0u));
    views.push_back(syn_view(0x4100u, 104u));
    views.push_back(syn_view(0x5000u, 0u));  // default T, not in the manifest
    return views;
}

// Build a synthetic 02 view that exactly covers a manifest's declared entries
// (full abi_id for non-T, 0 for the T entries in this slice).
std::vector<CrtFunctionEntryView> views_for_manifest(const CrtManifest& manifest) {
    std::vector<CrtFunctionEntryView> views;
    views.reserve(manifest.entries.size());
    for (const CrtEntry& entry : manifest.entries) {
        CrtFunctionEntryView view;
        view.module = manifest.module;
        view.pe_sha256 = manifest.pe_sha256;
        view.ea = entry.ea;
        view.symbol = entry.symbol;
        view.abi_id = entry.abi_id;
        views.push_back(std::move(view));
    }
    return views;
}

void test_enums_and_names() {
    CHECK(is_known(CrtRoute::Translate) && is_known(CrtRoute::Replace) &&
          is_known(CrtRoute::Forward) && is_known(CrtRoute::Shim) &&
          is_known(CrtRoute::Abort));
    CHECK(!is_known(static_cast<CrtRoute>(5)));
    CHECK(!is_known(static_cast<CrtRoute>(255)));
    CHECK(!is_known(static_cast<CrtClass>(14)));
    CHECK(!is_known(static_cast<CrtOwner>(12)));
    CHECK(!is_known(static_cast<CrtAbi>(9)));
    CHECK(!is_known(static_cast<CrtStage0>(5)));
    CHECK(!is_known(static_cast<StartupExceptionPtrRoute>(2)));
    CHECK(is_known(CrtManifestCoverage::StartupSubset));
    CHECK(is_known(CrtManifestCoverage::CompleteRouteTable));
    CHECK(!is_known(static_cast<CrtManifestCoverage>(2)));
    CHECK(std::string_view(age::engine::crt::crt_route_name(CrtRoute::Translate)) == "T");
    CHECK(std::string_view(age::engine::crt::crt_route_name(CrtRoute::Replace)) == "R");
    CHECK(std::string_view(age::engine::crt::crt_route_name(CrtRoute::Forward)) == "F");
    CHECK(std::string_view(age::engine::crt::crt_route_name(CrtRoute::Shim)) == "S");
    CHECK(std::string_view(age::engine::crt::crt_route_name(CrtRoute::Abort)) == "Abort");
    CHECK(std::string_view(age::engine::crt::crt_route_name(static_cast<CrtRoute>(9))) ==
          "<unknown>");
    CHECK(std::string_view(age::engine::crt::crt_manifest_coverage_name(
              CrtManifestCoverage::StartupSubset)) == "StartupSubset");
    CHECK(std::string_view(age::engine::crt::crt_manifest_coverage_name(
              CrtManifestCoverage::CompleteRouteTable)) == "CompleteRouteTable");
}

void test_startup_manifest_identity_and_validation() {
    const CrtManifest& manifest = startup_crt_manifest();
    CHECK(manifest.schema_version == 1);
    CHECK(manifest.module == "AGE");
    CHECK(manifest.startup_exception_ptr == StartupExceptionPtrRoute::Keep);
    CHECK(manifest.coverage == CrtManifestCoverage::StartupSubset);
    CHECK(!manifest.entries.empty());
    bool sha_nonzero = false;
    for (std::uint8_t byte : manifest.pe_sha256) {
        if (byte != 0) {
            sha_nonzero = true;
        }
    }
    CHECK(sha_nonzero);
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        CHECK(manifest.entries[i].module == manifest.module);
        CHECK(manifest.entries[i].pe_sha256 == manifest.pe_sha256);
        CHECK(manifest.entries[i].ea != 0);
        if (i != 0) {
            CHECK(manifest.entries[i - 1].ea < manifest.entries[i].ea);
        }
    }
    const std::vector<CrtRouteError> errors = validate_crt_manifest(manifest);
    if (!errors.empty()) {
        for (const CrtRouteError& error : errors) {
            std::fprintf(stderr, "manifest error: %s ea=0x%08X detail=%s\n",
                         error.code.c_str(), error.ea, error.detail.c_str());
        }
    }
    CHECK(errors.empty());
}

void test_startup_t_routes() {
    const CrtManifest& manifest = startup_crt_manifest();
    static const char* const kRequiredT[] = {
        "start",
        "___tmainCRTStartup",
        "__cinit",
        "__initterm_e",
        "__ioinit",
        "__setargv",
        "__setenvp",
        "__wincmdln",
        "_atexit",
        "__onexitinit",
        "doexit",
        "_exit",
        "__exit",
        "__cexit",
        "__c_exit",
        "__security_init_cookie",
        "__security_check_cookie",
        "___report_gsfailure",
        "__call_reportfault",
        "_malloc",
        "_free",
        "__heap_init",
        "operator new",
        "__mtinit",
        "__mtterm",
        "__getptd",
        "__getptd_noexit",
        "__initptd",
        "__freeptd",
        "_freefls",
        "_set_se_translator",
        "_set_new_handler",
        "___crtGetEnvironmentStringsA",
        "sub_4F110F",
        "sub_4F1644",
        "sub_503DFE",
        "sub_51C2A9",
        "_InitBadAllocException",
        "_CopyException",
        "__ExceptionPtr",
        "_CallCopyCtor",
        "__CxxUnhandledExceptionFilter",
    };
    for (const char* symbol : kRequiredT) {
        const CrtEntry* entry = find_symbol(manifest, symbol);
        if (entry == nullptr) {
            std::fprintf(stderr, "missing startup T route: %s\n", symbol);
            ++g_failures;
            continue;
        }
        CHECK(entry->route == CrtRoute::Translate);
        CHECK(entry->owner == CrtOwner::Crt11);
        CHECK(entry->stage0 == CrtStage0::Translate);
        CHECK(entry->abi == CrtAbi::Normal);
        CHECK(entry->abi_id == 0);
        CHECK(entry->host_symbol.empty());
        CHECK(entry->host_signature.empty());
        CHECK(!entry->is_variadic);
        CHECK(!entry->needs_guest_ptd);
        CHECK(!entry->needs_guest_heap);
    }
}

void test_memory_routes_and_reservation() {
    const CrtManifest& manifest = startup_crt_manifest();
    const CrtEntry* memcpy = find_symbol(manifest, "_memcpy");
    const CrtEntry* memcpy0 = find_symbol(manifest, "_memcpy_0");
    const CrtEntry* memset = find_symbol(manifest, "_memset");
    CHECK(memcpy != nullptr && memcpy0 != nullptr && memset != nullptr);
    if (memcpy == nullptr || memcpy0 == nullptr || memset == nullptr) {
        return;
    }
    CHECK(memcpy->route == CrtRoute::Replace);
    CHECK(memcpy->owner == CrtOwner::Crt11);
    CHECK(memcpy->cls == CrtClass::MemKernel);
    CHECK(memcpy->abi == CrtAbi::Normal);
    CHECK(memcpy->abi_id != 0);
    CHECK(memcpy->host_symbol == "crt_memcpy");
    CHECK(!memcpy->host_signature.empty());
    CHECK(memcpy->address_taken_ok);
    CHECK(memcpy->stage0 == CrtStage0::Replace);
    CHECK(memcpy->abi_id_placeholder);
    CHECK(memcpy->host_metadata_placeholder);
    CHECK(!memcpy->is_variadic && !memcpy->needs_guest_ptd && !memcpy->needs_guest_heap);

    CHECK(memcpy0->ea == 0x4E78E0u);
    CHECK(memcpy0->ea != memcpy->ea);
    CHECK(memcpy0->route == CrtRoute::Replace);
    CHECK(memcpy0->owner == CrtOwner::Crt11);
    CHECK(memcpy0->cls == CrtClass::MemKernel);
    CHECK(memcpy0->abi == CrtAbi::Normal);
    CHECK(memcpy0->abi_id == memcpy->abi_id);
    CHECK(memcpy0->host_symbol == memcpy->host_symbol);
    CHECK(memcpy0->host_signature == memcpy->host_signature);
    CHECK(memcpy0->address_taken_ok == memcpy->address_taken_ok);
    CHECK(memcpy0->stage0 == memcpy->stage0);

    CHECK(memset->route == CrtRoute::Replace);
    CHECK(memset->owner == CrtOwner::Crt11);
    CHECK(memset->cls == CrtClass::MemKernel);
    CHECK(memset->host_symbol == "crt_memset");
    CHECK(memset->host_signature == "g32 crt_memset(g32 dst, u8 v, u32 n)");
    CHECK(memset->address_taken_ok);
    CHECK(memset->stage0 == CrtStage0::Replace);
    CHECK(memset->needs_guest_ptd == false && memset->needs_guest_heap == false);

    // _memmove is a design-fixed R(11) route, but the design gives no fixed EA
    // (0x4EE?). It is reserved at symbol level, not invented into the manifest.
    const CrtRouteReservation* memmove = nullptr;
    for (const CrtRouteReservation& reservation : startup_crt_route_reservations()) {
        if (reservation.symbol == "_memmove") {
            memmove = &reservation;
            break;
        }
    }
    CHECK(memmove != nullptr);
    if (memmove != nullptr) {
        CHECK(memmove->route == CrtRoute::Replace);
        CHECK(memmove->owner == CrtOwner::Crt11);
        CHECK(memmove->cls == CrtClass::MemKernel);
        CHECK(memmove->abi == CrtAbi::Normal);
        CHECK(memmove->host_symbol == "crt_memmove");
        CHECK(!memmove->host_signature.empty());
        CHECK(memmove->address_taken_ok);
        CHECK(memmove->stage0 == CrtStage0::Replace);
        CHECK(!memmove->is_variadic && !memmove->needs_guest_ptd && !memmove->needs_guest_heap);
        // The built-in reservation must itself pass the reservation validator.
        CHECK(validate_crt_route_reservation(*memmove).empty());
        // Reservation negative paths: missing host / route-specific fields,
        // unknown enums, and R/F guest-state flags.
        {
            CrtRouteReservation bad = *memmove;
            bad.host_symbol.clear();
            CHECK(contains_code(validate_crt_route_reservation(bad), "crt_entry_invalid"));
        }
        {
            CrtRouteReservation bad = *memmove;
            bad.host_signature.clear();
            CHECK(contains_code(validate_crt_route_reservation(bad), "crt_entry_invalid"));
        }
        {
            CrtRouteReservation bad = *memmove;
            bad.route = static_cast<CrtRoute>(9);
            CHECK(contains_code(validate_crt_route_reservation(bad), "crt_entry_invalid"));
        }
        {
            CrtRouteReservation bad = *memmove;
            bad.needs_guest_ptd = true;
            CHECK(contains_code(validate_crt_route_reservation(bad), "crt_r_forbidden_state"));
        }
        {
            CrtRouteReservation bad = *memmove;
            bad.owner = CrtOwner::Win3210;
            CHECK(contains_code(validate_crt_route_reservation(bad), "crt_entry_invalid"));
        }
        {
            CrtRouteReservation bad = *memmove;
            bad.stage0 = CrtStage0::Translate;
            CHECK(contains_code(validate_crt_route_reservation(bad), "crt_entry_invalid"));
        }
    }
    CHECK(find_symbol(manifest, "_memmove") == nullptr);
}

void test_eh_routes() {
    const CrtManifest& manifest = startup_crt_manifest();
    const CrtEntry* thrower = find_symbol(manifest, "__CxxThrowException");
    CHECK(thrower != nullptr);
    if (thrower != nullptr) {
        CHECK(thrower->route == CrtRoute::Replace);
        CHECK(thrower->owner == CrtOwner::Eh06);
        CHECK(thrower->cls == CrtClass::EhRuntime);
        CHECK(thrower->abi == CrtAbi::Normal);
        CHECK(thrower->abi_id != 0);
        CHECK(thrower->host_symbol == "eh::throw_cxx");
        CHECK(!thrower->host_signature.empty());
        CHECK(thrower->address_taken_ok);
        CHECK(thrower->stage0 == CrtStage0::Replace);
        CHECK(thrower->abi_id_placeholder);
        CHECK(thrower->host_metadata_placeholder);
        // 11 design 5.3.3: Stage 0 host entry is machine-readable, not note-only.
        CHECK(thrower->stage0_host.host_symbol == "eh::stage0::terminate");
        CHECK(thrower->stage0_host.host_signature.find("stage0::terminate") !=
              std::string::npos);
        CHECK(thrower->stage0_host.abi == CrtAbi::Normal);
        CHECK(thrower->stage0_host.abi_id != 0);
        CHECK(thrower->stage0_host.abi_id_placeholder);
        CHECK(thrower->stage0_host.host_metadata_placeholder);
        CHECK(thrower->stage0_host.host_symbol != thrower->host_symbol);
        CHECK(!thrower->needs_guest_ptd && !thrower->needs_guest_heap);
    }

    static const char* const kRequiredEhRuntime[] = {
        "___CxxFrameHandler3",
        "FindHandler",
        "FindHandlerForForeignException",
        "CallCatchBlock",
        "___FrameUnwindToState",
        "___BuildCatchObject",
        "___DestructExceptionObject",
        "_CallSETranslator",
        "__CreateFrameInfo",
        "__IsExceptionObjectToBeDestroyed",
        "__FindAndUnlinkFrame",
        "__IsNonwritableInCurrentImage",
        "SEH4_handler@0x4F1290",
        "_EH4_CallFilterFunc",
        "_EH4_TransferToHandler",
        "_EH4_GlobalUnwind2",
        "_EH4_LocalUnwind",
        "terminate",
        "_inconsistency",
    };
    for (const char* symbol : kRequiredEhRuntime) {
        const CrtEntry* entry = find_symbol(manifest, symbol);
        if (entry == nullptr) {
            std::fprintf(stderr, "missing EH runtime route: %s\n", symbol);
            ++g_failures;
            continue;
        }
        CHECK(entry->route == CrtRoute::Replace);
        CHECK(entry->owner == CrtOwner::Eh06);
        CHECK(entry->cls == CrtClass::EhRuntime);
        CHECK(entry->abi == CrtAbi::Normal);
        CHECK(entry->abi_id != 0);
        CHECK(!entry->host_symbol.empty());
        CHECK(!entry->host_signature.empty());
        CHECK(!entry->address_taken_ok);
        CHECK(entry->stage0 == CrtStage0::TerminateIfReached);
        CHECK(!entry->needs_guest_ptd && !entry->needs_guest_heap);
    }
    // Both EAs listed by the design under ___BuildCatchObject* must be present
    // and must be R(06)/TerminateIfReached, not silently dropped.
    for (const CrtEntry& entry : manifest.entries) {
        if (entry.symbol == "___BuildCatchObject") {
            CHECK(entry.route == CrtRoute::Replace);
            CHECK(entry.owner == CrtOwner::Eh06);
            CHECK(entry.stage0 == CrtStage0::TerminateIfReached);
        }
    }

    const CrtEntry* type_match = find_symbol(manifest, "___TypeMatch");
    CHECK(type_match != nullptr);
    if (type_match != nullptr) {
        CHECK(type_match->route == CrtRoute::Replace);
        CHECK(type_match->owner == CrtOwner::Rtti08);
        CHECK(type_match->owner != CrtOwner::Eh06);
        CHECK(type_match->cls == CrtClass::Rtti);
        CHECK(type_match->abi == CrtAbi::Normal);
        CHECK(type_match->abi_id != 0);
        CHECK(type_match->host_symbol == "rtti::type_match");
        CHECK(type_match->host_signature == "bool rtti::type_match(g32 ht, g32 ct, g32 ti)");
        CHECK(type_match->stage0 == CrtStage0::Replace);
        CHECK(!type_match->address_taken_ok);
    }

    // __SEH_prolog4/__SEH_epilog4 are 06 ExpandFrame/03 frame material, not 11
    // host functions. They must not be present as 11 entries.
    for (const CrtEntry& entry : manifest.entries) {
        CHECK(entry.symbol.find("__SEH_prolog4") == std::string::npos);
        CHECK(entry.symbol.find("__SEH_epilog4") == std::string::npos);
    }
    CHECK(find_ea(manifest, 0x4F1230u) == nullptr);
    CHECK(find_ea(manifest, 0x4F1275u) == nullptr);
}

void test_fenv_routes() {
    const CrtManifest& manifest = startup_crt_manifest();
    const CrtEntry* fpmath = find_symbol(manifest, "__fpmath");
    const CrtEntry* precision = find_symbol(manifest, "__setdefaultprecision");
    CHECK(fpmath != nullptr && precision != nullptr);
    if (fpmath == nullptr || precision == nullptr) {
        return;
    }
    for (const CrtEntry* entry : {fpmath, precision}) {
        CHECK(entry->route == CrtRoute::Replace);
        CHECK(entry->owner == CrtOwner::Fp09);
        CHECK(entry->cls == CrtClass::FpFenv);
        CHECK(entry->abi == CrtAbi::Normal);
        CHECK(entry->abi_id != 0);
        CHECK(!entry->host_symbol.empty());
        CHECK(!entry->host_signature.empty());
        CHECK(entry->stage0 == CrtStage0::Replace);
        CHECK(!entry->address_taken_ok);
        CHECK(!entry->needs_guest_ptd && !entry->needs_guest_heap);
    }
    CHECK(fpmath->host_symbol == "crt_math::clear_fp_status");
    CHECK(precision->host_symbol == "crt_math::set_default_precision");
}

void test_rtti_exception_ptr_routes() {
    const CrtManifest& manifest = startup_crt_manifest();

    // 11 design 3.2.2: current_exception/rethrow are R(08) with the default-N
    // gate; they must not be T or silently defaulted.
    struct ExpectedGate {
        const char* symbol;
        std::uint32_t ea;
    };
    static const ExpectedGate kGate[] = {
        {"std::current_exception", 0x4FE7B9u},
        {"_CurrentException", 0x50C912u},
        {"__ExceptionPtrCurrentException", 0x50CB73u},
        {"_RethrowException", 0x50C4D0u},
        {"rethrow_wrapper@0x4FE7D1", 0x4FE7D1u},
    };
    for (const ExpectedGate& expected : kGate) {
        const CrtEntry* entry = find_symbol(manifest, expected.symbol);
        if (entry == nullptr) {
            std::fprintf(stderr, "missing R(08) gate route: %s\n", expected.symbol);
            ++g_failures;
            continue;
        }
        CHECK(entry->ea == expected.ea);
        CHECK(entry->route == CrtRoute::Replace);
        CHECK(entry->owner == CrtOwner::Rtti08);
        CHECK(entry->cls == CrtClass::Rtti);
        CHECK(entry->abi == CrtAbi::Normal);
        CHECK(entry->abi_id != 0);
        CHECK(entry->abi_id_placeholder);
        CHECK(entry->host_metadata_placeholder);
        CHECK(entry->host_symbol == "rtti::unsupported_current_exception");
        CHECK(entry->host_signature.find("unsupported_current_exception") !=
              std::string::npos);
        CHECK(entry->stage0 == CrtStage0::TerminateIfReached);
        CHECK(!entry->address_taken_ok);
        CHECK(!entry->is_variadic);
        CHECK(!entry->needs_guest_ptd && !entry->needs_guest_heap);
    }

    // __XcptFilter is T in the full set but not generated in Stage 0 (A17);
    // it must be an explicit T route with a non-Translate Stage 0 disposition,
    // not an unlisted default-T entry.
    const CrtEntry* xcpt = find_symbol(manifest, "__XcptFilter");
    CHECK(xcpt != nullptr);
    if (xcpt != nullptr) {
        CHECK(xcpt->ea == 0x4FA18Au);
        CHECK(xcpt->route == CrtRoute::Translate);
        CHECK(xcpt->owner == CrtOwner::Crt11);
        CHECK(xcpt->stage0 == CrtStage0::TerminateIfReached);
        CHECK(xcpt->host_symbol.empty());
        CHECK(xcpt->host_signature.empty());
        CHECK(xcpt->abi == CrtAbi::Normal);
        CHECK(xcpt->abi_id == 0);
    }

    // __uncaught_exception is deliberately unlisted until 06 decides the
    // PTD-sync/T-vs-R(06) route; the StartupSubset guard must refuse it rather
    // than silently choosing T.
    CHECK(find_symbol(manifest, "__uncaught_exception") == nullptr);
}

void test_five_routes_preserved() {
    CrtManifest manifest = make_mixed_manifest();
    std::vector<CrtFunctionEntryView> views = mixed_views();
    std::vector<CrtRouteError> errors;
    CrtResolvedTable table;
    const bool ok = resolve_crt_table(manifest, views, table, errors);
    CHECK(ok);
    CHECK(errors.empty());
    CHECK(table.errors.empty());
    CHECK(table.entries.size() == views.size());

    const CrtEntryResolved* f = find_resolved(table, 0x1000u);
    const CrtEntryResolved* r_addr_ok = find_resolved(table, 0x1001u);
    const CrtEntryResolved* r_addr_no = find_resolved(table, 0x1002u);
    const CrtEntryResolved* s = find_resolved(table, 0x2000u);
    const CrtEntryResolved* s_varargs = find_resolved(table, 0x2100u);
    const CrtEntryResolved* abort = find_resolved(table, 0x3000u);
    const CrtEntryResolved* t = find_resolved(table, 0x4000u);
    const CrtEntryResolved* t_varargs = find_resolved(table, 0x4100u);
    const CrtEntryResolved* default_t = find_resolved(table, 0x5000u);

    CHECK(f != nullptr && f->resolved_route == CrtRoute::Forward);
    if (f != nullptr) {
        CHECK(!f->is_default_t);
        CHECK(f->entry.owner == CrtOwner::Fp09);
        CHECK(f->entry.abi == CrtAbi::St0ToSt0);
        CHECK(f->entry.abi_id == 100u);
        CHECK(f->entry.host_symbol == "crt_sqrt");
        CHECK(f->entry.host_signature == "double crt_sqrt(double)");
        CHECK(f->entry.stage0 == CrtStage0::Replace);
    }
    CHECK(r_addr_ok != nullptr && r_addr_ok->resolved_route == CrtRoute::Replace);
    if (r_addr_ok != nullptr) {
        CHECK(r_addr_ok->entry.address_taken_ok);
        CHECK(!r_addr_ok->is_default_t);
    }
    CHECK(r_addr_no != nullptr && r_addr_no->resolved_route == CrtRoute::Replace);
    if (r_addr_no != nullptr) {
        CHECK(!r_addr_no->entry.address_taken_ok);
    }
    CHECK(s != nullptr && s->resolved_route == CrtRoute::Shim);
    if (s != nullptr) {
        CHECK(!s->is_default_t);
        CHECK(s->entry.owner == CrtOwner::Win3210);
        CHECK(s->entry.cls == CrtClass::Win32Import);
        CHECK(s->entry.abi == CrtAbi::Win32Shim);
        CHECK(s->entry.abi_id == 101u);
        CHECK(s->entry.host_symbol == "kernel32_test");
        CHECK(s->entry.host_signature == "u32 kernel32_test()");
        CHECK(!s->entry.is_variadic);
    }
    CHECK(s_varargs != nullptr && s_varargs->resolved_route == CrtRoute::Shim);
    if (s_varargs != nullptr) {
        CHECK(s_varargs->entry.abi == CrtAbi::HostVarargs);
        CHECK(s_varargs->entry.is_variadic);
        CHECK(!s_varargs->entry.address_taken_ok);
        CHECK(s_varargs->entry.host_symbol == "wsprintfA");
    }
    CHECK(abort != nullptr && abort->resolved_route == CrtRoute::Abort);
    if (abort != nullptr) {
        CHECK(!abort->is_default_t);
        CHECK(abort->entry.owner == CrtOwner::Eh06);
        CHECK(abort->entry.cls == CrtClass::EhRuntime);
        CHECK(abort->entry.abi == CrtAbi::Normal);
        CHECK(abort->entry.abi_id == 102u);
        CHECK(abort->entry.host_symbol == "eh::abort_stub");
        CHECK(abort->entry.stage0 == CrtStage0::TerminateIfReached);
    }
    CHECK(t != nullptr && t->resolved_route == CrtRoute::Translate);
    if (t != nullptr) {
        CHECK(!t->is_default_t);
        CHECK(t->entry.host_symbol.empty());
        CHECK(t->entry.host_signature.empty());
    }
    CHECK(t_varargs != nullptr && t_varargs->resolved_route == CrtRoute::Translate);
    if (t_varargs != nullptr) {
        CHECK(t_varargs->entry.abi == CrtAbi::VarargsGuest);
        CHECK(t_varargs->entry.is_variadic);
        CHECK(t_varargs->entry.host_symbol.empty());
        CHECK(!t_varargs->entry.address_taken_ok);
    }
    CHECK(default_t != nullptr && default_t->resolved_route == CrtRoute::Translate);
    if (default_t != nullptr) {
        CHECK(default_t->is_default_t);
        CHECK(default_t->entry.ea == 0x5000u);
        CHECK(default_t->entry.symbol == "syn_20480");
        CHECK(default_t->entry.route == CrtRoute::Translate);
        CHECK(default_t->entry.host_symbol.empty());
        CHECK(default_t->entry.host_signature.empty());
        CHECK(default_t->entry.stage0 == CrtStage0::Translate);
    }

    // Resolved entries are strictly sorted by EA and unique.
    for (std::size_t i = 0; i < table.entries.size(); ++i) {
        if (i != 0) {
            CHECK(table.entries[i - 1].entry.ea < table.entries[i].entry.ea);
        }
        for (std::size_t j = i + 1; j < table.entries.size(); ++j) {
            CHECK(table.entries[i].entry.ea != table.entries[j].entry.ea);
        }
    }
}

void test_resolve_determinism_and_atomicity() {
    CrtManifest manifest = make_mixed_manifest();
    std::vector<CrtFunctionEntryView> views = mixed_views();

    std::vector<CrtRouteError> errors_a;
    CrtResolvedTable table_a;
    CHECK(resolve_crt_table(manifest, views, table_a, errors_a));
    CHECK(errors_a.empty());

    // Reverse both input orders; the resolved table must be identical.
    CrtManifest reversed_manifest = manifest;
    std::reverse(reversed_manifest.entries.begin(), reversed_manifest.entries.end());
    std::vector<CrtFunctionEntryView> reversed_views = views;
    std::reverse(reversed_views.begin(), reversed_views.end());
    std::vector<CrtRouteError> errors_b;
    CrtResolvedTable table_b;
    CHECK(resolve_crt_table(reversed_manifest, reversed_views, table_b, errors_b));
    CHECK(errors_b.empty());
    CHECK(table_a.entries.size() == table_b.entries.size());
    for (std::size_t i = 0; i < table_a.entries.size() && i < table_b.entries.size(); ++i) {
        CHECK(same_entry(table_a.entries[i], table_b.entries[i]));
    }

    // Failure atomicity: on an invalid resolve the output table is untouched
    // (no partial entries, no errors injected into out).
    CrtResolvedTable sentinel;
    CrtEntryResolved sentinel_entry;
    sentinel_entry.entry.ea = 0xDEADBEEFu;
    sentinel_entry.entry.symbol = "sentinel";
    sentinel_entry.is_default_t = true;
    sentinel.entries.push_back(sentinel_entry);
    CrtRouteError sentinel_error;
    sentinel_error.code = "sentinel_error";
    sentinel_error.detail = "keep me";
    sentinel.errors.push_back(sentinel_error);

    CrtManifest bad_manifest = make_mixed_manifest();
    CrtEntry dup = bad_manifest.entries.front();
    bad_manifest.entries.push_back(dup);  // duplicate (module, sha, ea)
    std::vector<CrtRouteError> bad_errors;
    const bool bad_ok = resolve_crt_table(bad_manifest, views, sentinel, bad_errors);
    CHECK(!bad_ok);
    CHECK(contains_code(bad_errors, "crt_route_conflict"));
    CHECK(sentinel.entries.size() == 1);
    CHECK(sentinel.entries[0].entry.ea == 0xDEADBEEFu);
    CHECK(sentinel.entries[0].entry.symbol == "sentinel");
    CHECK(sentinel.errors.size() == 1);
    CHECK(sentinel.errors[0].code == "sentinel_error");

    // A successful resolve replaces the output and clears its errors.
    std::vector<CrtRouteError> good_errors;
    const bool good_ok = resolve_crt_table(manifest, views, sentinel, good_errors);
    CHECK(good_ok);
    CHECK(good_errors.empty());
    CHECK(sentinel.errors.empty());
    CHECK(sentinel.entries.size() == views.size());
}

CrtFunctionEntryView manifest_extra_view(const CrtManifest& manifest,
                                         std::uint32_t ea,
                                         const char* symbol,
                                         std::uint32_t abi_id = 0u,
                                         bool helper_shape_unclassified = false) {
    CrtFunctionEntryView view;
    view.module = manifest.module;
    view.pe_sha256 = manifest.pe_sha256;
    view.ea = ea;
    view.symbol = symbol;
    view.abi_id = abi_id;
    view.helper_shape_unclassified = helper_shape_unclassified;
    return view;
}

void test_startup_subset_guard() {
    const CrtManifest& manifest = startup_crt_manifest();
    CHECK(manifest.coverage == CrtManifestCoverage::StartupSubset);

    // A subset manifest can resolve exactly its declared entries, but every
    // resolved entry is explicit (no default-T rows).
    std::vector<CrtFunctionEntryView> declared_views = views_for_manifest(manifest);
    std::vector<CrtRouteError> errors;
    CrtResolvedTable table;
    CHECK(resolve_crt_table(manifest, declared_views, table, errors));
    CHECK(errors.empty());
    for (const CrtEntry& entry : manifest.entries) {
        const CrtEntryResolved* resolved = find_resolved(table, entry.ea);
        CHECK(resolved != nullptr);
        if (resolved != nullptr) {
            CHECK(!resolved->is_default_t);
            CHECK(resolved->resolved_route == entry.route);
        }
    }

    // M1 guard: an undeclared 02 view entry must not be defaulted to T by the
    // startup subset. The output table stays untouched on failure.
    {
        std::vector<CrtFunctionEntryView> views = declared_views;
        views.push_back(manifest_extra_view(manifest, 0x1234u, "undeclared_function"));
        CrtResolvedTable sentinel;
        CrtEntryResolved sentinel_entry;
        sentinel_entry.entry.ea = 0xABCDEF01u;
        sentinel.entries.push_back(sentinel_entry);
        std::vector<CrtRouteError> subset_errors;
        CHECK(!resolve_crt_table(manifest, views, sentinel, subset_errors));
        CHECK(contains_code(subset_errors, "crt_manifest_incomplete"));
        CHECK(sentinel.entries.size() == 1);
        CHECK(sentinel.entries[0].entry.ea == 0xABCDEF01u);
    }

    // The specific M1 example __uncaught_exception is not silently chosen as T
    // (06 must decide PTD-sync/T vs R(06)); the subset guard refuses it.
    {
        std::vector<CrtFunctionEntryView> views = declared_views;
        views.push_back(manifest_extra_view(manifest, 0x4EFED7u, "__uncaught_exception"));
        std::vector<CrtRouteError> subset_errors;
        CrtResolvedTable subset_table;
        CHECK(!resolve_crt_table(manifest, views, subset_table, subset_errors));
        CHECK(contains_code(subset_errors, "crt_manifest_incomplete"));
        CHECK(subset_table.entries.empty());
    }

    // Explicitly marking a manifest CompleteRouteTable re-enables the 11 design
    // default-T materialization; no subset guard remains.
    {
        CrtManifest complete = manifest;
        complete.coverage = CrtManifestCoverage::CompleteRouteTable;
        std::vector<CrtFunctionEntryView> views = declared_views;
        views.push_back(manifest_extra_view(manifest, 0x1234u, "undeclared_function"));
        std::vector<CrtRouteError> complete_errors;
        CrtResolvedTable complete_table;
        CHECK(resolve_crt_table(complete, views, complete_table, complete_errors));
        CHECK(complete_errors.empty());
        const CrtEntryResolved* resolved = find_resolved(complete_table, 0x1234u);
        CHECK(resolved != nullptr);
        if (resolved != nullptr) {
            CHECK(resolved->is_default_t);
            CHECK(resolved->resolved_route == CrtRoute::Translate);
        }
    }
}

void test_manifest_fail_closed() {
    // Duplicate EA / route conflict.
    {
        CrtManifest manifest = startup_crt_manifest();
        manifest.entries.push_back(manifest.entries.front());
        const auto errors = validate_crt_manifest(manifest);
        CHECK(contains_code(errors, "crt_route_conflict"));
    }
    // Unknown/reserved enum values.
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.front().route = static_cast<CrtRoute>(5);
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.front().cls = static_cast<CrtClass>(14);
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.front().owner = static_cast<CrtOwner>(12);
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.front().abi = static_cast<CrtAbi>(9);
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.front().stage0 = static_cast<CrtStage0>(5);
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.startup_exception_ptr = static_cast<StartupExceptionPtrRoute>(2);
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.startup_exception_ptr = StartupExceptionPtrRoute::Stub;
        CHECK(contains_code(validate_crt_manifest(manifest), "ExceptionPtrStubUnproven"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.schema_version = 0;
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    // Identity / pin.
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.front().module = "OTHER";
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.front().pe_sha256[0] ^= 0x01u;
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_manifest_sha_mismatch"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.front().evidence.clear();
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    // T must not carry a host entry.
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "__cinit");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->host_symbol = "not_allowed";
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // R/F must not require guest PTD or guest heap.
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "_memcpy");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->needs_guest_ptd = true;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_r_forbidden_state"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "_memcpy");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->needs_guest_heap = true;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_r_forbidden_state"));
        }
    }
    // Non-Normal ABI cannot be address-taken.
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_4096");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            CHECK(!entry->address_taken_ok);
            entry->address_taken_ok = true;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // Variadic flag must match the ABI.
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_16640");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            CHECK(entry->abi == CrtAbi::VarargsGuest);
            CHECK(entry->is_variadic);
            entry->is_variadic = false;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "__cinit");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->is_variadic = true;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // T must not use host-varargs; S must not use guest ABIs.
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_16384");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->abi = CrtAbi::HostVarargs;
            entry->is_variadic = true;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_8192");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->abi = CrtAbi::Normal;
            entry->is_variadic = false;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // Owner must be valid for the route.
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "_memcpy");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->owner = CrtOwner::Win3210;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_4096");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->owner = CrtOwner::Win3210;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_8192");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->owner = CrtOwner::Crt11;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_12288");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->owner = CrtOwner::Crt11;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // Stage 0 dispositions per route.
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "_memcpy");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0 = CrtStage0::NormalExitSpecial;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "_memcpy");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0 = CrtStage0::Translate;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "__cinit");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0 = CrtStage0::Replace;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_12288");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0 = CrtStage0::Replace;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // Missing host fields / abi_id on non-T.
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "_memcpy");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->host_symbol.clear();
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "_memcpy");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->host_signature.clear();
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "_memcpy");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->abi_id = 0;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // Coverage marker validation.
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.coverage = static_cast<CrtManifestCoverage>(2);
        CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
    }
    // T entry missing evidence (review L4).
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "__cinit");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->evidence.clear();
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // S missing host_symbol / host_signature / abi_id.
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_8192");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->host_symbol.clear();
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_8192");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->host_signature.clear();
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_8192");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->abi_id = 0;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // Abort missing host_symbol / abi_id.
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_12288");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->host_symbol.clear();
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "syn_12288");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->abi_id = 0;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // Stage 0 host override (M2): required fields, route and stage0=Replace.
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "__CxxThrowException");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0_host.host_signature.clear();
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "__CxxThrowException");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0_host.abi_id = 0;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "__CxxThrowException");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0_host.abi = static_cast<CrtAbi>(9);
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "___CxxFrameHandler3");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0_host.host_symbol = "eh::stage0::terminate";
            entry->stage0_host.host_signature = "void terminate()";
            entry->stage0_host.abi_id = 99u;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    {
        CrtManifest manifest = startup_crt_manifest();
        CrtEntry* entry = find_symbol_mut(manifest, "__cinit");
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            entry->stage0_host.host_symbol = "not_allowed";
            entry->stage0_host.host_signature = "void not_allowed()";
            entry->stage0_host.abi_id = 99u;
            CHECK(contains_code(validate_crt_manifest(manifest), "crt_entry_invalid"));
        }
    }
    // Multiple errors are reported in deterministic order (review L4).
    {
        CrtManifest manifest = make_mixed_manifest();
        CrtEntry* f = find_symbol_mut(manifest, "syn_4096");
        CrtEntry* s = find_symbol_mut(manifest, "syn_8192");
        CrtEntry* t = find_symbol_mut(manifest, "syn_16384");
        CHECK(f != nullptr && s != nullptr && t != nullptr);
        if (f != nullptr && s != nullptr && t != nullptr) {
            f->host_symbol.clear();          // F missing host_symbol
            f->stage0 = CrtStage0::Translate;  // and illegal stage0
            s->abi_id = 0;                    // S missing abi_id
            t->host_symbol = "not_allowed";    // T with host_symbol
            const std::vector<CrtRouteError> errors = validate_crt_manifest(manifest);
            CHECK(errors.size() >= 4);
            CHECK(errors_sorted(errors));
        }
    }
}

void test_resolve_fail_closed() {
    // Missing manifest target in 02 view.
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        views.erase(views.begin());  // drop 0x1000
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(!resolve_crt_table(manifest, views, table, errors));
        CHECK(contains_code(errors, "crt_entry_target_invalid"));
        CHECK(table.entries.empty());
    }
    // S entry requires import/10 catalog answer; import requires S.
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        for (CrtFunctionEntryView& view : views) {
            if (view.ea == 0x2000u) {
                view.is_import = false;
            }
        }
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(!resolve_crt_table(manifest, views, table, errors));
        CHECK(contains_code(errors, "crt_entry_target_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        views.push_back(syn_view(0x2200u, 200u, true));
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(!resolve_crt_table(manifest, views, table, errors));
        CHECK(contains_code(errors, "crt_entry_target_invalid"));
    }
    // Unknown helper shape not in the manifest must fail, not default to T.
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        views.push_back(syn_view(0x6000u, 0u, false, true));
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(!resolve_crt_table(manifest, views, table, errors));
        CHECK(contains_code(errors, "crt_helper_unclassified"));
    }
    // A helper shape becomes classified when an explicit manifest entry exists.
    {
        CrtManifest manifest = make_mixed_manifest();
        manifest.entries.push_back(syn_t(0x6000u));
        std::vector<CrtFunctionEntryView> views = mixed_views();
        views.push_back(syn_view(0x6000u, 0u, false, true));
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(resolve_crt_table(manifest, views, table, errors));
        CHECK(errors.empty());
        const CrtEntryResolved* resolved = find_resolved(table, 0x6000u);
        CHECK(resolved != nullptr && !resolved->is_default_t);
    }
    // 02 abi_id must match the manifest and be present for non-T.
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        for (CrtFunctionEntryView& view : views) {
            if (view.ea == 0x1000u) {
                view.abi_id = 999u;
            }
        }
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(!resolve_crt_table(manifest, views, table, errors));
        CHECK(contains_code(errors, "crt_entry_invalid"));
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        for (CrtFunctionEntryView& view : views) {
            if (view.ea == 0x1000u) {
                view.abi_id = 0u;
            }
        }
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(!resolve_crt_table(manifest, views, table, errors));
        CHECK(contains_code(errors, "crt_entry_invalid"));
    }
    // Address-taken: allowed when Normal and address_taken_ok=true; rejected
    // when address_taken_ok=false.
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        for (CrtFunctionEntryView& view : views) {
            if (view.ea == 0x1001u) {
                view.address_taken = true;
            }
        }
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(resolve_crt_table(manifest, views, table, errors));
        CHECK(errors.empty());
    }
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        for (CrtFunctionEntryView& view : views) {
            if (view.ea == 0x1002u) {
                view.address_taken = true;
            }
        }
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(!resolve_crt_table(manifest, views, table, errors));
        CHECK(contains_code(errors, "crt_address_taken_unsupported"));
    }
    // Duplicate 02 view entries / duplicate manifest entries conflict.
    {
        CrtManifest manifest = make_mixed_manifest();
        std::vector<CrtFunctionEntryView> views = mixed_views();
        views.push_back(syn_view(0x1000u, 100u));
        std::vector<CrtRouteError> errors;
        CrtResolvedTable table;
        CHECK(!resolve_crt_table(manifest, views, table, errors));
        CHECK(contains_code(errors, "crt_route_conflict"));
    }
}

void test_failure_atomicity_extra() {
    // Ensure a resolve error in the 02-view stage also leaves out untouched.
    CrtManifest manifest = make_mixed_manifest();
    std::vector<CrtFunctionEntryView> views = mixed_views();
    views.push_back(syn_view(0x6000u, 0u, false, true));
    CrtResolvedTable out;
    CrtEntryResolved sentinel;
    sentinel.entry.ea = 0xCAFEBABEu;
    out.entries.push_back(sentinel);
    std::vector<CrtRouteError> errors;
    CHECK(!resolve_crt_table(manifest, views, out, errors));
    CHECK(contains_code(errors, "crt_helper_unclassified"));
    CHECK(out.entries.size() == 1);
    CHECK(out.entries[0].entry.ea == 0xCAFEBABEu);
    CHECK(out.errors.empty());
}

}  // namespace

int main() {
    test_enums_and_names();
    test_startup_manifest_identity_and_validation();
    test_startup_t_routes();
    test_memory_routes_and_reservation();
    test_eh_routes();
    test_fenv_routes();
    test_rtti_exception_ptr_routes();
    test_five_routes_preserved();
    test_resolve_determinism_and_atomicity();
    test_startup_subset_guard();
    test_manifest_fail_closed();
    test_resolve_fail_closed();
    test_failure_atomicity_extra();

    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-11-crt-route: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age-engine-11-crt-route: PASS (pure data/validation; startup CRT route only; "
                "not CRT execution, not 11-S2 helpers, not a complete CRT/startup)\n");
    return 0;
}
