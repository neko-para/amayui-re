#pragma once

// Module 11-S1 (CRT/STL runtime): pure build-time route data and validation
// for the canonical five-value CrtRoute{T,R,F,S,Abort}. This slice ports the
// startup-CRT route list, the memory-kernel R routes (helpers themselves are
// 11-S2), and the EH runtime R(06) route entries from the module 11 design.
//
// Scope and boundaries:
//   - Data and validation only. Nothing here runs guest code, generates guest
//     bodies, calls a host CRT/libc/libm, invokes the Win32 shim, or implements
//     the 11-S2 memory helpers, formatting/FormatService, PTD accessors,
//     exception/RTTI runtime, or any Stage 0/full generator.
//   - CrtRoute{T,R,F,S,Abort} is the five-value canonical route (design 11
//     §2.3, A21/A31). F/S/Abort are not folded into T/R; every entry carries
//     owner, stage0, host_symbol, abi_id, host_signature, address_taken_ok,
//     variadic/PTD/heap flags and evidence from the start.
//   - CrtResolvedTable is a build-time result for 12/02/03 consumers. It is NOT
//     a runtime EA->route table; this component exposes no runtime lookup API.
//     Default T entries are materialized only for the caller-supplied 02
//     function-entry view AND only for a manifest explicitly marked
//     CompleteRouteTable; the product reads its generated function table.
//   - The built-in startup manifest is a STARTUP SUBSET (coverage =
//     StartupSubset), not the complete 11 route table. resolve_crt_table
//     refuses any undeclared 02 function entry for a subset manifest
//     (crt_manifest_incomplete) instead of defaulting it to T. 12/03 must not
//     consume startup_crt_manifest() as a complete manifest.
//   - The 02 function-entry/ABI view is synthetic in this slice
//     (CrtFunctionEntryView): 02's HostTypeSpec/AbiId/FunctionEntry runtime
//     surface is not implemented yet. abi_id values in the bundled data are
//     synthetic 02-view placeholders and are replaced by 02/12's canonical
//     AbiId at integration (A31). The 02 FunctionEntry* entry_view is not
//     embedded here; consumers join by (module, pe_sha256, ea)/abi_id.
//   - Host metadata in the built-in data (abi_id, host_signature, eh_runtime
//     family names) is placeholder metadata until 02/12 (and 06/09 for their
//     owners) integrate. CrtEntry (and CrtEntry::stage0_host) carries
//     machine-readable abi_id_placeholder / host_metadata_placeholder flags;
//     consumers must not treat placeholders as canonical 02 AbiId/HostTypeSpec.
//   - CrtCallRequirement/CrtCallOverride (including 06's
//     NormalExitSpecialOverride) are not part of this slice; 11 only carries
//     route/owner/stage0 data. No second ABI/route truth is created.
//
// Validation is fail closed. An error is reported with a design diagnostic
// code (crt_entry_invalid, crt_route_conflict, crt_entry_target_invalid,
// crt_helper_unclassified, crt_manifest_sha_mismatch, crt_r_forbidden_state,
// crt_address_taken_unsupported, ExceptionPtrStubUnproven) plus the local
// subset guard crt_manifest_incomplete; any error fails the whole resolve and
// leaves the output table untouched. The only built-in manifest is the
// startup-CRT route data below; it is not a claim that CRT execution or a
// complete CRT/STL runtime exists.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace age::engine::crt {

// 11 design §2.3: five-value canonical route. Underlying values are part of
// this slice's fail-closed checks: any value outside 0..Abort is unknown and
// rejected, never silently treated as T.
enum class CrtRoute : std::uint8_t {
    Translate = 0,  // T
    Replace = 1,    // R
    Forward = 2,    // F
    Shim = 3,       // S
    Abort = 4,      // Abort
};

// 11 design §2.3 diagnostic class. Not a substitute for the route.
enum class CrtClass : std::uint8_t {
    Startup = 0,
    Runtime = 1,
    Stdlib = 2,
    Stl = 3,
    EhRuntime = 4,
    Rtti = 5,
    FpMath = 6,
    FpFenv = 7,
    MemKernel = 8,
    Format = 9,
    Alloc = 10,
    ThreadCrt = 11,
    Win32Import = 12,
    Unknown = 13,
};

// 11 design §2.3 route owner. R/F/S/Abort have owner constraints documented in
// crt_route.cpp; T entries may name a supporting owner.
enum class CrtOwner : std::uint8_t {
    Crt11 = 0,
    Loader01 = 1,
    Abi02 = 2,
    Codegen03 = 3,
    Memory04 = 4,
    Threads05 = 5,
    Eh06 = 6,
    Fault07 = 7,
    Rtti08 = 8,
    Fp09 = 9,
    Win3210 = 10,
    Build12 = 11,
};

// 11 design §2.3/§3.11 projection of the 02 canonical GuestAbi. It describes
// only special value channels; the complete signature is host_signature and
// the canonical ABI truth remains 02's GuestAbi/AbiId.
enum class CrtAbi : std::uint8_t {
    Normal = 0,
    St0ToSt0 = 1,
    St0ToI32 = 2,
    St0ToI64 = 3,
    VaListPtr = 4,
    VarargsGuest = 5,
    HostVarargs = 6,
    FlagsOut = 7,
    Win32Shim = 8,
};

// 11 design §2.3 Stage 0 disposition. NormalExitSpecial is the projection
// alias used only by a future CrtCallOverride referencing 06's
// NormalExitSpecialOverride; it is not a function-level route and is rejected
// on entries.
enum class CrtStage0 : std::uint8_t {
    Translate = 0,
    Replace = 1,
    TerminateIfReached = 2,
    Unreachable = 3,
    NormalExitSpecial = 4,
};

// 11 design §2.3/A13: unique 08/11 startup exception_ptr route; default Keep.
// Stub requires an 08/11 equivalence (ExceptionPtrStubUnproven) that this
// slice does not implement, so a Stub manifest is rejected fail-closed.
enum class StartupExceptionPtrRoute : std::uint8_t {
    Keep = 0,
    Stub = 1,
};

// 11-S1 local coverage marker (not in the 11 design's CrtManifest): tells the
// resolver whether unlisted 02 function entries may be materialized as default
// T. StartupSubset (the default, fail closed) refuses undeclared entries with
// crt_manifest_incomplete; only CompleteRouteTable means "this manifest is the
// complete 11 route table" and permits design-default T entries.
enum class CrtManifestCoverage : std::uint8_t {
    StartupSubset = 0,
    CompleteRouteTable = 1,
};

inline constexpr std::uint32_t kCrtManifestSchemaVersion = 1;

// Stage 0 host entry for a route whose Stage 0 implementation differs from the
// full-set host entry (11 design §5.3.3: __CxxThrowException full =
// eh::throw_cxx, Stage 0 = 06's stage0 terminate). It is a machine-readable
// override, not a note. When absent, the full-set host_symbol/host_signature
// apply in Stage 0 as well. abi_id_placeholder / host_metadata_placeholder are
// the same 11-S1 placeholder markers as on CrtEntry.
struct CrtStage0HostEntry {
    std::string host_symbol;
    std::string host_signature;
    CrtAbi abi = CrtAbi::Normal;
    std::uint32_t abi_id = 0;
    bool abi_id_placeholder = false;
    bool host_metadata_placeholder = false;
};

// 11 design §2.3 CrtEntry (the 02 FunctionEntry* entry_view is not embedded in
// this pure-data slice; see the header comment). host_symbol/host_signature are
// empty for T. abi_id is 02's AbiId (nonzero for non-T; synthetic placeholder
// in the bundled S1 data). route is the full-set route; stage0 is the Stage 0
// disposition (design 11 §2.3/§5.3). stage0_host overrides the host entry used
// when stage0 == Replace (e.g. __CxxThrowException); it is empty otherwise.
struct CrtEntry {
    std::string module;
    std::array<std::uint8_t, 32> pe_sha256{};
    std::uint32_t ea = 0;
    std::string symbol;
    CrtRoute route = CrtRoute::Translate;
    CrtClass cls = CrtClass::Unknown;
    CrtOwner owner = CrtOwner::Crt11;
    CrtAbi abi = CrtAbi::Normal;
    std::uint32_t abi_id = 0;
    std::string host_symbol;
    std::string host_signature;
    bool address_taken_ok = false;
    bool is_variadic = false;
    bool needs_guest_ptd = false;
    bool needs_guest_heap = false;
    CrtStage0 stage0 = CrtStage0::Translate;
    CrtStage0HostEntry stage0_host;
    std::string evidence;
    std::string note;
    bool abi_id_placeholder = false;
    bool host_metadata_placeholder = false;
};

// 11 design §2.3 CrtManifest. Entries are keyed by (module, pe_sha256, ea);
// a manifest is for one module and one pinned PE. Entries not listed are
// default T only when coverage == CompleteRouteTable; a StartupSubset manifest
// refuses undeclared entries (fail closed) so a startup subset can never
// silently default a design R/F/S/Abort entry to T.
struct CrtManifest {
    std::uint32_t schema_version = kCrtManifestSchemaVersion;
    std::string module;
    std::array<std::uint8_t, 32> pe_sha256{};
    StartupExceptionPtrRoute startup_exception_ptr = StartupExceptionPtrRoute::Keep;
    CrtManifestCoverage coverage = CrtManifestCoverage::StartupSubset;
    std::vector<CrtEntry> entries;
};

// Minimal synthetic view of a 02 function entry and its ABI/address-taken
// facts. This is build-time input, not a runtime table. The helper-shape and
// import flags model the 11 design's unknown-helper and is_import/10-catalog
// checks without pretending 02/10 are implemented.
struct CrtFunctionEntryView {
    std::string module;
    std::array<std::uint8_t, 32> pe_sha256{};
    std::uint32_t ea = 0;
    std::string symbol;
    std::uint32_t abi_id = 0;
    bool is_import = false;
    bool helper_shape_unclassified = false;
    bool address_taken = false;
};

// 11 design §4.1 CrtEntryResolved/CrtRouteError/CrtResolvedTable.
struct CrtEntryResolved {
    CrtEntry entry;
    bool is_default_t = false;
    CrtRoute resolved_route = CrtRoute::Translate;
};

struct CrtRouteError {
    std::string code;
    std::string module;
    std::uint32_t ea = 0;
    std::uint32_t call_ea = 0;
    std::uint32_t caller_ea = 0;
    std::string symbol;
    std::string detail;
};

struct CrtResolvedTable {
    std::vector<CrtEntryResolved> entries;
    std::vector<CrtRouteError> errors;
};

// Symbol-level route reservation for a design-fixed route whose exact function
// EA is not fixed by the design (for 11-S2). A reservation is not a manifest
// entry and never enters CrtResolvedTable; 02 must supply the exact entry
// before it can become a CrtEntry. The built-in reservation list currently
// contains _memmove (R(11)); _memcpy/_memcpy_0/_memset have design-fixed EAs
// and are in the manifest.
struct CrtRouteReservation {
    std::string symbol;
    CrtRoute route = CrtRoute::Translate;
    CrtClass cls = CrtClass::Unknown;
    CrtOwner owner = CrtOwner::Crt11;
    CrtAbi abi = CrtAbi::Normal;
    bool address_taken_ok = false;
    bool is_variadic = false;
    bool needs_guest_ptd = false;
    bool needs_guest_heap = false;
    CrtStage0 stage0 = CrtStage0::Translate;
    std::string host_symbol;
    std::string host_signature;
    std::string evidence;
    std::string note;
};

// Enum predicates: true only for defined values; unknown/reserved casts fail.
[[nodiscard]] bool is_known(CrtRoute route) noexcept;
[[nodiscard]] bool is_known(CrtClass cls) noexcept;
[[nodiscard]] bool is_known(CrtOwner owner) noexcept;
[[nodiscard]] bool is_known(CrtAbi abi) noexcept;
[[nodiscard]] bool is_known(CrtStage0 stage0) noexcept;
[[nodiscard]] bool is_known(StartupExceptionPtrRoute route) noexcept;
[[nodiscard]] bool is_known(CrtManifestCoverage coverage) noexcept;

// Diagnostic names ("T"/"R"/"F"/"S"/"Abort" and enum spellings; "<unknown>"
// for out-of-range values).
[[nodiscard]] const char* crt_route_name(CrtRoute route) noexcept;
[[nodiscard]] const char* crt_class_name(CrtClass cls) noexcept;
[[nodiscard]] const char* crt_owner_name(CrtOwner owner) noexcept;
[[nodiscard]] const char* crt_abi_name(CrtAbi abi) noexcept;
[[nodiscard]] const char* crt_stage0_name(CrtStage0 stage0) noexcept;
[[nodiscard]] const char* crt_manifest_coverage_name(CrtManifestCoverage coverage) noexcept;

// Validate a manifest without a 02 function-entry view. Checks enum
// known-ness, identity/pin consistency, unique EA, per-route owner/stage0/ABI/
// host-entry invariants (including the machine-readable stage0_host override),
// variadic/address-taken/PTD/heap rules, required evidence, coverage known-ness,
// and the startup exception_ptr Keep/Stub rule. Returns all errors (empty =
// valid), in deterministic order.
[[nodiscard]] std::vector<CrtRouteError> validate_crt_manifest(const CrtManifest& manifest);

// Validate a symbol-level reservation with the same per-route invariants that
// apply to a CrtEntry (minus module/sha/EA/abi_id). Returns all errors (empty =
// valid), in deterministic order. The built-in reservation list is validated by
// the probe and can be validated by 12 before it becomes a CrtEntry.
[[nodiscard]] std::vector<CrtRouteError> validate_crt_route_reservation(
    const CrtRouteReservation& reservation);

// Resolve a manifest against a synthetic 02 function-entry view. On success,
// writes out.entries sorted by (module, ea) (each input function exactly once),
// clears out.errors and errors, and returns true. For a CompleteRouteTable
// manifest, functions absent from the manifest are materialized as default T
// (11 design C1); for a StartupSubset manifest, any undeclared function is a
// crt_manifest_incomplete error (fail closed, no silent default T). On any
// error, returns false, fills errors with deterministic diagnostics, and leaves
// out completely untouched (no partial table).
[[nodiscard]] bool resolve_crt_table(const CrtManifest& manifest,
                                     const std::vector<CrtFunctionEntryView>& function_entries,
                                     CrtResolvedTable& out,
                                     std::vector<CrtRouteError>& errors);

// The startup-CRT route data for the pinned AGE baseline (PE32 x86,
// sha256 1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134).
// **It is a STARTUP SUBSET (coverage = StartupSubset), not the complete 11
// route table.** It covers the startup/exit/init/heap/PTD/FLS/security-cookie
// T routes, R(11) _memcpy/_memcpy_0/_memset, R(09) startup fenv model entries,
// R(06) EH runtime routes (including __CreateFrameInfo/
// __IsExceptionObjectToBeDestroyed/__FindAndUnlinkFrame), R(08) ___TypeMatch
// and the current_exception/rethrow R(08) gate entries, and the T(full)
// __XcptFilter route. Unlisted functions are NOT defaulted to T by
// resolve_crt_table for this manifest (crt_manifest_incomplete). Consumers must
// use a manifest marked CompleteRouteTable before relying on default T, and
// must not treat this function as a complete 11 manifest. It is pinned route
// data only; no CRT body, helper, or runtime is implemented. __uncaught_exception
// is intentionally unlisted until 06 decides the PTD-sync/T-vs-R(06) route;
// the subset guard refuses it rather than choosing silently.
[[nodiscard]] const CrtManifest& startup_crt_manifest() noexcept;

// Symbol-level reservations for design-fixed routes without a design-fixed
// EA. Currently _memmove (R(11)); _memmove itself is not in the manifest.
[[nodiscard]] const std::vector<CrtRouteReservation>& startup_crt_route_reservations() noexcept;

}  // namespace age::engine::crt
