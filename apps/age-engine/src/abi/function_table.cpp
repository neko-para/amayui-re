#include "abi/function_table.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace age::engine::abi {
namespace {

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(value));
    return buffer;
}

// Structural ABI identity. These are the fields design 02 §4.1 lists for the
// AbiKey (for the fields this slice represents), with two explicit notes:
//  - ret.width_bits is NOT compared (the design ret key is
//    kind/value_cls/regs/sret/returns_pointer, not a width).
//  - comparing the full Location (including size/reg_hi/reg_width) is a
//    conservative extension of the design's key description; differences in
//    those location fields are treated as different ABIs rather than ignored.
// `GuestAbi::id`, `this_unused`, `this_loc`, `cleanup`, `writes`, and
// `name_hint` are deliberately excluded: `this_unused` is compatibility
// metadata, cleanup/writes are per-target observations, and name_hint is
// diagnostic only. The this parameter itself IS part of the key: design 02
// §2.4.3/§4.1 puts it in GuestAbi.params (is_this + Location), which is
// compared below; this_loc is informational. No address or hash is used.
bool abi_shape_equal(const GuestAbi& a, const GuestAbi& b) {
    if (a.arg_area_mode != b.arg_area_mode || a.params_count != b.params_count ||
        a.params.size() != b.params.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.params.size(); ++i) {
        const GuestParam& pa = a.params[i];
        const GuestParam& pb = b.params[i];
        if (pa.cls != pb.cls || pa.size != pb.size || pa.is_this != pb.is_this ||
            !(pa.loc == pb.loc)) {
            return false;
        }
    }
    if (a.ret.kind != b.ret.kind || a.ret.value_cls != b.ret.value_cls ||
        !(a.ret.regs == b.ret.regs)) {
        return false;
    }
    return true;
}

bool validate_inputs(const ModuleFnDesc& desc, const GuestAbi& abi,
                     std::span<const CodeRange> ranges, std::string* error) {
    if (desc.ea == 0) {
        return fail(error,
                    "root EA 0 is the reserved null guest_fn32; a function entry "
                    "must have a non-zero guest EA");
    }

    if (ranges.empty()) {
        return fail(error, "function entry at EA " + hex32(desc.ea) +
                               " has no CodeRange");
    }
    bool has_entry_range = false;
    for (const CodeRange& range : ranges) {
        if (!(range.begin < range.end)) {
            return fail(error, "CodeRange for function EA " + hex32(desc.ea) +
                                   " is empty or inverted: [" + hex32(range.begin) +
                                   ", " + hex32(range.end) + ")");
        }
        if (range.module != desc.module_id) {
            return fail(error, "CodeRange for function EA " + hex32(desc.ea) +
                                   " belongs to module " +
                                   std::to_string(range.module) +
                                   " but the root descriptor belongs to module " +
                                   std::to_string(desc.module_id));
        }
        if (range.role != RangeRole::NormalBody) {
            return fail(error, "CodeRange for function EA " + hex32(desc.ea) +
                                   " is not a NormalBody range");
        }
        if (range.begin == desc.ea) {
            has_entry_range = true;
        }
    }
    if (!has_entry_range) {
        return fail(error, "no NormalBody CodeRange starts at the function "
                           "entry EA " +
                               hex32(desc.ea));
    }

    if (static_cast<std::size_t>(abi.params_count) != abi.params.size()) {
        return fail(error, "GuestAbi.params_count (" +
                               std::to_string(static_cast<unsigned>(abi.params_count)) +
                               ") does not match params.size() (" +
                               std::to_string(abi.params.size()) + ")");
    }
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        if (static_cast<std::size_t>(abi.params[i].index) != i) {
            return fail(error, "GuestAbi.params[" + std::to_string(i) +
                                   "] has index " +
                                   std::to_string(static_cast<unsigned>(
                                       abi.params[i].index)) +
                                   "; params are in host canonical order and the "
                                   "index must equal the vector position");
        }
    }
    return true;
}

void fill_function_entry(const ModuleFnDesc& desc, const GuestAbi& abi,
                         std::span<const CodeRange> ranges, FnId fn_id,
                         AbiId abi_id, FunctionEntry* out) {
    FunctionEntry entry;
    entry.id = fn_id;
    entry.ea = desc.ea;
    entry.module = desc.module_id;
    entry.rva = desc.rva;
    entry.guest_fn32 = desc.ea;
    entry.kind = FnKind::GuestFunction;
    // 02-0: "this root descriptor itself is an Export root"; never inferred
    // from the export name. An entry/other root that is also a PE export is a
    // later manifest/export-facts edge.
    entry.exported = desc.root_kind == RootKind::Export;
    entry.is_root = true;
    entry.root_kind = desc.root_kind;
    entry.root_owner = desc.owner;
    entry.export_name = desc.export_name;
    entry.export_ordinal = desc.ordinal;
    entry.has_export_ordinal = desc.has_ordinal;
    entry.callable = true;
    entry.ranges.assign(ranges.begin(), ranges.end());
    entry.abi = abi;
    entry.abi.id = abi_id;
    entry.abi_id = abi_id;
    entry.this_unused = abi.this_unused;
    *out = std::move(entry);
}

}  // namespace

bool make_function_entry(const ModuleFnDesc& desc, const GuestAbi& abi,
                         std::span<const CodeRange> ranges, FnId fn_id,
                         AbiId abi_id, FunctionEntry* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "function entry output pointer is null");
    }
    if (fn_id == kInvalidFnId) {
        return fail(error, "FnId 0 is reserved; the caller must supply an "
                           "allocated FnId");
    }
    if (abi_id == kUnknownAbi) {
        return fail(error, "AbiId 0 is reserved for unknown ABI; the caller must "
                           "supply an allocated AbiId");
    }
    if (!validate_inputs(desc, abi, ranges, error)) {
        return false;
    }
    fill_function_entry(desc, abi, ranges, fn_id, abi_id, out);
    return true;
}

bool make_function_entry(const ModuleFnDesc& desc, const GuestAbi& abi,
                         const CodeRange& range, FnId fn_id, AbiId abi_id,
                         FunctionEntry* out, std::string* error) {
    return make_function_entry(desc, abi, std::span<const CodeRange>(&range, 1),
                               fn_id, abi_id, out, error);
}

bool FunctionTable::insert(const ModuleFnDesc& desc, const GuestAbi& abi,
                           std::span<const CodeRange> ranges, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }

    // Validate everything and reject duplicates before mutating any state, so
    // a failed insert cannot allocate an id or intern an ABI shape.
    if (!validate_inputs(desc, abi, ranges, error)) {
        return false;
    }
    const bool dup_fn32 = by_fn32_.find(desc.ea) != by_fn32_.end();
    const bool dup_ea = by_ea_.find(desc.ea) != by_ea_.end();
    if (dup_fn32 || dup_ea) {
        std::string what;
        if (dup_fn32 && dup_ea) {
            what = "duplicate guest_fn32 and EA ";
        } else if (dup_fn32) {
            what = "duplicate guest_fn32 ";
        } else {
            what = "duplicate EA ";
        }
        return fail(error, what + hex32(desc.ea) + " for function entry");
    }
    if (next_fn_id_ == kInvalidFnId) {
        return fail(error, "FnId space exhausted");
    }

    std::size_t abi_index = canonical_abis_.size();
    for (std::size_t i = 0; i < canonical_abis_.size(); ++i) {
        if (abi_shape_equal(canonical_abis_[i], abi)) {
            abi_index = i;
            break;
        }
    }
    const bool new_abi = abi_index == canonical_abis_.size();
    if (new_abi && canonical_abis_.size() >= static_cast<std::size_t>(0xFFFFFFFFu)) {
        return fail(error, "AbiId space exhausted");
    }

    const FnId fn_id = next_fn_id_;
    const AbiId abi_id = static_cast<AbiId>(abi_index + 1);

    // The pure helper re-validates and produces the entry; it does not touch
    // table state. Nothing below can fail after this point.
    FunctionEntry entry;
    if (!make_function_entry(desc, abi, ranges, fn_id, abi_id, &entry,
                             error)) {
        return false;
    }

    // FunctionTable owns the name: copy desc.export_name into stable deque
    // storage and point the entry at that copy. ModuleFnDesc only guarantees
    // the name during the registration call. This happens after all validation
    // and duplicate/id checks, so false results above never copy a name.
    if (desc.export_name != nullptr) {
        owned_names_.emplace_back(desc.export_name);
        entry.export_name = owned_names_.back().c_str();
    }

    if (new_abi) {
        GuestAbi canonical = abi;
        canonical.id = abi_id;
        canonical_abis_.push_back(std::move(canonical));
    }
    const std::size_t index = entries_.size();
    entries_.push_back(std::move(entry));
    by_fn32_.emplace(entries_[index].guest_fn32, index);
    by_ea_.emplace(entries_[index].ea, index);
    next_fn_id_ = fn_id + 1;
    return true;
}

bool FunctionTable::insert(const ModuleFnDesc& desc, const GuestAbi& abi,
                           const CodeRange& range, std::string* error) {
    return insert(desc, abi, std::span<const CodeRange>(&range, 1), error);
}

const FunctionEntry* FunctionTable::find_by_fn32(guest_fn32 value) const noexcept {
    const auto it = by_fn32_.find(value);
    if (it == by_fn32_.end()) {
        return nullptr;
    }
    return &entries_[it->second];
}

const FunctionEntry* FunctionTable::find_by_ea(guest_ea ea) const noexcept {
    const auto it = by_ea_.find(ea);
    if (it == by_ea_.end()) {
        return nullptr;
    }
    return &entries_[it->second];
}

std::span<const FunctionEntry> FunctionTable::entries() const noexcept {
    return std::span<const FunctionEntry>(entries_.data(), entries_.size());
}

std::size_t FunctionTable::size() const noexcept { return entries_.size(); }

bool FunctionTable::empty() const noexcept { return entries_.empty(); }

}  // namespace age::engine::abi
