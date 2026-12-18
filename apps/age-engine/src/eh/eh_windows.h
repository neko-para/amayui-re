#pragma once

// Module 06 C++ EH + SEH4: EH window / owner candidate manifest first slice
// (E1/S0-1 precursor, not E1/S0-1 complete).
//
// This slice consumes the 06 recognition/metadata/SEH4-scope manifests and
// the existing 01/02 discovery data:
//   - 01 product load Entry/Export roots (ModuleFnDesc, L0b);
//   - 02 S2 direct call/jmp target candidates;
//   - 02 S3 address-taken code pointer candidates (content classification
//     retained: T-DATA is not treated as a start);
//   - 02 S6 .lst entry/chunk/boundary candidates (disposition retained: only
//     EntryCandidate is treated as a start; chunk/loc hints are not entries).
//
// The mechanical rule is deliberately only an anchor association: function
// extents are unknown because 02 ownership / CFG / function extent is not
// implemented. A window anchor equal to a candidate start is Candidate; an
// anchor after the nearest preceding eligible start is Ambiguous (the start is
// recorded as evidence, but containment is NOT proven); an anchor below every
// eligible start is Missing. No range, CFG, symbol name, known EA, `.c`,
// `.lst`, AOT closure, hash, pin, or oracle is read. The 02 S6 manifest is
// supplied by the caller; this API never opens the .lst file.
//
// Windows:
//   - C++ EH owner windows: one per 06 metadata registration anchor, carrying
//     FuncInfo EA, handler stub EA, registered handler EA, try/cleanup role;
//   - C++ EH handler-stub windows: one per accepted handler stub (union of the
//     recognition and metadata evidence); handler stubs are non-callable EH
//     code windows, so their start mapping is diagnostic and MUST NOT be read
//     as an owner/entry claim;
//   - SEH4 frame windows: one per 06 SEH4 scope-manifest frame, kept separate
//     from C++ EH counts and roles.
//
// Not produced here: 02 ownership proof, FunctionPlan/EhFunctionPlan,
// FunctionEntry, ABI, FunctionTable, Stage 0 disposition, lowering, runtime,
// SEH4 T/E6, exception objects, ThrowInfo/CTA/CT, type_match, exception_ptr,
// PTD, 07/08/10/11, product tables, or any name for an unnamed guest EA.

#include <cstddef>
#include <string>
#include <vector>

#include "age/contracts/module.h"
#include "analysis/function_discovery.h"
#include "eh/eh_metadata.h"
#include "eh/eh_recognition.h"
#include "eh/eh_seh4_scopes.h"

namespace age::engine::eh {

// Where a candidate start EA came from. The enum order is stable for output
// and for the deduplicated per-EA source list.
enum class EhStartSource : u8 {
    ProductEntry,
    ProductDllEntry,
    ProductExport,
    ProductOtherRoot,
    S2Target,
    S3TFnptr,
    S3TData,
    S3Pending,
    S6EntryCandidate,
    S6ChunkHint,
    S6BoundaryHint,
};

const char* eh_start_source_name(EhStartSource source) noexcept;

// True for sources that 01/02 present as candidate function starts. S3 T-DATA
// (isolated data word) and S6 chunk/boundary hints are retained as evidence but
// are not eligible starts.
bool eh_start_source_is_eligible(EhStartSource source) noexcept;

// One deduplicated candidate start EA with every source that mentioned it.
struct EhStartCandidate {
    guest_ea ea = 0;
    std::vector<EhStartSource> sources;  // ascending enum order, deduplicated
    bool eligible_start = false;         // any eligible source
};

// The kind of an EH window candidate.
enum class EhWindowKind : u8 {
    CxxTryOwner,       // registration anchor whose parsed FuncInfo has try blocks
    CxxCleanupOwner,   // registration anchor whose parsed FuncInfo is cleanup-only
    CxxUnknownOwner,   // registration anchor whose FuncInfo is missing/unparsed
    HandlerStub,       // accepted handler stub (non-callable EH window)
    Seh4Frame,         // SEH4 frame, separate from C++ EH
};

const char* eh_window_kind_name(EhWindowKind kind) noexcept;

// How the anchor relates to the candidate starts. `Candidate` requires an exact
// EA match; `Ambiguous` records a nearest preceding eligible start without
// proving the anchor is inside that function.
enum class EhWindowStatus : u8 {
    Candidate,
    Ambiguous,
    Missing,
};

const char* eh_window_status_name(EhWindowStatus status) noexcept;

enum class EhWindowMappingRule : u8 {
    NoStart,
    ExactStart,
    NearestPrecedingStart,
};

const char* eh_window_mapping_rule_name(EhWindowMappingRule rule) noexcept;

// One EH window candidate. Owner and handler-stub fields are zero/false for
// SEH4 frames, and SEH4 fields are zero/false for C++ EH windows: the two
// families are never mixed into one role/count.
struct EhWindowCandidate {
    EhWindowKind kind = EhWindowKind::CxxUnknownOwner;
    guest_ea anchor_ea = 0;

    // C++ EH owner / handler-stub evidence. For owner windows,
    // `registration_anchor_ea` equals `anchor_ea`; for handler-stub windows the
    // anchor is the stub EA and `handler_stub_ea` is the same EA.
    guest_ea funcinfo_ea = 0;
    guest_ea registration_anchor_ea = 0;
    guest_ea registered_handler_ea = 0;
    guest_ea handler_stub_ea = 0;
    EhPatternKind registration_kind = EhPatternKind::CppEhStandardPrologue;
    bool has_registration_kind = false;
    bool registration_resolved = false;

    // Recognition/metadata cross-evidence. For SEH4 frames these are copied from
    // the SEH4 scope-manifest frame.
    bool has_recognition_evidence = false;
    bool has_metadata_evidence = false;

    // Handler-stub windows: owner registration anchors sharing this FuncInfo.
    // Owner windows: empty (use owner_windows_on_funcinfo / shared_funcinfo).
    std::vector<guest_ea> linked_owner_anchors;
    u32 owner_windows_on_funcinfo = 0;
    bool shared_funcinfo = false;

    // SEH4 evidence; only set for `Seh4Frame`.
    bool seh4_inline_frame = false;
    guest_ea seh4_scope_table_ea = 0;
    guest_ea seh4_handler_ea = 0;
    bool seh4_has_scope_table = false;
    Seh4ScopeStatus seh4_scope_status = Seh4ScopeStatus::Rejected;
    u32 seh4_record_count = 0;

    // Mechanical anchor -> candidate-start association. All kinds use
    // `anchor_ea`; for HandlerStub this is diagnostic only (see file header).
    EhWindowStatus status = EhWindowStatus::Missing;
    EhWindowMappingRule mapping_rule = EhWindowMappingRule::NoStart;
    guest_ea candidate_start_ea = 0;
    std::vector<EhStartSource> candidate_start_sources;
    u32 preceding_start_count = 0;

    // Number of deduplicated input window records merged into this record.
    u32 evidence_records = 1;
};

// Result of the window candidate build. Counters are read-only readings.
struct EhWindowManifest {
    // Deduplicated candidate start EAs (ascending), including ineligible hints.
    std::vector<EhStartCandidate> starts;
    // Deduplicated windows, ascending (anchor EA, kind, FuncInfo EA).
    std::vector<EhWindowCandidate> windows;

    // Candidate-start source accounting (raw input entries, before per-EA
    // deduplication).
    std::size_t product_entry_roots = 0;
    std::size_t product_dll_entry_roots = 0;
    std::size_t product_export_roots = 0;
    std::size_t product_other_roots = 0;
    std::size_t s2_candidates = 0;
    std::size_t s2_with_call_evidence = 0;
    std::size_t s2_with_jmp_evidence = 0;
    std::size_t s3_candidates = 0;
    std::size_t s3_t_fnptr_candidates = 0;
    std::size_t s3_t_data_candidates = 0;
    std::size_t s3_pending_candidates = 0;
    std::size_t s6_candidates = 0;
    std::size_t s6_entry_candidates = 0;
    std::size_t s6_chunk_hints = 0;
    std::size_t s6_boundary_hints = 0;

    std::size_t starts_total = 0;
    std::size_t starts_eligible = 0;
    std::size_t starts_multi_source = 0;
    std::size_t duplicate_start_sources_merged = 0;

    // Window accounting. C++ EH and SEH4 are counted separately.
    std::size_t windows_total = 0;
    std::size_t cxx_owner_windows = 0;
    std::size_t cxx_try_owner_windows = 0;
    std::size_t cxx_cleanup_owner_windows = 0;
    std::size_t cxx_unknown_owner_windows = 0;
    std::size_t handler_stub_windows = 0;
    std::size_t seh4_frame_windows = 0;

    std::size_t windows_candidate = 0;
    std::size_t windows_ambiguous = 0;
    std::size_t windows_missing = 0;
    std::size_t cxx_owner_candidate = 0;
    std::size_t cxx_owner_ambiguous = 0;
    std::size_t cxx_owner_missing = 0;
    std::size_t handler_stub_candidate = 0;
    std::size_t handler_stub_ambiguous = 0;
    std::size_t handler_stub_missing = 0;
    std::size_t seh4_frame_candidate = 0;
    std::size_t seh4_frame_ambiguous = 0;
    std::size_t seh4_frame_missing = 0;

    std::size_t duplicate_windows_merged = 0;

    std::size_t shared_func_infos = 0;
    std::size_t owner_windows_on_shared_func_infos = 0;
    std::size_t max_owner_windows_per_funcinfo = 0;

    // Input/evidence accounting from 06 recognition and metadata.
    std::size_t recognition_handler_stubs = 0;
    std::size_t metadata_handler_stub_links = 0;
    std::size_t metadata_stubs_without_funcinfo = 0;
    std::size_t handler_stub_windows_missing_recognition_evidence = 0;
    std::size_t handler_stub_windows_missing_metadata_evidence = 0;
};

// Build the EH window/owner candidate manifest.
//
// `product_roots` is the 01 L0b Entry/DllEntry/Export root list. `s2`, `s3`
// and `s6` are the existing 02 discovery results; `s6` may be null when the
// caller has no 02 S6 candidates, `s2`/`s3` may be null as well. This function
// only reads the supplied manifests; it never opens `.lst`, `.c`, closure,
// known-EA tables, pins, or any files. `recognition` is used for cross-evidence
// and accepted handler-stub windows; `metadata` supplies FuncInfo/owner/stub
// links; `seh4` supplies SEH4 frames and scope evidence.
//
// Null `out` is an error. On an error `*out` is cleared and `*error` (if
// non-null) explains why; there is no partial result. `*error` is cleared on
// success. A missing/unparsed FuncInfo or missing cross-evidence is a retained
// record with uncertainty, not a function error.
bool build_eh_window_manifest(
    const std::vector<ModuleFnDesc>& product_roots,
    const analysis::DirectCallRootDiscovery* direct_call_roots,
    const analysis::AddressTakenDiscovery* address_taken_roots,
    const analysis::LstCandidateDiscovery* lst_candidates,
    const EhRecognitionManifest& recognition,
    const EhFuncInfoManifest& metadata,
    const Seh4ScopeManifest& seh4,
    EhWindowManifest* out, std::string* error);

}  // namespace age::engine::eh
