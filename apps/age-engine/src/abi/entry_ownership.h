#pragma once

// Module 02 slice 02-entry-ownership (first slice): entry-ownership manifest.
//
// This slice turns 01 product roots, 02 S2/S3/S6 discovery inputs, and
// caller-supplied 03 `FunctionExtent` inputs into a read-only ownership
// manifest: entries (roots + independently-extented S2 targets), ownership
// edges (direct calls / tail jmps), and unproven candidates/sites. It produces
// DATA only:
//
//   - It does not call or mutate FunctionTable, does not allocate FnId / AbiId
//     / guest_fn32, does not infer ABI, and does not expose a callable entry.
//     `OwnershipEntry` deliberately has no FnId / AbiId / guest_fn32 / GuestAbi
//     / callable field, so an unresolved entry cannot be silently registered.
//   - It does not recover 03 extents, decode PE bytes, read `.lst` or `.c`, or
//     compare `.lst` ranges; S6 `LstRangeHint` never becomes a CodeRange.
//   - It does not consume 06 EH windows/candidates; EH owners/chunks/funclets
//     are not entry sources here.
//   - There is no per-EA/per-name/per-WinMain branch: EAs and export names are
//     data/diagnostics only.
//
// Input module identity:
//   - `product_roots` may span multiple modules. Root entries are keyed by
//     `(root.module_id, root.ea)`.
//   - S2/S3/S6 results carry no ModuleId, so all of their EAs are attributed to
//     the explicit `discovery_module` argument.
//   - Edge-owner and callee lookup are restricted to `discovery_module`
//     entries. A root in another module with the same EA is a distinct entry,
//     never an edge owner/callee.
//   - Range overlap (CodeOverlap) is checked only within one module.
//
// FunctionExtent validation (see codegen/function_extent.h): an extent is
// structurally valid iff entry_ea != 0, normal_ranges is non-empty, every
// range has begin < end, role == NormalBody, range.module == module,
// begin >= entry_ea, at least one range begins at entry_ea, and ranges are
// pairwise non-overlapping/non-duplicated. The builder sorts ranges by begin.
// `complete == false` is structurally valid but unusable for ownership
// (fail closed). Two extents with the same `(module, entry_ea)` key are
// `ExtentDuplicate` and hard-fail the whole build.
//
// Entry-producing rules:
//   - 01 `ModuleFnDesc` roots are always entries. Each root must have exactly
//     one structurally valid, complete extent at `(root.module_id, root.ea)`;
//     otherwise the build hard-fails with a structured issue:
//       * missing key but an extent for the same EA exists in another module
//         -> ExtentModuleMismatch;
//       * otherwise no extent -> ExtentMissing;
//       * extent structurally invalid -> ExtentInvalid;
//       * extent complete == false -> ExtentIncomplete;
//       * duplicate `(module, entry_ea)` extents -> ExtentDuplicate.
//     Duplicate root `(module_id, ea)` -> RootDuplicate. An ea == 0 or an
//     unknown root kind -> RootInvalid. Root fields (root_kind, root_owner,
//     export_name, export_ordinal, has_export_ordinal, rva) are copied;
//     `export_name` is copied into a manifest-owned std::string. Root issues
//     are hard failures: `ok == false`, `manifest` invalid/empty, `issues`
//     populated.
//   - S2 direct call and direct unconditional-jmp targets may become entries
//     only with an independent, structurally valid, complete extent at
//     `(discovery_module, candidate.ea)` whose range set does not overlap any
//     other entry range in the module. A candidate matching an existing entry
//     EA merges its S2 source(s) into that entry and does not create a second
//     entry. A candidate whose EA falls in another (same-module) entry's range
//     but is not that entry's start is NOT upgraded; it is
//     `unproven(MidEntry)`. A candidate with no usable extent is
//     `unproven(ExtentMissing / ExtentIncomplete / ExtentInvalid)`.
//   - S3 candidates never produce entries and are always retained in
//     `unproven(S3NotEntry)` with their classification source.
//   - S6 candidates never produce entries and are always retained in
//     `unproven(S6NotEntry)` with their disposition source. Their range hints
//     are ignored.
//   - A structurally valid extent that is not referenced by any root or S2
//     candidate never creates an entry; it is retained as
//     `unproven(ExtentWithoutSource)`. An unreferenced structurally invalid
//     extent is retained as `unproven(ExtentInvalid)` with no sources.
//
// Overlap rule:
//   - Entry ranges of two different entries in the same module must not
//     overlap (root-root, root-S2, S2-S2). Any overlap hard-fails the whole
//     build with `CodeOverlap` (listing both EAs); a root is never downgraded
//     to an S2 candidate. Different modules are not compared here (module
//     image windows / `ea == base + rva` belong to later table/12 checks).
//
// Edge rules (over S2 `candidates[].evidence`; rejected S2 edges are not
// product edges):
//   - owner = the unique entry of `discovery_module` that has a range with
//     begin <= site_ea < end. 0 owners -> no edge and
//     `unproven(site_ea, related_ea = target_ea, NoOwnerEntry)`; the builder
//     never guesses a nearest/preceding owner. >1 owners is impossible under
//     the no-overlap invariant and is reported as a hard `CodeOverlap` issue.
//   - Direct call whose target is an entry -> `DirectCall` edge
//     (callee = target EA). A target that is not an entry emits no edge; the
//     target stays in `unproven` by its own reason (or, if the target has no
//     candidate record at all, an edge-site `CalleeNotEntry` record is kept).
//   - Direct jmp whose target lies in the owner's own ranges is an ordinary
//     in-function jmp: no edge and no unproven record. A direct jmp leaving the
//     owner's ranges to an entry emits a `TailJmp` edge. A direct jmp to a
//     non-entry emits no edge; the target stays in `unproven` by its own
//     reason (or, if it has no candidate record, an edge-site
//     `TailTargetNotEntry` record is kept).
//   - An edge's callee may equal its owner (self-recursion is legal). Edges are
//     deduplicated by (module, site_ea, callee_ea, kind). `mnemonic`, `length`,
//     `byte_count`, and `bytes` are copied from the S2 evidence.
//
// Failure semantics:
//   - `EntryOwnershipBuildResult::ok == false` iff `issues` is non-empty. On
//     failure `manifest` is left default/empty and MUST NOT be consumed.
//   - On success `issues` is empty. `unproven` may be non-empty: unproven
//     candidates/sites are normal partial ownership, never entries, and must
//     not be injected into FunctionTable.
//   - The builder collects issues in the order they are discovered (roots in
//     input order, then overlap pairs, then edge-owner ambiguity); it only
//     promises structured codes, not exhaustive secondary errors.
//
// Deterministic ordering:
//   - `entries` sorted by (module, ea);
//   - `edges` sorted by (site_ea, callee_ea, kind);
//   - `unproven` sorted by (module, ea, reason, related_ea, sources), with
//     duplicate-identical keys merged and sources unioned/deduplicated;
//   - all `sources` vectors are ascending enum order and deduplicated.
//
// Inputs: `s2`, `s3`, `s6` may be null. `product_roots` and `extents` may be
// empty. `ModuleFnDesc::export_name` is non-owning and is copied during the
// call; `FunctionExtent` values are copied/read during the call.

#include <array>
#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/module.h"
#include "age/contracts/types.h"
#include "analysis/function_discovery.h"
#include "codegen/function_extent.h"

namespace age::engine::abi {

// Entry evidence sources produced by this slice. A root contributes exactly one
// Pe* source; an S2 target contributes S2DirectCallTarget and/or
// S2DirectJmpTarget according to its evidence kinds. S3/S6 sources appear only
// in unproven records (this slice), never on an entry.
enum class EntryEvidenceSource : u8 {
    PeEntry,
    PeDllEntry,
    PeExport,
    PeInitTable,
    PeAtexitTarget,
    PeOtherAddressTaken,
    S2DirectCallTarget,
    S2DirectJmpTarget,
    S3AddressTakenFnptr,
    S3AddressTakenData,
    S3AddressTakenPending,
    S6FunctionHint,
    S6ChunkHint,
    S6BoundaryHint,
};

// One ownership entry: ownership data only (no FnId/AbiId/guest_fn32/ABI or
// callable flag). `export_name` is manifest-owned; `ranges` are NormalBody,
// sorted, non-overlapping, and copied from the validated FunctionExtent.
struct OwnershipEntry {
    guest_ea ea = 0;
    ModuleId module = 0;
    u32 rva = 0;
    bool is_root = false;
    RootKind root_kind{};
    RootOwnerId root_owner = 0;
    bool has_export_name = false;
    std::string export_name;  // manifest-owned copy; diagnostics only
    u16 export_ordinal = 0;
    bool has_export_ordinal = false;
    std::vector<EntryEvidenceSource> sources;  // dedup; root/S2 sources only
    std::vector<CodeRange> ranges;             // NormalBody, sorted, non-overlapping
};

enum class OwnershipEdgeKind : u8 { DirectCall, TailJmp };

// One ownership edge. site_ea/owner_ea/callee_ea are entry-owned only under the
// no-overlap invariant; evidence fields are copied from S2.
struct OwnershipEdge {
    guest_ea site_ea = 0;     // S2 evidence source_ea
    guest_ea owner_ea = 0;    // unique entry in discovery_module containing site_ea
    guest_ea callee_ea = 0;   // S2 evidence target_ea (an entry)
    ModuleId module = 0;      // discovery_module
    OwnershipEdgeKind kind = OwnershipEdgeKind::DirectCall;
    std::string mnemonic;     // copied from S2 evidence (diagnostics)
    u8 length = 0;
    u8 byte_count = 0;
    std::array<u8, 15> bytes{};
};

enum class UnprovenReason : u8 {
    ExtentMissing,
    ExtentIncomplete,
    ExtentInvalid,
    MidEntry,
    NoOwnerEntry,
    CalleeNotEntry,
    TailTargetNotEntry,
    ExtentWithoutSource,
    S3NotEntry,
    S6NotEntry,
};

// One unproven record. Shape (a): a candidate target (ea = target EA,
// related_ea = 0). Shape (b): an edge site (ea = site_ea,
// related_ea = evidence target_ea). Sources are deduplicated and sorted.
struct UnprovenRecord {
    guest_ea ea = 0;
    guest_ea related_ea = 0;  // edge callee for a site record; 0 for a target
    ModuleId module = 0;
    std::vector<EntryEvidenceSource> sources;  // dedup
    UnprovenReason reason = UnprovenReason::ExtentMissing;
    std::string detail;  // diagnostics only; never branch on this text
};

struct EntryOwnershipManifest {
    std::vector<OwnershipEntry> entries;    // sorted by (module, ea)
    std::vector<OwnershipEdge> edges;       // sorted by (site_ea, callee_ea, kind)
    std::vector<UnprovenRecord> unproven;   // sorted; never entries
};

enum class OwnershipIssueCode : u8 {
    None,
    RootInvalid,
    RootDuplicate,
    ExtentMissing,
    ExtentIncomplete,
    ExtentInvalid,
    ExtentDuplicate,
    ExtentModuleMismatch,
    CodeOverlap,
};

// One structured hard-failure issue. `detail` is diagnostics only.
struct OwnershipIssue {
    OwnershipIssueCode code = OwnershipIssueCode::None;
    guest_ea ea = 0;        // root/candidate/range-start EA
    guest_ea other_ea = 0;  // other entry EA on overlap; 0 otherwise
    ModuleId module = 0;
    std::string detail;     // diagnostics only; never branch on this text
};

// `ok == false` => `manifest` invalid/empty and `issues` populated.
// `ok == true` => `issues` empty; `manifest.unproven` may be non-empty.
struct EntryOwnershipBuildResult {
    bool ok = false;
    EntryOwnershipManifest manifest;    // valid iff ok == true
    std::vector<OwnershipIssue> issues; // empty iff ok == true
};

// Build the 02 entry-ownership manifest. See the file header for the full rule
// set and invariants. `s2`, `s3`, `s6` may be null; all of their EAs belong to
// `discovery_module`. `product_roots` may span multiple modules. `extents` are
// caller/test-supplied 03 inputs (this slice does not recover them).
EntryOwnershipBuildResult build_entry_ownership(
    std::span<const ModuleFnDesc> product_roots,
    ModuleId discovery_module,
    const analysis::DirectCallRootDiscovery* s2,
    const analysis::AddressTakenDiscovery* s3,
    const analysis::LstCandidateDiscovery* s6,
    std::span<const codegen::FunctionExtent> extents);

}  // namespace age::engine::abi
