// Module 03 slice S2a-2: T0 direct guest call -> typed host call.
//
// This is a build-time generator library only. It consumes:
//   - a caller 02 FunctionEntry + GuestAbi and the caller's guest code. The
//     entry may have one or more NormalBody ranges; `code` is the single
//     contiguous hull [entry.ea, entry.ea + code.size()) that must cover every
//     range (first.begin == entry.ea, last.end == entry.ea + code.size()).
//     Bytes between ranges are gap bytes: they stay inside `code` (the caller
//     must NOT pass gap-stripped bytes) but are never decoded or classified by
//     the shared CFG/analyzer/emitter, and never count as normal returns
//     (e.g. a handler ret in a gap is excluded). Branches/fallthrough may not
//     enter a gap; adjacent ranges may fall through when the bytes are
//     contiguous. Range contract failures are emit-phase
//     gen.layout_mismatch with form "function_range";
//   - the 02 FunctionTable (exact target lookup, per-entry ABI only);
//   - the canonical CallSiteFact list produced by analyze_function (call
//     planning uses only analysis.facts.call_sites through the unique
//     call_plan_resolver; the legacy derived DirectCallFact view is not read);
//   - the shared host ABI lowering and CfgEmitter.
// and emits include-free declaration/definition snippets for the caller, where
// an adjacent-argument `push` cluster + direct `call rel32` is emitted as
//   r_eax = age::engine::generated::lift_fn_<module>_<ea8>(base, <args...>);
// The host arguments follow the target GuestAbi.params order and take the
// pushed slot at param.loc.stack_off / 4 (args[0] = last push = guest stack
// slot 0). In-layout hole slots are pushed as surplus but ignored: they never
// reach the host call. The guest argument pushes and the immediate caller
// cleanup `add esp` are metadata only and emit no code (the host has no guest
// stack).
//
// Closed table (this slice is a probe-only first cut; it is NOT a claim that
// real T0 targets generally fit):
//   - caller and target GuestAbi: ArgAreaMode::Direct, no `this` parameter
//     (this_unused may be true or false; this_loc is not consulted), every
//     parameter I32 / size 4 / Stack(reg NONE, reg_hi NONE, width 32) /
//     is_this=false / index i, params_count == params.size(); declared
//     stack_off values are 4-byte aligned and strictly increasing /
//     non-overlapping in params order (holes are allowed; L is
//     max(stack_off + 4), 0 for no parameters, and L <= 0xFFFF), return
//     I32 / I32 / {EAX} / width_bits 32, cleanup owner in {Caller, Callee},
//     cleanup.unique_ret == true, cleanup.normal_ret_count == 1, and
//     cleanup.ret_imm_bytes == 0 for Caller or == L for Callee;
//   - target only: writes == {EAX}. This is deliberately tight: any real
//     callee that uses ECX/EDX as scratch is rejected. It forbids hidden
//     outputs (ECX/EDX results); 02 does not model caller-saved clobbers, so
//     this is not needed to keep caller registers intact;
//   - call site: fact.args.size() * 4 == target L (the adjacent push cluster
//     must cover the declared layout span including in-layout holes; pushes
//     beyond L are rejected). Every pushed GPR, including surplus slots, is
//     EAX/ECX/EDX. Host arguments are taken in target params order from
//     fact.args[stack_off / 4]; surplus slots are ignored. The target owner
//     decides cleanup: Caller requires the immediate add esp,L after the call
//     (L == 0 accepts no add esp or add esp,0) and ret_imm 0; Callee requires
//     no add esp and ret_imm == L.
//
// The target is the exact FunctionEntry returned by the unique call-plan
// resolver's FunctionTable::find_by_ea lookup (no nearest/range lookup; this
// adapter performs no target lookup itself). A miss, !callable,
// kind != GuestFunction, or a
// target EA present in special_target_ea is gen.target_unresolved. Missing /
// inconsistent target ABI identity or shape (including writes != {EAX}) is
// gen.abi_missing. Call-site argument coverage / GPR mismatch is
// gen.abi_missing (form direct_call_args); call-site cleanup disagreement is
// gen.layout_mismatch (form direct_call_cleanup). Caller whole-function
// checks require empty entry_live_in, exit_writes == caller GuestAbi.writes
// and containing EAX,
// stack_arg_reads mapping to caller ABI stack params, and return_defs
// containing EAX (failures map to gen.undef_value_use / gen.abi_missing /
// gen.layout_mismatch, following the existing generators' convention). R3 S2:
// this adapter only supplies those T0 constraints through
// GenerateInputs.validation; generate_function calls the shared
// validate_generation_inputs exactly once (flags/local/GPR/restore failures
// keep gen.undef_value_use with the exact instruction EA, and this adapter
// maps the generic function_* forms back to direct_call_*). The adapter no
// longer checks whole-function/return_defs/flags or constructs the emitter
// config/emitter itself.
//
// The resolver reads only the per-entry target->abi from the table (never a
// canonical/cached ABI shape's per-target fields). Function EA / module /
// name are used only for the exact lookup, symbol spelling and diagnostics;
// there is no per-EA/per-name/byte ABI or behaviour selector.
//
// `special_target_ea` is an external target-exclusion set (for example 06
// helper targets such as __EH_prolog3/__SEH_prolog4/__CxxThrowException that
// may also have FunctionTable entries). It only guards the target lookup; it
// is not 06 lowering. The span is read synchronously during the call, so the
// caller must keep its storage alive for the duration of the call (do not
// pass a temporary vector's dangling span). The final 06 source will be
// EhEmitPlan / a 06 route; the temporary source can be
// EhRecognitionManifest::fs_helpers. This slice's probes pass an empty span.
//
// Generated forms/diagnostics:
//   - symbol/declaration/definition follow the leaf_codegen convention
//     (base-first host signature, fully qualified symbol
//     "age::engine::generated::lift_fn_<module_id>_<8hex>" with module id in
//     decimal and EA in lowercase 8-digit hex);
//   - the generated source contains no guest r_esp/r_ebp, no guest stack
//     operation, no IAT/lookup/invoker, and no per-EA/per-name branch;
//   - on success *out is replaced and *diagnostic is untouched; on failure
//     *out is left untouched (no partial snippets) and *diagnostic is filled
//     with the shared Diagnostic (phase "emit", fn_ea = entry.ea; failures
//     from analyze_function keep their analyze-phase diagnostic as-is).
// Codes used: gen.target_unresolved (this slice), gen.abi_missing,
// gen.layout_mismatch, gen.undef_value_use, gen.form_unsupported,
// gen.decode_error (via analyze_function).
#pragma once

#include <span>
#include <string>

#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/function_identity.h"
#include "codegen/leaf_codegen.h"

namespace age::engine::codegen {

// Diagnostic code for a direct-call target that is not a usable 02 entry.
// This is the design 03 §5.1 target_unresolved spelling with the repo's gen.
// prefix.
inline constexpr const char* kDiagCodeTargetUnresolved =
    "gen.target_unresolved";

// Generate the T0 direct-call caller snippets. See the header comment for
// the closed table, diagnostics and failure semantics.
//
// `special_target_ea` is read synchronously; the caller must keep the
// referenced storage alive for the duration of this call. It is placed after
// `out`/`diagnostic` and defaults to empty so existing callers can omit it.
bool generate_direct_call_function(
    const age::engine::abi::FunctionEntry& entry, std::span<const u8> code,
    guest_ea code_base, const age::engine::abi::FunctionTable& functions,
    LeafCodegenResult* out, Diagnostic* diagnostic,
    std::span<const guest_ea> special_target_ea = {});

}  // namespace age::engine::codegen
