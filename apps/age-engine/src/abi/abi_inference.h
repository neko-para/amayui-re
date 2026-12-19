// Module 02 slice 02-1: minimal leaf ABI inference for the first vertical
// slice, from the module 03 S1b AbiFacts machine facts.
//
// This is a build-time analysis library only. It consumes the explicit V1
// AbiFacts subset (src/codegen/abi_facts.h) produced by 03's
// analyze_leaf_facts and produces the minimal canonical GuestAbi that the
// first vertical slice's leaf path can represent. It does not decode guest bytes, discover
// functions/extents, build a CFG/SSA, analyze flags, emit code, or create a
// function table entry.
//
// The result is BODY-ONLY INFERRED (design 02 §2.4.3 step 6's body-only
// "inferred" class, not "confirmed"): it comes only from the V1 AbiFacts
// subset, has no call-site/prototype/interface corroboration, and the
// GuestAbi model in this slice has no Confidence/ParamSource/Evidence fields.
// Callers must not treat this output as a confirmed ABI or as a complete ABI;
// it is only the straight-line leaf subset of this slice described below.
//
// Scope (closed; every precondition is checked against the facts, never
// guessed):
//   - function_ea != 0 (0 is the reserved null guest_fn32; the same invalid
//     identity defense as 03/FunctionTable);
//   - facts.scope == AbiFactsScope::V1StraightLineLeaf;
//   - facts.frame_unknown == false and
//     facts.stack_base_model == StackBaseModel::NoStackAccess;
//   - facts.stack_arg_reads and facts.arg_address_taken are empty;
//   - facts.entry_live_in is empty (no ECX/EDX/other register parameters;
//     EBP is never a parameter here);
//   - facts.normal_returns has exactly one entry, tail_jump == false, and
//     ret_imm_bytes == 0. A non-zero ret imm only proves the callee pops N
//     bytes; this slice has no stack_arg_bytes/stack_arg_reads facts to
//     cross-check the callee-cleanup stack parameters required by design 02
//     §2.4.3, so it rejects rather than guessing a Callee cleanup or a
//     stack_bytes_conflict;
//   - facts.exit_writes contains EAX (the slice's I32/EAX return marker).
// Anything else is a Diagnostic; no partial or defaulted ABI is produced.
//
// Inferred GuestAbi (id left at kUnknownAbi == 0; FunctionTable allocates it):
//   arg_area_mode = Direct, this_loc = Location{} (Kind::None),
//   this_unused = true, params_count = 0, params empty,
//   ret = {kind=I32, value_cls=I32, regs={EAX}, width_bits=32},
//   cleanup = {owner=Caller, ret_imm_bytes=0, unique_ret=true,
//              normal_ret_count=1} (non-zero ret imm is rejected above),
//   writes = facts.exit_writes (copied verbatim, including non-EAX GPRs).
// No parameters are inferred: stack parameters need stack_arg_reads/frame
// facts this slice cannot validate, and register parameters are explicitly
// out of scope. EDX/other GPR writes are recorded in `writes` but do not
// imply an I64/other return; the return is always I32/EAX.
//
// Not treated as facts: the AbiFacts fields this V1 subset deliberately does
// not declare/analyze (saved_restored, call_sites, tail_targets,
// byval_copy_shape, frame_local_aliases, eh_region, flags_cross_call,
// address_taken, function_pointer_uses, NormalReturn's return-output location
// and definition source, and every frame model other than NoStackAccess).
// exit_writes is used only for the EAX-return existence check and as the
// `writes` set; it is not a complete return-output/definition-source fact.
// Function names and export names are never ABI sources. function_ea is used
// only for the diagnostic fn_ea and the reserved-0 identity check; any other
// function_ea does not change the rules or the inferred ABI.
//
// Diagnostics: shared age/contracts/diagnostic.h, phase="analyze",
// code="gen.abi_missing" (the only code this slice uses), fn_ea=function_ea,
// with form/reason identifying the failed precondition. On false, *out is
// left completely unchanged (no half-built ABI) and *diagnostic (when
// non-null) is filled. On success, *out is replaced and *diagnostic is left
// untouched. A null `out` is rejected defensively in the same style as the
// other analysis libraries (the diagnostic still names function_ea).
#pragma once

#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/abi_facts.h"

namespace age::engine::abi {

// P3: one generic ABI inference over interface evidence and data policy.
//
// The 12 infer_*_abi_from_facts entry points below are behavior-preserving
// compatibility wrappers over infer_guest_abi: each converts 03's AbiFacts to
// the interface evidence below, applies its legacy Function identity/scope
// defense in the wrapper (function scope is deliberately NOT policy data),
// then runs the same generic algorithm with one static data policy. That
// shared algorithm derives params/this/ret/cleanup/ret_imm/this_unused/writes/
// normal_ret_count from the evidence; it never dispatches on a scope, an ABI
// name, a capability profile, a function name/EA, or guest bytes.
//
// The policy is pure data: an ordered list of generic constraints (with the
// legacy diagnostic prose attached) plus the return contract and the ECX
// role. It contains no function scope, function name, EA, or byte pattern.
// A policy constraint list may differ per legacy shape (the old closed-scope
// rejection boundary and its diagnostic order are preserved verbatim), but
// there is no per-shape inference logic and no ABI-name branch in the generic
// algorithm.
//
// Stack-argument geometry follows design 02 §2.4.3. Each distinct
// read-before-write StackArgRead becomes an I32 stack parameter in ascending
// address order; Location::stack_off is its real EBP displacement relative to
// the first stack-argument slot framed by the stack base model (standard EBP
// frame: arg0 = [ebp+8]), so read-slot holes are preserved instead of being
// compacted to i*4. stack_arg_bytes = max_read_end - arg0_offset (each read
// end is its EBP displacement plus its width, rounded up to a 4-byte slot),
// not parameter_count * 4; a nonzero ret_imm must equal that span or the
// inference fails with facts_ret_imm_bytes. A read below arg0 or an unframed
// stack base model for a stack-argument read is rejected rather than guessed
// (facts_stack_arg_slots / facts_stack_base_model).

enum class EcxRole : u8 {
    NotAParameter,
    RegisterParameter,  // single-ECX equivalence class: normal param, is_this=false
    ThisParameter,      // this is params[0] with is_this=true and this_loc=ECX
};

// Interface evidence. The first group is the ABI interface evidence; the
// second group carries the legacy closed-scope body facts that the
// compatibility policies must still reject. The second group never
// influences the inferred GuestAbi fields.
struct AbiEvidence {
    codegen::StackBaseModel stack_base_model = codegen::StackBaseModel::Unknown;
    bool frame_known = false;
    RegSet entry_live_in;
    RegSet exit_writes;
    std::vector<codegen::NormalReturn> normal_returns;
    std::vector<codegen::StackArgRead> stack_arg_reads;
    std::vector<guest_ea> arg_address_taken;
    std::vector<codegen::SavedRestored> saved_restored;

    // Legacy closed-scope gate evidence (old body-shape rejection boundary
    // only; these do not select or derive ABI data).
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

    // SavedRestoredValid: the legacy wrappers accept the two ESI/EDI slots
    // with at most two entries. The shared policy can widen this to the x86
    // callee-saved set EBX/ESI/EDI and max_saved_count 3. Data only.
    RegSet saved_allowed = RegSet::of(Reg::ESI).with(Reg::EDI);
    u8 max_saved_count = 2;
};

// Data policy for infer_guest_abi. `checks` are evaluated in order and the
// first violation fails the inference; `ret` is stamped into the result;
// `ecx_role` describes whether ECX is ignored, a normal register parameter,
// or the this pointer. Cleanup owner/ret_imm/unique_ret/normal_ret_count and
// writes are derived generically from the evidence: owner is Caller for
// ret_imm==0 else Callee, ret_imm is the evidence return immediate (cross-
// checked against stack_arg_bytes, see infer_guest_abi), normal_ret_count is
// the normal-return count, unique_ret records that all return immediates
// agree, and writes copies exit_writes (the checked saved/restored registers
// are already absent from the facts exit_writes).
struct AbiInferencePolicy {
    std::vector<AbiInferenceCheck> checks;
    ReturnDesc ret;
    EcxRole ecx_role = EcxRole::NotAParameter;
};

// Structured failure. The compatibility wrappers turn this into the existing
// Diagnostic (phase=analyze, code=gen.abi_missing, fn_ea from the wrapper).
struct AbiInferenceError {
    std::string form;
    std::string reason;
};

// Generic evidence + data policy -> GuestAbi. On failure *out is untouched
// and *error (when non-null) is filled; on success *error is left untouched.
// This function has no scope/name/EA/byte input and no ABI-name branch.
// Stack parameters use the design 02 §2.4.3 geometry described above:
// Location::stack_off is the real EBP displacement relative to arg0 (holes
// preserved), stack_arg_bytes = max_read_end - arg0_offset, and a nonzero
// ret_imm that disagrees with stack_arg_bytes fails with facts_ret_imm_bytes.
[[nodiscard]] bool infer_guest_abi(const AbiEvidence& evidence,
                                   const AbiInferencePolicy& policy,
                                   GuestAbi* out, AbiInferenceError* error);

// Shared policy data for the generic EBP-frame CFG path (P5). It performs no
// per-target count/slot/return-immediate assertions: stack parameters (their
// stack_off taken from the real EBP displacements relative to [ebp+8], so
// read-slot holes are preserved), the cleanup ret_imm/normal_ret_count/
// unique_ret and writes are all derived from AbiEvidence by infer_guest_abi;
// stack_arg_bytes = max_read_end - arg0_offset is used to cross-check a
// nonzero ret_imm. The checks only state generic interface invariants: a
// known EBP frame, ECX role according to the caller's interface evidence,
// plain 32-bit stack-argument reads, no address-taken arguments, no tail-jump
// return, EAX in the exit-write set (I32/EAX return contract), and
// saved/restored callee-saved registers from the EBX/ESI/EDI set. There is no
// scope, ABI name, function EA or byte selector here.
[[nodiscard]] AbiInferencePolicy make_shared_cfg_abi_policy(EcxRole ecx_role);

// 02-product-binding generic facts adapter (design-02-bind §5.1/§5.2).
//
// Purely structural mapping from 03 AbiFacts to the interface evidence above.
// It copies the frame/ABI evidence fields (stack_base_model, frame_known =
// !frame_unknown, entry_live_in, exit_writes, normal_returns, stack_arg_reads,
// arg_address_taken, saved_restored) and the legacy gate fields (memory_reads,
// memory_writes, flags_read) verbatim. It does NOT copy facts.call_sites,
// frame_local_aliases, return_outputs or eh_region (none of those is ABI
// evidence in this slice), never merges call_sites[].caller_saved_writes into
// exit_writes, and never branches on facts.scope, an EA, or a function name.
AbiEvidence abi_evidence_from_facts(const codegen::AbiFacts& facts);

// Generic product build-time adapter: facts -> abi_evidence_from_facts ->
// infer_guest_abi(evidence, make_shared_cfg_abi_policy(ecx_role), ...). There
// is no scope/EA/name/byte selector here and it never touches FunctionTable.
// On failure *out is left completely unchanged and *diagnostic (when non-null)
// is the existing Diagnostic shape: phase="analyze", code="gen.abi_missing",
// fn_ea=function_ea. On success *out is replaced and *diagnostic is untouched.
// A null *out or function_ea == 0 is rejected defensively in the same shape.
[[nodiscard]] bool infer_generic_abi_from_facts(
    const codegen::AbiFacts& facts, guest_ea function_ea, EcxRole ecx_role,
    GuestAbi* out, Diagnostic* diagnostic);

// Infer the minimal leaf GuestAbi (the first vertical slice's minimal ABI
// shape) from 03's straight-line leaf AbiFacts.
// See the header comment for the closed precondition table, the inferred
// fields, the diagnostic shape, and the failure/success output semantics.
bool infer_leaf_abi_from_facts(const codegen::AbiFacts& facts, guest_ea function_ea,
                       GuestAbi* out, Diagnostic* diagnostic);

// Probe-only V2 simple-frame ABI inference from 03's V2 AbiFacts.
//
// This is a separate, closed scope (V1 inference behavior is unchanged). It
// consumes only codegen::AbiFactsScope::V2SimpleFrameLeaf facts and infers a
// plain cdecl shape:
//   - stack_base_model == EbpFrame and frame_unknown == false;
//   - no entry live-ins (no ECX this / register parameters);
//   - exactly two stack-argument reads, both 32-bit, read-before-write, not
//     byval/object-field, EBP-relative at [ebp+8] and [ebp+0Ch];
//   - no arg_address_taken;
//   - a single plain normal return (ret_imm_bytes == 0 => Caller cleanup);
//   - exit_writes contains EAX (I32/EAX return marker).
// It infers GuestAbi with two I32 stack params in ascending address order
// (params[0].loc = Stack(off 0, size 4), params[1].loc = Stack(off 4, size 4),
// is_this = false), ArgAreaMode::Direct, this_unused = true, return
// I32/I32/{EAX}/32, Cleanup{Caller, 0, unique, count 1}, writes copied from
// facts.exit_writes (EAX and EDX for the probe target; EDX does not imply an
// I64 return). No host-lowering fields are invented; GuestAbi's V1 subset has
// no host type fields. The inference never selects an ABI by function name,
// EA, or bytes; function_ea is only the diagnostic identity and the reserved
// 0 check.
//
// Diagnostics: shared age/contracts/diagnostic.h, phase="analyze",
// code="gen.abi_missing", form naming the violated precondition, fn_ea =
// function_ea. On false *out is untouched; on success *out is replaced and
// *diagnostic is untouched.
bool infer_v2_simple_frame_abi_from_facts(const codegen::AbiFacts& facts,
                                          guest_ea function_ea, GuestAbi* out,
                                          Diagnostic* diagnostic);

// Probe-only V2 memory simple-frame ABI inference (1 or 2 I32 stack
// parameters, from AbiFactsScope::V2MemoryLeaf).
//
// This is a distinct closed scope: it consumes only V2MemoryLeaf facts and
// applies the same strict stack-argument/frame/return preconditions (standard
// EBP frame, no entry live-ins, no arg_address_taken, plain 32-bit
// EBP-relative stack-argument reads at [ebp+8] and/or [ebp+0Ch], one plain
// normal return with ret_imm_bytes == 0, exit_writes contains EAX). The
// parameter count follows the analyzed reads: one read at [ebp+8] yields one
// I32 stack parameter at Stack(0, size 4); reads at both [ebp+8] and
// [ebp+0Ch] (in either order) yield two I32 stack params at Stack(0/4, size
// 4). A lone [ebp+0Ch] read is rejected. ArgAreaMode::Direct, this_unused,
// return I32/I32/{EAX}/32, Cleanup{Caller, 0}, and writes copied from
// facts.exit_writes. General guest memory reads (32-bit or the 8-bit movzx
// byte read) are not parameters and do not change the inferred ABI. The V2
// simple-frame inference above stays fixed at exactly two parameters. This is
// NOT a general ABI inference and not product discovery; function
// name/EA/bytes never select the ABI.
bool infer_v2_memory_abi_from_facts(const codegen::AbiFacts& facts,
                                    guest_ea function_ea, GuestAbi* out,
                                    Diagnostic* diagnostic);

// Probe-only V2 flag straight-line ABI inference (two I32 stack parameters,
// I32/EAX, one normal return), from AbiFactsScope::V2FlagLeaf.
//
// Closed preconditions: standard EBP frame, no entry live-ins, no
// arg_address_taken, exactly two plain 32-bit EBP-relative stack-argument
// reads at [ebp+8] and [ebp+0Ch] (any order), one plain normal return
// (tail_jump=false, ret_imm_bytes=0 -> Caller cleanup), and exit_writes
// contains EAX. Flags are NOT parameters and NOT a return value: flags_read/
// flags_written never affect the inferred ABI. The result is exactly two I32
// stack params at Stack(0/4), ArgAreaMode::Direct, this_unused=true, Return
// I32/I32/{EAX}/32, Cleanup{Caller,0,unique,1}, and writes copied from
// facts.exit_writes (the probe target is EAX/ECX/EDX). Function name/EA/bytes
// never select the ABI. Diagnostics: phase="analyze",
// code="gen.abi_missing", form names the failed precondition; on failure *out
// is untouched, on success *diagnostic is untouched.
bool infer_v2_flag_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, GuestAbi* out,
                                  Diagnostic* diagnostic);

// Probe-only V2 memory+shift straight-line ABI inference (one I32 stack
// parameter, I32/EAX return, one normal return), from
// AbiFactsScope::V2ShiftLeaf.
//
// Closed preconditions, all derived only from facts: standard EBP frame, no
// entry live-ins (this_unused; no register parameters), no arg_address_taken,
// exactly one plain 32-bit read-before-write EBP stack-argument read at
// [ebp+8] (params[0].loc = Stack(off 0, size 4)), exactly one normal return
// (tail_jump=false, plain ret), and exit_writes contains EAX. shl/or flag
// facts are not parameters and not a return value: flags_read/flags_written
// never affect the inferred ABI. The result is one I32 stack param,
// ArgAreaMode::Direct, this_unused=true, Return I32/I32/{EAX}/32,
// Cleanup{Caller,0,unique,1}, writes copied from facts.exit_writes. Function
// name/EA/bytes never select the ABI (function_ea is only the diagnostic
// identity and the reserved-0 check). Diagnostics: phase="analyze",
// code="gen.abi_missing", form names the failed precondition; on false *out is
// untouched, on success *diagnostic is untouched. This is probe-only, not
// product function discovery or general ABI inference.
bool infer_v2_shift_abi_from_facts(const codegen::AbiFacts& facts,
                                   guest_ea function_ea, GuestAbi* out,
                                   Diagnostic* diagnostic);

// Probe-only V2 FP leaf ABI inference (one I32 stack parameter, F64/ST0
// return, one normal return), from AbiFactsScope::V2FpLeaf.
//
// Closed preconditions, all derived only from facts: standard EBP frame
// (EbpFrame, frame_unknown=false), no entry live-ins (this_unused; no register
// parameters), no arg_address_taken, no saved/restored callee-saved registers,
// exactly one 32-bit read-before-write EBP stack-argument read at [ebp+8]
// (additional reads of the same [ebp+8] slot after the arg-slot write have
// written_before_read=true and are not parameter evidence), exactly one normal
// return (tail_jump=false, plain ret => Caller cleanup), flags_read==0, and
// exit_writes contains ST0 (the fld/ST0 return marker) and only the closed
// scope's allowed writes EAX/ECX/EDX/ST0 (no EBX/ESI/EDI/XMM/... clobbers).
// The result is one I32 stack param, ArgAreaMode::Direct, this_unused=true,
// ReturnDesc{kind=F64, value_cls=F64, regs={ST0}, width_bits=64},
// Cleanup{Caller,0,unique,1}, writes copied from facts.exit_writes (the target
// is EAX+ST0; the arg-slot write is a local, not guest memory). The guest
// ST0 return maps to host `double` at codegen time; this is the narrow
// probe-only mapping, not a complete x87/fenv model. function name/EA/bytes
// never select the ABI (function_ea is only the diagnostic identity and the
// reserved-0 check). Diagnostics: phase="analyze", code="gen.abi_missing",
// form names the failed precondition; on false *out is untouched, on success
// *diagnostic is untouched.
bool infer_v2_fp_abi_from_facts(const codegen::AbiFacts& facts,
                                guest_ea function_ea, GuestAbi* out,
                                Diagnostic* diagnostic);

// Probe-only V2 I64 straight-line ABI inference (one I32 stack parameter,
// I64/EDX:EAX return, one normal return), from AbiFactsScope::V2I64Leaf.
//
// Closed preconditions, all derived only from facts:
//   - standard EBP frame (EbpFrame, frame_unknown=false), no entry live-ins
//     (this_unused; no register parameters), no arg_address_taken;
//   - exactly one plain 32-bit read-before-write EBP stack-argument read at
//     [ebp+8] (params[0].loc = Stack(off 0, size 4));
//   - exactly one normal return, tail_jump=false and plain ret
//     (ret_imm_bytes == 0) => Caller cleanup, normal_ret_count=1, unique_ret;
//   - exit_writes contains EAX and EDX (the EDX:EAX / I64 return locations);
//   - every saved/restored callee-saved register (ESI/EDI) is NOT listed in
//     exit_writes and has at least one restore site.
// The result is one I32 stack param, ArgAreaMode::Direct, this_unused=true,
// ReturnDesc{kind=I64, value_cls=I64, regs={EAX,EDX}, width_bits=64},
// Cleanup{Caller,0,unique,1}, writes copied from facts.exit_writes. The
// function name/EA/bytes never select the ABI (function_ea is only the
// diagnostic identity and the reserved-0 check). Diagnostics:
// phase="analyze", code="gen.abi_missing", form names the failed
// precondition. On false *out is untouched; on success *out is replaced and
// *diagnostic is untouched. This is probe-only, not product function
// discovery or general ABI inference.
bool infer_v2_i64_abi_from_facts(const codegen::AbiFacts& facts,
                                 guest_ea function_ea, GuestAbi* out,
                                 Diagnostic* diagnostic);

// Probe-only V2 write/zeroing straight-line ABI inference (one I32 stack
// parameter, I32/EAX return, one normal return), from
// AbiFactsScope::V2WriteLeaf.
//
// Closed preconditions, all derived only from facts: standard EBP frame, no
// entry live-ins (this_unused; no register parameters), no arg_address_taken,
// exactly one plain 32-bit read-before-write EBP stack-argument read at
// [ebp+8] (params[0].loc = Stack(off 0, size 4)), exactly one normal return
// (tail_jump=false, plain ret), and exit_writes contains EAX. Guest memory
// writes (facts.memory_writes) are outputs of the body, not parameters or a
// return value, and do not change the inferred ABI; writes are copied from
// facts.exit_writes (the target is EAX+ECX). Function name/EA/bytes never
// select the ABI (function_ea is only the diagnostic identity and the
// reserved-0 check). Diagnostics: phase="analyze", code="gen.abi_missing",
// form names the failed precondition; on false *out is untouched, on success
// *diagnostic is untouched. This is probe-only, not product function discovery
// or general ABI inference.
bool infer_v2_write_abi_from_facts(const codegen::AbiFacts& facts,
                                   guest_ea function_ea, GuestAbi* out,
                                   Diagnostic* diagnostic);

// Probe-only V2 write/read (stdcall copy) straight-line ABI inference (two I32
// stack parameters, I32/EAX return, Callee cleanup with ret_imm_bytes 8), from
// AbiFactsScope::V2WriteReadLeaf.
//
// Closed preconditions, all derived only from facts: standard EBP frame, no
// entry live-ins (this_unused; no register parameters), no arg_address_taken,
// no saved/restored callee-saved registers, exactly two plain 32-bit
// read-before-write EBP stack-argument reads at [ebp+8] and [ebp+0Ch] (any
// order, sorted by address into params at Stack(0/4)), exactly one 32-bit
// memory read fact and one 32-bit memory write fact (they are body effects,
// not parameters or return values), exactly one normal return with
// ret_imm_bytes == 8 (the two I32 stack parameters occupy 8 bytes; a
// mismatching ret_imm is rejected rather than guessed), and exit_writes
// contains EAX and no callee-saved/other registers outside EAX/ECX/EDX. The
// result is 2x I32 stack params, ArgAreaMode::Direct, this_unused=true, Return
// I32/I32/{EAX}/32, Cleanup{owner=Callee, ret_imm_bytes=8, unique_ret=true,
// normal_ret_count=1}, and writes copied from facts.exit_writes. This is guest
// ABI/function-table metadata only: no guest stack operations are synthesized
// (there is no 05 stack). Function name/EA/bytes never select the ABI
// (function_ea is only the diagnostic identity and the reserved-0 check).
// Diagnostics: phase="analyze", code="gen.abi_missing", form names the failed
// precondition; on failure *out is untouched, on success *diagnostic is
// untouched. This is probe-only, not product function discovery or general ABI
// inference.
bool infer_v2_write_read_abi_from_facts(const codegen::AbiFacts& facts,
                                        guest_ea function_ea, GuestAbi* out,
                                        Diagnostic* diagnostic);

// Probe-only V2 thiscall straight-line ABI inference (ECX this + two I32 stack
// parameters, I32/EAX return, Callee cleanup with ret_imm_bytes 8), from
// AbiFactsScope::V2ThisLeaf.
//
// Closed preconditions, all derived only from facts: standard EBP frame
// (EbpFrame, frame_unknown=false); entry_live_in == {ECX} exactly (the
// incoming ECX this pointer; any other register parameter or EBX/ESI/EDI
// read-before-write is rejected); no arg_address_taken; no saved/restored
// callee-saved registers; exactly two plain 32-bit read-before-write
// EBP-relative stack-argument reads at [ebp+8]/[ebp+0Ch] (any order, sorted by
// address into params at Stack(0/4)); no general guest memory reads; exactly
// two 32-bit general guest memory write facts, both based on ECX; exactly one
// normal return with ret_imm_bytes == 8 (the two I32 stack parameters occupy 8
// bytes; a mismatching ret_imm is rejected rather than guessed); exit_writes
// contains EAX and no register outside EAX/ECX/EDX. The result is
// params_count=3: params[0] is I32/size 4 at Register ECX (width 32, size 4),
// is_this=true (the guest this in host canonical order), params[1]/params[2]
// are I32 at Stack(0/4) with index 1/2 and is_this=false. this_loc is also
// Register ECX (width 32, size 4) and this_unused=false. ArgAreaMode::Direct,
// Return I32/I32/{EAX}/32, Cleanup{owner=Callee, ret_imm_bytes=8,
// unique_ret=true, normal_ret_count=1}, and writes copied from
// facts.exit_writes (the target is EAX+EDX; ECX is read as this and not
// written). This is guest ABI/function-table metadata only: no guest stack
// operations are synthesized (there is no 05 stack). Host parameter order is
// base, params[0] this (guest ECX), then params[1]/params[2] stack
// parameters (design 02 §2.4.3). Function name/EA/bytes never select the ABI
// (function_ea is only the diagnostic identity and the reserved-0 check).
// Diagnostics: phase="analyze", code="gen.abi_missing", form names the failed
// precondition; on failure *out is untouched, on success *diagnostic is
// untouched. This is probe-only, not product function discovery or general ABI
// inference.
bool infer_v2_this_abi_from_facts(const codegen::AbiFacts& facts,
                                  guest_ea function_ea, GuestAbi* out,
                                  Diagnostic* diagnostic);

// Probe-only V2 single-ECX frameless CFG ABI inference (one Register ECX
// parameter, I32/EAX, one plain normal return), from
// AbiFactsScope::V2FastcallLeaf.
//
// This is the probe-only **single Register ECX parameter equivalence class**:
// a single-argument fastcall and a zero-stack-argument thiscall have identical
// behavior for this shape and are deliberately not distinguished. The
// inference does not claim to classify fastcall vs thiscall from facts and
// does not implement general call-site/method-slot classification (the corpus
// 0x4DCD50 two-register special case is a separate, unimplemented case).
//
// Closed preconditions, all derived only from facts: scope V2FastcallLeaf,
// frameless (frame_unknown=false, stack_base_model=NoStackAccess; no EBP
// frame), entry_live_in exactly {ECX} (the one Register ECX parameter; no
// other register parameters), no arg_address_taken, no stack_arg_reads, no
// guest memory reads/writes, no saved/restored callee-saved registers, exactly
// one normal return (tail_jump=false, ret_imm_bytes=0 => Caller cleanup), and
// exit_writes contains EAX and no register outside EAX/ECX/EDX. The result is
// params_count=1 with params[0] I32/size 4 at Register ECX (width 32, size 4,
// is_this=false), this_loc = Location{} (absent in the canonical result),
// this_unused=false (the target reads ECX), ArgAreaMode::Direct,
// ReturnDesc{kind=I32, value_cls=I32, regs={EAX}, width_bits=32},
// Cleanup{Caller,0,unique,1}, and writes copied from facts.exit_writes.
// this_loc and this_unused are metadata, not AbiKey fields: an equivalent
// zero-stack thiscall metadata form (informational this_loc Register ECX with
// the same single-ECX params) therefore shares the same AbiId. A 2-stack
// thiscall (e.g. 0x4D49E0) and a 2-stack stdcall (e.g. 0x4D1820) still have
// different AbiIds because their params/param locations differ. Function
// name/EA/bytes never select the ABI (function_ea is only the diagnostic
// identity and the reserved-0 check). Diagnostics: phase="analyze",
// code="gen.abi_missing", form names the failed precondition; on false *out is
// untouched, on success *diagnostic is untouched. This is probe-only, not
// product function discovery or general ABI inference.
bool infer_v2_fastcall_abi_from_facts(const codegen::AbiFacts& facts,
                                      guest_ea function_ea, GuestAbi* out,
                                      Diagnostic* diagnostic);

// Probe-only V3 CFG ABI inference (three I32 stack parameters, I32/EAX,
// two normal returns), from AbiFactsScope::V3CfgLeaf.
//
// Closed preconditions, all derived only from facts:
//   - standard EBP frame (EbFrame, frame_unknown=false), no entry live-ins
//     (this_unused; no register parameters), no arg_address_taken;
//   - exactly three plain 32-bit read-before-write EBP stack-argument reads
//     at [ebp+8]/[ebp+0Ch]/[ebp+10h] (any order; sorted by address into
//     params at Stack(0/4/8));
//   - exactly two normal returns, both tail_jump=false and plain ret
//     (ret_imm_bytes == 0) => Caller cleanup, normal_ret_count=2, unique_ret;
//   - exit_writes contains EAX (I32/EAX return);
//   - every saved/restored callee-saved register (ESI/EDI) is NOT listed in
//     exit_writes (a saved/restored register is not a callee clobber) and has
//     at least one restore site.
// The result is 3x I32 stack params, ArgAreaMode::Direct, this_unused=true,
// Return I32/I32/{EAX}/32, Cleanup{Caller,0,unique,2}, writes copied from
// facts.exit_writes. function name/EA/bytes never select the ABI. Diagnostics:
// phase="analyze", code="gen.abi_missing", form names the failed precondition.
// On false *out is untouched; on success *out is replaced and *diagnostic is
// untouched.
bool infer_v3_cfg_abi_from_facts(const codegen::AbiFacts& facts,
                                 guest_ea function_ea, GuestAbi* out,
                                 Diagnostic* diagnostic);

}  // namespace age::engine::abi
