// Module 03 M1b-1b: P6 HelperSelection pass
// (design-03-m1b-action-lowering §4.5, §6.1/§6.2, H1/P-8/M13/L-7).
//
// P6 is the single Action-level support gate + helper selector: it reuses the
// shared legacy support predicate (Machine is read only for that predicate and
// its mnemonic per P-8), decides Direct/Helper from the frozen helper matrix
// (Action/analysis/catalog only), and publishes the ActionLoweringPlan for the
// later P7 consumer. It does not change the Action, does not emit C++/output,
// and does not consume P7/lowering flags.
#include "codegen/action_helper_selection.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_analysis.h"
#include "codegen/action_lowering.h"
#include "codegen/action_pass_util.h"
#include "codegen/function_validation.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

namespace {

PassResult fail_with(PassResult result, const char* code, std::string reason,
                     guest_ea function_ea,
                     std::optional<guest_ea> insn_ea = std::nullopt) {
    result.ok = false;
    result.changed = false;
    result.next_action.reset();
    PassDiagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.form = "p6_helper_selection";
    diagnostic.reason = std::move(reason);
    diagnostic.function_ea = function_ea;
    diagnostic.insn_ea = insn_ea;
    diagnostic.pass = std::string(kPassP6HelperSelection);
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

PassResult fail_with_diagnostic(PassResult result, PassDiagnostic diagnostic) {
    result.ok = false;
    result.changed = false;
    result.next_action.reset();
    result.published_analyses.clear();
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

PassDiagnostic support_diagnostic(const EmitterSupportFailure& failure) {
    return pass_diagnostic_from_generation(failure.diagnostic,
                                           kPassP6HelperSelection);
}

PassDiagnostic generic_unsupported(const action::ActionProgram& action,
                                   const action::ActionNode& node,
                                   const std::string& why) {
    PassDiagnostic diagnostic;
    diagnostic.code = "gen.form_unsupported";
    diagnostic.form = "function_emit";
    diagnostic.reason =
        why.empty()
            ? std::string("action node form is not lowerable: ") +
                  action::action_kind_name(node.kind)
            : why;
    diagnostic.function_ea = action.function_ea;
    diagnostic.insn_ea = node.sources.front().ea;
    diagnostic.pass = std::string(kPassP6HelperSelection);
    return diagnostic;
}

bool catalog_can_lower(const HelperCatalog& catalog,
                       const P7TerminalSet& terminal, HelperId id,
                       HelperKind kind, u8 width_bits, std::string* why) {
    if (!terminal.is_legal_helper(id)) {
        *why = "helper is not legal in the frozen terminal set";
        return false;
    }
    if (catalog.version != terminal.helper_catalog_version) {
        *why = "helper catalog version differs from the terminal set";
        return false;
    }
    for (const HelperCapability& capability : catalog.capabilities) {
        if (capability.id != id) {
            continue;
        }
        if (!capability.implemented || capability.kind != kind ||
            capability.width_bits != width_bits ||
            !capability.supports_linear_guest_address) {
            *why =
                "helper capability does not satisfy kind/width/linear-address "
                "requirements";
            return false;
        }
        return true;
    }
    *why = "helper capability is missing from the frozen HelperCatalog";
    return false;
}

bool choose_helper(const action::ActionNode& node, const HelperCatalog& catalog,
                   const P7TerminalSet& terminal, LoweringKind* kind,
                   std::optional<HelperId>* helper, std::string* why) {
    switch (node.kind) {
        case action::ActionKind::Assign:
        case action::ActionKind::Branch:
        case action::ActionKind::Jump:
        case action::ActionKind::Return:
        case action::ActionKind::CalleeSavedSave:
        case action::ActionKind::CalleeSavedRestore:
        case action::ActionKind::AbiCall:
            *kind = LoweringKind::Direct;
            helper->reset();
            return true;
        case action::ActionKind::Load: {
            const auto& payload =
                std::get<action::LoadPayload>(node.payload);
            const action::MemoryRef& mem = payload.mem;
            if (mem.kind == action::MemoryKind::StackArg ||
                mem.kind == action::MemoryKind::StackLocal) {
                if (mem.width_bits == 32 || mem.width_bits == 8) {
                    *kind = LoweringKind::Direct;
                    helper->reset();
                    return true;
                }
                *why = "Load stack width is not lowerable";
                return false;
            }
            if (mem.kind == action::MemoryKind::General) {
                HelperId id = HelperId::MemRd32;
                if (mem.width_bits == 32) {
                    id = HelperId::MemRd32;
                } else if (mem.width_bits == 8) {
                    id = HelperId::MemRd8;
                } else {
                    *why = "Load general memory width is not lowerable";
                    return false;
                }
                if (!catalog_can_lower(catalog, terminal, id,
                                       HelperKind::MemoryRead, mem.width_bits,
                                       why)) {
                    return false;
                }
                *kind = LoweringKind::Helper;
                *helper = id;
                return true;
            }
            *why = "Load memory kind is not lowerable";
            return false;
        }
        case action::ActionKind::Store: {
            const auto& payload =
                std::get<action::StorePayload>(node.payload);
            const action::MemoryRef& mem = payload.mem;
            if (mem.kind == action::MemoryKind::StackLocal) {
                if (mem.width_bits == 32 || mem.width_bits == 8) {
                    *kind = LoweringKind::Direct;
                    helper->reset();
                    return true;
                }
                *why = "Store local width is not lowerable";
                return false;
            }
            if (mem.kind == action::MemoryKind::General) {
                if (mem.width_bits != 32) {
                    *why = "Store general memory width is not lowerable";
                    return false;
                }
                if (!catalog_can_lower(catalog, terminal, HelperId::MemWr32,
                                       HelperKind::MemoryWrite, 32, why)) {
                    return false;
                }
                *kind = LoweringKind::Helper;
                *helper = HelperId::MemWr32;
                return true;
            }
            *why = "Store memory kind is not lowerable";
            return false;
        }
        case action::ActionKind::IntOp: {
            const auto& payload =
                std::get<action::IntOpPayload>(node.payload);
            if (!payload.has_source) {
                *kind = LoweringKind::Direct;
                helper->reset();
                return true;
            }
            if (payload.source.kind == action::ValueKind::Immediate ||
                payload.source.kind == action::ValueKind::GuestGpr) {
                *kind = LoweringKind::Direct;
                helper->reset();
                return true;
            }
            if (payload.source.kind == action::ValueKind::Memory) {
                const action::MemoryRef& mem = payload.source.mem;
                if (mem.kind == action::MemoryKind::StackArg ||
                    mem.kind == action::MemoryKind::StackLocal) {
                    *kind = LoweringKind::Direct;
                    helper->reset();
                    return true;
                }
                if (mem.kind == action::MemoryKind::General) {
                    if (mem.width_bits != 32) {
                        *why = "IntOp general memory source width is not "
                               "lowerable";
                        return false;
                    }
                    if (!catalog_can_lower(catalog, terminal,
                                           HelperId::MemRd32,
                                           HelperKind::MemoryRead, 32, why)) {
                        return false;
                    }
                    *kind = LoweringKind::Helper;
                    *helper = HelperId::MemRd32;
                    return true;
                }
                *why = "IntOp memory source kind is not lowerable";
                return false;
            }
            *why = "IntOp source kind is not lowerable";
            return false;
        }
        case action::ActionKind::Compare: {
            const auto& payload =
                std::get<action::ComparePayload>(node.payload);
            const action::ValueRef& rhs = payload.rhs;
            if (rhs.kind == action::ValueKind::Immediate ||
                rhs.kind == action::ValueKind::GuestGpr) {
                *kind = LoweringKind::Direct;
                helper->reset();
                return true;
            }
            if (rhs.kind == action::ValueKind::Memory) {
                const action::MemoryRef& mem = rhs.mem;
                if (mem.kind == action::MemoryKind::StackArg ||
                    mem.kind == action::MemoryKind::StackLocal) {
                    *kind = LoweringKind::Direct;
                    helper->reset();
                    return true;
                }
                if (mem.kind == action::MemoryKind::General) {
                    HelperId id = HelperId::MemRd32;
                    if (mem.width_bits == 32) {
                        id = HelperId::MemRd32;
                    } else if (mem.width_bits == 8) {
                        id = HelperId::MemRd8;
                    } else {
                        *why = "Compare general memory rhs width is not "
                               "lowerable";
                        return false;
                    }
                    if (!catalog_can_lower(catalog, terminal, id,
                                           HelperKind::MemoryRead,
                                           mem.width_bits, why)) {
                        return false;
                    }
                    *kind = LoweringKind::Helper;
                    *helper = id;
                    return true;
                }
                *why = "Compare memory rhs kind is not lowerable";
                return false;
            }
            *why = "Compare rhs kind is not lowerable";
            return false;
        }
        default:
            *why = "action kind is not lowerable in the M1b helper matrix";
            return false;
    }
}

}  // namespace

PassManifest p6_helper_selection_manifest() {
    PassManifest manifest;
    manifest.id = kPassP6HelperSelection;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Validate;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.reads_ir = {IrKind::Machine, IrKind::Action};
    manifest.writes_ir.clear();
    manifest.reads_analysis = {AnalysisId::ActionEffectFacts};
    manifest.produces_analysis = {AnalysisId::ActionLoweringPlan};
    RequirementRef helpers_requirement;
    helpers_requirement.kind = InputKind::HelperCatalog;
    RequirementRef terminal_requirement;
    terminal_requirement.kind = InputKind::TerminalSet;
    RequirementRef policy_requirement;
    policy_requirement.kind = InputKind::Policy;
    policy_requirement.unit = UnitId{UnitKind::Policy, 0,
                                     static_cast<u64>(PolicyId::M1aDefault)};
    manifest.requirements = {helpers_requirement, terminal_requirement,
                             policy_requirement};
    manifest.owner = Owner::Module03;
    return manifest;
}

PassManifest P6HelperSelectionPass::manifest() const {
    return p6_helper_selection_manifest();
}

PassResult P6HelperSelectionPass::run(const PassView& view) {
    PassResult result;
    const FunctionAnalysis* machine = view.machine();
    const action::ActionProgram* action = view.action();
    const HelperCatalog* helpers = view.helpers();
    const P7TerminalSet* terminal = view.terminal_set();
    const PolicySnapshot* policy = view.policy();
    const guest_ea function_ea =
        machine != nullptr ? machine->function_ea
                           : (action != nullptr ? action->function_ea : 0);
    if (machine == nullptr || action == nullptr || helpers == nullptr ||
        terminal == nullptr || policy == nullptr) {
        return fail_with(std::move(result), "p6.input_missing",
                         "P6 requires Machine, Action, HelperCatalog, "
                         "TerminalSet and Policy inputs",
                         function_ea);
    }
    if (action->function_ea != function_ea) {
        return fail_with(std::move(result), "p6.function_mismatch",
                         "ActionProgram and Machine function identity differ",
                         function_ea);
    }
    if (policy->id == PolicyId::None) {
        return fail_with(std::move(result), "p6.policy_invalid",
                         "P6 requires a non-None Policy snapshot", function_ea);
    }
    if (!(terminal->version == kM1bTerminalSetVersion)) {
        return fail_with(std::move(result), "p6.terminal_set_version",
                         "P6 requires the M1b terminal set version",
                         function_ea);
    }
    if (helpers->version != terminal->helper_catalog_version) {
        return fail_with(std::move(result), "p6.helper_catalog_mismatch",
                         "HelperCatalog version differs from the terminal "
                         "set's helper catalog version",
                         function_ea);
    }
    action::ActionProgramValidation action_validation;
    if (!action::validate_action_program(*action, &action_validation)) {
        return fail_with(std::move(result), "p6.invalid_action",
                         action_validation.code + ": " +
                             action_validation.reason,
                         function_ea);
    }
    if (!action::action_sources_unique(*action)) {
        return fail_with(std::move(result), "p6.duplicate_source",
                         "ActionProgram source EAs are not globally unique",
                         function_ea);
    }

    // A1 ActionEffectFacts (Nop no-effect proof); expected stamp is the
    // A1-published {Action, Policy}.
    CacheStamp effects_stamp;
    std::string stamp_error;
    if (!make_cache_stamp(view.versions(),
                          {InputKind::Action, InputKind::Policy},
                          &effects_stamp, &stamp_error)) {
        return fail_with(std::move(result), "p6.stamp_missing",
                         std::move(stamp_error), function_ea);
    }
    const std::shared_ptr<const ActionEffectFacts> effects =
        view.analyses().get<ActionEffectFacts>(
            AnalysisId::ActionEffectFacts, effects_stamp);
    if (effects == nullptr) {
        return fail_with(std::move(result), "p6.effect_facts_missing",
                         "P6 requires the A1 ActionEffectFacts analysis",
                         function_ea);
    }
    std::map<action::NodeId, const NodeEffectFacts*> effects_by_node;
    for (const NodeEffectFacts& facts : effects->nodes) {
        effects_by_node.emplace(facts.node, &facts);
    }

    // Single legacy support predicate (P-8): Machine is read only here for
    // the support gate and its instruction mnemonics.
    const std::vector<EmitterSupportFailure> failures =
        collect_emitter_support_failures(function_ea, *machine);
    // P4 resolves a planned indirect call into an AbiCall. The legacy support
    // predicate still reports the Machine call form as IndirectCall; a
    // resolved AbiCall at the same EA is the authority that the call is now
    // lowerable. Unconverted indirect calls stay CallSite and remain rejected.
    std::set<guest_ea> resolved_call_eas;
    for (const action::ActionNode& node : action->nodes) {
        if (node.kind == action::ActionKind::AbiCall) {
            resolved_call_eas.insert(
                std::get<action::AbiCallPayload>(node.payload).call_ea);
        }
    }
    std::map<guest_ea, const EmitterSupportFailure*> failures_by_ea;
    for (const EmitterSupportFailure& failure : failures) {
        if (resolved_call_eas.count(failure.insn_ea) != 0) {
            continue;
        }
        failures_by_ea.emplace(failure.insn_ea, &failure);
    }
    std::map<guest_ea, const action::ActionNode*> node_by_source_ea;
    for (const action::ActionNode& node : action->nodes) {
        for (const SourceRef& source : node.sources) {
            node_by_source_ea.emplace(source.ea, &node);
        }
    }
    // A support failure whose source EA no longer has a node means a
    // predecessor removed a failing node; P6 fails closed with the old support
    // diagnostic.
    for (const EmitterSupportFailure& failure : failures) {
        if (node_by_source_ea.find(failure.insn_ea) ==
            node_by_source_ea.end()) {
            return fail_with_diagnostic(std::move(result),
                                        support_diagnostic(failure));
        }
    }
    std::map<const action::ActionNode*, const EmitterSupportFailure*>
        failure_by_node;
    for (const action::ActionNode& node : action->nodes) {
        for (const SourceRef& source : node.sources) {
            const auto it = failures_by_ea.find(source.ea);
            if (it != failures_by_ea.end()) {
                failure_by_node.emplace(&node, it->second);
                break;
            }
        }
    }

    // P6 plan stamp: {Action, Machine, HelperCatalog, Policy}. TerminalSet is
    // an explicit version-gate input carried in the plan value, not a stamp
    // dependency.
    CacheStamp plan_stamp;
    if (!make_cache_stamp(view.versions(),
                          {InputKind::Action, InputKind::Machine,
                           InputKind::HelperCatalog, InputKind::Policy},
                          &plan_stamp, &stamp_error)) {
        return fail_with(std::move(result), "p6.stamp_missing",
                         std::move(stamp_error), function_ea);
    }

    std::vector<LoweringDecision> decisions;
    std::optional<PassDiagnostic> support_failure;
    decisions.reserve(action->nodes.size());

    for (const action::ActionNode& node : action->nodes) {
        LoweringDecision decision;
        decision.node = node.id;

        const auto failure_it = failure_by_node.find(&node);
        if (failure_it != failure_by_node.end()) {
            // WORKAROUND: the current support predicate rejects forms whose
            // lowering is not implemented yet; fail closed at P6.
            PassDiagnostic diagnostic = support_diagnostic(*failure_it->second);
            if (!support_failure.has_value()) {
                support_failure = diagnostic;
            }
            decision.kind = LoweringKind::Unsupported;
            decision.failure = diagnostic;
        } else if (node.kind == action::ActionKind::Nop) {
            const auto fact_it = effects_by_node.find(node.id);
            const bool proven_no_effect =
                fact_it != effects_by_node.end() &&
                fact_it->second->no_effect_proof;
            if (proven_no_effect) {
                decision.kind = LoweringKind::ExplicitDrop;
            } else {
                PassDiagnostic diagnostic = generic_unsupported(
                    *action, node,
                    "Nop has no A1 no_effect_proof; not dropped");
                decision.kind = LoweringKind::Unsupported;
                decision.failure = diagnostic;
            }
        } else {
            LoweringKind kind = LoweringKind::Direct;
            std::optional<HelperId> helper;
            std::string why;
            bool lowerable = terminal->accepts(node, *helpers);
            if (!lowerable) {
                why = "action form is not legal in the M1b terminal set";
            } else if (!choose_helper(node, *helpers, *terminal, &kind,
                                      &helper, &why)) {
                lowerable = false;
            }
            if (lowerable) {
                decision.kind = kind;
                decision.helper = helper;
            } else {
                // WORKAROUND: the helper matrix only covers the currently
                // supported action forms; fail closed for the rest.
                PassDiagnostic diagnostic =
                    generic_unsupported(*action, node, why);
                decision.kind = LoweringKind::Unsupported;
                decision.failure = diagnostic;
            }
        }
        decisions.push_back(std::move(decision));
    }

    ActionLoweringPlan plan;
    plan.action_revision = action->revision;
    plan.terminal_set_version = terminal->version;
    plan.helper_catalog_version = helpers->version;
    plan.decisions = std::move(decisions);
    plan.support_failure = std::move(support_failure);

    const UnitId unit{UnitKind::Function, 0, action->function_ea};
    AnalysisSubmission submission;
    submission.id = AnalysisIdentity{AnalysisId::ActionLoweringPlan, unit};
    submission.stamp = std::move(plan_stamp);
    submission.value = std::make_shared<const ActionLoweringPlan>(std::move(plan));

    result.ok = true;
    result.changed = false;
    result.published_analyses.push_back(std::move(submission));
    return result;
}

}  // namespace age::engine::codegen
