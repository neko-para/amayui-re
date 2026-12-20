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
#include <string>
#include <vector>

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
struct FrameAccessFact;

// Call-plan completeness over analysis.facts.call_sites. Duplicate/extra/
// missing plans and argument provenance are checked in the historical order;
// target ABI/params/stack_off/hole/surplus/lowering belong to the resolver.
// Non-Reg plan arguments are matched against all recorded candidate pushes
// (the analyzer's per-site args are candidate clusters; a deferred push may be
// attributed to a later call) and each candidate push may be used at most once
// across the function's plans.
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

// Shared frame-access requiredness predicate (also used to enumerate the M1b
// B4_PlanBoundActions domain; P3 does not reimplement it).
bool frame_access_requires_plan(const FrameAccessFact& access);

// Per-instruction support-failure classification for the additive M1b enum
// interface. P6 uses it to map an unsupported node to its owner/target slice
// without re-deriving the support predicate.
enum class EmitterSupportFailureKind : u8 {
    StructuralForm,
    // Indirect call target form (register/memory). Same old support predicate
    // and diagnostic text as StructuralForm; only the classification differs
    // so P6 can map it to the route slice (L-7).
    IndirectCall,
    Lea,
    Fs0,
    Test16,
    FrameRegisterReference,
    UnclaimedBodyPush,
    MemoryReadModifyWrite,
    NonLocalMemoryWrite,
    AbsoluteOrFrameMemoryRead,
};

struct EmitterSupportFailure {
    EmitterSupportFailureKind kind = EmitterSupportFailureKind::StructuralForm;
    guest_ea insn_ea = 0;
    std::optional<std::string> mnemonic;
    // code/form/reason/fn_ea/insn_ea/mnemonic identical to the old first
    // failure produced by validate_emitter_support.
    Diagnostic diagnostic;
};

// M1b additive: enumerate every rejected instruction of analysis.insns, in
// instruction order, using the single shared support predicate. The first
// entry equals validate_emitter_support's failure diagnostic; an empty vector
// means supported. Does not change the old bool/first-failure API below.
std::vector<EmitterSupportFailure> collect_emitter_support_failures(
    guest_ea function_ea, const FunctionAnalysis& analysis);

// Generic emitter-support predicate over canonical analysis facts. The current
// emitter's supported shape is the only accepted shape here; unsupported forms
// fail closed with the historical form/reason text. Still returns the first
// failure only (old product behavior unchanged); it is the same predicate as
// collect_emitter_support_failures().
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
