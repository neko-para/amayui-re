// Shared generation-entry validators (M1b-1a shared validator/data layer).
//
// One implementation of:
//   - validate_call_plans: call-plan completeness over analysis.facts.call_sites;
//   - validate_frame_plan / validate_eh_emit_plan: required-ness and
//     identity/coverage checks derived from canonical analysis facts;
//   - validate_emitter_support: the generic fail-closed emitter-support
//     predicate over analysis.insns;
//   - map_validation_failure: the generation-entry mapping of a shared
//     validation failure to the existing gen.* diagnostic vocabulary.
//
// Signatures take the guest function EA plus FunctionAnalysis/plans, never a
// 02 FunctionEntry or FunctionTable, so P3/P4/P5/P6 can call the same
// implementation. The generation entry keeps its own entry ABI/identity
// checks. Diagnostics (code/form/reason/fn_ea/insn_ea/mnemonic) and the
// first-failure order are identical to the former function_codegen.cpp
// implementations; the old generate_function calls these functions exactly
// once in the same order.
#pragma once

#include <span>

#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/call_plan.h"

namespace age::engine::threads {
struct FramePlan;
}

namespace age::engine::eh {
struct EhEmitPlan;
}

namespace age::engine::codegen {

struct FunctionAnalysis;
struct GenerationValidationFailure;

// Call-plan completeness over analysis.facts.call_sites. Duplicate/extra/
// missing plans and argument provenance are checked in the historical order;
// target ABI/params/stack_off/hole/surplus/lowering belong to the resolver.
bool validate_call_plans(guest_ea function_ea,
                         const FunctionAnalysis& analysis,
                         std::span<const CallEmitPlan> calls,
                         Diagnostic* diagnostic);

// FramePlan fail-closed check (required-ness from analysis facts, never plan
// presence; identity/coverage/complete checks).
bool validate_frame_plan(guest_ea function_ea,
                         const FunctionAnalysis& analysis,
                         const threads::FramePlan* frame_plan,
                         Diagnostic* diagnostic);

// EhEmitPlan fail-closed check (required-ness from EH/GS/node/FS facts;
// complete/entry-bound/identity/sites/canonical prologue sites).
bool validate_eh_emit_plan(guest_ea function_ea,
                           const FunctionAnalysis& analysis,
                           const eh::EhEmitPlan* plan,
                           Diagnostic* diagnostic);

// Generic emitter-support predicate over canonical analysis facts. The current
// emitter's supported shape is the only accepted shape here; unsupported forms
// fail closed with the historical form/reason text.
bool validate_emitter_support(guest_ea function_ea,
                              const FunctionAnalysis& analysis,
                              Diagnostic* diagnostic);

// Map a shared validation failure to the generic generation-entry diagnostic
// (whole-function forms keep gen.undef_value_use / gen.abi_missing /
// gen.layout_mismatch; per-instruction failures keep
// make_generation_validation_diagnostic's code/form).
bool map_validation_failure(guest_ea function_ea,
                            const FunctionAnalysis& analysis,
                            const GenerationValidationFailure& failure,
                            Diagnostic* diagnostic);

}  // namespace age::engine::codegen
