// Module 03 M1b-1b: P6 HelperSelection candidate pass
// (design-03-m1b-action-lowering §4.5, §6.1/§6.2, H1/P-8/M13/L-7).
//
// P6 is the single Action-level support gate + helper selector: it reuses the
// shared legacy support predicate (Machine is read only for that predicate and
// its mnemonic per P-8), decides Direct/Helper from the frozen helper matrix
// (Action/analysis/catalog only), records Nop as the only ExplicitDrop, records
// every unsupported form as KnownGap(Unsupported), and publishes the
// ActionLoweringPlan for the later P7 consumer. It does not change the Action,
// does not emit C++/output, and does not consume P7/lowering flags.
#include "codegen/action_helper_selection.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_analysis.h"
#include "codegen/action_lowering.h"
#include "codegen/action_pass_util.h"
#include "codegen/barrier_ledger.h"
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
    result.coverage_items.clear();
    result.drop_decisions.clear();
    result.known_gaps.clear();
    result.published_analyses.clear();
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

PassDiagnostic support_diagnostic(const EmitterSupportFailure& failure) {
    return pass_diagnostic_from_generation(failure.diagnostic,
                                           kPassP6HelperSelection);
}

struct GapTarget {
    Owner owner = Owner::Module03;
    const char* target_slice = "M5/current-support";
    const char* deferred_plan = nullptr;
    const char* proof_detail = nullptr;
};

constexpr GapTarget kEhTarget{
    Owner::Module06, "M5-EH",
    "M5 EH/segment support (P6 support failure; the consumer fails closed)",
    "EH/segment form is rejected by the current support predicate; no "
    "lowering is performed"};
constexpr GapTarget kCurrentSupportTarget{
    Owner::Module03, "M5/current-support",
    "M5/current-support form lowering (P6 support failure; the consumer fails "
    "closed)",
    "form is not lowerable by the frozen helper catalog; no lowering is "
    "performed"};
constexpr GapTarget kRouteTarget{
    Owner::Module03, "M6/route",
    "M6/route indirect-call support (P6 support failure; the consumer fails "
    "closed)",
    "indirect call target/route is unsupported; no lowering is performed"};

bool is_eh_or_segment_opaque(const action::ActionNode& node) {
    if (node.kind != action::ActionKind::Opaque) {
        return false;
    }
    const auto& payload = std::get<action::OpaquePayload>(node.payload);
    return payload.reason == action::OpaqueReason::EhStructuralForm ||
           payload.reason == action::OpaqueReason::SegmentAccessForm;
}

bool is_indirect_call_node(const action::ActionNode& node) {
    if (node.kind != action::ActionKind::CallSite) {
        return false;
    }
    const auto& payload = std::get<action::CallSitePayload>(node.payload);
    return payload.target_form != action::CallTargetForm::Direct;
}

const GapTarget& gap_target_for_failure(
    const EmitterSupportFailure& failure, const action::ActionNode& node) {
    if (failure.kind == EmitterSupportFailureKind::IndirectCall) {
        return kRouteTarget;
    }
    if (failure.kind == EmitterSupportFailureKind::Fs0 ||
        is_eh_or_segment_opaque(node)) {
        return kEhTarget;
    }
    // LEA/frame/ESP/16-bit/RMW/nonlocal/absolute-frame read/structural and
    // unclaimed body push/AddEsp all stay with the current-support slice.
    return kCurrentSupportTarget;
}

const GapTarget& gap_target_for_node(const action::ActionNode& node) {
    if (is_eh_or_segment_opaque(node)) {
        return kEhTarget;
    }
    if (is_indirect_call_node(node)) {
        return kRouteTarget;
    }
    return kCurrentSupportTarget;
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

// M3a-2a: a matched Abort/Trap rule is not activated (no termination output).
// The caller keeps the old first-failure code/form/mnemonic and only prefixes
// the reason with the explicit M3a-2a runtime-not-ready explanation.
PassDiagnostic with_requested_fallback_note(PassDiagnostic diagnostic,
                                            GapFallback requested) {
    diagnostic.reason =
        "M3a-2a: explicit " + std::string(gap_fallback_name(requested)) +
        " fallback rule is not activated: the 07/12 termination runtime is not "
        "ready; product fails closed. " +
        diagnostic.reason;
    return diagnostic;
}

KnownGap make_gap(const action::ActionProgram& action,
                  const action::ActionNode& node, const ItemId& item,
                  const GapTarget& target, const PolicySnapshot& policy,
                  GapFallback* requested_fallback = nullptr) {
    KnownGap gap;
    gap.item = item;
    gap.recorder = kPassP6HelperSelection;
    gap.owner = target.owner;
    gap.input_revision = action.revision;
    gap.reason = GapReason::ActionLoweringNotImplemented;
    gap.target_slice = target.target_slice;
    gap.deferred_plan = target.deferred_plan;
    gap.sources = node.sources;
    const GenerationFallbackPolicy& fallback_policy = policy.fallback_policy;
    const GenerationFallbackRule* rule = match_generation_fallback_rule(
        fallback_policy, gap.reason, target.owner,
        std::string(target.target_slice), fallback_policy.id);
    const GapFallback requested =
        rule != nullptr ? rule->fallback : GapFallback::Unsupported;
    if (requested_fallback != nullptr) {
        *requested_fallback = requested;
    }
    // M3a-2a records only FailClosed/Unsupported as the actual product
    // behavior. A requested Abort/Trap rule is explicitly not activated and is
    // recorded as Unsupported with a proof that states the 2a limitation; the
    // owner/policy proof detail is carried through, never replaced by a faked
    // safety proof. A rule's FailClosed/Unsupported proof is used verbatim.
    // Provenance: a matched rule's policy id; no rule means no policy was
    // involved (None), matching KnownGap's documented field semantics and the
    // sidecar's policy_id projection.
    gap.policy = rule != nullptr ? rule->policy : PolicyId::None;
    if (rule == nullptr) {
        gap.fallback = GapFallback::Unsupported;
        gap.product_behavior = ProductBehavior::Unsupported;
        gap.effect_proof =
            EffectProof{EffectProofKind::UnsupportedProof, target.proof_detail};
    } else if (requested == GapFallback::FailClosed ||
               requested == GapFallback::Unsupported) {
        gap.fallback = effective_generation_fallback(requested);
        gap.product_behavior = gap.fallback;
        gap.effect_proof = rule->proof;
    } else {
        gap.fallback = GapFallback::Unsupported;
        gap.product_behavior = ProductBehavior::Unsupported;
        gap.effect_proof = EffectProof{
            EffectProofKind::UnsupportedProof,
            "M3a-2a: requested " + std::string(gap_fallback_name(requested)) +
                " fallback is not activated (the 07/12 termination runtime is "
                "not ready); product fails closed. owner proof: " +
                rule->proof.detail};
    }
    GapKey key;
    key.barrier = item.barrier;
    key.item = item;
    key.reason = gap.reason;
    key.target_slice = gap.target_slice;
    gap.id = make_gap_id(key);
    return gap;
}

DropDecision make_nop_drop(const action::ActionProgram& action,
                           const action::ActionNode& node,
                           const ItemId& item, const PolicySnapshot& policy) {
    DropDecision drop;
    drop.barrier = BarrierId::B5_ActionToOutput;
    drop.pass = kPassP6HelperSelection;
    drop.item = item;
    drop.input_revision = action.revision;
    drop.reason = DropReason::Nop;
    drop.lifetime = DropLifetime::Permanent;
    drop.owner = Owner::Module03;
    drop.sources = node.sources;
    drop.evidence =
        Evidence{EvidenceKind::NoEffect,
                 "A1 ActionEffectFacts.no_effect_proof for the Nop node"};
    drop.effect_proof =
        EffectProof{EffectProofKind::NoObservableEffect,
                    "Nop carries no register/memory/flags/stack effects"};
    drop.policy = policy.id;
    DropKey key;
    key.barrier = drop.barrier;
    key.item = drop.item;
    key.pass = drop.pass;
    key.reason = drop.reason;
    drop.id = make_drop_id(key);
    return drop;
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
        case action::ActionKind::ZeroReg:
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

namespace {

// M4 test-only terminal set selection by configured version. The product
// default (v2) keeps the exact existing set.
P7TerminalSet terminal_set_for_version(TerminalSetVersion version) {
    if (version == kM4TerminalSetVersion) {
        return make_m4_terminal_set();
    }
    if (version == kM1bTerminalSetVersion) {
        return make_m1b_terminal_set();
    }
    P7TerminalSet unknown;
    unknown.version = version;
    unknown.legal_actions.clear();
    unknown.reserved_actions.clear();
    return unknown;
}

}  // namespace

PassManifest p6_helper_selection_manifest(TerminalSetVersion terminal_version) {
    const P7TerminalSet m1b_terminal = terminal_set_for_version(terminal_version);
    PassManifest manifest;
    manifest.id = kPassP6HelperSelection;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Validate;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.barrier = BarrierId::B5_ActionToOutput;
    manifest.coverage.barrier = BarrierId::B5_ActionToOutput;
    manifest.coverage.input_domains = {InputDomainId::B5_LowerableActions};
    CoverageObligation obligation;
    obligation.domain = InputDomainId::B5_LowerableActions;
    obligation.kinds = {ItemKind::ActionNode};
    manifest.coverage.obligations = {obligation};
    // H1: the only drop P6 may decide is Nop; the P3 frame-structure drop
    // reason belongs to P3 only.
    manifest.coverage.allowed_drop_reasons = {DropReason::Nop};
    manifest.coverage.allowed_gap_reasons = {
        GapReason::ActionLoweringNotImplemented};
    manifest.coverage.drop_policy = DropPolicy::ExplicitDecisionOnly;
    manifest.coverage.preserve_policy = PreservePolicy::TerminalOnly;
    manifest.coverage.terminal_legal = m1b_terminal.legal_actions;
    manifest.coverage.terminal_set_version = terminal_version;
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
    return p6_helper_selection_manifest(terminal_version_);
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
    // M3a-2a D15 fallback policy: pure validation of the explicit policy, plus
    // the snapshot consistency gate. A non-default policy must carry a
    // non-zero revision and the Policy snapshot must carry that same revision,
    // so the existing Policy dependency/P6 plan stamp changes (stale plans
    // miss). The default empty policy keeps the legacy PolicySnapshot{}.
    {
        std::string policy_error;
        if (!validate_generation_fallback_policy(policy->fallback_policy,
                                                 &policy_error)) {
            return fail_with(std::move(result), "p6.fallback_policy_invalid",
                             std::move(policy_error), function_ea);
        }
        if (!is_default_generation_fallback_policy(policy->fallback_policy)) {
            if (policy->fallback_policy.id != policy->id) {
                return fail_with(std::move(result),
                                 "p6.fallback_policy_invalid",
                                 "fallback policy id differs from the Policy "
                                 "snapshot id",
                                 function_ea);
            }
            if (policy->revision != policy->fallback_policy.revision) {
                return fail_with(std::move(result),
                                 "p6.fallback_policy_invalid",
                                 "Policy snapshot revision does not carry the "
                                 "fallback policy revision",
                                 function_ea);
            }
        }
    }
    if (!(terminal->version == terminal_version_)) {
        return fail_with(std::move(result), "p6.terminal_set_version",
                         "P6 requires the configured terminal set version " +
                             std::to_string(terminal_version_.value),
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
    std::map<guest_ea, const EmitterSupportFailure*> failures_by_ea;
    for (const EmitterSupportFailure& failure : failures) {
        failures_by_ea.emplace(failure.insn_ea, &failure);
    }
    std::map<guest_ea, const action::ActionNode*> node_by_source_ea;
    for (const action::ActionNode& node : action->nodes) {
        for (const SourceRef& source : node.sources) {
            node_by_source_ea.emplace(source.ea, &node);
        }
    }
    // A support failure whose source EA no longer has a B5 node means a
    // predecessor removed a failing node; P6 fails closed with the old support
    // diagnostic and does not fabricate a B5 gap.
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
    std::vector<CoverageItem> coverage_items;
    std::vector<DropDecision> drop_decisions;
    std::vector<KnownGap> known_gaps;
    std::optional<PassDiagnostic> support_failure;
    decisions.reserve(action->nodes.size());
    coverage_items.reserve(action->nodes.size());

    for (const action::ActionNode& node : action->nodes) {
        CoverageItem item;
        item.barrier = BarrierId::B5_ActionToOutput;
        item.item.barrier = BarrierId::B5_ActionToOutput;
        item.item.kind = ItemKind::ActionNode;
        item.item.function_ea = action->function_ea;
        item.item.source_ea = node.sources.empty() ? 0 : node.sources.front().ea;
        item.kind = ItemKind::ActionNode;
        item.sources = node.sources;
        item.disposer = kPassP6HelperSelection;

        LoweringDecision decision;
        decision.node = node.id;

        const auto failure_it = failure_by_node.find(&node);
        if (failure_it != failure_by_node.end()) {
            PassDiagnostic diagnostic = support_diagnostic(*failure_it->second);
            GapFallback requested = GapFallback::Unsupported;
            KnownGap gap = make_gap(
                *action, node, item.item,
                gap_target_for_failure(*failure_it->second, node), *policy,
                &requested);
            if (requested == GapFallback::Abort ||
                requested == GapFallback::Trap) {
                diagnostic =
                    with_requested_fallback_note(std::move(diagnostic),
                                                 requested);
            }
            if (!support_failure.has_value()) {
                support_failure = diagnostic;
            }
            decision.kind = LoweringKind::Unsupported;
            decision.failure = diagnostic;
            item.disposition = CoverageDisposition::KnownGap;
            item.known_gap = gap;
            known_gaps.push_back(gap);
        } else if (node.kind == action::ActionKind::Nop) {
            const auto fact_it = effects_by_node.find(node.id);
            const bool proven_no_effect =
                fact_it != effects_by_node.end() &&
                fact_it->second->no_effect_proof;
            if (proven_no_effect) {
                decision.kind = LoweringKind::ExplicitDrop;
                DropDecision drop = make_nop_drop(*action, node, item.item,
                                                  *policy);
                item.disposition = CoverageDisposition::ExplicitDrop;
                item.drop = drop;
                drop_decisions.push_back(drop);
            } else {
                PassDiagnostic diagnostic = generic_unsupported(
                    *action, node,
                    "Nop has no A1 no_effect_proof; not dropped");
                GapFallback requested = GapFallback::Unsupported;
                KnownGap gap = make_gap(*action, node, item.item,
                                        gap_target_for_node(node), *policy,
                                        &requested);
                if (requested == GapFallback::Abort ||
                    requested == GapFallback::Trap) {
                    diagnostic = with_requested_fallback_note(
                        std::move(diagnostic), requested);
                }
                decision.kind = LoweringKind::Unsupported;
                decision.failure = diagnostic;
                item.disposition = CoverageDisposition::KnownGap;
                item.known_gap = gap;
                known_gaps.push_back(gap);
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
                item.disposition = CoverageDisposition::Preserved;
                item.terminal_legal = true;
                // Terminal at B5: no forward_to.
            } else {
                PassDiagnostic diagnostic =
                    generic_unsupported(*action, node, why);
                GapFallback requested = GapFallback::Unsupported;
                KnownGap gap = make_gap(*action, node, item.item,
                                        gap_target_for_node(node), *policy,
                                        &requested);
                if (requested == GapFallback::Abort ||
                    requested == GapFallback::Trap) {
                    diagnostic = with_requested_fallback_note(
                        std::move(diagnostic), requested);
                }
                decision.kind = LoweringKind::Unsupported;
                decision.failure = diagnostic;
                item.disposition = CoverageDisposition::KnownGap;
                item.known_gap = gap;
                known_gaps.push_back(gap);
            }
        }
        decisions.push_back(std::move(decision));
        coverage_items.push_back(std::move(item));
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
    result.coverage_items = std::move(coverage_items);
    result.drop_decisions = std::move(drop_decisions);
    result.known_gaps = std::move(known_gaps);
    result.published_analyses.push_back(std::move(submission));
    return result;
}

}  // namespace age::engine::codegen
