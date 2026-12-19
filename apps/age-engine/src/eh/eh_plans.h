#pragma once

// Module 06 C++ EH + SEH4: 06-M1c-1 pure metadata-derived plan data, plus
// 06-M1c-2 narrow byte analysis + explicit caller inputs.
//
// 06-M1c-1 (`build_eh_plan_metadata`) consumes ONLY the already-parsed 06
// manifests:
//   - `EhRecognitionManifest` (required: SEH4 prologue-helper evidence),
//   - `EhFuncInfoManifest` (required: C++ EH FuncInfo / owner / try /
//     handler / unwind records),
//   - `Seh4ScopeManifest` (required: SEH4 frames / scope tables / records),
//   - `EhWindowManifest` (optional: candidate anchor -> candidate start
//     association).
// It never reads PE image bytes, `.c`, `.lst`, the AOT closure, known-EA
// tables, names, hashes or pins. It has no image/PE parameter and does not
// depend on 03 function extent or 02 ownership.
//
// 06-M1c-2 (`apply_eh_plan_code_facts`, appended at the end of this header)
// adds narrow, explicitly sourced code facts on top of an existing metadata
// plan: it reads PE bytes only through `codegen::decode_instruction` and uses
// the caller-supplied explicit normal-code windows and state observations.
// Evidence sources are exact:
//   - state slot: the same-anchor `CppEhStandardPrologue` recognition
//     candidate's `push_minus_one` + unique `fs0_write` evidence, then a
//     linear decode of the standard prologue's `lea reg,[ebp+node_disp]` and
//     `mov fs:[0],reg` (state = node + 8). NEVER a hardcoded `[ebp-4]`;
//     `CppEhPrologueHelperCall` stays unknown.
//   - state writes: normalized `Op` writes to `[ebp+state_slot_ebp_disp]` in
//     the caller's explicit normal windows only (Store / ReadModifyWrite).
//     This is NOT a complete state-write set: `Op::Unclassified`/implicit
//     accesses/overlapping writes are not classified and are only reported as
//     diagnostics when an explicit unclassified memory operand hits the slot.
//   - handler exit: a linear decode of each Handler funclet (never followed
//     into branches) classifies only continuation shape (`mov eax,imm32; ret`)
//     vs Unknown. It never emits FunctionReturn/NewThrow/Rethrow. A handler
//     `ret` is that funclet's exit, NEVER a normal function return.
//   - state observations: ONLY caller inputs (`source == CallerInput`). They
//     are not byte-derived, not dataflow, not CFG, not constant propagation,
//     and they are not validated against the try ranges or the windows.
// `apply_eh_plan_code_facts` never includes 03 extent / FunctionTable / ABI;
// converting normal ranges to `EhPlanCodeWindow` is the caller's job.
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
// 06-M1c-2 fields (state slot/writes/observations, FuncletExit/ret_ea/
// continuation_ea) are appended to the structs below; the 06-M1c-1 metadata
// fields and `build_eh_plan_metadata` behavior are unchanged.
//
// Still NOT in 06-M1c-1/06-M1c-2: SEH4 epilog (`has_epilog/epilog_ea` stays
// absent), complete state dataflow / try coverage proof over a call,
// in_try/call-state derivation, normal-return sets, SEH4 state/scope ranges,
// frame extent, routes, Stage 0, ThrowPlan / type matching / exception objects.

#include <cstdint>
#include <span>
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

// Funclet exit classification from design 06 §4.1. 06-M1c-2 only ever emits
// `Unknown` or `Continuation`; `FunctionReturn`/`NewThrow`/`Rethrow` stay in
// the enum for later slices but are never produced here. A handler `ret` is
// never a normal function return. `exit_analyzed` (on FuncletPlan) separates
// "not analyzed" from "analyzed and Unknown".
enum class FuncletExit : u8 {
    Unknown,
    Continuation,
    FunctionReturn,
    NewThrow,
    Rethrow,
};

// How a state slot write was performed. `Store` is a direct `mov`/`pop` store;
// `ReadModifyWrite` is a read-modify-write operation whose destination is the
// slot (its value is not statically known in this slice).
enum class StateWriteKind : u8 {
    Store,
    ReadModifyWrite,
};

// Where a state observation came from. `CallerInput` is the ONLY value in this
// slice: the observation is an explicit caller assertion, not byte-derived.
enum class StateObservationSource : u8 {
    CallerInput,
};

// One state-slot memory write observed in an explicit normal-code window.
// `width` is the written operand width in bytes (1/2/4), not the slot width.
// `value` is only meaningful when `value_known` is true and is the immediate
// sign-extended to int32 according to `width` (e.g. `mov byte [slot],0xFF`
// gives width 1, value -1). When `width < 4` the value is that write's value
// only, not the complete 4-byte slot. Register/memory/pop sources are always
// `value_known == false` (their value is never guessed).
struct StateWrite {
    guest_ea ea = 0;
    u8 width = 0;  // written operand width in bytes: 1/2/4
    bool value_known = false;
    std::int32_t value = 0;  // sign-extended by `width`; meaningful iff known
    StateWriteKind kind = StateWriteKind::Store;
};

// One explicit state observation at a call/site EA. This is an assertion by
// the caller (`source == CallerInput`), NOT a byte-derived, dataflow, CFG or
// constant-propagation result. The builder does not prove that `site_ea` is in
// a window or in a try range.
struct StateObservation {
    guest_ea site_ea = 0;
    bool known = false;
    std::int32_t state = 0;  // meaningful iff known
    StateObservationSource source = StateObservationSource::CallerInput;
};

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

    // 06-M1c-2 (appended; filled only by apply_eh_plan_code_facts, which
    // recomputes them on every successful call). `exit_analyzed` is true only
    // for Handler funclets that this apply evaluated (UnwindAction stays
    // false). `ret_ea` is the Handler's terminating near-ret EA and is NEVER a
    // normal function return; `continuation_ea` is meaningful only when
    // `exit_kind == Continuation`. This slice never emits FunctionReturn.
    FuncletExit exit_kind = FuncletExit::Unknown;
    bool exit_analyzed = false;
    guest_ea continuation_ea = 0;
    guest_ea ret_ea = 0;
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

    // 06-M1c-2 code facts (appended; filled ONLY by apply_eh_plan_code_facts,
    // which recomputes all of them on every successful call; failure leaves
    // them untouched). None of these fields changes any 06-M1c-1 metadata
    // field/order above.
    //
    // `state_slot_analyzed` == the apply evaluated this plan's state slot:
    //   - true for a CppEhStandardPrologue plan (success AND fail-closed;
    //     `state_slot_known` says which), and
    //   - true but always `state_slot_known == false` for helper/non-standard
    //     families (unsupported prologue, no byte scan), even when
    //     `recognition` is null;
    //   - false (and `state_slot_known == false`) only for a standard-prologue
    //     plan when the recognition manifest is missing.
    // `state_slot_known` is true only for a byte-derived standard-prologue
    // slot (node+8); helper-family slots stay unknown (never washed to known
    // by explicit input). `state_slot_ebp_disp` is meaningful only when known;
    // audit EAs are 0 when unknown.
    bool state_slot_analyzed = false;
    bool state_slot_known = false;
    std::int32_t state_slot_ebp_disp = 0;
    guest_ea state_slot_lea_ea = 0;       // audit: paired `lea [ebp+node]` EA
    guest_ea state_slot_fs_write_ea = 0;  // audit: `mov fs:[0],reg` EA
    // `state_writes_analyzed` is true only when the slot is known, the caller
    // supplied at least one normal window, and every window decoded cleanly.
    // An empty `state_writes` is not proof of "analyzed and no writes". The
    // write set is limited to normalized explicit writes in those windows and
    // is NOT a complete state-write proof.
    bool state_writes_analyzed = false;
    std::vector<StateWrite> state_writes;  // ea ascending, deduped
    std::vector<StateObservation> state_observations;  // caller inputs only,
                                                       // sorted/deduped
    std::vector<std::string> code_diagnostics;  // sorted, deduped; recomputed
                                                // by apply, separate from the
                                                // 06-M1c-1 `diagnostics`

    // Not in 06-M1c-1/06-M1c-2: has_epilog/epilog_ea, entry/name/eh_ref_id,
    // stage0, in_try/call-state-derived fields.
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

// ---------------------------------------------------------------------------
// 06-M1c-2: narrow byte analysis + explicit caller inputs.
// ---------------------------------------------------------------------------

// Half-open caller-supplied normal-code window [begin,end). This is 06's own
// window type; converting 03 `FunctionExtent.normal_ranges` (or 02-confirmed
// normal windows) into these is exclusively the caller's job. The 06 product
// code never includes/calls 03 extent, FunctionTable or ABI. The caller is
// responsible for these being normal-code windows: 06 does not verify that a
// window excludes handler/funclet code, and a linear envelope that includes a
// handler would put that handler's state writes into `state_writes`.
struct EhPlanCodeWindow {
    guest_ea begin = 0;
    guest_ea end = 0;  // exclusive; requires begin < end
};

// Per-owner code-window input. `owner_candidate_anchor_ea` matches
// `EhFunctionPlan.owner_candidate_anchor_ea` (a registration-pattern anchor,
// NOT a function entry). Each owner anchor may appear at most once in
// `EhPlanCodeInputs.owners`; duplicates are a hard failure. Inside one input,
// multiple / unsorted / overlapping / duplicate windows are normalized
// (sorted, deduplicated, merged). Every window must lie entirely inside one
// executable + raw-backed PE section, and every ORIGINAL window begin must
// fall on an instruction boundary of the merged decode; otherwise the whole
// apply is a hard failure.
struct EhOwnerCodeInput {
    guest_ea owner_candidate_anchor_ea = 0;
    std::span<const EhPlanCodeWindow> normal_windows;
};

// Per-owner explicit state observations. Each owner anchor may appear at most
// once (duplicates are a hard failure). Observations are caller assertions
// (`source == CallerInput`); they are stored on the plan as such and are not
// checked against windows or try ranges. Same-site conflicts (same `site_ea`
// with different `known`/`state`) are a hard failure; exact duplicates are
// deduplicated.
struct EhStateInput {
    guest_ea owner_candidate_anchor_ea = 0;
    std::span<const StateObservation> observations;
};

// Input contract for 06-M1c-2. `recognition` is optional: when null it does
// not hard-fail. A standard-prologue plan then has `state_slot_analyzed ==
// false`, `state_slot_known == false` and a `state_slot_recognition_missing`
// diagnostic; helper/non-standard plans still have `state_slot_analyzed ==
// true`, `state_slot_known == false` (unsupported-prologue fail-closed, no
// byte scan). Handler exit analysis still runs in every case. `owners` and
// `state_inputs` are keyed by owner candidate anchor; an anchor not present in
// `plans->functions` is a hard failure.
struct EhPlanCodeInputs {
    const EhRecognitionManifest* recognition = nullptr;
    std::span<const EhOwnerCodeInput> owners;
    std::span<const EhStateInput> state_inputs;
};

// Recompute all 06-M1c-2 fields on an existing metadata plan manifest.
//
// Whole-recompute semantics: every `EhFunctionPlan`'s state_slot_* /
// state_slot_lea_ea / state_slot_fs_write_ea / state_writes* /
// state_observations / code_diagnostics and every Handler funclet's
// exit_kind / exit_analyzed / continuation_ea / ret_ea are derived from THIS
// call's image + inputs. Plans without windows/observations go back to
// defaults/empty. Calling twice with the same inputs is idempotent.
//
// The 06-M1c-1 metadata fields (`owner_* / funcinfo_* / role /
// registration_kind / window / magic / unwind / tries / funclets (except the
// appended exit fields) / diagnostics`) are NEVER modified; the
// `functions`/`seh4_frames` vectors keep their order and membership. SEH4
// frames are not code-analyzed by this slice.
//
// Failure semantics: `plans == nullptr` is an error. Hard failures (out of the
// caller's control) are: an `owners`/`state_inputs` anchor not found in
// `plans->functions` (an SEH4 frame anchor does not count) or duplicated;
// a window with `begin >= end`, not entirely inside one executable + raw-backed
// section, failing to decode, crossing a window end, or an original window
// begin not on the merged decode's instruction boundary; a same-site
// observation conflict. On ANY error, return false, set `*error` (if non-null)
// to a readable reason, and leave `*plans` completely unchanged (unlike
// `build_eh_plan_metadata`, which clears on failure). On success return true
// and clear `*error`.
//
// Non-fatal per-plan problems (helper-family or unknown state slot, missing
// recognition, handler decode failure/scan limit/unsupported exit shape,
// `Op::Unclassified` memory operand explicitly hitting the slot) stay in
// `code_diagnostics` and do not fail the call. A state slot is NEVER taken
// from an explicit input (there is no slot override) and NEVER hardcoded.
bool apply_eh_plan_code_facts(const loader::PeImage& image,
                              const EhPlanCodeInputs& inputs,
                              EhPlanManifest* plans, std::string* error);

}  // namespace age::engine::eh
