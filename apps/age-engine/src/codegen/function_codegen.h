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
//   5. validate_generation_inputs ONCE with validation.abi = &entry.abi;
//      flags/local/GPR/post-restore/return-defs failures keep the R2
//      gen.undef_value_use diagnostic forms; whole-function failures map to
//      gen.undef_value_use (entry live-in), gen.abi_missing (ABI writes) or
//      gen.layout_mismatch (stack-arg mapping) with function_* forms;
//   6. CfgEmitter (the only emitter) with structured CfgEmitterConfig.
//
// `GenerateInputs.validation` is owned by the caller/driver: whole-function
// constraints, the exit_writes view, enforce_gpr_definedness and
// allowed_entry_live_in are used exactly as supplied (generate_function only
// forces validation.abi to &entry.abi). The legacy direct-call adapter fills
// its T0/legacy constraints; a unified driver fills its generic constraints.
// GenerateInputs does not carry special_target_ea or any T0 constraints.
//
// S2 reserves frame_plan / eh_emit_plan fields for the S3 plan fail-closed
// interface; this slice adds no frame/EH plan requirement check.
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
    // Reserved for R3 S3 (frame/EH plan completeness); not checked in S2.
    const threads::FramePlan* frame_plan = nullptr;
    const eh::EhEmitPlan* eh_emit_plan = nullptr;
    // D1 transitional legacy header comment channel (see header comment).
    std::vector<out::CommentLine> header_comments;
    // Driver-supplied shared generation validation inputs. generate_function
    // forces validation.abi = &entry.abi before calling
    // validate_generation_inputs exactly once.
    GenerationValidationInputs validation;
};

bool generate_function(const abi::FunctionEntry& entry,
                       const FunctionAnalysis& analysis,
                       const GenerateInputs& inputs, LeafCodegenResult* out,
                       Diagnostic* diagnostic);

}  // namespace age::engine::codegen
