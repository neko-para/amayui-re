// Module 03 M1b-1a (second half): P3 PlanBinding candidate pass.
#include "codegen/action_plan_binding.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_lowering_inputs.h"
#include "codegen/action_pass_util.h"
#include "codegen/barrier_ledger.h"
#include "codegen/function_validation.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

namespace {

PassResult fail_result(PassResult result, const char* code,
                       const std::string& reason,
                       std::optional<guest_ea> insn_ea) {
    result.ok = false;
    result.changed = false;
    result.next_action.reset();
    PassDiagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.form = "p3_plan_binding";
    diagnostic.reason = reason;
    diagnostic.insn_ea = insn_ea;
    diagnostic.pass = kPassP3PlanBinding;
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

PassResult validation_failure(PassResult result, const Diagnostic& diagnostic) {
    result.ok = false;
    result.changed = false;
    result.next_action.reset();
    result.diagnostics.push_back(
        pass_diagnostic_from_generation(diagnostic, kPassP3PlanBinding));
    return result;
}

}  // namespace

PassManifest p3_plan_binding_manifest() {
    PassManifest manifest;
    manifest.id = kPassP3PlanBinding;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Transform;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.barrier = BarrierId::B4_CallSiteAndPlan;
    manifest.coverage.barrier = BarrierId::B4_CallSiteAndPlan;
    manifest.coverage.input_domains = {InputDomainId::B4_PlanBoundActions};
    CoverageObligation obligation;
    obligation.domain = InputDomainId::B4_PlanBoundActions;
    obligation.kinds = {ItemKind::ActionNode};
    manifest.coverage.obligations = {obligation};
    manifest.coverage.allowed_drop_reasons = {
        DropReason::AbiStructuralAbsorbedIntoFramePlan};
    manifest.coverage.drop_policy = DropPolicy::ExplicitDecisionOnly;
    manifest.coverage.preserve_policy = PreservePolicy::MustForward;
    manifest.reads_ir = {IrKind::Machine, IrKind::Action};
    manifest.writes_ir = {IrKind::Action};
    RequirementRef plan_requirement;
    plan_requirement.kind = InputKind::Plan;
    manifest.requirements = {plan_requirement};
    manifest.owner = Owner::Module03;
    return manifest;
}

PassManifest P3PlanBindingPass::manifest() const {
    return p3_plan_binding_manifest();
}

PassResult P3PlanBindingPass::run(const PassView& view) {
    PassResult result;
    const FunctionAnalysis* machine = view.machine();
    const action::ActionProgram* action = view.action();
    const PlanView* plans = view.plans();
    if (machine == nullptr || action == nullptr || plans == nullptr) {
        return fail_result(std::move(result), "p3.input_missing",
                           "P3 requires Machine, Action and Plan inputs",
                           std::nullopt);
    }
    if (action->function_ea != machine->function_ea) {
        return fail_result(std::move(result), "p3.function_mismatch",
                           "ActionProgram and Machine function identity differ",
                           std::nullopt);
    }
    const threads::FramePlan* frame_plan = nullptr;
    const eh::EhEmitPlan* eh_emit_plan = nullptr;
    if (plans->bundle != nullptr) {
        if (plans->bundle->frame_plan.has_value()) {
            frame_plan = &*plans->bundle->frame_plan;
        }
        if (plans->bundle->eh_emit_plan.has_value()) {
            eh_emit_plan = &*plans->bundle->eh_emit_plan;
        }
    }
    Diagnostic diagnostic;
    if (!validate_frame_plan(machine->function_ea, *machine, frame_plan,
                             &diagnostic)) {
        return validation_failure(std::move(result), diagnostic);
    }
    if (!validate_eh_emit_plan(machine->function_ea, *machine, eh_emit_plan,
                               &diagnostic)) {
        return validation_failure(std::move(result), diagnostic);
    }

    std::set<action::NodeId> removed;
    for (const action::ActionNode& node : action->nodes) {
        if (!b4_plan_bound_action(node, *machine)) {
            continue;
        }
        CoverageItem item;
        item.barrier = BarrierId::B4_CallSiteAndPlan;
        item.item.barrier = BarrierId::B4_CallSiteAndPlan;
        item.item.kind = ItemKind::ActionNode;
        item.item.function_ea = action->function_ea;
        item.item.source_ea =
            node.sources.empty() ? 0 : node.sources.front().ea;
        item.kind = ItemKind::ActionNode;
        item.sources = node.sources;
        item.disposer = kPassP3PlanBinding;
        if (node.kind == action::ActionKind::FrameStructure) {
            // Only the five old-emitter-no-op frame structures reach here; the
            // old support gate accepts these structural kinds and emits no
            // statement for them. Non-FrameStructure plan-bound nodes are
            // never dropped (M-2).
            DropDecision drop;
            drop.barrier = BarrierId::B4_CallSiteAndPlan;
            drop.pass = kPassP3PlanBinding;
            drop.item = item.item;
            drop.input_revision = action->revision;
            drop.reason = DropReason::AbiStructuralAbsorbedIntoFramePlan;
            drop.lifetime = DropLifetime::Permanent;
            drop.owner = Owner::Module03;
            drop.sources = node.sources;
            drop.evidence =
                Evidence{EvidenceKind::AbiStructural,
                         "frame structure is absorbed into the host frame plan"};
            drop.effect_proof =
                EffectProof{EffectProofKind::SafetyProof,
                            "old emitter emits no statement for frame "
                            "structure; absorbed into the frame plan"};
            drop.policy = PolicyId::M1aDefault;
            DropKey key;
            key.barrier = drop.barrier;
            key.item = drop.item;
            key.pass = drop.pass;
            key.reason = drop.reason;
            drop.id = make_drop_id(key);
            item.disposition = CoverageDisposition::ExplicitDrop;
            item.drop = drop;
            result.drop_decisions.push_back(drop);
            removed.insert(node.id);
        } else {
            item.disposition = CoverageDisposition::Preserved;
            item.forward_to = BarrierId::B5_ActionToOutput;
        }
        result.coverage_items.push_back(std::move(item));
    }

    const bool changed = !removed.empty();
    if (changed) {
        action::ActionProgram next = *action;
        next.nodes.clear();
        for (const action::ActionNode& node : action->nodes) {
            if (removed.count(node.id) == 0) {
                next.nodes.push_back(node);
            }
        }
        for (action::ActionBlock& block : next.blocks) {
            block.nodes.erase(
                std::remove_if(block.nodes.begin(), block.nodes.end(),
                               [&](action::NodeId id) {
                                   return removed.count(id) != 0;
                               }),
                block.nodes.end());
        }
        result.next_action = std::move(next);
    }
    result.ok = true;
    result.changed = changed;
    return result;
}

}  // namespace age::engine::codegen
