#include "abi/function_table.h"

#include <cstdio>
#include <iterator>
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

// Structural GuestAbi validation shared by 02-0 insert (via validate_inputs)
// and 02-0b attach_root_abi. Messages/order are the 02-0 ones; no semantic
// inference is done here (callers/02-1 own semantic shape choices).
bool validate_abi_shape(const GuestAbi& abi, std::string* error) {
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

const char* root_kind_text(RootKind kind) {
    switch (kind) {
        case RootKind::Entry:
            return "Entry";
        case RootKind::DllEntry:
            return "DllEntry";
        case RootKind::Export:
            return "Export";
        case RootKind::InitTable:
            return "InitTable";
        case RootKind::AtexitTarget:
            return "AtexitTarget";
        case RootKind::OtherAddressTaken:
            return "OtherAddressTaken";
    }
    return "?";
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

    return validate_abi_shape(abi, error);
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

    std::size_t abi_index = find_abi_shape_index(abi);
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

std::size_t FunctionTable::find_abi_shape_index(const GuestAbi& abi) const noexcept {
    for (std::size_t i = 0; i < canonical_abis_.size(); ++i) {
        if (abi_shape_equal(canonical_abis_[i], abi)) {
            return i;
        }
    }
    return canonical_abis_.size();
}

namespace {

void set_issue(RootIssue* issue, RootIssueCode code, guest_ea ea, ModuleId module,
               FnId fn, std::string detail) {
    if (issue == nullptr) {
        return;
    }
    issue->code = code;
    issue->ea = ea;
    issue->module = module;
    issue->fn = fn;
    issue->detail = std::move(detail);
}

std::string describe_desc(const ModuleFnDesc& desc) {
    return "module=" + std::to_string(desc.module_id) +
           " owner=" + std::to_string(desc.owner) +
           " kind=" + root_kind_text(desc.root_kind);
}

std::string describe_entry(const FunctionEntry& entry) {
    return "fn=" + std::to_string(entry.id) +
           " module=" + std::to_string(entry.module) +
           " owner=" + std::to_string(entry.root_owner) +
           " kind=" + root_kind_text(entry.root_kind);
}

}  // namespace

const char* root_issue_code_text(RootIssueCode code) noexcept {
    switch (code) {
        case RootIssueCode::None:
            return "none";
        case RootIssueCode::RootInvalid:
            return "root_invalid";
        case RootIssueCode::RootDuplicate:
            return "root_duplicate";
        case RootIssueCode::RootNotDeclared:
            return "root_not_declared";
        case RootIssueCode::ModuleConflict:
            return "module_conflict";
        case RootIssueCode::CodeOverlap:
            return "code_overlap";
        case RootIssueCode::RangeConflict:
            return "range_conflict";
        case RootIssueCode::UnknownAbi:
            return "unknown_abi";
        case RootIssueCode::ExtentMissing:
            return "extent_missing";
        case RootIssueCode::AbiInvalid:
            return "abi_invalid";
    }
    return "unknown";
}

bool FunctionTable::add_module_image(const ModuleImageRange& image,
                                     RootIssue* issue) {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    if (image.size == 0) {
        set_issue(issue, RootIssueCode::RootInvalid, image.base, image.module,
                  kInvalidFnId,
                  "module image window has size 0 for module " +
                      std::to_string(image.module));
        return false;
    }
    const u64 end = static_cast<u64>(image.base) + static_cast<u64>(image.size);
    if (end > 0xFFFFFFFFull) {
        set_issue(issue, RootIssueCode::RootInvalid, image.base, image.module,
                  kInvalidFnId,
                  "module image window [" + hex32(image.base) + ", " +
                      hex32(static_cast<u32>(end)) +
                      ") overflows the 32-bit guest space for module " +
                      std::to_string(image.module));
        return false;
    }
    if (module_images_.find(image.module) != module_images_.end()) {
        set_issue(issue, RootIssueCode::ModuleConflict, image.base, image.module,
                  kInvalidFnId,
                  "module id " + std::to_string(image.module) +
                      " already has a module image window");
        return false;
    }
    for (const auto& [module, existing] : module_images_) {
        const u64 existing_end =
            static_cast<u64>(existing.base) + static_cast<u64>(existing.size);
        if (static_cast<u64>(image.base) < existing_end &&
            static_cast<u64>(existing.base) < end) {
            set_issue(issue, RootIssueCode::ModuleConflict, image.base,
                      image.module, kInvalidFnId,
                      "module image window [" + hex32(image.base) + ", " +
                          hex32(static_cast<u32>(end)) +
                          ") overlaps module " + std::to_string(module) +
                          " window [" + hex32(existing.base) + ", " +
                          hex32(static_cast<u32>(existing_end)) + ")");
            return false;
        }
    }
    module_images_.emplace(image.module, image);
    return true;
}

RootRegistrationResult FunctionTable::register_module_functions(
    std::span<const ModuleFnDesc> descs) {
    RootRegistrationResult result;
    if (descs.empty()) {
        result.ok = true;
        return result;
    }

    // FnId space check up front: a batch needs one FnId per descriptor and no
    // partial registration is allowed.
    if (next_fn_id_ == kInvalidFnId ||
        static_cast<u64>(next_fn_id_) + static_cast<u64>(descs.size()) - 1 >
            0xFFFFFFFFull) {
        result.issues.push_back(RootIssue{
            RootIssueCode::RootInvalid, 0, 0, kInvalidFnId, "FnId space exhausted"});
        return result;
    }

    // Validate the whole batch first; nothing is mutated until every
    // descriptor has passed. Issues are collected in input order.
    std::vector<RootIssue> issues;
    // EAs of descriptors that already passed validation in this batch, with
    // the descriptor index for the duplicate diagnostic.
    std::map<guest_ea, std::size_t> batch_seen;
    for (std::size_t i = 0; i < descs.size(); ++i) {
        const ModuleFnDesc& desc = descs[i];
        const auto fail_desc = [&](RootIssueCode code, std::string detail) {
            issues.push_back(RootIssue{code, desc.ea, desc.module_id,
                                       kInvalidFnId, std::move(detail)});
        };

        if (desc.ea == 0) {
            fail_desc(RootIssueCode::RootInvalid,
                      "root EA 0 is the reserved null guest_fn32");
            continue;
        }
        const auto image_it = module_images_.find(desc.module_id);
        if (image_it == module_images_.end()) {
            fail_desc(RootIssueCode::RootInvalid,
                      "root EA " + hex32(desc.ea) + " has no module image window for module " +
                          std::to_string(desc.module_id));
            continue;
        }
        const ModuleImageRange& image = image_it->second;
        const u64 window_end =
            static_cast<u64>(image.base) + static_cast<u64>(image.size);
        if (static_cast<u64>(desc.ea) < static_cast<u64>(image.base) ||
            static_cast<u64>(desc.ea) >= window_end) {
            fail_desc(RootIssueCode::RootInvalid,
                      "root EA " + hex32(desc.ea) +
                          " is outside module " + std::to_string(desc.module_id) +
                          " image window [" + hex32(image.base) + ", " +
                          hex32(static_cast<u32>(window_end)) + ")");
            continue;
        }
        if (desc.rva != 0 &&
            static_cast<u64>(desc.ea) !=
                static_cast<u64>(image.base) + static_cast<u64>(desc.rva)) {
            fail_desc(RootIssueCode::RootInvalid,
                      "root EA " + hex32(desc.ea) + " does not equal fixed base " +
                          hex32(image.base) + " + rva " + hex32(desc.rva));
            continue;
        }

        const auto existing_ea = by_ea_.find(desc.ea);
        if (existing_ea != by_ea_.end()) {
            const FunctionEntry& existing = entries_[existing_ea->second];
            issues.push_back(RootIssue{
                RootIssueCode::RootDuplicate, desc.ea, desc.module_id, existing.id,
                "duplicate root EA " + hex32(desc.ea) + ": existing(" +
                    describe_entry(existing) + ") new(" + describe_desc(desc) +
                    ")"});
            continue;
        }
        const auto existing_fn32 = by_fn32_.find(desc.ea);
        if (existing_fn32 != by_fn32_.end()) {
            const FunctionEntry& existing = entries_[existing_fn32->second];
            issues.push_back(RootIssue{
                RootIssueCode::RootDuplicate, desc.ea, desc.module_id, existing.id,
                "duplicate root EA " + hex32(desc.ea) +
                    " (guest_fn32 duplicate): existing(" +
                    describe_entry(existing) + ") new(" + describe_desc(desc) +
                    ")"});
            continue;
        }
        const auto seen = batch_seen.find(desc.ea);
        if (seen != batch_seen.end()) {
            const ModuleFnDesc& first = descs[seen->second];
            fail_desc(RootIssueCode::RootDuplicate,
                      "duplicate root EA " + hex32(desc.ea) +
                          " in this batch: existing(" + describe_desc(first) +
                          ") new(" + describe_desc(desc) + ")");
            continue;
        }
        batch_seen.emplace(desc.ea, i);
    }

    if (!issues.empty()) {
        result.ok = false;
        result.fn_ids.clear();
        result.issues = std::move(issues);
        return result;
    }

    // All validated and no duplicates. Nothing below can fail; ids/names/table
    // state are committed only now.
    result.ok = true;
    result.fn_ids.reserve(descs.size());
    for (const ModuleFnDesc& desc : descs) {
        const FnId fn_id = next_fn_id_;
        FunctionEntry entry;
        entry.id = fn_id;
        entry.ea = desc.ea;
        entry.module = desc.module_id;
        entry.rva = desc.rva;
        entry.guest_fn32 = desc.ea;
        entry.kind = FnKind::GuestFunction;
        entry.exported = desc.root_kind == RootKind::Export;
        entry.is_root = true;
        entry.root_kind = desc.root_kind;
        entry.root_owner = desc.owner;
        entry.export_name = nullptr;
        if (desc.export_name != nullptr) {
            owned_names_.emplace_back(desc.export_name);
            entry.export_name = owned_names_.back().c_str();
        }
        entry.export_ordinal = desc.ordinal;
        entry.has_export_ordinal = desc.has_ordinal;
        entry.callable = false;
        entry.ranges.clear();
        entry.abi = GuestAbi{};
        entry.abi_id = kUnknownAbi;
        entry.this_unused = false;
        const std::size_t index = entries_.size();
        entries_.push_back(std::move(entry));
        by_fn32_.emplace(entries_[index].guest_fn32, index);
        by_ea_.emplace(entries_[index].ea, index);
        product_roots_.push_back(fn_id);
        product_root_entries_.emplace(fn_id, index);
        result.fn_ids.push_back(fn_id);
        next_fn_id_ = fn_id + 1;
    }
    result.issues.clear();
    return result;
}

bool FunctionTable::attach_root_extents(FnId fn, std::span<const CodeRange> ranges,
                                        RootIssue* issue) {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    const auto root_it = product_root_entries_.find(fn);
    if (root_it == product_root_entries_.end()) {
        set_issue(issue, RootIssueCode::RootInvalid, 0, 0, fn,
                  "FnId is not a registered product root");
        return false;
    }
    FunctionEntry& entry = entries_[root_it->second];
    if (!entry.ranges.empty()) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module, fn,
                  "root extents already attached");
        return false;
    }
    if (ranges.empty()) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module, fn,
                  "no CodeRange supplied for root extents");
        return false;
    }
    const auto image_it = module_images_.find(entry.module);
    if (image_it == module_images_.end()) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module, fn,
                  "root module has no module image window");
        return false;
    }
    const ModuleImageRange& image = image_it->second;
    const u64 window_end =
        static_cast<u64>(image.base) + static_cast<u64>(image.size);
    bool has_entry_range = false;
    for (const CodeRange& range : ranges) {
        if (!(range.begin < range.end)) {
            set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module,
                      fn, "extent range is empty or inverted: [" +
                              hex32(range.begin) + ", " + hex32(range.end) + ")");
            return false;
        }
        if (range.module != entry.module) {
            set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module,
                      fn, "extent range module " + std::to_string(range.module) +
                              " differs from root module " +
                              std::to_string(entry.module));
            return false;
        }
        if (range.role != RangeRole::NormalBody) {
            set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module,
                      fn, "extent range is not a NormalBody range");
            return false;
        }
        if (static_cast<u64>(range.begin) < static_cast<u64>(image.base) ||
            static_cast<u64>(range.end) > window_end) {
            set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module,
                      fn, "extent range [" + hex32(range.begin) + ", " +
                              hex32(range.end) +
                              ") is outside the module image window [" +
                              hex32(image.base) + ", " +
                              hex32(static_cast<u32>(window_end)) + ")");
            return false;
        }
        if (range.begin < entry.ea) {
            set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module,
                      fn, "extent range [" + hex32(range.begin) + ", " +
                              hex32(range.end) +
                              ") begins before the root entry EA " +
                              hex32(entry.ea));
            return false;
        }
        if (range.begin == entry.ea) {
            has_entry_range = true;
        }
    }
    if (!has_entry_range) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module, fn,
                  "no NormalBody extent range starts at the root entry EA " +
                      hex32(entry.ea));
        return false;
    }
    // Self overlap within the attached set.
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        for (std::size_t j = i + 1; j < ranges.size(); ++j) {
            if (ranges[i].begin < ranges[j].end &&
                ranges[j].begin < ranges[i].end) {
                set_issue(issue, RootIssueCode::CodeOverlap, entry.ea,
                          entry.module, fn,
                          "extent ranges overlap within the root: [" +
                              hex32(ranges[i].begin) + ", " +
                              hex32(ranges[i].end) + ") and [" +
                              hex32(ranges[j].begin) + ", " +
                              hex32(ranges[j].end) + ")");
                return false;
            }
        }
    }
    // Cross-entry overlap with any other entry (legacy insert entries too).
    for (const FunctionEntry& other : entries_) {
        for (const CodeRange& existing : other.ranges) {
            for (const CodeRange& range : ranges) {
                if (range.begin < existing.end && existing.begin < range.end) {
                    set_issue(issue, RootIssueCode::CodeOverlap, entry.ea,
                              entry.module, fn,
                              "extent range [" + hex32(range.begin) + ", " +
                                  hex32(range.end) + ") overlaps " +
                                  describe_entry(other) + " range [" +
                                  hex32(existing.begin) + ", " +
                                  hex32(existing.end) + ")");
                    return false;
                }
            }
        }
    }
    entry.ranges.assign(ranges.begin(), ranges.end());
    return true;
}

bool FunctionTable::attach_root_abi(FnId fn, const GuestAbi& abi,
                                    RootIssue* issue) {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    const auto root_it = product_root_entries_.find(fn);
    if (root_it == product_root_entries_.end()) {
        set_issue(issue, RootIssueCode::RootInvalid, 0, 0, fn,
                  "FnId is not a registered product root");
        return false;
    }
    FunctionEntry& entry = entries_[root_it->second];
    if (entry.abi_id != kUnknownAbi) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module, fn,
                  "root ABI already attached");
        return false;
    }
    std::string error;
    if (!validate_abi_shape(abi, &error)) {
        set_issue(issue, RootIssueCode::AbiInvalid, entry.ea, entry.module, fn,
                  std::move(error));
        return false;
    }
    const std::size_t abi_index = find_abi_shape_index(abi);
    const bool new_abi = abi_index == canonical_abis_.size();
    if (new_abi &&
        canonical_abis_.size() >= static_cast<std::size_t>(0xFFFFFFFFu)) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module, fn,
                  "AbiId space exhausted");
        return false;
    }
    const AbiId abi_id = static_cast<AbiId>(abi_index + 1);
    if (new_abi) {
        GuestAbi canonical = abi;
        canonical.id = abi_id;
        canonical_abis_.push_back(std::move(canonical));
    }
    // Per-entry metadata is copied from the caller-supplied ABI, never read
    // from canonical_abis_ (this_unused/this_loc/cleanup/writes/name_hint).
    entry.abi = abi;
    entry.abi.id = abi_id;
    entry.abi_id = abi_id;
    entry.this_unused = abi.this_unused;
    entry.callable = true;
    return true;
}

LookupResult FunctionTable::lookup_fn32(guest_fn32 value) const {
    LookupResult result;
    // Diagnostics: nearest entry EA strictly above / strictly below value.
    const auto upper = by_ea_.upper_bound(value);
    if (upper != by_ea_.end()) {
        result.nearest_above = upper->first;
    }
    const auto lower = by_ea_.lower_bound(value);
    if (lower != by_ea_.begin()) {
        result.nearest_below = std::prev(lower)->first;
    }
    if (value == 0) {
        result.status = LookupStatus::Miss;
        return result;
    }
    const auto exact = by_fn32_.find(value);
    if (exact != by_fn32_.end()) {
        const FunctionEntry& entry = entries_[exact->second];
        result.entry = &entry;
        if (entry.abi_id == kUnknownAbi) {
            result.status = LookupStatus::UnknownAbi;
        } else if (entry.ranges.empty()) {
            result.status = LookupStatus::NotGenerated;
        } else {
            result.status = LookupStatus::Found;
        }
        return result;
    }
    for (const FunctionEntry& owner : entries_) {
        for (const CodeRange& range : owner.ranges) {
            if (range.role != RangeRole::NormalBody) {
                continue;
            }
            if (value >= range.begin && value < range.end) {
                result.status = LookupStatus::MidEntry;
                result.entry = nullptr;
                result.owner_ea = owner.ea;
                result.offset = value - owner.ea;
                return result;
            }
        }
    }
    result.status = LookupStatus::Miss;
    result.entry = nullptr;
    return result;
}

std::vector<RootIssue> FunctionTable::incomplete_roots() const {
    std::vector<RootIssue> issues;
    for (FnId fn : product_roots_) {
        const auto it = product_root_entries_.find(fn);
        if (it == product_root_entries_.end()) {
            continue;
        }
        const FunctionEntry& entry = entries_[it->second];
        if (entry.abi_id == kUnknownAbi) {
            issues.push_back(RootIssue{
                RootIssueCode::UnknownAbi, entry.ea, entry.module, fn,
                "product root has no resolved ABI"});
        }
        if (entry.ranges.empty()) {
            issues.push_back(RootIssue{
                RootIssueCode::ExtentMissing, entry.ea, entry.module, fn,
                "product root has no attached NormalBody extents"});
        }
    }
    return issues;
}

}  // namespace age::engine::abi
