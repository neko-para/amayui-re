// Module 02 slice 02-0: explicit root -> FunctionEntry mapping and minimal
// function table.
//
// Boundary of this slice:
//
//  - `ModuleFnDesc` is the 01 root seed. `GuestAbi` is caller-supplied: an
//    explicit ABI (this 02-0 slice) or the leaf ABI inferred from 03's
//    AbiFacts by 02-1 (src/abi/abi_inference.*). The table does not care how
//    the ABI was obtained and never infers one itself; it has no AbiFacts
//    consumption, no function/extent discovery, no call-site resolution, no
//    T0–T5, no invoker, and no runtime dispatch.
//  - There is no `register_module_functions` root registration here. The
//    function table below is a minimal in-memory table (insert + exact lookup
//    by guest_fn32/EA), not the later runtime table or root-registration API.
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
//
// Root mapping (make_function_entry / insert):
//  - ea/module/rva and the root fields (root_kind/root_owner/export_name/
//    export_ordinal/has_export_ordinal) are copied verbatim from ModuleFnDesc.
//    `rva` is copied as given; checking `ea == fixed base + rva` needs the
//    01/12 module table and is not done in this slice.
//  - `ea` -> guest_fn32, kind = GuestFunction, is_root = true,
//    callable = true, this_unused = GuestAbi::this_unused, ranges = supplied
//    ranges.
//  - `exported` in 02-0 is defined as "this root descriptor itself is an Export
//    root" (`root_kind == RootKind::Export`). It is never inferred from name
//    text. An Entry/other root that is simultaneously a PE export (current 01
//    dedup drops the export identity) is deferred to later manifest/export
//    facts.
//  - The entry's `abi.id` and `abi_id` both receive the allocated AbiId; any
//    `GuestAbi.id` on the input is ignored.
//
// Export-name lifetime:
//  - ModuleFnDesc::export_name is non-owning and only guaranteed for the
//    registration/insert call (design 02 §4.1). FunctionTable::insert copies
//    it into table-owned storage (std::deque<std::string>), and the stored
//    entry points at that stable copy; PeImage/name storage does not need to
//    outlive the table.
//  - The pure make_function_entry helper preserves the caller's pointer; the
//    caller is responsible for keeping that name storage alive while using the
//    returned entry.
//  - Name text is diagnostic only and never selects an ABI.
//
// Failure semantics: insert/make_function_entry return false, write a reason
// to `*error` (if non-null), and leave the table (insert) unchanged. Lookup
// misses return nullptr. No partial insert, no silently skipped range.
//
// Validation in this slice:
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
// Lookup is exact. There is no mid-entry/non-callable/nearest search in this
// slice. Because every constructed entry has guest_fn32 == ea, both lookup
// maps currently resolve to the same entries; they stay separate because
// later slices add synthetic values. The table is not thread-safe; it is a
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

private:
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
};

}  // namespace age::engine::abi
