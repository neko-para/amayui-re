// Module 03 M4 test-only P2 IdiomRewrites pass (design-03-m4-idiom §4/§5).
#include "codegen/action_idiom.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "codegen/action_analysis.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen {

namespace {

PassResult fail_result(PassResult result, const char* code, std::string reason,
                       guest_ea function_ea) {
    result.ok = false;
    result.changed = false;
    result.next_action.reset();
    result.coverage_items.clear();
    result.rule_hits.clear();
    result.produced.clear();
    PassDiagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.form = "p2_idiom_rewrites";
    diagnostic.reason = std::move(reason);
    diagnostic.function_ea = function_ea;
    diagnostic.pass = std::string(kPassP2IdiomRewrites);
    result.diagnostics.push_back(std::move(diagnostic));
    return result;
}

const NodeEffectFacts* effect_for(const ActionEffectFacts& effects,
                                  action::NodeId id) {
    for (const NodeEffectFacts& facts : effects.nodes) {
        if (facts.node == id) {
            return &facts;
        }
    }
    return nullptr;
}

bool effect_is_safe(const NodeEffectFacts& facts) {
    return !facts.barrier && !facts.unknown && !facts.has_control_effect &&
           facts.mems.empty() && !facts.may_throw;
}

}  // namespace

ZeroIdiomMatch match_zero_idiom(const action::ActionNode& node,
                                const ActionFlagsLiveness& liveness,
                                const ActionAvailabilityFacts& availability,
                                const ActionEffectFacts& effects,
                                const PolicySnapshot& policy) {
    ZeroIdiomMatch match;
    if (!action::is_zeroing_intop(node)) {
        return match;
    }
    match.pattern = true;
    if (node.sources.size() != 1) {
        match.reject_reason = "source_count";
        return match;
    }
    const auto live = liveness.live_after(node.id);
    if (!live.has_value()) {
        match.reject_reason = "flags_missing";
        return match;
    }
    if ((*live & policy.tracked_flags) != 0) {
        match.reject_reason = "flags_live";
        return match;
    }
    const NodeEffectFacts* node_effects = effect_for(effects, node.id);
    if (node_effects == nullptr) {
        match.reject_reason = "effect_missing";
        return match;
    }
    if (!effect_is_safe(*node_effects)) {
        match.reject_reason = "effect_not_safe";
        return match;
    }
    const NodeAvailability* node_avail =
        availability.node_for_source(node.sources.front().ea);
    if (node_avail == nullptr) {
        match.reject_reason = "availability_missing";
        return match;
    }
    if (!node_avail->fact_index.has_value() ||
        node_avail->status == AvailabilityStatus::UnknownProvenance) {
        match.reject_reason = "availability_unknown";
        return match;
    }
    return match;
}

namespace {

CoverageItem make_item(const action::ActionProgram& action,
                               const action::ActionNode& node) {
    CoverageItem item;
    item.barrier = BarrierId::B3_PrimitiveToComposite;
    item.item.barrier = BarrierId::B3_PrimitiveToComposite;
    item.item.kind = ItemKind::ActionNode;
    item.item.function_ea = action.function_ea;
    item.item.source_ea = node.sources.empty() ? 0 : node.sources.front().ea;
    item.kind = ItemKind::ActionNode;
    item.sources = node.sources;
    item.disposer = kPassP2IdiomRewrites;
    return item;
}

action::ActionNode make_zero_reg(const action::ActionNode& original,
                                 action::NodeId new_id) {
    const auto& intop = std::get<action::IntOpPayload>(original.payload);
    action::ActionNode node;
    node.id = new_id;
    node.kind = action::ActionKind::ZeroReg;
    node.sources = original.sources;
    node.inputs.clear();
    action::ValueRef output;
    output.kind = action::ValueKind::GuestGpr;
    output.gpr = intop.dst;
    output.width_bits = 32;
    output.byte_offset = 0;
    node.outputs.push_back(output);
    action::RegEffect effect;
    effect.gpr = intop.dst;
    effect.width_bits = 32;
    effect.byte_offset = 0;
    effect.read = false;
    effect.write = true;
    effect.clobber = false;
    node.effects.regs.push_back(effect);
    node.requirements.clear();
    action::ZeroRegPayload payload;
    payload.dst = intop.dst;
    payload.width_bits = 32;
    node.payload = payload;
    node.origin_nodes = {original.id};
    node.effect_proof = EffectProof{
        EffectProofKind::SafetyProof,
        "ZeroIdiom: xor/sub same-GPR zeroing; flags dead; no memory/call"};
    return node;
}

bool is_matching_intop(const action::ActionNode& node) {
    return action::is_zeroing_intop(node);
}

}  // namespace

PassManifest p2_idiom_rewrites_manifest() {
    PassManifest manifest;
    manifest.id = kPassP2IdiomRewrites;
    manifest.scope = Scope::Function;
    manifest.kind = PassKind::Transform;
    manifest.iteration = IterationSpec{IterationKind::Once, 0};
    manifest.barrier = BarrierId::B3_PrimitiveToComposite;
    manifest.coverage.barrier = BarrierId::B3_PrimitiveToComposite;
    manifest.coverage.input_domains = {InputDomainId::B3_PrimitiveActions};
    CoverageObligation obligation;
    obligation.domain = InputDomainId::B3_PrimitiveActions;
    obligation.kinds = {ItemKind::ActionNode};
    manifest.coverage.obligations = {obligation};
    // P2 main line only produces Transformed/Preserved: NoDrop, no gap path,
    // no terminal_legal. forward_to is filled by the test-only B3 finalizer.
    manifest.coverage.drop_policy = DropPolicy::NoDrop;
    manifest.coverage.preserve_policy = PreservePolicy::MustForward;
    manifest.coverage.allowed_drop_reasons.clear();
    manifest.coverage.allowed_gap_reasons = {
        GapReason::ActionLoweringNotImplemented, GapReason::Other};
    manifest.coverage.terminal_legal.clear();
    manifest.rule_order = {kRuleZeroIdiom};
    manifest.reads_ir = {IrKind::Action};
    manifest.writes_ir = {IrKind::Action};
    manifest.reads_analysis = {AnalysisId::ActionFlagsLiveness,
                               AnalysisId::ActionAvailability,
                               AnalysisId::ActionEffectFacts};
    manifest.produces_analysis.clear();
    RequirementRef policy_requirement;
    policy_requirement.kind = InputKind::Policy;
    policy_requirement.unit = UnitId{UnitKind::Policy, 0,
                                     static_cast<u64>(PolicyId::M1aDefault)};
    manifest.requirements = {policy_requirement};
    manifest.owner = Owner::Module03;
    return manifest;
}

PassManifest P2IdiomRewritesPass::manifest() const {
    return p2_idiom_rewrites_manifest();
}

PassResult P2IdiomRewritesPass::run(const PassView& view) {
    PassResult result;
    const action::ActionProgram* action = view.action();
    const PolicySnapshot* policy = view.policy();
    const guest_ea function_ea =
        action != nullptr ? action->function_ea : 0;
    if (action == nullptr || policy == nullptr) {
        return fail_result(std::move(result), "p2.input_missing",
                           "P2 requires Action and Policy inputs", function_ea);
    }
    action::ActionProgramValidation validation;
    if (!action::validate_action_program(*action, &validation)) {
        return fail_result(std::move(result), "p2.invalid_action",
                           validation.code + ": " + validation.reason,
                           function_ea);
    }
    if (!action::action_sources_unique(*action)) {
        return fail_result(std::move(result), "p2.invalid_action",
                           "ActionProgram source EAs are not globally unique",
                           function_ea);
    }
    // P2 requires the A1-published analyses under their declared stamps. A
    // missing analysis/stamp is fail closed (never recomputed here).
    CacheStamp liveness_stamp;
    CacheStamp effects_stamp;
    CacheStamp availability_stamp;
    std::string stamp_error;
    bool have_availability = false;
    if (!make_cache_stamp(view.versions(),
                          {InputKind::Action, InputKind::Policy},
                          &liveness_stamp, &stamp_error)) {
        return fail_result(std::move(result), "p2.analysis_missing",
                           std::move(stamp_error), function_ea);
    }
    if (!make_cache_stamp(view.versions(),
                          {InputKind::Action, InputKind::Policy},
                          &effects_stamp, &stamp_error)) {
        return fail_result(std::move(result), "p2.analysis_missing",
                           std::move(stamp_error), function_ea);
    }
    bool has_caller_abi = false;
    for (const InputDependency& dep : view.versions().deps) {
        if (dep.kind == InputKind::CallerAbi) {
            has_caller_abi = true;
            break;
        }
    }
    if (has_caller_abi) {
        have_availability = make_cache_stamp(
            view.versions(),
            {InputKind::Machine, InputKind::Action, InputKind::Policy,
             InputKind::CallerAbi},
            &availability_stamp, &stamp_error);
    } else {
        have_availability = make_cache_stamp(
            view.versions(),
            {InputKind::Machine, InputKind::Action, InputKind::Policy},
            &availability_stamp, &stamp_error);
    }
    if (!have_availability) {
        return fail_result(std::move(result), "p2.analysis_missing",
                           std::move(stamp_error), function_ea);
    }
    const std::shared_ptr<const ActionFlagsLiveness> liveness =
        view.analyses().get<ActionFlagsLiveness>(
            AnalysisId::ActionFlagsLiveness, liveness_stamp);
    const std::shared_ptr<const ActionAvailabilityFacts> availability =
        view.analyses().get<ActionAvailabilityFacts>(
            AnalysisId::ActionAvailability, availability_stamp);
    const std::shared_ptr<const ActionEffectFacts> effects =
        view.analyses().get<ActionEffectFacts>(
            AnalysisId::ActionEffectFacts, effects_stamp);
    if (liveness == nullptr || availability == nullptr || effects == nullptr) {
        return fail_result(std::move(result),
                           "p2.analysis_missing",
                           "P2 requires the A1 ActionFlagsLiveness, "
                           "ActionAvailability and ActionEffectFacts analyses",
                           function_ea);
    }

    action::ActionProgram program = *action;
    action::NodeId max_id{};
    for (const action::ActionNode& node : program.nodes) {
        if (max_id < node.id) {
            max_id = node.id;
        }
    }
    std::map<action::NodeId, action::NodeId> replacement;
    std::vector<action::ActionNode> new_nodes;
    std::vector<CoverageItem> coverage_items;
    std::vector<RuleHit> rule_hits;
    std::vector<action::NodeId> produced;
    bool next_id_valid = max_id.value != 0xFFFFFFFFu;

    for (const action::ActionNode& node : action->nodes) {
        CoverageItem item = make_item(*action, node);
        bool transformed = false;
        if (is_matching_intop(node)) {
            // The rule pattern matched; every precondition must hold or the
            // node stays Preserved (Rejected) without trying another rule.
            std::string reject_reason;
            const ZeroIdiomMatch match = match_zero_idiom(
                node, *liveness, *availability, *effects, *policy);
            if (!match.accepted()) {
                reject_reason = match.reject_reason.empty()
                                    ? std::string("precondition")
                                    : match.reject_reason;
            } else if (!next_id_valid) {
                reject_reason = "node_id_exhausted";
            }
            if (reject_reason.empty()) {
                action::NodeId new_id{max_id.value + 1};
                max_id = new_id;
                replacement.emplace(node.id, new_id);
                new_nodes.push_back(make_zero_reg(node, new_id));
                produced.push_back(new_id);
                item.disposition = CoverageDisposition::Transformed;
                item.outputs = {new_id};
                transformed = true;
                RuleHit hit;
                hit.rule = kRuleZeroIdiom;
                hit.input = item.item;
                hit.outcome = RuleOutcome::Matched;
                rule_hits.push_back(std::move(hit));
            } else {
                RuleHit hit;
                hit.rule = kRuleZeroIdiom;
                hit.input = item.item;
                hit.outcome = RuleOutcome::Rejected;
                hit.reason_code = reject_reason;
                rule_hits.push_back(std::move(hit));
            }
        }
        if (!transformed) {
            item.disposition = CoverageDisposition::Preserved;
            item.terminal_legal = false;
        }
        coverage_items.push_back(std::move(item));
    }

    if (!replacement.empty()) {
        std::vector<action::ActionNode> kept;
        kept.reserve(program.nodes.size());
        for (action::ActionNode& node : program.nodes) {
            if (replacement.find(node.id) != replacement.end()) {
                continue;  // consumed/retired input node
            }
            kept.push_back(std::move(node));
        }
        for (action::ActionNode& node : new_nodes) {
            kept.push_back(std::move(node));
        }
        std::sort(kept.begin(), kept.end(),
                  [](const action::ActionNode& a,
                     const action::ActionNode& b) { return a.id < b.id; });
        program.nodes = std::move(kept);
        for (action::ActionBlock& block : program.blocks) {
            for (action::NodeId& id : block.nodes) {
                const auto it = replacement.find(id);
                if (it != replacement.end()) {
                    id = it->second;
                }
            }
        }
        program.version = action::ActionIrVersion::M1b;
    }

    result.ok = true;
    result.changed = !replacement.empty();
    if (result.changed) {
        result.next_action = std::move(program);
    }
    result.coverage_items = std::move(coverage_items);
    result.rule_hits = std::move(rule_hits);
    result.produced = std::move(produced);
    return result;
}

}  // namespace age::engine::codegen
