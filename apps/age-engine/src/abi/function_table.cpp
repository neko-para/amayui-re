#include "abi/function_table.h"
#include "analysis/emit_util.h"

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
        return fail(error, "function entry at EA " + codegen::detail::format_ea_upper(desc.ea) +
                               " has no CodeRange");
    }
    bool has_entry_range = false;
    for (const CodeRange& range : ranges) {
        if (!(range.begin < range.end)) {
            return fail(error, "CodeRange for function EA " + codegen::detail::format_ea_upper(desc.ea) +
                                   " is empty or inverted: [" + codegen::detail::format_ea_upper(range.begin) +
                                   ", " + codegen::detail::format_ea_upper(range.end) + ")");
        }
        if (range.module != desc.module_id) {
            return fail(error, "CodeRange for function EA " + codegen::detail::format_ea_upper(desc.ea) +
                                   " belongs to module " +
                                   std::to_string(range.module) +
                                   " but the root descriptor belongs to module " +
                                   std::to_string(desc.module_id));
        }
        if (range.role != RangeRole::NormalBody) {
            return fail(error, "CodeRange for function EA " + codegen::detail::format_ea_upper(desc.ea) +
                                   " is not a NormalBody range");
        }
        if (range.begin == desc.ea) {
            has_entry_range = true;
        }
    }
    if (!has_entry_range) {
        return fail(error, "no NormalBody CodeRange starts at the function "
                           "entry EA " +
                               codegen::detail::format_ea_upper(desc.ea));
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
        return fail(error, what + codegen::detail::format_ea_upper(desc.ea) + " for function entry");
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
           " kind=" + root_kind_text(entry.root_kind) +
           " is_root=" + (entry.is_root ? "true" : "false");
}

// Placement validation shared by the root batch, non-root registration and
// validate_module_function so the ea/module-window/rva rules cannot drift.
// `role_label` is "root" or "non-root" and only affects diagnostic text.
// Returns true when valid; on failure fills *out_code / *out_detail.
bool check_function_placement(
    guest_ea ea, ModuleId module_id, u32 rva,
    const std::map<ModuleId, ModuleImageRange>& module_images,
    const char* role_label, RootIssueCode* out_code, std::string* out_detail) {
    const auto fail = [&](RootIssueCode code, std::string detail) {
        *out_code = code;
        *out_detail = std::move(detail);
        return false;
    };
    if (ea == 0) {
        return fail(RootIssueCode::RootInvalid,
                    std::string(role_label) +
                        " EA 0 is the reserved null guest_fn32");
    }
    const auto image_it = module_images.find(module_id);
    if (image_it == module_images.end()) {
        return fail(RootIssueCode::RootInvalid,
                    std::string(role_label) + " EA " + codegen::detail::format_ea_upper(ea) +
                        " has no module image window for module " +
                        std::to_string(module_id));
    }
    const ModuleImageRange& image = image_it->second;
    const u64 window_end =
        static_cast<u64>(image.base) + static_cast<u64>(image.size);
    if (static_cast<u64>(ea) < static_cast<u64>(image.base) ||
        static_cast<u64>(ea) >= window_end) {
        return fail(RootIssueCode::RootInvalid,
                    std::string(role_label) + " EA " + codegen::detail::format_ea_upper(ea) +
                        " is outside module " + std::to_string(module_id) +
                        " image window [" + codegen::detail::format_ea_upper(image.base) + ", " +
                        codegen::detail::format_ea_upper(static_cast<u32>(window_end)) + ")");
    }
    if (rva != 0 &&
        static_cast<u64>(ea) !=
            static_cast<u64>(image.base) + static_cast<u64>(rva)) {
        return fail(RootIssueCode::RootInvalid,
                    std::string(role_label) + " EA " + codegen::detail::format_ea_upper(ea) +
                        " does not equal fixed base " + codegen::detail::format_ea_upper(image.base) +
                        " + rva " + codegen::detail::format_ea_upper(rva));
    }
    *out_code = RootIssueCode::None;
    out_detail->clear();
    return true;
}

// Duplicate-EA diagnostic shared by root batches and non-root registration.
// Checks the same global EA / guest_fn32 keys in the same order. Returns true
// when the EA is already present and fills `issue` with RootDuplicate.
bool build_duplicate_issue(const std::map<guest_ea, std::size_t>& by_ea,
                           const std::map<guest_fn32, std::size_t>& by_fn32,
                           const std::vector<FunctionEntry>& entries,
                           guest_ea ea, ModuleId module_id,
                           const std::string& new_desc,
                           const char* role_label, RootIssue* issue) {
    const auto existing_ea = by_ea.find(ea);
    if (existing_ea != by_ea.end()) {
        const FunctionEntry& existing = entries[existing_ea->second];
        if (issue != nullptr) {
            *issue = RootIssue{
                RootIssueCode::RootDuplicate, ea, module_id, existing.id,
                "duplicate " + std::string(role_label) + " EA " + codegen::detail::format_ea_upper(ea) +
                    ": existing(" + describe_entry(existing) + ") new(" +
                    new_desc + ")"};
        }
        return true;
    }
    const auto existing_fn32 = by_fn32.find(ea);
    if (existing_fn32 != by_fn32.end()) {
        const FunctionEntry& existing = entries[existing_fn32->second];
        if (issue != nullptr) {
            *issue = RootIssue{
                RootIssueCode::RootDuplicate, ea, module_id, existing.id,
                "duplicate " + std::string(role_label) + " EA " + codegen::detail::format_ea_upper(ea) +
                    " (guest_fn32 duplicate): existing(" +
                    describe_entry(existing) + ") new(" + new_desc + ")"};
        }
        return true;
    }
    return false;
}

std::string describe_non_root(const NonRootFunctionDesc& desc) {
    return "module=" + std::to_string(desc.module_id) + " ea=" +
           codegen::detail::format_ea_upper(desc.ea) + " rva=" + codegen::detail::format_ea_upper(desc.rva);
}

// Shared extent-range validation for deferred entries (root / non-root) and
// for preflight validation of a not-yet-registered entry identity. `label` is
// "root" or "function" and only affects diagnostic text. Never mutates.
bool check_entry_extent_ranges(
    ModuleId module_id, guest_ea entry_ea, std::span<const CodeRange> ranges,
    const std::map<ModuleId, ModuleImageRange>& module_images,
    const std::vector<FunctionEntry>& entries, const char* label, FnId fn,
    RootIssue* issue) {
    if (ranges.empty()) {
        set_issue(issue, RootIssueCode::RootInvalid, entry_ea, module_id, fn,
                  std::string("no CodeRange supplied for ") + label +
                      " extents");
        return false;
    }
    const auto image_it = module_images.find(module_id);
    if (image_it == module_images.end()) {
        set_issue(issue, RootIssueCode::RootInvalid, entry_ea, module_id, fn,
                  std::string(label) + " module has no module image window");
        return false;
    }
    const ModuleImageRange& image = image_it->second;
    const u64 window_end =
        static_cast<u64>(image.base) + static_cast<u64>(image.size);
    bool has_entry_range = false;
    for (const CodeRange& range : ranges) {
        if (!(range.begin < range.end)) {
            set_issue(issue, RootIssueCode::RootInvalid, entry_ea, module_id,
                      fn, "extent range is empty or inverted: [" +
                              codegen::detail::format_ea_upper(range.begin) + ", " + codegen::detail::format_ea_upper(range.end) +
                              ")");
            return false;
        }
        if (range.module != module_id) {
            set_issue(issue, RootIssueCode::RootInvalid, entry_ea, module_id,
                      fn, "extent range module " +
                              std::to_string(range.module) +
                              " differs from " + label + " module " +
                              std::to_string(module_id));
            return false;
        }
        if (range.role != RangeRole::NormalBody) {
            set_issue(issue, RootIssueCode::RootInvalid, entry_ea, module_id,
                      fn, "extent range is not a NormalBody range");
            return false;
        }
        if (static_cast<u64>(range.begin) < static_cast<u64>(image.base) ||
            static_cast<u64>(range.end) > window_end) {
            set_issue(issue, RootIssueCode::RootInvalid, entry_ea, module_id,
                      fn, "extent range [" + codegen::detail::format_ea_upper(range.begin) + ", " +
                              codegen::detail::format_ea_upper(range.end) +
                              ") is outside the module image window [" +
                              codegen::detail::format_ea_upper(image.base) + ", " +
                              codegen::detail::format_ea_upper(static_cast<u32>(window_end)) + ")");
            return false;
        }
        if (range.begin < entry_ea) {
            set_issue(issue, RootIssueCode::RootInvalid, entry_ea, module_id,
                      fn, "extent range [" + codegen::detail::format_ea_upper(range.begin) + ", " +
                              codegen::detail::format_ea_upper(range.end) + ") begins before the " +
                              label + " entry EA " + codegen::detail::format_ea_upper(entry_ea));
            return false;
        }
        if (range.begin == entry_ea) {
            has_entry_range = true;
        }
    }
    if (!has_entry_range) {
        set_issue(issue, RootIssueCode::RootInvalid, entry_ea, module_id, fn,
                  std::string("no NormalBody extent range starts at the ") +
                      label + " entry EA " + codegen::detail::format_ea_upper(entry_ea));
        return false;
    }
    // Self overlap within the attached set.
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        for (std::size_t j = i + 1; j < ranges.size(); ++j) {
            if (ranges[i].begin < ranges[j].end &&
                ranges[j].begin < ranges[i].end) {
                set_issue(issue, RootIssueCode::CodeOverlap, entry_ea,
                          module_id, fn,
                          std::string("extent ranges overlap within the ") +
                              label + ": [" + codegen::detail::format_ea_upper(ranges[i].begin) + ", " +
                              codegen::detail::format_ea_upper(ranges[i].end) + ") and [" +
                              codegen::detail::format_ea_upper(ranges[j].begin) + ", " +
                              codegen::detail::format_ea_upper(ranges[j].end) + ")");
                return false;
            }
        }
    }
    // Cross-entry overlap with any other entry (legacy insert entries too).
    for (const FunctionEntry& other : entries) {
        for (const CodeRange& existing : other.ranges) {
            for (const CodeRange& range : ranges) {
                if (range.begin < existing.end && existing.begin < range.end) {
                    set_issue(issue, RootIssueCode::CodeOverlap, entry_ea,
                              module_id, fn,
                              "extent range [" + codegen::detail::format_ea_upper(range.begin) + ", " +
                                  codegen::detail::format_ea_upper(range.end) + ") overlaps " +
                                  describe_entry(other) + " range [" +
                                  codegen::detail::format_ea_upper(existing.begin) + ", " +
                                  codegen::detail::format_ea_upper(existing.end) + ")");
                    return false;
                }
            }
        }
    }
    return true;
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
                  "module image window [" + codegen::detail::format_ea_upper(image.base) + ", " +
                      codegen::detail::format_ea_upper(static_cast<u32>(end)) +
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
                      "module image window [" + codegen::detail::format_ea_upper(image.base) + ", " +
                          codegen::detail::format_ea_upper(static_cast<u32>(end)) +
                          ") overlaps module " + std::to_string(module) +
                          " window [" + codegen::detail::format_ea_upper(existing.base) + ", " +
                          codegen::detail::format_ea_upper(static_cast<u32>(existing_end)) + ")");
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

        RootIssueCode placement_code = RootIssueCode::None;
        std::string placement_detail;
        if (!check_function_placement(desc.ea, desc.module_id, desc.rva,
                                      module_images_, "root", &placement_code,
                                      &placement_detail)) {
            fail_desc(placement_code, std::move(placement_detail));
            continue;
        }
        RootIssue duplicate_issue;
        if (build_duplicate_issue(by_ea_, by_fn32_, entries_, desc.ea,
                                  desc.module_id, describe_desc(desc), "root",
                                  &duplicate_issue)) {
            issues.push_back(std::move(duplicate_issue));
            continue;
        }
        const auto seen = batch_seen.find(desc.ea);
        if (seen != batch_seen.end()) {
            const ModuleFnDesc& first = descs[seen->second];
            fail_desc(RootIssueCode::RootDuplicate,
                      "duplicate root EA " + codegen::detail::format_ea_upper(desc.ea) +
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

std::size_t FunctionTable::find_deferred_entry_index(FnId fn) const noexcept {
    const auto root_it = product_root_entries_.find(fn);
    if (root_it != product_root_entries_.end()) {
        return root_it->second;
    }
    const auto non_root_it = non_root_entries_.find(fn);
    if (non_root_it != non_root_entries_.end()) {
        return non_root_it->second;
    }
    return entries_.size();
}

bool FunctionTable::validate_module_function_impl(const NonRootFunctionDesc& desc,
                                                  RootIssue* issue) const {
    RootIssueCode placement_code = RootIssueCode::None;
    std::string placement_detail;
    if (!check_function_placement(desc.ea, desc.module_id, desc.rva,
                                  module_images_, "non-root", &placement_code,
                                  &placement_detail)) {
        set_issue(issue, placement_code, desc.ea, desc.module_id, kInvalidFnId,
                  std::move(placement_detail));
        return false;
    }
    RootIssue duplicate_issue;
    if (build_duplicate_issue(by_ea_, by_fn32_, entries_, desc.ea,
                              desc.module_id, describe_non_root(desc),
                              "non-root", &duplicate_issue)) {
        if (issue != nullptr) {
            *issue = std::move(duplicate_issue);
        }
        return false;
    }
    if (next_fn_id_ == kInvalidFnId) {
        set_issue(issue, RootIssueCode::RootInvalid, desc.ea, desc.module_id,
                  kInvalidFnId, "FnId space exhausted");
        return false;
    }
    return true;
}

bool FunctionTable::attach_extents_impl(FunctionEntry& entry,
                                        std::span<const CodeRange> ranges,
                                        const char* entry_label,
                                        RootIssue* issue) {
    if (!entry.ranges.empty()) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module,
                  entry.id,
                  std::string(entry_label) + " extents already attached");
        return false;
    }
    if (!check_entry_extent_ranges(entry.module, entry.ea, ranges,
                                   module_images_, entries_, entry_label,
                                   entry.id, issue)) {
        return false;
    }
    entry.ranges.assign(ranges.begin(), ranges.end());
    return true;
}

bool FunctionTable::attach_abi_impl(FunctionEntry& entry, const GuestAbi& abi,
                                    const char* entry_label, RootIssue* issue) {
    if (entry.abi_id != kUnknownAbi) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module,
                  entry.id, std::string(entry_label) + " ABI already attached");
        return false;
    }
    std::string error;
    if (!validate_abi_shape(abi, &error)) {
        set_issue(issue, RootIssueCode::AbiInvalid, entry.ea, entry.module,
                  entry.id, std::move(error));
        return false;
    }
    const std::size_t abi_index = find_abi_shape_index(abi);
    const bool new_abi = abi_index == canonical_abis_.size();
    if (new_abi &&
        canonical_abis_.size() >= static_cast<std::size_t>(0xFFFFFFFFu)) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module,
                  entry.id, "AbiId space exhausted");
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

bool FunctionTable::register_module_function(const NonRootFunctionDesc& desc,
                                             FnId* fn_out, RootIssue* issue) {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    if (fn_out != nullptr) {
        *fn_out = kInvalidFnId;
    }
    if (!validate_module_function_impl(desc, issue)) {
        return false;
    }
    // All validation passed. Nothing below can fail; commit the entry + id.
    const FnId fn_id = next_fn_id_;
    FunctionEntry entry;
    entry.id = fn_id;
    entry.ea = desc.ea;
    entry.module = desc.module_id;
    entry.rva = desc.rva;
    entry.guest_fn32 = desc.ea;
    entry.kind = FnKind::GuestFunction;
    entry.exported = false;
    entry.is_root = false;
    // root_kind / root_owner keep their FunctionEntry defaults and are
    // meaningless for a non-root: every consumer must check is_root first.
    entry.export_name = nullptr;
    entry.export_ordinal = 0;
    entry.has_export_ordinal = false;
    entry.callable = false;
    entry.ranges.clear();
    entry.abi = GuestAbi{};
    entry.abi_id = kUnknownAbi;
    entry.this_unused = false;
    const std::size_t index = entries_.size();
    entries_.push_back(std::move(entry));
    by_fn32_.emplace(entries_[index].guest_fn32, index);
    by_ea_.emplace(entries_[index].ea, index);
    non_root_entries_.emplace(fn_id, index);
    next_fn_id_ = fn_id + 1;
    if (fn_out != nullptr) {
        *fn_out = fn_id;
    }
    return true;
}

bool FunctionTable::validate_module_function(const NonRootFunctionDesc& desc,
                                             RootIssue* issue) const {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    return validate_module_function_impl(desc, issue);
}

bool FunctionTable::validate_entry_extents(ModuleId module_id,
                                           guest_ea entry_ea,
                                           std::span<const CodeRange> ranges,
                                           RootIssue* issue) const {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    return check_entry_extent_ranges(module_id, entry_ea, ranges,
                                     module_images_, entries_, "function",
                                     kInvalidFnId, issue);
}

bool FunctionTable::validate_function_extents(FnId fn,
                                              std::span<const CodeRange> ranges,
                                              RootIssue* issue) const {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    const std::size_t index = find_deferred_entry_index(fn);
    if (index == entries_.size()) {
        set_issue(issue, RootIssueCode::RootInvalid, 0, 0, fn,
                  "FnId is not a registered deferred entry (product root or "
                  "non-root)");
        return false;
    }
    const FunctionEntry& entry = entries_[index];
    if (!entry.ranges.empty()) {
        set_issue(issue, RootIssueCode::RootInvalid, entry.ea, entry.module, fn,
                  "function extents already attached");
        return false;
    }
    return check_entry_extent_ranges(entry.module, entry.ea, ranges,
                                     module_images_, entries_, "function", fn,
                                     issue);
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
    return attach_extents_impl(entries_[root_it->second], ranges, "root", issue);
}

bool FunctionTable::attach_function_extents(FnId fn,
                                            std::span<const CodeRange> ranges,
                                            RootIssue* issue) {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    const std::size_t index = find_deferred_entry_index(fn);
    if (index == entries_.size()) {
        set_issue(issue, RootIssueCode::RootInvalid, 0, 0, fn,
                  "FnId is not a registered deferred entry (product root or "
                  "non-root)");
        return false;
    }
    return attach_extents_impl(entries_[index], ranges, "function", issue);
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
    return attach_abi_impl(entries_[root_it->second], abi, "root", issue);
}

bool FunctionTable::attach_function_abi(FnId fn, const GuestAbi& abi,
                                        RootIssue* issue) {
    if (issue != nullptr) {
        *issue = RootIssue{};
    }
    const std::size_t index = find_deferred_entry_index(fn);
    if (index == entries_.size()) {
        set_issue(issue, RootIssueCode::RootInvalid, 0, 0, fn,
                  "FnId is not a registered deferred entry (product root or "
                  "non-root)");
        return false;
    }
    return attach_abi_impl(entries_[index], abi, "function", issue);
}

const FunctionEntry* FunctionTable::find_product_root_by_ea(
    guest_ea ea) const noexcept {
    const auto it = by_ea_.find(ea);
    if (it == by_ea_.end()) {
        return nullptr;
    }
    const FunctionEntry& entry = entries_[it->second];
    if (!entry.is_root ||
        product_root_entries_.find(entry.id) == product_root_entries_.end()) {
        return nullptr;
    }
    return &entry;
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

std::vector<RootIssue> FunctionTable::incomplete_entries() const {
    std::vector<RootIssue> issues;
    for (const FunctionEntry& entry : entries_) {
        const bool deferred =
            product_root_entries_.find(entry.id) != product_root_entries_.end() ||
            non_root_entries_.find(entry.id) != non_root_entries_.end();
        if (!deferred) {
            continue;
        }
        if (entry.abi_id == kUnknownAbi) {
            issues.push_back(RootIssue{
                RootIssueCode::UnknownAbi, entry.ea, entry.module, entry.id,
                "deferred entry has no resolved ABI"});
        }
        if (entry.ranges.empty()) {
            issues.push_back(RootIssue{
                RootIssueCode::ExtentMissing, entry.ea, entry.module, entry.id,
                "deferred entry has no attached NormalBody extents"});
        }
    }
    return issues;
}

}  // namespace age::engine::abi
