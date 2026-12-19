#pragma once

// Module 06 C++ EH + SEH4: 06-M1c-1 pure metadata-derived plan data.
//
// This slice consumes ONLY the already-parsed 06 manifests:
//   - `EhRecognitionManifest` (required: SEH4 prologue-helper evidence),
//   - `EhFuncInfoManifest` (required: C++ EH FuncInfo / owner / try /
//     handler / unwind records),
//   - `Seh4ScopeManifest` (required: SEH4 frames / scope tables / records),
//   - `EhWindowManifest` (optional: candidate anchor -> candidate start
//     association).
//
// It never reads PE image bytes, `.c`, `.lst`, the AOT closure, known-EA
// tables, names, hashes or pins. It has no image/PE parameter and does not
// depend on 03 function extent or 02 ownership. The 06-M1c-2 byte analysis
// (state slot / state writes / handler continuation / epilog) is a separate
// slice and is not pre-declared here.
//
// This is build-time data only. It does NOT produce FunctionEntry, FunctionTable
// items, FnId/AbiId/guest_fn32, ABI, Stage 0 disposition, owner route, lowering
// or runtime. C++ EH plans and SEH4 frame plans are two separate vectors with
// separate types; neither family can be placed in the other.
//
// CANDIDATE DISCIPLINE (read repeatedly; these are not entry/ownership claims):
//   - `owner_candidate_anchor_ea` / `shared_owner_candidate_anchors` are
//     registration-pattern anchors, NOT function entries or owner proofs.
//   - `window_anchor_ea`, `candidate_start_ea`, `window_status` and
//     `candidate_start_sources` are candidate associations. `Candidate` only
//     means an exact EA match and `Ambiguous` only means a nearest preceding
//     eligible start; neither proves containment/ownership.
//   - `registered_handler_ea` / `handler_stub_ea` are glue EAs, not funclets or
//     entries. Handler/action `FuncletPlan.ea`, SEH4 `shared_handler_ea`,
//     scope `handler_ea` and `filter_ea` are guest code facts, never normal
//     function entries or normal returns.
//   - `frame_anchor_ea` / `prolog_helper_ea` / `shared_handler_ea` are
//     recognition/evidence anchors, not function entries.
//
// Not in this slice (frozen for 06-M1c-2): state slot/writes/observations,
// FuncletExit/continuation_ea/ret_ea, has_epilog/epilog_ea, try coverage over
// a call, normal-return sets, SEH4 state/scope ranges, frame extent, routes,
// Stage 0, ThrowPlan / type matching / exception objects.

#include <cstdint>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "eh/eh_metadata.h"
#include "eh/eh_recognition.h"
#include "eh/eh_seh4_scopes.h"
#include "eh/eh_windows.h"

namespace age::engine::eh {

// C++ EH plan role, derived only when the owner resolved, the FuncInfo record
// exists, and that record is effectively parsed (parsed && no rejection &&
// empty reason). Otherwise `CxxUnknown`; empty vectors are never proof of
// `CxxCleanupOnly`.
enum class EhPlanFunctionRole : u8 {
    CxxTryCatch,
    CxxCleanupOnly,
    CxxUnknown,
};

const char* eh_plan_function_role_name(EhPlanFunctionRole role) noexcept;

// SEH4 scope record kind, derived from `FilterFunc != 0` (`filter_present`).
enum class Seh4ScopeKind : u8 {
    Cleanup,
    Filtered,
};

const char* seh4_scope_kind_name(Seh4ScopeKind kind) noexcept;

// C++ EH funclet kind in this slice. SEH4 filter/cleanup records stay on
// `Seh4ScopePlan` and are never Cxx funclets. `FuncletExit` is not part of
// 06-M1c-1.
enum class FuncletKind : u8 {
    UnwindAction,
    Handler,
};

const char* funclet_kind_name(FuncletKind kind) noexcept;

// One UnwindMap entry. `to_state` is copied as a signed value (terminal -1 is
// recorded, not interpreted). `action_ea`/`action_executable` are metadata
// facts; `has_action` is `action_ea != 0`.
struct EhUnwindPlan {
    u32 index = 0;
    std::int32_t to_state = 0;
    guest_ea action_ea = 0;
    bool has_action = false;
    bool action_executable = false;
};

// One HandlerType record. `handler_type_ea` is the HandlerType* EA;
// `type_descriptor_ea` is its pType (0 for catch-all). `adjectives` keeps the
// metadata u32 width. `is_std_dotdot` is `(adjectives & 0x40) != 0`, a derived
// metadata fact only; `catch_all` is copied from the record, not recomputed.
struct EhHandlerPlan {
    u32 adjectives = 0;
    guest_ea handler_type_ea = 0;
    guest_ea type_descriptor_ea = 0;
    std::int32_t disp_catch_obj = 0;
    guest_ea address_of_handler_ea = 0;
    bool catch_all = false;
    bool is_std_dotdot = false;
};

// One TryBlockMap entry with its handlers in `handler_index` (matching) order.
struct EhTryPlan {
    u32 index = 0;
    u32 try_low = 0;
    u32 try_high = 0;
    u32 catch_high = 0;
    std::vector<EhHandlerPlan> handlers;  // handler_index ascending
};

// One Cxx funclet (unwind cleanup action or HandlerType address of handler).
// `owner_candidate_anchor_ea` is the registration-pattern anchor of the plan
// that references this code, NOT a function entry; `ea` is a guest code fact,
// never an entry. `shared_owner_candidate_anchors` lists the OTHER owner
// candidate anchors that reference the same `(kind, ea)`, ascending and
// deduplicated (self is excluded).
struct FuncletPlan {
    guest_ea ea = 0;
    guest_ea owner_candidate_anchor_ea = 0;
    FuncletKind kind = FuncletKind::Handler;
    std::vector<guest_ea> shared_owner_candidate_anchors;
};

// Optional window-candidate association copied from `EhWindowManifest`.
// `window_status` / `window_anchor_ea` / `candidate_start_ea` /
// `candidate_start_sources` / `mapping_rule` are candidate facts only: they
// never establish ownership, FunctionEntry or a proven range. When no window
// is attached, `has_window == false` and the remaining fields keep their
// defaults.
struct EhWindowRef {
    bool has_window = false;
    EhWindowKind window_kind = EhWindowKind::CxxUnknownOwner;
    EhWindowStatus window_status = EhWindowStatus::Missing;
    EhWindowMappingRule mapping_rule = EhWindowMappingRule::NoStart;
    guest_ea window_anchor_ea = 0;
    guest_ea candidate_start_ea = 0;
    u32 preceding_start_count = 0;
    std::vector<EhStartSource> candidate_start_sources;  // enum order, deduped
};

// One C++ EH plan per owner candidate (shared FuncInfo expands to one plan per
// owner, never deduplicated by FuncInfo). Rejected/unresolved/missing-FuncInfo
// records are retained with `owner_resolved` / `funcinfo_record_found` /
// `funcinfo_parsed` and diagnostics; empty vectors are not proof of
// `CxxCleanupOnly`.
struct EhFunctionPlan {
    guest_ea owner_candidate_anchor_ea = 0;  // registration anchor; NOT entry
    bool owner_resolved = false;             // from EhOwnerCandidate.resolved
    std::string owner_reason;
    guest_ea funcinfo_ea = 0;
    bool funcinfo_record_found = false;
    bool funcinfo_parsed = false;  // parsed && rejection==None && reason empty
    EhPlanFunctionRole role = EhPlanFunctionRole::CxxUnknown;
    EhPatternKind registration_kind = EhPatternKind::CppEhStandardPrologue;
    guest_ea registered_handler_ea = 0;  // glue, not a funclet/entry
    guest_ea handler_stub_ea = 0;        // glue, not a funclet/entry
    EhWindowRef window;                  // optional candidate association

    u32 magic_number = 0;
    u32 bbt_flags = 0;
    u32 max_state = 0;
    u32 eh_flags = 0;
    EhMetadataRejection metadata_rejection = EhMetadataRejection::None;
    std::string metadata_reason;

    std::vector<EhUnwindPlan> unwind;    // index ascending
    std::vector<EhTryPlan> tries;        // index ascending
    std::vector<FuncletPlan> funclets;   // (kind, ea) deduped, ascending
    std::vector<std::string> diagnostics;  // sorted, deduplicated strings

    // Not in 06-M1c-1: state_slot_known/state_slot_ebp_disp/state_writes/
    // state_observations, FuncletExit/continuation_ea/ret_ea, has_epilog/
    // epilog_ea, entry/name/eh_ref_id/stage0.
};

// One SEH4 scope record copied from a scope table. `kind` is derived from
// `filter_present` (FilterFunc != 0). `handler_ea` / `filter_ea` are guest code
// facts, not Cxx funclets or entries.
struct Seh4ScopePlan {
    u32 index = 0;
    guest_ea record_ea = 0;
    std::int32_t enclosing_level = 0;
    bool enclosing_terminal = false;
    guest_ea filter_ea = 0;
    guest_ea handler_ea = 0;
    bool filter_present = false;
    Seh4ScopeKind kind = Seh4ScopeKind::Cleanup;
};

// One SEH4 frame plan per `Seh4ScopeManifest.frames` entry. `frame_anchor_ea`
// is the recognition anchor (`push frame_size` / inline shape), NOT a function
// entry. A shared scope table is copied into each referencing frame plan with
// `scope_table_ea` / `has_table` / `table_found` / table status retained so the
// shared-table relation stays visible. `shared_handler_ea` is the frame's
// shared handler (e.g. the `0x4F1290`-style guest handler); scope record
// handlers are separate. `has_prolog_helper`/`prolog_helper_ea` come from the
// recognition slice's same-anchor `Seh4PrologueHelperCall` PatternCandidate
// with a transfer target; inline frames have no prologue helper and report no
// missing-helper diagnostic. `scope_count_basis` is taken from the TABLE, never
// from the frame. Frame and table status/rejection/reason are both retained.
struct Seh4FramePlan {
    guest_ea frame_anchor_ea = 0;  // recognition anchor; NOT entry
    Seh4ScopeFrameKind frame_kind = Seh4ScopeFrameKind::PrologueHelper;
    guest_ea scope_table_ea = 0;
    bool has_table = false;    // from Seh4ScopeFrame.has_table
    guest_ea shared_handler_ea = 0;  // from Seh4ScopeFrame.handler_ea
    bool has_prolog_helper = false;
    guest_ea prolog_helper_ea = 0;  // recognition transfer_target_ea
    std::vector<Seh4ScopePlan> scopes;  // index ascending

    EhWindowRef window;  // only Seh4Frame windows; no match => has_window=false

    Seh4ScopeStatus frame_status = Seh4ScopeStatus::Rejected;
    Seh4ScopeRejection frame_rejection = Seh4ScopeRejection::None;
    std::string frame_reason;
    bool table_found = false;  // has_table && valid table_index
    Seh4ScopeStatus table_status = Seh4ScopeStatus::Rejected;
    Seh4ScopeRejection table_rejection = Seh4ScopeRejection::None;
    std::string table_reason;
    Seh4ScopeCountBasis scope_count_basis = Seh4ScopeCountBasis::NotParsed;

    std::vector<std::string> diagnostics;  // sorted, deduplicated strings

    // Not in 06-M1c-1: has_epilog/epilog_ea, route, state_low/state_high,
    // frame_extent, filter/cleanup FuncletPlan union, FuncInfo/try/unwind.
};

// Derived plan manifest: C++ EH and SEH4 are separate vectors/types.
struct EhPlanManifest {
    std::vector<EhFunctionPlan> functions;   // C++ EH only, sorted by
                                             // (owner_candidate_anchor_ea,
                                             // funcinfo_ea)
    std::vector<Seh4FramePlan> seh4_frames;  // SEH4 only, sorted by
                                             // frame_anchor_ea
};

// Input contract for 06-M1c-1. `recognition`, `metadata` and `seh4` are
// required (any null is a hard failure); `windows` is optional (null means
// every `has_window == false`).
struct EhPlanMetadataInputs {
    const EhRecognitionManifest* recognition = nullptr;
    const EhFuncInfoManifest* metadata = nullptr;
    const Seh4ScopeManifest* seh4 = nullptr;
    const EhWindowManifest* windows = nullptr;
};

// Build the metadata-derived EH/SEH4 plan manifest. Pure function over the
// supplied manifests; it reads no files and no PE bytes.
//
// Null `out` is an error. A null required input is an error. On any error
// `*out` is cleared and `*error` (if non-null) explains why; there is no
// partial result. On success `*error` is cleared.
//
// Duplicate input records with identical content are normalized
// deterministically; two records with the same key but conflicting content
// (owner anchor, FuncInfo EA, unwind/try/handler key, SEH4 frame anchor/table
// EA, window key) are a hard error (the builder never picks one by order).
// Per-record problems (unresolved owner, missing/rejected/missing-parsed
// FuncInfo, missing SEH4 helper/table, invalid table index, frame/table
// status, unmatched or conflicting window) are NOT function errors: the plan is
// retained with diagnostics. Ordering, per-EA deduplication and diagnostic
// sorting are done here and never depend on the input manifest order.
bool build_eh_plan_metadata(const EhPlanMetadataInputs& inputs,
                            EhPlanManifest* out, std::string* error);

}  // namespace age::engine::eh
