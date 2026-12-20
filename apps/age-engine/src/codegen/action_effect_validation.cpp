// Module 03 M1b-1a (second half): P5 EffectValidation candidate pass.
#include "codegen/action_effect_validation.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_lowering_inputs.h"
#include "codegen/action_pass_util.h"
#include "codegen/diagnostic_util.h"
#include "codegen/emit_util.h"
#include "codegen/function_validation.h"
#include "codegen/generation_validation.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

namespace {

PassResult fail_with(PassResult result, Diagnostic diagnostic) {
    result.ok = false;
    result.changed = false;
    result.next_action.reset();
    result.diagnostics.push_back(
        pass_diagnostic_from_generation(diagnostic, kPassP5EffectValidation));
    return result;
}

PassResult fail_code(PassResult result, const char* code,
                     const std::string& reason, guest_ea function_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "emit";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = function_ea;
    diagnostic.reason = reason;
    return fail_with(std::move(result), std::move(diagnostic));
}

}  // namespace

PassManifest p5_effect_validation_manifest() {
    PassManifest manifest;
    manifest.id = kPassP5EffectValidation;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Validate;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.barrier = BarrierId::None;
    manifest.coverage.barrier = BarrierId::None;
    manifest.reads_ir = {IrKind::Machine};
    manifest.writes_ir.clear();
    RequirementRef validation_requirement;
    validation_requirement.kind = InputKind::ValidationInputs;
    RequirementRef plan_requirement;
    plan_requirement.kind = InputKind::Plan;
    manifest.requirements = {validation_requirement, plan_requirement};
    manifest.owner = Owner::Module03;
    return manifest;
}

PassManifest P5EffectValidationPass::manifest() const {
    return p5_effect_validation_manifest();
}

PassResult P5EffectValidationPass::run(const PassView& view) {
    PassResult result;
    const FunctionAnalysis* machine = view.machine();
    const FunctionValidationInputs* validation_inputs =
        view.validation_inputs();
    const PlanView* plans = view.plans();
    if (machine == nullptr || validation_inputs == nullptr ||
        plans == nullptr) {
        return fail_code(std::move(result), "p5.input_missing",
                         "P5 requires Machine, ValidationInputs and Plan "
                         "inputs",
                         machine != nullptr ? machine->function_ea : 0);
    }
    const abi::FunctionEntry* entry = validation_inputs->entry;
    if (entry == nullptr) {
        return fail_code(std::move(result), "p5.entry_missing",
                         "P5 requires the FunctionEntry validation input",
                         machine->function_ea);
    }
    if (entry->ea != machine->function_ea) {
        return fail_code(std::move(result), "p5.function_mismatch",
                         "FunctionEntry EA and Machine function EA differ",
                         machine->function_ea);
    }
    GenerationValidationInputs validation = validation_inputs->validation;
    if (validation.abi != &entry->abi) {
        return fail_code(std::move(result), "p5.validation_unmerged",
                         "P5 requires validation merged from entry+driver "
                         "(validation.abi must be the entry ABI)",
                         machine->function_ea);
    }
    // M4: bind the immutable PlanBundle call plans for this call only; the
    // span does not outlive validate_generation_inputs. A machine with call
    // sites must carry a PlanBundle: empty call plans would silently skip the
    // F2a Reg-argument checks.
    if (plans->bundle == nullptr && !machine->facts.call_sites.empty()) {
        return fail_code(std::move(result), "p5.plan_bundle_missing",
                         "P5 requires a PlanBundle for call-site validation",
                         machine->function_ea);
    }
    std::span<const CallEmitPlan> calls;
    if (plans->bundle != nullptr) {
        calls = std::span<const CallEmitPlan>(plans->bundle->call_plans.data(),
                                             plans->bundle->call_plans.size());
    }
    validation.calls = calls;
    GenerationValidationFailure failure;
    if (!validate_generation_inputs(*machine, validation, &failure)) {
        Diagnostic diagnostic;
        map_validation_failure(machine->function_ea, *machine, failure,
                               &diagnostic);
        return fail_with(std::move(result), std::move(diagnostic));
    }

    // Generation-side derived write set: exit_writes union call-site caller-
    // saved clobbers union prologue setup writes (never written back to
    // exit_writes/AbiFacts/entry.abi; not compared with ABI writes). Here it
    // covers the ABI return register(s), matching the old generation entry.
    const abi::RegSet codegen_writes =
        codegen_writes_from_facts(machine->facts);
    for (u8 i = 0; i < static_cast<u8>(abi::Reg::NONE); ++i) {
        const abi::Reg reg = static_cast<abi::Reg>(i);
        if (!entry->abi.ret.regs.contains(reg) ||
            codegen_writes.contains(reg)) {
            continue;
        }
        Diagnostic diagnostic = detail::make_diag(
            kDiagCodeAbiMissing, "function_abi_writes",
            "generation-side codegen write set (exit_writes ∪ call clobbers ∪ "
            "prologue setup) does not cover the ABI return register(s): "
            "abi.ret.regs mask=" +
                detail::format_u32_literal(entry->abi.ret.regs.mask()) +
                " codegen_writes mask=" +
                detail::format_u32_literal(codegen_writes.mask()),
            entry->ea, std::nullopt, std::nullopt);
        return fail_with(std::move(result), std::move(diagnostic));
    }

    result.ok = true;
    result.changed = false;
    return result;
}

}  // namespace age::engine::codegen
