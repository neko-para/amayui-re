#pragma once

// Module 06 C++ EH + SEH4: 06-S0-1 Stage 0 emit-plan data contract.
//
// `build_eh_emit_manifest` turns an existing 06-M1c-1/M1c-2 EhPlanManifest plus
// explicit caller inputs into the Stage 0 data that 03 will eventually consume:
//   - `EhEmitPlan` (one per EhFunctionPlan, same order): standard C++ EH frames;
//   - `Seh4EmitPlan` (one per Seh4FramePlan, same order): SEH4 prolog4/epilog4
//     frames.
// The two families have separate types, separate vectors and separate anchor
// key spaces; they are never merged. Binding the same function entry to both
// families is a hard error.
//
// This slice is DATA ONLY. `complete == true` means "the data can be handed to
// 03"; it does NOT mean the function can be generated or executed. This file
// never includes/calls 03 validator/cfg_emitter/function_extent/direct_call_
// codegen, 02 FunctionTable, 05 FramePlan or any generator; it produces no
// code, ABI, FnId, FramePlan, host call, route, terminate runtime, S0-6A/S0-6B
// or NormalExitSpecial data.
//
// Supported shapes (fail closed otherwise):
//   - C++ EH standard prologue (`CppEhStandardPrologue`) only, using the state
//     slot already derived by 06-M1c-2 (never a hardcoded `[ebp-4]`, never a
//     re-analysis of state writes / handler exits);
//   - SEH4 prolog4 (`PrologueHelper`) + epilog4 only.
// Other prologue/frame kinds stay in the manifest with `complete == false` and
// a named diagnostic. All EA selection comes from the supplied manifests and
// narrow linear decoding through `codegen::decode_instruction` (no CFG, no
// SSA, no constant propagation, no branch following). There are no per-EA or
// per-name rules in this product code: EA constants used for identity/locating
// belong only to probes.
//
// Normal code windows are caller-supplied (`EhPlanCodeWindow`), exactly like
// 06-M1c-2. 06 does not recover or include 03 function extent; converting
// 03/02 ranges into windows is the caller's job. Windows containing any known
// funclet/handler/action/filter/cleanup-handler EA are a hard error.
//
// Failure semantics: on a hard error `build_eh_emit_manifest` returns false,
// clears `*out`, and sets `*error`. Per-plan problems are NOT function errors:
// the plan is retained with `complete == false` and sorted/deduplicated
// diagnostics. Inputs, plans and image are only read; the builder is
// deterministic/idempotent and never modifies them.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "eh/eh_plans.h"
#include "loader/pe_image.h"

namespace age::engine::eh {

// EH structural/bookkeeping site kind. `ea` is a guest fact; `kind` is 06's
// semantic classification, never an ABI/ownership claim.
enum class EhEmitSiteKind : u8 {
    ProloguePushMinusOne,      // push -1
    ProloguePushHandler,       // push <registered handler>
    PrologueFs0Read,           // mov reg, fs:[0]
    ProloguePushSavedFsChain,  // push <reg> (old fs chain)
    PrologueSavedRegPush,      // non-callee-saved EH bookkeeping push
    PrologueNodeLea,           // lea reg, [ebp+node]
    PrologueFs0Write,          // mov fs:[0], reg
    PrologueEspCapture,        // mov [ebp+disp], esp
    EpilogueNodeRead,          // mov reg, [ebp+node]
    EpilogueFs0Restore,        // mov fs:[0], reg (epilogue restore)
    EpilogueSavedRegPop,       // pop paired with PrologueSavedRegPush
    PrologueFrameSizePush,     // prolog3/prolog4 push frame_size
    PrologueHandlerMov,        // prolog3 mov eax, handler
    PrologueScopeTablePush,    // prolog4/inline push scope_table
    PrologueHelperCall,        // call fs-registration helper
    EpilogueHelperCall,        // call fs-restore helper
};

// What 03 is allowed to do with a site. Only ExpandFrame synthesizes a frame
// setup/teardown; it is never a normal call and never a plain skip.
enum class EhEmitAction : u8 {
    KeepNormal,          // keep as ordinary frame memory/code
    DropStructure,       // pure EH registration/bookkeeping; do not emit
    ExpandFrame,         // helper call: synthesize equivalent frame setup/teardown
    Omit,                // owner handler/funclet/filter; normal entry is an error
    TerminateStub,       // if fed as a function body: replace with terminate stub
    KeepCleanupFragment, // SEH4 filter==0 cleanup: keep if normally reachable
};

struct EhEmitSite {
    guest_ea ea = 0;  // instruction start EA (guest fact)
    EhEmitSiteKind kind = EhEmitSiteKind::PrologueFs0Read;
    EhEmitAction action = EhEmitAction::DropStructure;
};

// Frame slot disposition. StateSlot is KeepNormal; RegistrationNode/SavedEsp
// are DropStructure (Stage 0 does not initialize them or put them on the fs
// chain).
struct EhEmitSlot {
    std::int32_t ebp_disp = 0;
    enum class Kind : u8 { StateSlot, RegistrationNode, SavedEsp } kind =
        EhEmitSlot::Kind::RegistrationNode;
    EhEmitAction action = EhEmitAction::DropStructure;
};

// One C++ EH funclet (unwind action or HandlerType address of handler). Exit
// facts are copied from the input EhFunctionPlan::funclets (already computed by
// 06-M1c-2); this builder does not re-analyze them. `ret_ea` is the handler's
// exit, never a normal return.
struct EhEmitFunclet {
    guest_ea ea = 0;
    FuncletKind kind = FuncletKind::Handler;
    FuncletExit exit_kind = FuncletExit::Unknown;
    guest_ea ret_ea = 0;
    guest_ea continuation_ea = 0;
    bool omit_in_owner = true;
    bool terminate_if_entry = true;
};

// One C++ EH owner's Stage 0 emit plan; same length/order as
// EhPlanManifest::functions.
struct EhEmitPlan {
    // Identity copied from the input plan. The anchor is a registration anchor,
    // NOT a function entry.
    guest_ea owner_candidate_anchor_ea = 0;
    guest_ea funcinfo_ea = 0;
    EhPatternKind registration_kind = EhPatternKind::CppEhStandardPrologue;
    EhPlanFunctionRole role = EhPlanFunctionRole::CxxUnknown;

    // Caller-supplied entry binding (06 never discovers the entry).
    bool entry_bound = false;
    guest_ea function_entry_ea = 0;

    // True only when the data is complete enough to hand to 03. Diagnostics
    // explain every incomplete decision; 03 must reject `complete == false`.
    bool complete = false;
    std::vector<std::string> diagnostics;  // sorted, deduplicated

    // Epilogue facts (new in the emit plan; existing plans are unchanged).
    bool has_epilogue = false;
    guest_ea epilogue_ea = 0;         // inline fs restore write site
    guest_ea epilogue_helper_ea = 0;  // 0 = inline restore

    // State slot byte fact from 06-M1c-2; always kept as ordinary frame memory.
    bool state_slot_known = false;
    std::int32_t state_slot_ebp_disp = 0;

    // Handler glue: not an entry and not a funclet.
    guest_ea registered_handler_ea = 0;
    guest_ea handler_stub_ea = 0;
    bool handler_stub_not_generated = true;
    bool handler_stub_terminate_if_entry = true;

    std::vector<EhEmitSite> sites;      // prologue/epilogue Drop/Expand sites
    std::vector<EhEmitSlot> slots;      // StateSlot Keep + node/SavedEsp Drop
    std::vector<EhEmitFunclet> funclets;  // copied from input plan
};

// SEH4 scope-record Stage 0 disposition.
enum class EhEmitScopeDisposition : u8 {
    CleanupCodeKeepIfNormalReachable,  // FilterFunc == 0: drop the record, keep cleanup code
    FilteredTerminate,                 // FilterFunc != 0: filter/handler not generated
};

struct Seh4EmitScope {
    u32 index = 0;
    guest_ea record_ea = 0;
    Seh4ScopeKind kind = Seh4ScopeKind::Cleanup;
    guest_ea filter_ea = 0;
    guest_ea handler_ea = 0;
    EhEmitScopeDisposition disposition =
        EhEmitScopeDisposition::CleanupCodeKeepIfNormalReachable;
};

// One SEH4 frame's Stage 0 emit plan; same length/order as
// EhPlanManifest::seh4_frames.
struct Seh4EmitPlan {
    guest_ea frame_anchor_ea = 0;  // recognition anchor, NOT an entry
    Seh4ScopeFrameKind frame_kind = Seh4ScopeFrameKind::PrologueHelper;
    guest_ea scope_table_ea = 0;
    guest_ea shared_handler_ea = 0;  // shared handler is not an entry
    guest_ea prolog_helper_ea = 0;

    bool entry_bound = false;
    guest_ea function_entry_ea = 0;
    bool complete = false;
    std::vector<std::string> diagnostics;  // sorted, deduplicated

    bool frame_size_known = false;  // prolog4 push frame_size immediate
    u32 frame_size = 0;
    bool drop_scope_table = true;
    bool shared_handler_terminate_if_entry = true;

    bool has_epilogue = false;
    guest_ea epilogue_ea = 0;         // epilog4 helper call site
    guest_ea epilogue_helper_ea = 0;

    std::vector<EhEmitSite> sites;  // prologue/epilogue helper calls + pushes
    std::vector<Seh4EmitScope> scopes;
};

// The two families stay separate; never merged or deduplicated across them.
struct EhEmitManifest {
    std::vector<EhEmitPlan> functions;      // one-to-one with plans.functions
    std::vector<Seh4EmitPlan> seh4_frames;  // one-to-one with plans.seh4_frames
};

// Explicit inputs. Windows are never recovered from 03 extent automatically.
struct EhEmitOwnerInput {
    guest_ea owner_candidate_anchor_ea = 0;
    guest_ea function_entry_ea = 0;
    std::span<const EhPlanCodeWindow> normal_windows;
};

struct EhEmitSeh4Input {
    guest_ea frame_anchor_ea = 0;
    guest_ea function_entry_ea = 0;
    std::span<const EhPlanCodeWindow> normal_windows;
};

struct EhEmitInputs {
    // fs0 inventory / helper facts. Null means the plan cannot be complete.
    const EhRecognitionManifest* recognition = nullptr;
    std::span<const EhEmitOwnerInput> cxx_inputs;
    std::span<const EhEmitSeh4Input> seh4_inputs;
};

// Build the Stage 0 emit-plan manifest from an existing 06 plan manifest.
//
// The input plans must already have been built by `build_eh_plan_metadata` and
// (for C++ standard frames) have had `apply_eh_plan_code_facts` fill the state
// slot / handler-exit fields. This function does not recompute those facts.
//
// Hard errors (return false, clear `*out`, set `*error`): null `out`; duplicate
// plan/input anchor within a family; input anchor not in the matching vector
// (including a family mismatch); invalid normal window (begin >= end, not
// inside one executable raw-backed section, decode failure, instruction
// crossing a window end, original window begin not on a merged-decode
// instruction boundary); a window containing a known funclet/handler/action/
// filter/cleanup-handler EA; the same function entry bound to both families;
// a derived Drop/Expand site outside the windows or not on a window instruction
// boundary; a state-write EA covered by a Drop/Expand site; a Drop site equal
// to the bound function entry (except the documented SEH4 prolog4 entry
// sequence).
//
// Per-plan incomplete (return true, plan retained, `complete == false` + named
// diagnostics): unsupported prologue/frame kind, state slot unavailable,
// missing/ambiguous recognition evidence, missing/ambiguous epilogue, unexpected
// epilogue pop, unclassified fs:[0] access, missing windows, entry unbound.
//
// Output order equals input plan order; diagnostics are sorted/deduplicated;
// two calls with the same inputs produce identical fields (idempotent).
// `inputs`, `plans` and `image` are read-only.
bool build_eh_emit_manifest(const loader::PeImage& image,
                            const EhPlanManifest& plans,
                            const EhEmitInputs& inputs,
                            EhEmitManifest* out, std::string* error);

}  // namespace age::engine::eh
