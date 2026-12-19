#pragma once

// Module 02 slice 02-0c: EntryOwnershipManifest -> FunctionTable consumer.
//
// This slice is the build-time binding step between the read-only ownership
// manifest (abi/entry_ownership.h) and the deferred FunctionTable entries
// (abi/function_table.h). It ONLY consumes `manifest.entries`:
//
//   - `manifest.edges` are never consumed (no table field/edge storage here;
//     03/06 consume edges in later slices).
//   - `manifest.unproven` records are never consumed and never act as entries.
//     An unproven record does NOT veto an EA that is already an entry: S3/S6
//     can retain an unproven record for an EA that is also an S2-upgraded
//     entry, and ownership is decided strictly by `entries` + `is_root`.
//   - No ABI is inferred or attached. This slice never calls
//     attach_function_abi / attach_root_abi; every consumed entry keeps
//     `abi_id == kUnknownAbi`, `callable == false` after a successful apply.
//   - No extent is recovered; `entry.ranges` is passed through verbatim as
//     the caller/test-provided extent input. The FunctionTable still applies
//     its own structural/window/overlap validation.
//   - No 01 product wiring, no PE/.lst/.c reads, no per-EA/per-name branch.
//
// Preconditions (must be guaranteed by the product assembly caller):
//   - The table already has the module image window(s) and the product roots
//     registered via register_module_functions(declared_roots). This consumer
//     never registers roots again.
//   - `manifest` comes from a successful build_entry_ownership(..., same
//     product_roots, ...). EntryOwnershipManifest has no `ok` flag, so the
//     caller must not pass a failed build's empty/default manifest.
//
// Root mapping / root_not_declared:
//   - Product-root FnIds are resolved only through
//     FunctionTable::find_product_root_by_ea(entry.ea); a matching
//     is_root=true legacy insert entry is NOT a product root and is rejected.
//   - `root_not_declared` is detected ONLY here, using declared_roots:
//       1. a declared root has no product-root entry in the table (whether the
//          table has no entry or has a non-root/legacy entry at that EA);
//       2. a manifest non-root entry's (module, ea) belongs to a declared root
//          (a root registered as non-root, or a root entry marked is_root=false);
//       3. (defensive) a manifest root entry is not in declared_roots; that is
//          reported as RootInvalid per the manifest-consistency rule below.
//     FunctionTable::register_module_function itself only reports
//     RootDuplicate / RootInvalid and never produces RootNotDeclared.
//
// Preflight -> commit (failure atomicity):
//   1. Preflight is read-only and never changes the table or consumes an id.
//      It validates declared_roots (unique (module,ea) keys, ea != 0); manifest
//      entry key uniqueness; declared-root <-> manifest-root coverage; root
//      field consistency with declared_roots and the table; and each entry's
//      extents via validate_function_extents (roots) or validate_module_function
//      + validate_entry_extents (non-roots). Any issue returns immediately with
//      {ok=false, fn_ids={}, issues}; the table is unchanged (no root extent
//      attached, no non-root registered, no FnId consumed).
//   2. Commit runs only after the whole preflight passed, in this order:
//      first all manifest root entries in manifest order get their extents
//      attached; then all manifest non-root entries in manifest order are
//      registered and immediately get their extents attached. `fn_ids` is
//      parallel to `manifest.entries` (roots use the existing product-root
//      FnId, non-roots use the newly allocated FnId); `issues` is empty.
//   3. Commit is not rolled back if an unexpected failure still occurs (e.g.
//      FnId space exhaustion at commit time or a table-level global-EA /
//      cross-entry conflict the preflight could not see for a malformed
//      manifest). On such a failure this function returns {ok=false, issues}
//      with empty fn_ids. The caller MUST treat it as a build error and
//      DISCARD the table; it must not use the partially updated table.
//   4. Applying the same manifest twice fails in preflight (root extents
//      already attached -> RootInvalid, or non-root EA already present ->
//      RootDuplicate) and leaves the table unchanged; the operation is not
//      idempotent.
//
// Known boundary (not expanded by this slice): FunctionTable keys entries
// globally by EA/guest_fn32 and compares ranges across all entries, while
// ownership keys entries by (module, ea) and compares ranges only within one
// module. Multi-module/same-EA or cross-module range conflicts therefore fail
// closed at the table's existing global EA/range checks; this slice does not
// add per-module EA namespaces or ownership semantics to FunctionTable. Module
// image windows are non-overlapping in the table, so such conflicts cannot
// produce a valid cross-module entry pair in practice.
//
// Non-root entries keep FunctionEntry's default root_kind/root_owner (the
// FunctionEntry layout is unchanged in this slice); consumers MUST check
// `is_root` before reading any root field.

#include <span>
#include <vector>

#include "abi/abi_model.h"
#include "abi/entry_ownership.h"
#include "abi/function_table.h"
#include "age/contracts/module.h"

namespace age::engine::abi {

struct EntryOwnershipTableResult {
    bool ok = false;
    // Parallel to manifest.entries on success; empty on failure.
    std::vector<FnId> fn_ids;
    // Empty iff ok == true.
    std::vector<RootIssue> issues;
};

// Bind the manifest entries to the FunctionTable. See the file header for the
// full preflight/commit contract, root_not_declared placement, and atomicity
// boundary. `declared_roots` must be the same root span used to register the
// table's product roots and to build the manifest.
EntryOwnershipTableResult apply_entry_ownership_manifest(
    FunctionTable& table,
    std::span<const ModuleFnDesc> declared_roots,
    const EntryOwnershipManifest& manifest);

}  // namespace age::engine::abi
