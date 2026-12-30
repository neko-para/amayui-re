// Module 02: generic ABI inference over interface evidence and data policy.
//
// This is a build-time analysis library only. It converts 03 AbiFacts to
// AbiEvidence (abi_evidence_from_facts), runs one generic constraint-based
// inference (infer_guest_abi), and exposes the shared product adapter
// (infer_generic_abi_from_facts) plus the shared CFG-frame policy
// (make_shared_cfg_abi_policy). It does not decode guest bytes, discover
// functions/extents, build a CFG/SSA, analyze flags, emit code, or create a
// function table entry.
//
// The result is BODY-ONLY INFERRED (design 02 §2.4.3 step 6's body-only
// "inferred" class, not "confirmed"): it comes only from the AbiFacts
// evidence, has no call-site/prototype/interface corroboration, and the
// GuestAbi model has no Confidence/ParamSource/Evidence fields. Callers must
// not treat this output as a confirmed ABI or as a complete ABI.
//
// The policy is pure data: an ordered list of generic constraints (with
// diagnostic prose attached) plus the return contract and the ECX role. It
// contains no function scope, function name, EA, or byte pattern. There is no
// per-shape inference logic and no ABI-name branch in the generic algorithm.
//
// Function names and export names are never ABI sources. function_ea is used
// only for the diagnostic fn_ea and the reserved-0 identity check.
//
// Diagnostics: shared age/contracts/diagnostic.h, phase="analyze",
// code="gen.abi_missing", fn_ea=function_ea, with form/reason identifying the
// failed precondition. On false, *out is left completely unchanged (no
// half-built ABI) and *diagnostic (when non-null) is filled. On success, *out
// is replaced and *diagnostic is left untouched. A null `out` is rejected
// defensively in the same style as the other analysis libraries (the
// diagnostic still names function_ea).
#pragma once

#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "analysis/abi_facts.h"

namespace age::engine::abi {

// One generic ABI inference over interface evidence and data policy.
//
// The shared algorithm derives params/this/ret/cleanup/ret_imm/this_unused/
// writes/normal_ret_count from the evidence; it never dispatches on a scope,
// an ABI name, a capability profile, a function name/EA, or guest bytes.
//
// The policy is pure data: an ordered list of generic constraints (with
// diagnostic prose attached) plus the return contract and the ECX role. It
// contains no function scope, function name, EA, or byte pattern. There is no
// per-shape inference logic and no ABI-name branch in the generic algorithm.
//
// Stack-argument geometry follows design 02 §2.4.3. Each distinct StackArgRead
// becomes an I32 stack parameter in ascending address order; a
// written-before-read slot is still a read (the write is parameter
// assignment), so it is not dropped. Location::stack_off is its real EBP
// displacement relative to the first stack-argument slot framed by the stack
// base model (standard EBP frame: arg0 = [ebp+8]), so read-slot holes are
// preserved instead of being compacted to i*4. ret_imm is authoritative for
// cleanup (owner Callee when non-zero, else Caller; cleanup.ret_imm_bytes is
// the unique normal-return ret imm). It is NOT required to equal the read
// span, and holes implied by ret_imm are never filled with synthetic
// parameters; conflicting ret imm values fail with facts_ret_imm_bytes. A read
// below arg0 or an unframed stack base model for a stack-argument read is
// rejected rather than guessed (facts_stack_arg_slots /
// facts_stack_base_model).

enum class EcxRole : u8 {
    NotAParameter,
    RegisterParameter,  // single-ECX equivalence class: normal param, is_this=false
    ThisParameter,      // this is params[0] with is_this=true and this_loc=ECX
};

// F2a: how the per-binding ECX role is selected. AutoFromFacts uses the shared
// facts selector below (entry_live_in {} -> NotAParameter, {ECX} ->
// ThisParameter, any other non-empty set -> facts_ecx_role failure); Fixed
// uses the caller-supplied role and is the explicit fastcall/test policy.
// RegisterParameter is never selected automatically. There is no per-function
// policy and no EA/name/byte selector.
enum class EcxRolePolicy : u8 {
    AutoFromFacts = 0,
    Fixed,
};

// Select the ECX role from interface facts only. `{}` -> NotAParameter;
// `{ECX}` -> ThisParameter; any other non-empty entry_live_in fails closed
// with code gen.abi_missing, form facts_ecx_role. On false *role is untouched.
[[nodiscard]] bool select_ecx_role_from_facts(const codegen::AbiFacts& facts,
                                              guest_ea function_ea,
                                              EcxRole* role,
                                              Diagnostic* diagnostic);

// Interface evidence. The first group is the ABI interface evidence; the
// second group carries body-shape gate evidence kept for generic policy
// checks. The second group never influences the inferred GuestAbi fields.
struct AbiEvidence {
    codegen::StackBaseModel stack_base_model = codegen::StackBaseModel::Unknown;
    bool frame_known = false;
    RegSet entry_live_in;
    RegSet exit_writes;
    std::vector<codegen::NormalReturn> normal_returns;
    std::vector<codegen::StackArgRead> stack_arg_reads;
    std::vector<guest_ea> arg_address_taken;
    std::vector<codegen::SavedRestored> saved_restored;
    // Diagnostic/shape marker, NOT a shared CFG ABI policy gate. True means
    // the stack-slot reaching-definitions analysis could not prove
    // completeness (or was not run); it is carried through for diagnostics
    // and manifest/skeleton marking. Default true so evidence copied from an
    // unanalyzed/default AbiFacts cannot claim completeness.
    bool stack_slot_analysis_unknown = true;

    // Body-shape gate evidence (does not select or derive ABI data).
    std::vector<codegen::MemoryRead> memory_reads;
    std::vector<codegen::MemoryWrite> memory_writes;
    codegen::FlagsMask flags_read = 0;
};

// One generic constraint over AbiEvidence. `reason` (and `messages`, for the
// multi-failure checks) are diagnostic templates; `{count}` and `{ret_imm}`
// are substituted by the generic evaluator. Only the fields documented for
// `kind` are read.
struct AbiInferenceCheck {
    enum class Kind : u8 {
        FrameKnown,
        StackBaseModel,
        StackBaseModelIn,
        EntryLiveInEmpty,
        EntryLiveInEquals,
        ArgAddressTakenEmpty,
        StackArgReadsCount,
        StackArgPlainReads,
        StackArgSlotSets,
        StackArgReadBeforeWriteAtLeast,
        NormalReturnCount,
        NormalReturnNoTailJump,
        NormalReturnRetImm,
        // Per-return composite: for each normal return check tail_jump first
        // (reason), then ret_imm_bytes (messages[0], supports {ret_imm}).
        NormalReturnShape,
        ExitWritesContains,
        ExitWritesAllowedMask,
        SavedRestoredEmpty,
        SavedRestoredValid,
        MemoryReadsCount,
        MemoryReadsValid,
        MemoryWritesCount,
        MemoryWritesValid,
        MemoryReadsWritesEmpty,
        FlagsReadZero,
    };

    Kind kind = Kind::FrameKnown;
    std::string reason;
    // SavedRestoredValid: {bad register, no restore site, listed in
    // exit_writes, duplicate, too many}. StackArgPlainReads with
    // reject_duplicate_read_before_write: {duplicate read-before-write}.
    // NormalReturnShape: {per-return ret_imm message}; `reason` is the
    // per-return tail-jump message.
    std::vector<std::string> messages;

    // Generic parameters (only the fields for `kind` are read).
    u16 min_count = 0;
    u16 max_count = 0;
    codegen::StackBaseModel stack_base_model = codegen::StackBaseModel::Unknown;
    // StackBaseModelIn: accepted frame models (data only; EbpFrame and/or
    // proven NoStackAccess). StackBaseModel reads only stack_base_model above.
    std::vector<codegen::StackBaseModel> stack_base_models;
    RegSet regs;
    u16 ret_imm_bytes = 0;
    bool allow_written_before_read = false;
    bool require_disp = false;
    bool reject_duplicate_read_before_write = false;
    u16 disp = 0;
    // Accepted sorted stack-slot displacement lists (e.g. {{8,12}} means the
    // exactly-two-read [ebp+8]/[ebp+0Ch] layout in any source order).
    std::vector<std::vector<u16>> slot_sets;
    Reg required_base = Reg::NONE;
    bool require_non_none_base = false;
    u8 width_bits = 32;

    // SavedRestoredValid: the default accepts the two ESI/EDI slots with at
    // most two entries. The shared policy can widen this to the x86
    // callee-saved set EBX/ESI/EDI and max_saved_count 3. Data only.
    RegSet saved_allowed = RegSet::of(Reg::ESI).with(Reg::EDI);
    u8 max_saved_count = 2;
};

// Data policy for infer_guest_abi. `checks` are evaluated in order and the
// first violation fails the inference; `ret` is stamped into the result;
// `ecx_role` describes whether ECX is ignored, a normal register parameter,
// or the this pointer. Cleanup owner/ret_imm/unique_ret/normal_ret_count and
// writes are derived generically from the evidence: owner is Caller for
// ret_imm==0 else Callee, ret_imm is the evidence return immediate
// (authoritative for cleanup; it is not cross-checked against the read span,
// and conflicting return immediates fail), normal_ret_count is the
// normal-return count, unique_ret records that all return immediates agree,
// and writes copies exit_writes (the checked saved/restored registers are
// already absent from the facts exit_writes).
struct AbiInferencePolicy {
    std::vector<AbiInferenceCheck> checks;
    ReturnDesc ret;
    EcxRole ecx_role = EcxRole::NotAParameter;
};

// Structured failure. The facts adapter turns this into the existing
// Diagnostic (phase=analyze, code=gen.abi_missing, fn_ea from the caller).
struct AbiInferenceError {
    std::string form;
    std::string reason;
};

// Generic evidence + data policy -> GuestAbi. On failure *out is untouched
// and *error (when non-null) is filled; on success *error is left untouched.
// This function has no scope/name/EA/byte input and no ABI-name branch.
// Stack parameters use the design 02 §2.4.3 geometry described above:
// Location::stack_off is the real EBP displacement relative to arg0 (holes
// preserved, written-before-read reads included). ret_imm is authoritative
// for cleanup; it is not cross-checked against the read span, and multiple
// conflicting ret imm values fail with facts_ret_imm_bytes.
[[nodiscard]] bool infer_guest_abi(const AbiEvidence& evidence,
                                   const AbiInferencePolicy& policy,
                                   GuestAbi* out, AbiInferenceError* error);

// Shared policy data for the generic CFG path (P5). It performs no per-target
// count/slot/return-immediate assertions: stack parameters (their stack_off
// taken from the real EBP displacements relative to [ebp+8], so read-slot
// holes are preserved and written-before-read reads are included), the
// cleanup ret_imm/normal_ret_count/unique_ret and writes are all derived from
// AbiEvidence by infer_guest_abi; ret imm is authoritative for cleanup and is
// not cross-checked against the read span. The checks only state generic
// interface invariants: a known frame model (standard/EH EBP frame or proven
// no-stack frameless leaf; stack_arg_reads still require EbpFrame), ECX role
// according to the caller's interface evidence, plain 32-bit stack-argument
// reads (writes are parameter assignment), no address-taken arguments, no
// tail-jump return (unless allow_tail_jump is set), EAX in the exit-write set
// (I32/EAX return contract), and saved/restored callee-saved registers from
// the EBX/ESI/EDI set. AbiEvidence.stack_slot_analysis_unknown is carried as a
// diagnostic/shape marker only and is NOT a policy gate. There is no scope,
// ABI name, function EA or byte selector here.
[[nodiscard]] AbiInferencePolicy make_shared_cfg_abi_policy(
    EcxRole ecx_role, bool allow_tail_jump = false);

// 02-product-binding generic facts adapter (design-02-bind §5.1/§5.2).
//
// Purely structural mapping from 03 AbiFacts to the interface evidence above.
// It copies the frame/ABI evidence fields (stack_base_model, frame_known =
// !frame_unknown, entry_live_in, exit_writes, normal_returns, stack_arg_reads,
// arg_address_taken, saved_restored, stack_slot_analysis_unknown) and the
// legacy gate fields (memory_reads, memory_writes, flags_read) verbatim. The
// stack_slot_analysis_unknown copy is a diagnostic/shape marker, not a policy
// gate. It
// does NOT copy facts.call_sites,
// frame_local_aliases, return_outputs or eh_region (none of those is ABI
// evidence in this slice), never merges call_sites[].caller_saved_writes into
// exit_writes, and never branches on facts.scope, an EA, or a function name.
// (infer_generic_abi_from_facts separately consults facts.return_outputs for
// the call-result EAX workaround; the evidence mapping itself still omits it.)
AbiEvidence abi_evidence_from_facts(const codegen::AbiFacts& facts);

// Generic product build-time adapter: facts -> abi_evidence_from_facts ->
// infer_guest_abi(evidence, make_shared_cfg_abi_policy(ecx_role), ...). There
// is no scope/EA/name/byte selector here and it never touches FunctionTable.
// This overload uses an explicit fixed ECX role (tests/explicit fastcall). On
// failure *out is left completely unchanged and *diagnostic (when non-null) is
// the existing Diagnostic shape: phase="analyze", code="gen.abi_missing",
// fn_ea=function_ea. On success *out is replaced and *diagnostic is untouched.
// A null *out or function_ea == 0 is rejected defensively in the same shape.
// When allow_tail_jump is true, a direct tail-jump return is treated as an
// I32/EAX return by the project convention (EAX is added to the inferred
// exit-write set); this is the product-binding bridge for tail thunks whose
// target ABI is not yet modeled. Independently, when exit_writes lacks EAX
// but every normal return has a fully defined CallResult EAX return_output,
// EAX is temporarily treated as an exit write for the shared policy and the
// inferred writes are then restored to the canonical facts.exit_writes.
[[nodiscard]] bool infer_generic_abi_from_facts(
    const codegen::AbiFacts& facts, guest_ea function_ea, EcxRole ecx_role,
    GuestAbi* out, Diagnostic* diagnostic, bool allow_tail_jump = false);

// Policy entry shared by product binding and probes. With
// EcxRolePolicy::AutoFromFacts the role is chosen per function by
// select_ecx_role_from_facts; a facts_ecx_role failure leaves *out untouched.
// With EcxRolePolicy::Fixed, `fixed_role` is used unchanged.
[[nodiscard]] bool infer_generic_abi_from_facts(
    const codegen::AbiFacts& facts, guest_ea function_ea, EcxRolePolicy policy,
    EcxRole fixed_role, GuestAbi* out, Diagnostic* diagnostic,
    bool allow_tail_jump = false);

}  // namespace age::engine::abi
