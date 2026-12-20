// Module 03 M1b-1a (second half): P4 CallResolution candidate pass.
#include "codegen/action_call_resolution.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_lowering_inputs.h"
#include "codegen/action_pass_util.h"
#include "codegen/function_validation.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

namespace {

bool call_site_references(const action::CallSitePayload& site,
                          action::NodeId candidate) {
    if (site.cleanup_node.has_value() && *site.cleanup_node == candidate) {
        return true;
    }
    return std::find(site.arg_nodes.begin(), site.arg_nodes.end(), candidate) !=
           site.arg_nodes.end();
}

PassResult fail_result(PassResult result, const char* code,
                       const std::string& reason, guest_ea function_ea,
                       std::optional<guest_ea> insn_ea) {
    result.ok = false;
    result.changed = false;
    result.next_action.reset();
    PassDiagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.form = "p4_call_resolution";
    diagnostic.reason = reason;
    diagnostic.function_ea = function_ea;
    diagnostic.insn_ea = insn_ea;
    diagnostic.pass = kPassP4CallResolution;
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

}  // namespace

PassManifest p4_call_resolution_manifest() {
    PassManifest manifest;
    manifest.id = kPassP4CallResolution;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Transform;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.reads_ir = {IrKind::Machine, IrKind::Action};
    manifest.writes_ir = {IrKind::Action};
    RequirementRef plan_requirement;
    plan_requirement.kind = InputKind::Plan;
    manifest.requirements = {plan_requirement};
    manifest.owner = Owner::Module03;
    return manifest;
}

PassManifest P4CallResolutionPass::manifest() const {
    return p4_call_resolution_manifest();
}

PassResult P4CallResolutionPass::run(const PassView& view) {
    PassResult result;
    const FunctionAnalysis* machine = view.machine();
    const action::ActionProgram* action = view.action();
    const PlanView* plans = view.plans();
    if (machine == nullptr || action == nullptr || plans == nullptr) {
        return fail_result(std::move(result), "p4.input_missing",
                           "P4 requires Machine, Action and Plan inputs",
                           machine != nullptr ? machine->function_ea : 0,
                           std::nullopt);
    }
    if (action->function_ea != machine->function_ea) {
        return fail_result(std::move(result), "p4.function_mismatch",
                           "ActionProgram and Machine function identity differ",
                           machine->function_ea, std::nullopt);
    }
    std::span<const CallEmitPlan> call_plans;
    if (plans->bundle != nullptr) {
        call_plans = std::span<const CallEmitPlan>(
            plans->bundle->call_plans.data(),
            plans->bundle->call_plans.size());
    }
    Diagnostic validation;
    if (!validate_call_plans(machine->function_ea, *machine, call_plans,
                             &validation)) {
        result.ok = false;
        result.changed = false;
        result.diagnostics.push_back(pass_diagnostic_from_generation(
            validation, kPassP4CallResolution));
        return result;
    }

    std::map<guest_ea, const CallEmitPlan*> plan_by_ea;
    std::set<guest_ea> plan_push_eas;
    for (const CallEmitPlan& plan : call_plans) {
        plan_by_ea.emplace(plan.call_ea, &plan);
        for (const CallArgSource& plan_arg : plan.args) {
            if (plan_arg.kind != CallArgSource::Kind::Reg) {
                plan_push_eas.insert(plan_arg.push_ea);
            }
        }
    }
    std::set<guest_ea> site_eas;
    for (const action::ActionNode& node : action->nodes) {
        if (node.kind != action::ActionKind::CallSite) {
            continue;
        }
        const auto& payload =
            std::get<action::CallSitePayload>(node.payload);
        site_eas.insert(payload.fact.call_ea);
    }
    for (const auto& [call_ea, plan] : plan_by_ea) {
        (void)plan;
        if (site_eas.count(call_ea) == 0) {
            return fail_result(
                std::move(result), "p4.action_site_missing",
                "CallEmitPlan call EA is not a CallSite in the Action input",
                machine->function_ea, call_ea);
        }
    }

    std::map<action::NodeId, action::ActionNode> replacements;
    std::map<action::NodeId, std::vector<action::NodeId>> claims;
    std::set<action::NodeId> converted_sites;
    for (const action::ActionNode& node : action->nodes) {
        if (node.kind != action::ActionKind::CallSite) {
            continue;
        }
        const auto& call = std::get<action::CallSitePayload>(node.payload);
        const auto plan_it = plan_by_ea.find(call.fact.call_ea);
        guest_ea resolved_target_ea = call.target_ea;
        if (call.target_form == action::CallTargetForm::Direct) {
            if (plan_it == plan_by_ea.end()) {
                return fail_result(
                    std::move(result), "p4.call_site_without_plan",
                    "Direct CallSite has no CallEmitPlan in the PlanBundle",
                    machine->function_ea, call.fact.call_ea);
            }
            if (resolved_target_ea == 0) {
                return fail_result(
                    std::move(result), "p4.target_missing",
                    "Direct CallSite has no resolved target EA",
                    machine->function_ea, call.fact.call_ea);
            }
        } else if (call.target_form == action::CallTargetForm::Memory &&
                   plan_it != plan_by_ea.end() &&
                   !call.target_mem.has_base &&
                   !call.target_mem.has_index &&
                   call.target_mem.disp != 0) {
            // T1b import-slot memory call: the IAT slot EA is the resolved
            // target identity carried into the AbiCall node.
            resolved_target_ea =
                static_cast<guest_ea>(call.target_mem.disp);
            if (resolved_target_ea == 0) {
                return fail_result(
                    std::move(result), "p4.target_missing",
                    "Memory CallSite has no resolved import-slot EA",
                    machine->function_ea, call.fact.call_ea);
            }
        } else if (call.target_form == action::CallTargetForm::Register &&
                   plan_it != plan_by_ea.end() &&
                   call.target_reg_abs_source != 0) {
            // T1b import-sourced register call: the in-block IAT load EA is
            // the resolved target identity.
            resolved_target_ea = call.target_reg_abs_source;
            if (resolved_target_ea == 0) {
                return fail_result(
                    std::move(result), "p4.target_missing",
                    "Register CallSite has no resolved import-slot EA",
                    machine->function_ea, call.fact.call_ea);
            }
        } else {
            // WORKAROUND: only direct, import-slot memory and import-sourced
            // register call plans are implemented; other indirect calls remain
            // CallSite for the P6 support gate to fail closed.
            continue;
        }
        const CallEmitPlan& plan = *plan_it->second;
        action::AbiCallPayload payload;
        payload.call_ea = call.fact.call_ea;
        payload.target_ea = resolved_target_ea;
        payload.host_symbol = plan.host_symbol;
        payload.caller_saved_writes = call.caller_saved_writes;
        payload.result_gpr = Gpr32::Eax;
        payload.result_width_bits = 32;
        for (const CallArgSource& plan_arg : plan.args) {
            action::AbiCallArg arg;
            arg.width_bits = 32;
            switch (plan_arg.kind) {
                case CallArgSource::Kind::Gpr:
                case CallArgSource::Kind::Imm32:
                case CallArgSource::Kind::StackArg: {
                    // Claim by the plan's push EA across the whole function
                    // Action, not through call.arg_nodes: the analyzer's
                    // per-site args are candidate clusters, and an early
                    // deferred push may belong to a later call's plan while it
                    // remains a candidate of the earlier call site.
                    const action::ActionNode* push = nullptr;
                    for (const action::ActionNode& candidate : action->nodes) {
                        if (candidate.kind != action::ActionKind::CallArgPush ||
                            candidate.sources.empty()) {
                            continue;
                        }
                        if (candidate.sources.front().ea ==
                            plan_arg.push_ea) {
                            push = &candidate;
                            break;
                        }
                    }
                    if (push == nullptr) {
                        return fail_result(
                            std::move(result), "p4.action_arg_mismatch",
                            "CallEmitPlan argument does not match a "
                            "CallArgPush node of the Action input",
                            machine->function_ea, call.fact.call_ea);
                    }
                    const auto& push_payload =
                        std::get<action::CallArgPushPayload>(push->payload);
                    if (plan_arg.kind == CallArgSource::Kind::Gpr) {
                        if (!push_payload.is_reg ||
                            push_payload.reg != plan_arg.gpr) {
                            return fail_result(
                                std::move(result), "p4.action_arg_mismatch",
                                "CallEmitPlan GPR argument disagrees with the "
                                "CallArgPush payload",
                                machine->function_ea, call.fact.call_ea);
                        }
                        arg.kind = action::AbiCallArgKind::Gpr;
                        arg.gpr = plan_arg.gpr;
                    } else if (plan_arg.kind == CallArgSource::Kind::Imm32) {
                        if (!push_payload.is_imm ||
                            push_payload.imm != plan_arg.imm) {
                            return fail_result(
                                std::move(result), "p4.action_arg_mismatch",
                                "CallEmitPlan immediate argument disagrees with "
                                "the CallArgPush payload",
                                machine->function_ea, call.fact.call_ea);
                        }
                        arg.kind = action::AbiCallArgKind::Imm32;
                        arg.gpr = plan_arg.gpr;
                        arg.imm = plan_arg.imm;
                    } else {
                        if (!push_payload.is_mem ||
                            push_payload.mem.kind !=
                                action::MemoryKind::StackArg ||
                            push_payload.mem.disp != plan_arg.stack_disp) {
                            return fail_result(
                                std::move(result), "p4.action_arg_mismatch",
                                "CallEmitPlan stack-argument push disagrees "
                                "with the CallArgPush payload",
                                machine->function_ea, call.fact.call_ea);
                        }
                        arg.kind = action::AbiCallArgKind::StackArg;
                        arg.stack_disp = plan_arg.stack_disp;
                    }
                    arg.push_ea = plan_arg.push_ea;
                    claims[push->id].push_back(node.id);
                    break;
                }
                case CallArgSource::Kind::Reg:
                    arg.kind = action::AbiCallArgKind::Reg;
                    arg.gpr = plan_arg.gpr;
                    arg.push_ea = 0;
                    break;
            }
            payload.args.push_back(arg);
        }
        payload.has_cleanup = call.has_cleanup;
        payload.cleanup_bytes = call.cleanup_bytes;
        if (call.has_cleanup) {
            if (!call.cleanup_node.has_value()) {
                return fail_result(
                    std::move(result), "p4.cleanup_missing",
                    "CallSite with cleanup has no cleanup node",
                    machine->function_ea, call.fact.call_ea);
            }
            const action::ActionNode* cleanup =
                action::action_node_by_id(*action, *call.cleanup_node);
            if (cleanup == nullptr ||
                cleanup->kind != action::ActionKind::CallCleanup ||
                cleanup->sources.empty()) {
                return fail_result(
                    std::move(result), "p4.cleanup_missing",
                    "CallSite cleanup node is not a CallCleanup in the Action "
                    "input",
                    machine->function_ea, call.fact.call_ea);
            }
            payload.cleanup_ea = cleanup->sources.front().ea;
        }

        action::ActionNode abi = node;
        abi.kind = action::ActionKind::AbiCall;
        abi.payload = payload;
        replacements.emplace(node.id, std::move(abi));
        converted_sites.insert(node.id);
        // Keep the call-site's in-layout hole/surplus pushes (pushed for the
        // guest stack shape but filtered out of plan.args) claimed and
        // removed. A candidate push used by ANY plan argument is preserved
        // for that plan (deferred early push) instead of being deleted here.
        for (const action::NodeId arg_node : call.arg_nodes) {
            const action::ActionNode* candidate =
                action::action_node_by_id(*action, arg_node);
            const bool is_plan_push =
                candidate != nullptr &&
                candidate->kind == action::ActionKind::CallArgPush &&
                !candidate->sources.empty() &&
                plan_push_eas.count(candidate->sources.front().ea) != 0;
            if (!is_plan_push) {
                claims[arg_node].push_back(node.id);
            }
        }
        if (call.cleanup_node.has_value()) {
            claims[*call.cleanup_node].push_back(node.id);
        }
    }

    // Shared-reference protection: keep a claimed arg/cleanup whenever a
    // CallSite that is not being converted still references it.
    std::set<action::NodeId> removed;
    for (const auto& [candidate, owners] : claims) {
        (void)owners;
        bool shared_with_preserved_site = false;
        for (const action::ActionNode& node : action->nodes) {
            if (node.kind != action::ActionKind::CallSite ||
                converted_sites.count(node.id) != 0) {
                continue;
            }
            const auto& site = std::get<action::CallSitePayload>(node.payload);
            if (call_site_references(site, candidate)) {
                shared_with_preserved_site = true;
                break;
            }
        }
        if (!shared_with_preserved_site) {
            removed.insert(candidate);
        }
    }

    const bool changed = !converted_sites.empty();
    action::ActionProgram next;
    if (changed) {
        next = *action;
        next.version = action::ActionIrVersion::M1b;
        next.nodes.clear();
        for (const action::ActionNode& node : action->nodes) {
            if (removed.count(node.id) != 0) {
                continue;
            }
            const auto replacement = replacements.find(node.id);
            next.nodes.push_back(replacement != replacements.end()
                                     ? replacement->second
                                     : node);
        }
        for (action::ActionBlock& block : next.blocks) {
            block.nodes.erase(
                std::remove_if(block.nodes.begin(), block.nodes.end(),
                               [&](action::NodeId id) {
                                   return removed.count(id) != 0;
                               }),
                block.nodes.end());
        }
    }

    result.ok = true;
    result.changed = changed;
    if (changed) {
        result.next_action = std::move(next);
    }
    return result;
}

}  // namespace age::engine::codegen
