// Module 03 R3 S2: the single generation entry (function_codegen).
//
// `generate_function` is the only generation entry for the unified 03 path.
// It consumes a 02 FunctionEntry whose GuestAbi is already attached, one
// successful FunctionAnalysis (produced by analyze_function), the call plans
// resolved by call_plan_resolver, and the caller-supplied shared generation
// validation inputs. It never reads guest bytes, never looks up a
// FunctionTable/FunctionExtent/scope/name/target ABI, never calls
// analyze_function/decode/build_cfg/find_by_ea, and never re-implements the
// shared generation validation.
//
// Order (fail closed):
//   1. out == nullptr -> gen.form_unsupported / function_result;
//   2. entry ABI identity/lowering (abi_id/abi.id, lower_guest_abi + host
//      signature) -> gen.abi_missing / function_abi;
//   3. entry/analysis field-level binding: analysis.function_ea == entry.ea
//      -> gen.layout_mismatch / function_identity; analysis.normal_ranges ==
//      entry.ranges (begin/end window identity) -> gen.layout_mismatch /
//      function_window;
//   4. call-plan completeness over analysis.facts.call_sites: one CallEmitPlan
//      per call site matched by call_ea, no duplicate/extra plan, and each
//      plan argument must come from that site's adjacent-push args ->
//      gen.call_plan_missing / gen.call_plan_mismatch / function_call_plan.
//      Target ABI/params/stack_off/hole/surplus/lowering checks belong ONLY to
//      call_plan_resolver;
//   5. frame/EH plan completeness, required-ness derived from canonical
//      analysis facts (never from plan presence): a required FramePlan/EhEmitPlan
//      that is null -> gen.frame_plan_missing / gen.eh_emit_plan_missing; a
//      non-null plan with a bad identity/coverage/complete/entry-bound/site ->
//      gen.frame_plan_mismatch / gen.eh_emit_plan_mismatch; forms
//      function_frame_plan / function_eh_emit_plan. Plans are validated only:
//      they are not consumed by the emitter as an emission capability.
//      Standard fixed-ebp/stack-arg accesses and non-EH functions need no plan;
//      an extra plan for a function that does not need one is not passed to the
//      emitter;
//   6. validate_generation_inputs ONCE with validation.abi = &entry.abi;
//      generic whole-function rules are unconditional and derived here from
//      entry.abi + analysis facts: canonical exit_writes (or the driver's
//      explicit legacy exit_writes_view) == entry.abi.writes, stack_arg_reads
//      map to declared ABI stack params, supported return shape is I32/EAX/32
//      and EAX must be in return_defs, allowed_entry_live_in = ABI register
//      params merged with the driver's allowed set (EBP/ESP excluded),
//      enforce_gpr_definedness is true, and a stack-only/parameter-less ABI
//      requires an empty entry live-in. Driver-provided validation only adds
//      extra constraints and the legacy exit-writes view. flags/local/GPR/
//      post-restore/return-defs failures keep the R2 gen.undef_value_use
//      diagnostic forms; whole-function failures map to gen.undef_value_use
//      (entry live-in), gen.abi_missing (ABI writes) or gen.layout_mismatch
//      (stack-arg mapping) with function_* forms;
//   7. CfgEmitter (the only emitter) with structured CfgEmitterConfig.
//
// `GenerateInputs.validation` is owned by the caller/driver for extra
// constraints (T0 adapter), but generic rules above cannot be disabled by it.
// GenerateInputs does not carry special_target_ea or any T0 constraints.
//
// `codegen_writes_from_facts` is the generation-side total write set
// (exit_writes ∪ call_sites[].caller_saved_writes ∪ prologue_setup_writes).
// generate_function derives and uses it for a return-register coverage check
// and tests; it is never written back to exit_writes/AbiFacts/entry.abi and is
// not compared with ABI writes. The emitter does not consume it in R3.
//
// `header_comments` is the D1 transitional field: the legacy adapter passes
// the old T0 comment so R0 stays byte-identical; a unified driver may leave it
// empty. No signature/declaration/header string is built here.
//
// Failure semantics: on failure *out is left untouched and *diagnostic is
// filled (phase "emit", fn_ea = entry.ea, form/reason/insn_ea); on success
// *out is replaced and *diagnostic is untouched.
#pragma once

#include <span>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/call_plan.h"
#include "codegen/generation_validation.h"
#include "codegen/out_model.h"

namespace age::engine::threads {
struct FramePlan;
}

namespace age::engine::eh {
struct EhEmitPlan;
}

namespace age::engine::codegen {

struct LeafCodegenResult;

struct GenerateInputs {
    // One plan per analysis.facts.call_sites entry (matched by call_ea).
    std::span<const CallEmitPlan> calls;
    // Required only when the analysis facts need frame materialization /
    // address formation / LEA / indexed/dynamic/ESP-capture frame accesses
    // (S3 fail-closed); null otherwise. Validated, not consumed by the emitter.
    const threads::FramePlan* frame_plan = nullptr;
    // Required only when the analysis facts show EH/GS/node/FS shape (S3
    // fail-closed); null otherwise. Validated, not consumed by the emitter.
    const eh::EhEmitPlan* eh_emit_plan = nullptr;
    // D1 transitional legacy header comment channel (see header comment).
    std::vector<out::CommentLine> header_comments;
    // Driver-supplied shared generation validation inputs. generate_function
    // forces validation.abi = &entry.abi and merges the unconditional generic
    // whole-function/return-defs/allowed-live-in/entry-live-in rules before
    // calling validate_generation_inputs exactly once.
    GenerationValidationInputs validation;
};

bool generate_function(const abi::FunctionEntry& entry,
                       const FunctionAnalysis& analysis,
                       const GenerateInputs& inputs, LeafCodegenResult* out,
                       Diagnostic* diagnostic);

}  // namespace age::engine::codegen
