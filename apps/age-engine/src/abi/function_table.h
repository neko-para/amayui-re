// Module 02 slices 02-0 + 02-0b: explicit root / product root registration
// and the minimal function table.
//
// Boundary of these slices:
//
//  - `ModuleFnDesc` is the 01 root seed. Two paths write entries into the one
//    `FunctionTable`:
//      * 02-0 legacy/probe path: `insert(desc, GuestAbi, ranges)` — explicit
//        caller-supplied ABI and extents (existing probes/tests);
//      * 02-0b product root path (P6): `register_module_functions(span<const
//        ModuleFnDesc>)` is the unique root registration path. It registers a
//        root in the explicit unresolved state (`abi_id == kUnknownAbi`,
//        `abi == GuestAbi{}`, `callable == false`, `ranges.empty()`). The
//        later 02-1 inference step calls `attach_root_abi`; the caller of
//        extent discovery calls `attach_root_extents`. The table itself never
//        infers an ABI and never discovers extents; these slices have no
//        AbiFacts consumption, no function/EH extent discovery, no call-site
//        resolution, no T0–T5, no invoker, and no runtime dispatch.
//  - `declare_root` does not exist and there is no second root path.
//    `root_not_declared` and `range_conflict` are reserved error codes for
//    later slices and are not produced here. `register_module_function` /
//    `register_host_function` / `register_alias` / invoker/runtime tables are
//    not part of this slice.
//  - For every entry constructed here `guest_fn32 == ea` (a guest-mirror
//    function). Synthetic guest_fn32 allocation is not implemented.
//
// Canonical ABI scope (build-wide ruling, parent 2026-12-17):
//  - This build has ONE canonical ABI table owned by module 02. `FunctionTable`
//    is the only AbiId allocator; 03/10/11 consume the AbiId/ABI that 02 hands
//    them and never allocate ABI ids on their own.
//  - This slice does not extract a separate AbiTable; `FunctionTable` is that
//    single owner. Callers must therefore use one owning FunctionTable per
//    build. Two independent tables would have unrelated AbiId namespaces (the
//    same number could mean different shapes). If a future slice needs multiple
//    tables, extract a shared canonical ABI table/context first; tables must
//    never allocate AbiIds independently.
//
// Deterministic allocation:
//  - FnId: sequential from 1 (kInvalidFnId + 1) in insertion order, never
//    reused. Failed insertions consume neither an FnId nor an AbiId.
//  - AbiId: sequential from 1 (kUnknownAbi + 1) in first-appearance order of
//    the structural AbiKey. The key is structural equality over
//    `arg_area_mode`, `params_count`, each param's `cls`/`size`/`is_this`/full
//    `Location`, and the return's `kind`/`value_cls`/`regs`. The AbiKey does
//    NOT include `ret.width_bits` (design 02 §4.1's ret key is
//    kind/value_cls/regs/sret/returns_pointer). Comparing the full `Location`
//    (including `size`/`reg_hi`/`reg_width`) is a conservative extension of
//    the design's key description; differences in those location fields are
//    treated as different ABIs rather than ignored.
//    `GuestAbi.id`, `this_unused`, `this_loc`, `cleanup`, `writes`, and
//    `name_hint` are NOT part of the AbiKey, so different compatibility/
//    cleanup/diagnostic metadata shares one AbiId. The this parameter itself
//    IS in params (is_this + Location) and therefore in the key; this_loc is
//    informational. No address, pointer value, or hash is used as ABI
//    identity.
//  - `canonical_abis_` is a private shape cache holding the first full GuestAbi
//    seen for each key. Only the identity fields above define the shape;
//    per-target fields (this_unused/this_loc/cleanup/writes/name_hint) from
//    that first entry are NOT canonical and must not be exposed or treated as
//    the descriptor for all entries sharing the AbiId. Later runtime ABI
//    descriptors must be derived from AbiKey (or an explicit shape-only
//    store), not from this cache's per-target fields.
//  - 02-0b invariant: legacy `insert` and product `attach_root_abi` share the
//    SAME `canonical_abis_` cache and the same AbiId namespace. The same
//    structural AbiKey yields the same AbiId across both paths; a different
//    shape yields a different AbiId. Each entry's per-entry metadata
//    (`this_unused`, `this_loc`, `cleanup`, `writes`, `name_hint`) is copied
//    from the GuestAbi the caller supplied for that entry and is NEVER read
//    from `canonical_abis_` (asserted by the probe).
//
// Root mapping (make_function_entry / insert):
//  - ea/module/rva and the root fields (root_kind/root_owner/export_name/
//    export_ordinal/has_export_ordinal) are copied verbatim from ModuleFnDesc.
//    On the legacy 02-0 insert path `rva` is copied as given; checking
//    `ea == fixed base + rva` belongs to the 02-0b product root path below.
//  - `ea` -> guest_fn32, kind = GuestFunction, is_root = true,
//    callable = true, this_unused = GuestAbi::this_unused, ranges = supplied
//    ranges.
//  - `exported` is defined as "this root descriptor itself is an Export root"
//    (`root_kind == RootKind::Export`). It is never inferred from name text.
//    An Entry/other root that is simultaneously a PE export (current 01 dedup
//    drops the export identity) is deferred to later manifest/export facts.
//  - The entry's `abi.id` and `abi_id` both receive the allocated AbiId; any
//    `GuestAbi.id` on the input is ignored.
//
// Root mapping (02-0b `register_module_functions` / `attach_root_abi`):
//  - `register_module_functions` validates every descriptor in the batch:
//    `ea != 0`; `module_id` has a `ModuleImageRange`; `ea` is inside
//    `[base, base + size)` (u64 arithmetic); if `rva != 0` then
//    `ea == base + rva` (`rva == 0` means "not provided", the check is
//    skipped); and the EA (also the guest_fn32) is not already present in the
//    table or earlier in the batch. Any failure rejects the whole batch.
//  - On success each root gets: `guest_fn32 = ea`, `kind = GuestFunction`,
//    `is_root = true`, `exported = (root_kind == Export)`, `abi_id =
//    kUnknownAbi`, `abi = GuestAbi{}` (`abi.id == kUnknownAbi`), `callable =
//    false`, `ranges.empty()`, and the root fields/ordinal/rva copied verbatim.
//    `export_name` is copied into table-owned storage (`owned_names_`).
//  - `attach_root_abi` (only product roots, once) validates the GuestAbi
//    structure exactly like 02-0 insert, allocates/reuses an AbiId from the
//    shared `canonical_abis_` cache, then sets `entry.abi = abi` (with
//    `abi.id = AbiId`), `entry.abi_id`, `entry.this_unused =
//    abi.this_unused`, `entry.callable = true`. Input `GuestAbi.id` is
//    ignored.
//  - `attach_root_extents` (only product roots, once) stores caller-supplied
//    NormalBody ranges; it does not change ABI/callable state.
//  - No per-EA / per-name branch exists: function names, export names and EA
//    values are data/diagnostics only and never select ABI, arity or behavior.
//
// Export-name lifetime:
//  - ModuleFnDesc::export_name is non-owning and only guaranteed for the
//    registration/insert call (design 02 §4.1). Both `FunctionTable::insert`
//    and `FunctionTable::register_module_functions` copy it into table-owned
//    storage (std::deque<std::string>), and the stored entry points at that
//    stable copy; PeImage/name storage does not need to outlive the table.
//  - The pure make_function_entry helper preserves the caller's pointer; the
//    caller is responsible for keeping that name storage alive while using the
//    returned entry.
//  - Name text is diagnostic only and never selects an ABI.
//
// Failure semantics:
//  - insert/make_function_entry return false, write a reason to `*error` (if
//    non-null), and leave the table (insert) unchanged. No partial insert, no
//    silently skipped range.
//  - `register_module_functions` returns `RootRegistrationResult`: on failure
//    `ok == false`, `fn_ids` is empty, `issues` holds every problem in input
//    order, and the table is unchanged (no FnId/AbiId consumed, no name
//    copied). On success `ok == true`, `issues` is empty and `fn_ids` is
//    parallel to the input descriptors.
//  - `add_module_image`, `attach_root_extents` and `attach_root_abi` return
//    false, fill `*issue` (if non-null) with a structured code, and leave the
//    table unchanged on failure. On success `*issue` is reset to
//    `RootIssueCode::None`.
//  - Legacy exact lookups return nullptr on a miss. `lookup_fn32` returns a
//    classified `LookupResult` and never mutates the table.
//
// Validation in 02-0 insert:
//  - root ea must not be 0 (0 is the reserved null guest_fn32);
//  - at least one CodeRange must be supplied; each range must be non-empty
//    (begin < end), belong to desc.module_id, and have role NormalBody; at
//    least one NormalBody range must start at desc.ea (the guest-mirror root
//    entry is the start of its normal body);
//  - abi.params_count must equal abi.params.size(), and params[i].index must
//    equal i (canonical host order);
//  - the pure helper requires non-zero fn_id/abi_id (0 is reserved).
//  - `FnId == 0` is a 02-0 implementation convention ("no function"); design
//    02 does not define an FnId sentinel. AbiId 0 is the design's unknown sentinel.
//
// Validation in 02-0b product path:
//  - module image (`add_module_image`): `size != 0`; `base + size <=
//    0xFFFFFFFF` (computed in u64); `module` not already present; the
//    half-open window `[base, base + size)` must not overlap any existing
//    window. Duplicate module / overlapping window -> `ModuleConflict`;
//    size 0 / overflow -> `RootInvalid`.
//  - root batch (`register_module_functions`): duplicate EA in the batch or
//    against the table -> `RootDuplicate` (detail keeps module/owner/kind of
//    both sides); other descriptor/module/window/rva problems -> `RootInvalid`.
//  - extents (`attach_root_extents`): only a product-root FnId, only once
//    (second attach -> `RootInvalid`); non-empty; every range has begin < end,
//    `range.module == entry.module`, role NormalBody, lies inside the module
//    image window, and begins at or after `entry.ea`; at least one range
//    starts at `entry.ea`; no overlap within the attached set; no overlap
//    with any other entry's ranges (legacy insert entries included). Overlap
//    -> `CodeOverlap`; other invalid -> `RootInvalid`.
//  - ABI (`attach_root_abi`): only a product-root FnId, only once (second
//    attach / already resolved -> `RootInvalid`); structural validation as in
//    02-0 insert; structural failure -> `AbiInvalid` and the entry is
//    unchanged.
//
// Lookup (02-0b `lookup_fn32`; query only, build-time):
//  - 0 -> Miss (0 is the reserved null guest_fn32).
//  - Exact hit in `by_fn32_`: `abi_id == kUnknownAbi` -> UnknownAbi; else
//    `ranges.empty()` -> NotGenerated; else -> Found. `entry` points at the
//    hit entry for these three statuses.
//  - No exact hit, and the value lies inside a NormalBody range of an entry
//    -> MidEntry with `entry == nullptr`, `owner_ea = owner.ea` and
//    `offset = value - owner.ea`. It NEVER falls back to the nearest entry;
//    `nearest_below` / `nearest_above` are strictly below/above entry-EA
//    diagnostics only (0 when absent) and are filled for every status.
//  - Otherwise -> Miss. `NonCallableEh` / `Unloaded` are reserved and not
//    produced in this slice (no EH windows / unload). If legacy insert entries
//    overlap (legacy insert does not check cross-entry overlap), the first
//    matching entry in insertion order owns the MidEntry.
//  - Legacy exact `find_by_ea` / `find_by_fn32` remain exact-only and return
//    nullptr for a mid-entry / miss.
//
// Completeness gate (`incomplete_roots`):
//  - Iterates product roots in registration order. For each root: missing ABI
//    (`abi_id == kUnknownAbi`) -> `UnknownAbi`; missing extents
//    (`ranges.empty()`) -> `ExtentMissing`. When both are missing both issues
//    are emitted in that order. Legacy insert entries are not product roots
//    and never appear. The table never aborts; build pipeline 12 must turn a
//    non-empty result into a build error.
//
// Deterministic allocation and pointer stability:
//  - FnId: sequential from 1 (kInvalidFnId + 1) in insertion/registration
//    order, never reused. Failed insertions and failed root batches consume
//    neither an FnId nor an AbiId.
//  - AbiId: sequential from 1 (kUnknownAbi + 1) in first-appearance order of
//    the structural AbiKey, across both insert and attach_root_abi.
//  - `entries()` pointers remain valid until the next successful insert or
//    register_module_functions (the underlying vector may reallocate).
//    `add_module_image`, `attach_root_abi` and `attach_root_extents` do not
//    reallocate `entries_` and do not invalidate pointers into the table.
//
// Because every constructed entry has guest_fn32 == ea, both lookup maps
// currently resolve to the same entries; they stay separate because later
// slices add synthetic values. The table is not thread-safe; it is a
// build-time data structure, not a runtime registration path.
#pragma once

#include <cstddef>
#include <deque>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"

namespace age::engine::abi {

// Pure mapping helper: validate and map the root seed + caller-supplied ABI + ranges
// to a FunctionEntry using the caller-provided ids. It does not allocate ids,
// touch any table, or infer anything. `out` must be non-null; on failure `out`
// is left untouched and `*error` (if non-null) explains why. `export_name` is
// the caller's non-owning pointer; keep the name storage alive with the entry
// (FunctionTable::insert instead stores a table-owned copy).
bool make_function_entry(const ModuleFnDesc& desc, const GuestAbi& abi,
                         std::span<const CodeRange> ranges, FnId fn_id,
                         AbiId abi_id, FunctionEntry* out, std::string* error);

// Single-range convenience form of make_function_entry.
bool make_function_entry(const ModuleFnDesc& desc, const GuestAbi& abi,
                         const CodeRange& range, FnId fn_id, AbiId abi_id,
                         FunctionEntry* out, std::string* error);

// 02-0b: 01/12 module image window used for root/extent validation. This is a
// temporary validation input (not ModuleManifest/ModuleScope and not a module
// table body); it lives in the 02 header rather than include/age/contracts.
struct ModuleImageRange {
    ModuleId module = 0;
    guest_ea base = 0;  // fixed image base (design 02 A4)
    u32 size = 0;       // SizeOfImage; window is [base, base + size)
};

// Structured root/attach/completeness issue codes. Text is diagnostic only;
// callers branch on the enum, never on the text. RootNotDeclared and
// RangeConflict are reserved for later slices and are not produced in 02-0b.
enum class RootIssueCode : u8 {
    None,
    RootInvalid,     // "root_invalid": descriptor/EA/module/rva/attach state invalid
    RootDuplicate,   // "root_duplicate": duplicate EA (including owner/kind conflicts)
    RootNotDeclared, // "root_not_declared": reserved for non-root registration slice
    ModuleConflict,  // "module_conflict": duplicate/overlapping module image
    CodeOverlap,     // "code_overlap": range overlaps another item or itself
    RangeConflict,   // "range_conflict": reserved for later CFG/.lst range conflicts
    UnknownAbi,      // "unknown_abi": completeness gate — root has no resolved ABI
    ExtentMissing,   // "extent_missing": completeness gate — root has no extents
    AbiInvalid,      // "abi_invalid": attach_root_abi structural validation failed
};

const char* root_issue_code_text(RootIssueCode code) noexcept;

struct RootIssue {
    RootIssueCode code = RootIssueCode::None;
    guest_ea ea = 0;
    ModuleId module = 0;
    FnId fn = kInvalidFnId;  // filled when known
    std::string detail;      // diagnostics only; never branch on this text
};

struct RootRegistrationResult {
    bool ok = false;
    std::vector<FnId> fn_ids;      // parallel to input descriptors; empty on failure
    std::vector<RootIssue> issues; // empty on success; input order on failure
};

// 02-0b lookup classification (design 02 §3.4.2/§4.1). NonCallableEh and
// Unloaded are reserved for later slices and are not produced in 02-0b.
enum class LookupStatus : u8 {
    Found,
    Miss,
    MidEntry,
    NonCallableEh,
    Unloaded,
    UnknownAbi,
    NotGenerated,
};

struct LookupResult {
    LookupStatus status = LookupStatus::Miss;
    const FunctionEntry* entry = nullptr;  // Found/UnknownAbi/NotGenerated: hit
    guest_ea owner_ea = 0;                 // MidEntry: owning function entry EA
    u32 offset = 0;                        // MidEntry: value - owner entry EA
    guest_ea nearest_below = 0;            // diagnostics: nearest entry EA below
    guest_ea nearest_above = 0;            // diagnostics: nearest entry EA above
};

// Minimal deterministic function table. See the header comment for allocation
// and failure semantics.
class FunctionTable {
public:
    // Insert one guest-mirror root with a caller-supplied ABI. Allocates FnId
    // and (if this structural ABI is new) AbiId, copies desc.export_name into
    // table-owned storage, then stores the mapped FunctionEntry.
    bool insert(const ModuleFnDesc& desc, const GuestAbi& abi,
                std::span<const CodeRange> ranges, std::string* error = nullptr);

    // Single-range convenience form of insert.
    bool insert(const ModuleFnDesc& desc, const GuestAbi& abi,
                const CodeRange& range, std::string* error = nullptr);

    // Exact lookups. Return nullptr on a miss. If guest_fn32 and EA both map
    // to the same entry, the returned pointer is the same object.
    [[nodiscard]] const FunctionEntry* find_by_fn32(guest_fn32 value) const noexcept;
    [[nodiscard]] const FunctionEntry* find_by_ea(guest_ea ea) const noexcept;

    // Entries in insertion order. Pointers into the table remain valid until
    // the next successful insert (the underlying vector may reallocate).
    [[nodiscard]] std::span<const FunctionEntry> entries() const noexcept;
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] bool empty() const noexcept;

    // —— 02-0b product root path (P6) ——
    // Add a module image window used to validate roots and extents. The window
    // is a temporary 01/12 input, not a ModuleManifest/ModuleScope. Fails with
    // ModuleConflict on duplicate/overlap or RootInvalid on size 0/overflow,
    // and leaves the table unchanged.
    bool add_module_image(const ModuleImageRange& image,
                          RootIssue* issue = nullptr);

    // Unique root registration path (P6). Batch-atomic: if any descriptor
    // fails, no FnId/AbiId is allocated and the table is unchanged. On success
    // each root is stored in the unresolved-ABI / no-extent state; `fn_ids` is
    // parallel to `descs` and `issues` is empty. Products roots are kept in
    // registration order.
    RootRegistrationResult register_module_functions(
        std::span<const ModuleFnDesc> descs);

    // Attach caller-supplied NormalBody extents to one product root, once.
    // Fails (table unchanged) with RootInvalid / CodeOverlap.
    bool attach_root_extents(FnId fn, std::span<const CodeRange> ranges,
                             RootIssue* issue = nullptr);

    // Attach a resolved GuestAbi to one product root, once. Shares the
    // canonical AbiId cache with legacy insert. Fails (table unchanged) with
    // RootInvalid / AbiInvalid.
    bool attach_root_abi(FnId fn, const GuestAbi& abi,
                         RootIssue* issue = nullptr);

    // Query-only build-time lookup with diagnostic classification. Does not
    // create entries, run T4, or trap at runtime.
    [[nodiscard]] LookupResult lookup_fn32(guest_fn32 value) const;

    // Completeness gate over product roots in registration order: missing ABI
    // -> UnknownAbi, missing extents -> ExtentMissing. Never aborts the table;
    // build pipeline 12 turns a non-empty result into a build error.
    [[nodiscard]] std::vector<RootIssue> incomplete_roots() const;

private:
    // Shape lookup shared by legacy insert and attach_root_abi. Returns the
    // index in canonical_abis_ or canonical_abis_.size() when the shape is new.
    [[nodiscard]] std::size_t find_abi_shape_index(const GuestAbi& abi) const noexcept;

    // Private shape cache in first-appearance order; AbiId = index + 1.
    // Holds the first full GuestAbi for key comparison only. Per-target fields
    // (this_unused/this_loc/cleanup/writes/name_hint) in these copies are not
    // canonical ABI data and must not be exposed as the descriptor for every
    // entry sharing the AbiId (see the header comment).
    std::vector<GuestAbi> canonical_abis_;
    // Stable storage for names copied by insert; entry.export_name points here.
    std::deque<std::string> owned_names_;
    std::vector<FunctionEntry> entries_;
    std::map<guest_fn32, std::size_t> by_fn32_;
    std::map<guest_ea, std::size_t> by_ea_;
    FnId next_fn_id_ = kInvalidFnId + 1;

    // 02-0b product state. Module windows are keyed by module id; product
    // roots are tracked by registration order and by FnId -> entries_ index.
    std::map<ModuleId, ModuleImageRange> module_images_;
    std::vector<FnId> product_roots_;
    std::map<FnId, std::size_t> product_root_entries_;
};

}  // namespace age::engine::abi
