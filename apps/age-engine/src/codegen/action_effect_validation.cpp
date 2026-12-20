// Module 03 M1b-1a (second half): P5 EffectValidation candidate pass.
#include "codegen/action_effect_validation.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_analysis.h"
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
    manifest.reads_analysis = {AnalysisId::ActionAvailability};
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
    // A machine with call sites must carry a PlanBundle: empty call plans would
    // silently skip the F2a Reg-argument checks.
    if (plans->bundle == nullptr && !machine->facts.call_sites.empty()) {
        return fail_code(std::move(result), "p5.plan_bundle_missing",
                         "P5 requires a PlanBundle for call-site validation",
                         machine->function_ea);
    }
    GenerationValidationFailure failure;
    if (!validate_generation_inputs(*machine, validation, &failure)) {
        Diagnostic diagnostic;
        map_validation_failure(machine->function_ea, *machine, failure,
                               &diagnostic);
        return fail_with(std::move(result), std::move(diagnostic));
    }

    // M2 (D-M2-1/M-7): fetch A1's ActionAvailability with the expected
    // {Machine, Action, CallerAbi} stamp. P5 declares no Policy requirement;
    // make_cache_stamp appends the unique Policy dependency when the pipeline
    // has a policy, matching A1's availability stamp. A miss is an internal
    // fail-closed error, never a fallback to Machine facts or get_or_compute.
    CacheStamp expected;
    std::string stamp_error;
    if (!make_cache_stamp(view.versions(),
                          {InputKind::Machine, InputKind::Action,
                           InputKind::CallerAbi},
                          &expected, &stamp_error)) {
        return fail_code(std::move(result), "p5.availability_stamp_missing",
                         "P5 requires the ActionAvailability input revision: " +
                             stamp_error,
                         machine->function_ea);
    }
    const std::shared_ptr<const ActionAvailabilityFacts> availability =
        view.analyses().get<ActionAvailabilityFacts>(
            AnalysisId::ActionAvailability, expected);
    if (availability == nullptr) {
        return fail_code(std::move(result), "p5.availability_missing",
                         "P5 requires the A1 ActionAvailability analysis",
                         machine->function_ea);
    }
    if (availability->function_ea != machine->function_ea) {
        return fail_code(std::move(result), "p5.availability_mismatch",
                         "ActionAvailability function EA differs from Machine",
                         machine->function_ea);
    }

    const auto fail_call_arg = [&](guest_ea call_ea, abi::Reg reg, u8 missing,
                                   u8 clobbered) -> PassResult {
        GenerationValidationFailure call_failure;
        call_failure.kind =
            GenerationValidationFailureKind::CallArgReadBeforeWrite;
        call_failure.fn_ea = machine->function_ea;
        call_failure.insn_ea = call_ea;
        call_failure.reg = reg;
        call_failure.missing_mask = missing;
        call_failure.clobbered_mask = clobbered;
        Diagnostic diagnostic;
        map_validation_failure(machine->function_ea, *machine, call_failure,
                               &diagnostic);
        return fail_with(std::move(result), std::move(diagnostic));
    };

    // M2 (D-M2-2/L-5): the single F2a call-arg rule. Reg arguments come from
    // the current PlanBundle (never from AbiCall payloads); each call point's
    // defined/clobbered bytes come only from the A1 availability node whose
    // single source EA is the call EA. Missing/multi-source/unprojected facts
    // fail closed with the old fact==nullptr shape (missing=0x0F,
    // clobbered=0), even when ECX is allowed as an entry live-in.
    if (plans->bundle != nullptr) {
        for (const CallEmitPlan& plan : plans->bundle->call_plans) {
            for (const CallArgSource& arg : plan.args) {
                if (arg.kind != CallArgSource::Kind::Reg) {
                    continue;
                }
                const u8 index = static_cast<u8>(arg.gpr);
                const abi::Reg reg = index < 8
                                         ? static_cast<abi::Reg>(index)
                                         : abi::Reg::NONE;
                const CallerAbiAvailability& caller =
                    availability->caller_abi;
                // Caller ABI identity/allowance must be the merged validation
                // input before any Reg argument is checked (internal
                // fail-closed; product-unreachable for valid inputs).
                if (!caller.present ||
                    !caller.entry_abi_allowance_applied) {
                    return fail_code(
                        std::move(result),
                        "p5.availability_allowance_unapplied",
                        "P5 requires an applied caller ABI allowance for Reg "
                        "call arguments",
                        machine->function_ea);
                }
                if (!(caller.allowed_entry_live_in ==
                      validation.allowed_entry_live_in)) {
                    return fail_code(
                        std::move(result),
                        "p5.availability_allowance_mismatch",
                        "ActionAvailability allowance differs from the merged "
                        "validation allowance",
                        machine->function_ea);
                }
                if (caller.entry_ea != entry->ea ||
                    caller.abi_id != entry->abi_id ||
                    caller.table_abi_id != entry->abi.id) {
                    return fail_code(
                        std::move(result), "p5.availability_abi_mismatch",
                        "ActionAvailability caller ABI identity differs from "
                        "the FunctionEntry",
                        machine->function_ea);
                }
                const NodeAvailability* node =
                    availability->node_for_source(plan.call_ea);
                if (node == nullptr || node->sources.size() != 1 ||
                    !node->source.has_value() ||
                    node->source->ea != plan.call_ea ||
                    !node->fact_index.has_value()) {
                    return fail_call_arg(plan.call_ea, reg, 0x0F, 0);
                }
                u8 defined = 0;
                u8 clobbered = 0;
                if (index < 8) {  // H-2: never index gpr_* [index] for >= 8
                    defined = static_cast<u8>(
                        node->gpr_defined_before[index] & 0x0Fu);
                    clobbered = static_cast<u8>(
                        node->gpr_clobbered_before[index] & 0x0Fu);
                }
                const u8 missing = static_cast<u8>(~defined & 0x0Fu);
                const bool valid_reg =
                    reg != abi::Reg::NONE && reg != abi::Reg::EBP &&
                    reg != abi::Reg::ESP && reg == abi::Reg::ECX;
                const bool entry_allowed =
                    valid_reg && gpr_missing_allowed(
                                     caller.allowed_entry_live_in, reg);
                if (valid_reg && clobbered == 0 &&
                    (missing == 0 || entry_allowed)) {
                    continue;
                }
                return fail_call_arg(plan.call_ea, reg, missing, clobbered);
            }
        }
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
