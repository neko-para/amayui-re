#pragma once

// Module 12 build-time glue (slice 02-product-binding): product binding of
// 01 roots, 03 recovered extents, 02 ownership, the one unified 03 analysis +
// AbiFacts projection and the 02 generic ABI inference into one fresh
// FunctionTable.
//
// Boundary of this slice (design-02-bind §3/§4/§5):
//   - Build-time data only. It never emits code, never executes a guest, and
//     never creates a host function/invoker. `age_engine_build` is a separate
//     build-time library; product targets must not link it, and the core /
//     gen libraries must not depend on it.
//   - One fresh single-module FunctionTable per call. On ANY table/ownership
//     binding failure the whole result is `ok == false` and `table == nullptr`
//     (the fresh table is discarded; no half-table, no rollback, no multi-module
//     merge). `ok == true` only means the table/ownership binding succeeded:
//     module image + product roots registered, the 02-0c manifest consumer
//     attached every manifest entry's extents. ABI is per-entry best effort:
//     a failed facts/ABI/attach step leaves that entry with
//     `abi_id == kUnknownAbi` / `callable == false` and records it in
//     `abi.unresolved`; it never rolls back other entries and never fabricates
//     an ABI.
//   - Extent policy (design §4): B = 01 roots + caller-confirmed
//     `extra_function_entries` + the direct-call closure over S2 direct-call
//     evidence, limited by `call_depth` (default 1). S2 direct-jmp targets are
//     NOT automatically confirmed; a tail-jmp-only target must be supplied by
//     the caller as an extra boundary. A call site counts only when it is an
//     instruction boundary inside a recovered normal range. An S2 candidate is
//     confirmed only with a successful complete extent. `other_function_entries`
//     is always `B \ {self}`. `non_normal_windows` is passed through verbatim
//     from the caller (default empty; never inferred from 03 gaps or 06).
//     `s3` is passed only to ownership as unproven evidence; `s6` is always
//     nullptr. Manifest `unproven`/`edges` are never consumed or written to the
//     table.
//   - ABI phase (design-03-unify-analysis §4): for each bound manifest entry,
//     copy the hull bytes `[entry.ea, last_range.end)` from `module.image`
//     using only executable + raw-backed section bytes (gap bytes stay zero
//     and are never sent to the decoder), call the one unified
//     `analyze_function` with `FunctionAnalysisOptions.normal_ranges =
//     entry.ranges` (no exclusion windows are added; same input set the old
//     EH adapter took), project with `abi_facts_from_analysis` (scope =
//     UnifiedFunction), then
//     `infer_generic_abi_from_facts(..., inputs.ecx_role_policy,
//     inputs.fixed_ecx_role, ...)` and `attach_function_abi`. The default
//     EcxRolePolicy::AutoFromFacts uses the shared facts selector
//     (entry_live_in {} -> NotAParameter, {ECX} -> ThisParameter, other
//     non-empty -> facts_ecx_role failure). RegisterParameter is only an
//     explicit per-binding fixed policy, never auto. Entries whose unified
//     analysis or inference rejects stay unresolved; that is expected and does
//     not fail the binding.
//   - No per-EA / per-name / per-export branch exists in this file. Function
//     names and EAs are data/diagnostics only. Product code contains no real
//     asset EA constants; tests supply any probe-confirmed extra boundary.
//
// Failure semantics:
//   - Input validation, S2 discovery, module image, root batch, ownership
//     build and manifest consumer failures set `ok == false`, `table == nullptr`
//     and leave `manifest` / `ownership_fn_ids` empty. Structured issues go to
//     `root_issues` (module/root/consumer) or `ownership_issues` (ownership);
//     `diagnostics` carries non-fatal/seed failure text.
//   - ABI failures do not change `ok`; they append to `abi.unresolved` and
//     `abi.diagnostics` (and `root_issues` for a structured attach issue).

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/entry_ownership.h"
#include "abi/function_table.h"
#include "age/contracts/types.h"
#include "analysis/function_discovery.h"
#include "codegen/function_extent.h"
#include "loader/product_load.h"

namespace age::engine::build {

// Inputs of the product binding. `s2` / `s3` are borrowed for the duration of
// the call; when `s2 == nullptr` the entry calls
// `analysis::discover_direct_call_jmp_targets` itself. `extra_function_entries`
// must only contain caller-confirmed true function entries (never an
// in-function jmp label); `non_normal_windows` is caller-supplied (default
// empty). `call_depth == 0` means "roots/extras only"; the default 1 covers the
// root/extra -> direct-callee hop.
struct ProductBindingInputs {
    const analysis::DirectCallRootDiscovery* s2 = nullptr;
    const analysis::AddressTakenDiscovery* s3 = nullptr;

    std::span<const guest_ea> extra_function_entries;
    std::span<const codegen::FunctionExtentWindow> non_normal_windows;

    u8 call_depth = 1;
    // F2a: per-binding ECX role policy. AutoFromFacts (default) selects from
    // each function's facts with the shared 02 selector; Fixed uses
    // fixed_ecx_role and is the explicit fastcall/test policy. There is no
    // per-function fixed role.
    abi::EcxRolePolicy ecx_role_policy = abi::EcxRolePolicy::AutoFromFacts;
    abi::EcxRole fixed_ecx_role = abi::EcxRole::NotAParameter;
};

// Per-entry best-effort ABI outcome. `attempted == attached + unresolved.size()`
// for manifest entries that reached the ABI loop. `diagnostics` holds one or
// more reasons per unresolved entry (diagnostic only).
struct ProductAbiResolution {
    std::size_t attempted = 0;
    std::size_t attached = 0;
    std::vector<FnId> unresolved;
    std::vector<std::string> diagnostics;
};

// Product binding result. `ok == true` iff the fresh table/ownership binding
// succeeded; then `table != nullptr` and `manifest` / `ownership_fn_ids` are
// valid and parallel (same length, same index order).
struct ProductFunctionBindingResult {
    bool ok = false;
    std::unique_ptr<abi::FunctionTable> table;
    abi::EntryOwnershipManifest manifest;
    std::vector<FnId> ownership_fn_ids;
    std::vector<abi::RootIssue> root_issues;
    std::vector<abi::OwnershipIssue> ownership_issues;
    std::vector<std::string> diagnostics;
    ProductAbiResolution abi;
};

// Build the fresh product FunctionTable for one loaded module. See the file
// header for the fixed step order, extent policy, ABI policy and failure
// semantics. Never emits code and never executes a guest.
ProductFunctionBindingResult build_product_function_table(
    const loader::LoadedModule& module, const ProductBindingInputs& inputs);

}  // namespace age::engine::build
