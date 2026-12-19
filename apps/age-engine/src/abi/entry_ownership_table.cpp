#include "abi/entry_ownership_table.h"

#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace age::engine::abi {
namespace {

using EntryKey = std::pair<ModuleId, guest_ea>;

bool manifest_root_matches_declared(const OwnershipEntry& entry,
                                    const ModuleFnDesc& declared) {
    if (!entry.is_root || entry.module != declared.module_id ||
        entry.ea != declared.ea || entry.rva != declared.rva ||
        entry.root_kind != declared.root_kind ||
        entry.root_owner != declared.owner ||
        entry.export_ordinal != declared.ordinal ||
        entry.has_export_ordinal != declared.has_ordinal) {
        return false;
    }
    if (declared.export_name == nullptr) {
        return !entry.has_export_name && entry.export_name.empty();
    }
    return entry.has_export_name && entry.export_name == declared.export_name;
}

bool product_root_matches_declared(const FunctionEntry& product,
                                   const ModuleFnDesc& declared) {
    if (product.module != declared.module_id || product.ea != declared.ea ||
        product.rva != declared.rva ||
        product.root_kind != declared.root_kind ||
        product.root_owner != declared.owner ||
        product.export_ordinal != declared.ordinal ||
        product.has_export_ordinal != declared.has_ordinal) {
        return false;
    }
    if (declared.export_name == nullptr) {
        return product.export_name == nullptr;
    }
    return product.export_name != nullptr &&
           std::strcmp(product.export_name, declared.export_name) == 0;
}

}  // namespace

EntryOwnershipTableResult apply_entry_ownership_manifest(
    FunctionTable& table, std::span<const ModuleFnDesc> declared_roots,
    const EntryOwnershipManifest& manifest) {
    EntryOwnershipTableResult result;

    const auto fail = [&](RootIssueCode code, guest_ea ea, ModuleId module,
                          FnId fn, std::string detail) {
        result.ok = false;
        result.fn_ids.clear();
        result.issues.push_back(
            RootIssue{code, ea, module, fn, std::move(detail)});
        return result;
    };

    // ---- Preflight: declared roots ----
    // Validate declared_roots keys: unique (module, ea) and ea != 0.
    std::map<EntryKey, std::size_t> declared_by_key;
    for (std::size_t i = 0; i < declared_roots.size(); ++i) {
        const ModuleFnDesc& declared = declared_roots[i];
        if (declared.ea == 0) {
            return fail(RootIssueCode::RootInvalid, declared.ea,
                        declared.module_id, kInvalidFnId,
                        "declared root EA 0 is the reserved null guest_fn32");
        }
        const EntryKey key{declared.module_id, declared.ea};
        if (!declared_by_key.emplace(key, i).second) {
            return fail(RootIssueCode::RootDuplicate, declared.ea,
                        declared.module_id, kInvalidFnId,
                        "duplicate declared root (module, ea)");
        }
    }

    // ---- Preflight: manifest entry keys ----
    // (module, ea) must be unique, and the table keys entries by EA globally,
    // so mirror that global-EA rule here to fail closed before commit. This is
    // the table's existing boundary, not a new cross-module product guarantee.
    std::map<EntryKey, std::size_t> manifest_by_key;
    std::map<guest_ea, std::size_t> manifest_by_ea;
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        const OwnershipEntry& entry = manifest.entries[i];
        const EntryKey key{entry.module, entry.ea};
        if (!manifest_by_key.emplace(key, i).second) {
            return fail(RootIssueCode::RootDuplicate, entry.ea, entry.module,
                        kInvalidFnId,
                        "duplicate manifest entry (module, ea)");
        }
        if (!manifest_by_ea.emplace(entry.ea, i).second) {
            return fail(RootIssueCode::RootDuplicate, entry.ea, entry.module,
                        kInvalidFnId,
                        "duplicate manifest EA (the table keys EA globally)");
        }
    }

    // ---- Preflight: declared roots vs manifest roots ----
    // A manifest non-root entry whose key belongs to a declared root is a
    // root_not_declared error (the root was registered/marked as non-root);
    // check this before the "declared root must have a root entry" rule so the
    // specific root_not_declared code wins.
    for (const OwnershipEntry& entry : manifest.entries) {
        if (entry.is_root) {
            continue;
        }
        const EntryKey key{entry.module, entry.ea};
        if (declared_by_key.find(key) != declared_by_key.end()) {
            return fail(
                RootIssueCode::RootNotDeclared, entry.ea, entry.module,
                kInvalidFnId,
                "manifest non-root entry is a declared root (root was not "
                "registered via register_module_functions)");
        }
    }
    for (const auto& [key, declared_index] : declared_by_key) {
        const auto manifest_it = manifest_by_key.find(key);
        if (manifest_it == manifest_by_key.end()) {
            const ModuleFnDesc& declared = declared_roots[declared_index];
            return fail(RootIssueCode::RootInvalid, declared.ea,
                        declared.module_id, kInvalidFnId,
                        "declared root is missing from manifest.entries");
        }
        const OwnershipEntry& entry = manifest.entries[manifest_it->second];
        if (!entry.is_root) {
            return fail(
                RootIssueCode::RootNotDeclared, entry.ea, entry.module,
                kInvalidFnId,
                "manifest entry for a declared root is not is_root=true");
        }
    }
    for (const OwnershipEntry& entry : manifest.entries) {
        if (!entry.is_root) {
            continue;
        }
        const EntryKey key{entry.module, entry.ea};
        if (declared_by_key.find(key) == declared_by_key.end()) {
            return fail(RootIssueCode::RootInvalid, entry.ea, entry.module,
                        kInvalidFnId,
                        "manifest root entry is not in declared_roots");
        }
    }

    // ---- Preflight: per-entry validation and root FnId resolution ----
    std::vector<FnId> resolved_root_ids(manifest.entries.size(),
                                        kInvalidFnId);
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        const OwnershipEntry& entry = manifest.entries[i];
        if (entry.is_root) {
            const auto declared_it =
                declared_by_key.find(EntryKey{entry.module, entry.ea});
            const ModuleFnDesc& declared =
                declared_roots[declared_it->second];
            if (!manifest_root_matches_declared(entry, declared)) {
                return fail(RootIssueCode::RootInvalid, entry.ea, entry.module,
                            kInvalidFnId,
                            "manifest root fields do not match declared root");
            }
            const FunctionEntry* product_root =
                table.find_product_root_by_ea(entry.ea);
            if (product_root == nullptr) {
                return fail(
                    RootIssueCode::RootNotDeclared, entry.ea, entry.module,
                    kInvalidFnId,
                    "declared root has no product-root entry in the table "
                    "(registered via register_module_functions)");
            }
            if (product_root->module != entry.module ||
                !product_root_matches_declared(*product_root, declared)) {
                return fail(RootIssueCode::RootInvalid, entry.ea, entry.module,
                            product_root->id,
                            "table product-root entry does not match declared "
                            "root");
            }
            RootIssue extent_issue;
            if (!table.validate_function_extents(product_root->id,
                                                 entry.ranges,
                                                 &extent_issue)) {
                result.ok = false;
                result.fn_ids.clear();
                result.issues.push_back(std::move(extent_issue));
                return result;
            }
            resolved_root_ids[i] = product_root->id;
        } else {
            const EntryKey key{entry.module, entry.ea};
            if (declared_by_key.find(key) != declared_by_key.end()) {
                return fail(
                    RootIssueCode::RootNotDeclared, entry.ea, entry.module,
                    kInvalidFnId,
                    "manifest non-root entry is a declared root");
            }
            const NonRootFunctionDesc desc{entry.module, entry.ea, entry.rva};
            RootIssue issue;
            if (!table.validate_module_function(desc, &issue)) {
                result.ok = false;
                result.fn_ids.clear();
                result.issues.push_back(std::move(issue));
                return result;
            }
            if (!table.validate_entry_extents(entry.module, entry.ea,
                                              entry.ranges, &issue)) {
                result.ok = false;
                result.fn_ids.clear();
                result.issues.push_back(std::move(issue));
                return result;
            }
        }
    }

    // ---- Commit: only after the whole preflight passed ----
    // Root extents first (manifest order), then non-root registration + extent
    // attach (manifest order). No ABI attach. If commit still fails, do not
    // roll back: the caller must discard the table (see the header contract).
    result.fn_ids.assign(manifest.entries.size(), kInvalidFnId);
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        const OwnershipEntry& entry = manifest.entries[i];
        if (!entry.is_root) {
            continue;
        }
        const FnId fn = resolved_root_ids[i];
        RootIssue issue;
        if (fn == kInvalidFnId ||
            !table.attach_function_extents(fn, entry.ranges, &issue)) {
            if (fn == kInvalidFnId) {
                issue = RootIssue{RootIssueCode::RootInvalid, entry.ea,
                                  entry.module, kInvalidFnId,
                                  "product root FnId was not resolved"};
            }
            result.ok = false;
            result.fn_ids.clear();
            result.issues.push_back(std::move(issue));
            return result;
        }
    }
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        const OwnershipEntry& entry = manifest.entries[i];
        if (entry.is_root) {
            continue;
        }
        const NonRootFunctionDesc desc{entry.module, entry.ea, entry.rva};
        FnId fn = kInvalidFnId;
        RootIssue issue;
        if (!table.register_module_function(desc, &fn, &issue)) {
            result.ok = false;
            result.fn_ids.clear();
            result.issues.push_back(std::move(issue));
            return result;
        }
        if (!table.attach_function_extents(fn, entry.ranges, &issue)) {
            result.ok = false;
            result.fn_ids.clear();
            result.issues.push_back(std::move(issue));
            return result;
        }
        result.fn_ids[i] = fn;
    }
    // Fill root FnIds into their manifest positions.
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        if (manifest.entries[i].is_root) {
            result.fn_ids[i] = resolved_root_ids[i];
        }
    }
    result.ok = true;
    result.issues.clear();
    return result;
}

}  // namespace age::engine::abi
