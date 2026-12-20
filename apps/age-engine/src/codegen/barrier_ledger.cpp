// Module 03 M1a-2 BarrierLedger / B1 root batch / B2 domain / D15 policy
// (design-03-m1a-action-ir §7).
#include "codegen/barrier_ledger.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "codegen/function_validation.h"
#include "codegen/pass_pipeline.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

namespace {

bool fail(std::vector<PassDiagnostic>* diagnostics, const char* code,
          std::string reason, const PassId& pass = {}) {
    if (diagnostics != nullptr) {
        PassDiagnostic diagnostic;
        diagnostic.code = code;
        diagnostic.form = "barrier_ledger";
        diagnostic.reason = std::move(reason);
        if (!pass.empty()) {
            diagnostic.pass = pass;
        }
        diagnostics->push_back(std::move(diagnostic));
    }
    return false;
}

void merge_items(std::vector<ItemId>& destination,
                 const std::vector<ItemId>& additions) {
    if (additions.empty()) {
        return;
    }
    std::vector<ItemId> merged;
    merged.reserve(destination.size() + additions.size());
    std::merge(destination.begin(), destination.end(), additions.begin(),
               additions.end(), std::back_inserter(merged));
    merged.erase(std::unique(merged.begin(), merged.end()), merged.end());
    destination.swap(merged);
}

bool is_later_barrier(BarrierId from, BarrierId to) {
    if (to == BarrierId::None) {
        return false;
    }
    return static_cast<u8>(to) > static_cast<u8>(from);
}

bool barrier_mode_valid(BarrierId barrier, InputDomainId id,
                        BarrierDomainMode mode) {
    if (barrier == BarrierId::B1_FunctionToMachine &&
        id == InputDomainId::B1_FrontendAnalyzeFailedRoots) {
        return mode == BarrierDomainMode::RootDiagnosticOnly;
    }
    if (barrier == BarrierId::B2_MachineToAction &&
        id == InputDomainId::B2_FunctionMachineInstructions) {
        return mode == BarrierDomainMode::Full;
    }
    if (barrier == BarrierId::B4_CallSiteAndPlan &&
        (id == InputDomainId::B4_CallActions ||
         id == InputDomainId::B4_PlanBoundActions)) {
        return mode == BarrierDomainMode::Full;
    }
    if (barrier == BarrierId::B5_ActionToOutput &&
        id == InputDomainId::B5_LowerableActions) {
        return mode == BarrierDomainMode::Full;
    }
    return false;
}

KnownGap make_frontend_inventory_gap(guest_ea root_ea) {
    KnownGap gap;
    gap.item.barrier = BarrierId::B1_FunctionToMachine;
    gap.item.kind = ItemKind::FunctionRoot;
    gap.item.function_ea = root_ea;
    gap.item.source_ea = root_ea;
    gap.item.ordinal = 0;
    gap.recorder = kPassF1MachineFrontend;
    gap.owner = Owner::Module03;
    gap.input_revision = 0;
    gap.reason = GapReason::FrontendInventoryNotImplemented;
    gap.target_slice = "M3b";
    gap.deferred_plan =
        "M3b frontend inventory; root-level diagnostic until then";
    gap.fallback = GapFallback::FailClosed;
    gap.product_behavior = ProductBehavior::FailClosed;
    gap.sources = {SourceRef{root_ea, 0}};
    gap.effect_proof = EffectProof{EffectProofKind::FailClosed,
                                   "product generation fails closed; no output"};
    GapKey key;
    key.barrier = BarrierId::B1_FunctionToMachine;
    key.item = gap.item;
    key.reason = gap.reason;
    key.target_slice = gap.target_slice;
    gap.id = make_gap_id(key);
    return gap;
}

bool root_gap_canonical(const KnownGap& gap, guest_ea root_ea,
                        std::string* why) {
    const auto bad = [&](const char* message) {
        if (why != nullptr) {
            *why = message;
        }
        return false;
    };
    if (gap.item.barrier != BarrierId::B1_FunctionToMachine ||
        gap.item.kind != ItemKind::FunctionRoot ||
        gap.item.function_ea != root_ea || gap.item.source_ea != root_ea ||
        gap.item.ordinal != 0) {
        return bad("root gap item key is not the canonical B1 root item");
    }
    if (gap.recorder != kPassF1MachineFrontend) {
        return bad("root gap recorder is not the F1 frontend recorder");
    }
    if (gap.owner != Owner::Module03) {
        return bad("root gap owner is not Module03");
    }
    if (gap.input_revision != 0) {
        return bad("root gap input_revision must be 0 (no Machine snapshot)");
    }
    if (gap.reason != GapReason::FrontendInventoryNotImplemented) {
        return bad("root gap reason is not FrontendInventoryNotImplemented");
    }
    if (gap.target_slice != "M3b") {
        return bad("root gap target_slice is not M3b");
    }
    if (gap.deferred_plan.empty()) {
        return bad("root gap deferred_plan is empty");
    }
    if (gap.fallback != GapFallback::FailClosed ||
        gap.product_behavior != ProductBehavior::FailClosed) {
        return bad("root gap must be FailClosed");
    }
    if (gap.sources.size() != 1 || gap.sources.front().ea != root_ea ||
        gap.sources.front().length != 0) {
        return bad("root gap sources are not {root_ea, 0}");
    }
    if (gap.effect_proof.kind != EffectProofKind::FailClosed ||
        gap.effect_proof.detail.empty()) {
        return bad("root gap effect proof is not FailClosed");
    }
    GapKey key;
    key.barrier = BarrierId::B1_FunctionToMachine;
    key.item = gap.item;
    key.reason = gap.reason;
    key.target_slice = gap.target_slice;
    if (!(gap.id == make_gap_id(key))) {
        return bad("root gap id is not canonical");
    }
    std::string policy_reason;
    if (!validate_known_gap_policy(gap, &policy_reason)) {
        return bad("root gap violates KnownGap policy");
    }
    return true;
}

bool same_drop_policy(const DropDecision& drop, std::string* why) {
    const auto bad = [&](const char* message) {
        if (why != nullptr) {
            *why = message;
        }
        return false;
    };
    if (drop.pass.empty()) {
        return bad("DropDecision has no pass");
    }
    if (drop.owner == Owner::Unknown) {
        return bad("DropDecision owner is Unknown");
    }
    if (drop.sources.empty()) {
        return bad("DropDecision has no sources");
    }
    if (drop.evidence.kind == EvidenceKind::None) {
        return bad("DropDecision evidence is None");
    }
    if (drop.effect_proof.kind == EffectProofKind::None ||
        drop.effect_proof.detail.empty()) {
        return bad("DropDecision effect proof is missing");
    }
    if (drop.policy == PolicyId::None) {
        return bad("DropDecision policy is None");
    }
    DropKey key;
    key.barrier = drop.barrier;
    key.item = drop.item;
    key.pass = drop.pass;
    key.reason = drop.reason;
    if (!(drop.id == make_drop_id(key))) {
        return bad("DropDecision id is not canonical");
    }
    return true;
}

}  // namespace

GapId make_gap_id(const GapKey& key) {
    GapId id;
    id.key = key;
    return id;
}

DropId make_drop_id(const DropKey& key) {
    DropId id;
    id.key = key;
    return id;
}

GenerationOutcome outcome_for_fallback(GapFallback fallback) {
    switch (fallback) {
        case GapFallback::FailClosed:
        case GapFallback::Unsupported:
            return GenerationOutcome::Failed;
        case GapFallback::Abort:
        case GapFallback::Trap:
            return GenerationOutcome::GeneratedWithKnownGapFallback;
    }
    return GenerationOutcome::Failed;
}

bool is_clean_success(GenerationOutcome outcome) {
    return outcome == GenerationOutcome::Generated;
}

bool validate_known_gap_policy(const KnownGap& gap, std::string* reason) {
    const auto bad = [&](const char* message) {
        if (reason != nullptr) {
            *reason = message;
        }
        return false;
    };
    if (gap.recorder.empty()) {
        return bad("KnownGap recorder is empty");
    }
    if (gap.owner == Owner::Unknown) {
        return bad("KnownGap owner is Unknown");
    }
    if (gap.item.barrier == BarrierId::None) {
        return bad("KnownGap item has no barrier");
    }
    if (gap.target_slice.empty()) {
        return bad("KnownGap target_slice is empty");
    }
    if (gap.deferred_plan.empty()) {
        return bad("KnownGap deferred_plan is empty");
    }
    if (gap.sources.empty()) {
        return bad("KnownGap has no sources");
    }
    if (gap.fallback != gap.product_behavior) {
        return bad("KnownGap fallback differs from product_behavior");
    }
    const GapKey key{gap.item.barrier, gap.item, gap.reason,
                     gap.target_slice};
    if (!(gap.id == make_gap_id(key))) {
        return bad("KnownGap id is not canonical");
    }
    switch (gap.fallback) {
        case GapFallback::FailClosed:
            if (gap.effect_proof.kind != EffectProofKind::FailClosed ||
                gap.effect_proof.detail.empty()) {
                return bad("FailClosed KnownGap requires a FailClosed proof");
            }
            break;
        case GapFallback::Abort:
        case GapFallback::Trap:
            if (gap.effect_proof.kind != EffectProofKind::SafetyProof ||
                gap.effect_proof.detail.empty()) {
                return bad("Abort/Trap KnownGap requires a SafetyProof");
            }
            break;
        case GapFallback::Unsupported:
            if (gap.effect_proof.kind != EffectProofKind::UnsupportedProof ||
                gap.effect_proof.detail.empty()) {
                return bad("Unsupported KnownGap requires an UnsupportedProof");
            }
            break;
    }
    return true;
}

RootDiagnosticBatch make_frontend_inventory_batch(
    std::span<const RootFrontendObservation> observations) {
    RootDiagnosticBatch batch;
    batch.barrier = BarrierId::B1_FunctionToMachine;
    batch.domain_id = InputDomainId::B1_FrontendAnalyzeFailedRoots;
    batch.mode = BarrierDomainMode::RootDiagnosticOnly;
    batch.observations.assign(observations.begin(), observations.end());
    for (const RootFrontendObservation& observation : observations) {
        if (observation.analysis_failed) {
            batch.gaps.push_back(
                make_frontend_inventory_gap(observation.root_ea));
        }
    }
    return batch;
}

std::vector<ItemId> enumerate_b2_machine_domain(
    const FunctionAnalysis& analysis) {
    std::vector<ItemId> items;
    for (const CfgBlock& block : analysis.cfg.blocks) {
        for (const std::size_t index : block.insn_indices) {
            if (index >= analysis.insns.size()) {
                continue;
            }
            ItemKey key;
            key.barrier = BarrierId::B2_MachineToAction;
            key.kind = ItemKind::MachineInstruction;
            key.function_ea = analysis.function_ea;
            key.source_ea = analysis.insns[index].insn.ea;
            key.ordinal = 0;
            items.push_back(key);
        }
    }
    return items;
}

namespace {

ItemId action_item(BarrierId barrier, const action::ActionProgram& program,
                   const action::ActionNode& node) {
    ItemKey key;
    key.barrier = barrier;
    key.kind = ItemKind::ActionNode;
    key.function_ea = program.function_ea;
    key.source_ea = node.sources.empty() ? 0 : node.sources.front().ea;
    key.ordinal = 0;
    return key;
}

bool is_call_action_kind(action::ActionKind kind) {
    return kind == action::ActionKind::CallSite ||
           kind == action::ActionKind::CallArgPush ||
           kind == action::ActionKind::CallCleanup;
}

bool plan_bound_opaque_reason(action::OpaqueReason reason) {
    switch (reason) {
        case action::OpaqueReason::EhStructuralForm:
        case action::OpaqueReason::SegmentAccessForm:
        case action::OpaqueReason::FrameRegisterValue:
        case action::OpaqueReason::StackPopToValue:
        case action::OpaqueReason::UnsupportedStructuralForm:
            return true;
        default:
            return false;
    }
}

}  // namespace

std::vector<ItemId> enumerate_b4_call_action_domain(
    const action::ActionProgram& program) {
    std::vector<ItemId> items;
    for (const action::ActionNode& node : program.nodes) {
        if (!is_call_action_kind(node.kind)) {
            continue;
        }
        items.push_back(action_item(BarrierId::B4_CallSiteAndPlan, program,
                                    node));
    }
    return items;
}

bool b4_plan_bound_action(const action::ActionNode& node,
                          const FunctionAnalysis& analysis) {
    if (is_call_action_kind(node.kind)) {
        return false;
    }
    if (node.kind == action::ActionKind::FrameStructure ||
        node.kind == action::ActionKind::AddressOf) {
        return true;
    }
    if (node.kind == action::ActionKind::Opaque) {
        const auto& payload =
            std::get<action::OpaquePayload>(node.payload);
        if (plan_bound_opaque_reason(payload.reason)) {
            return true;
        }
    }
    for (const SourceRef& source : node.sources) {
        for (const FrameAccessFact& access : analysis.facts.frame_accesses) {
            if (access.source_ea == source.ea &&
                frame_access_requires_plan(access)) {
                return true;
            }
        }
        for (const LeaFact& lea : analysis.facts.lea_facts) {
            if (lea.site_ea == source.ea) {
                return true;
            }
        }
    }
    return false;
}

std::vector<ItemId> enumerate_b4_plan_bound_domain(
    const FunctionAnalysis& analysis, const action::ActionProgram& program) {
    std::vector<ItemId> items;
    for (const action::ActionNode& node : program.nodes) {
        if (!b4_plan_bound_action(node, analysis)) {
            continue;
        }
        items.push_back(action_item(BarrierId::B4_CallSiteAndPlan, program,
                                    node));
    }
    return items;
}

std::vector<ItemId> enumerate_b5_lowerable_domain(
    const action::ActionProgram& program) {
    std::vector<ItemId> items;
    for (const action::ActionNode& node : program.nodes) {
        items.push_back(
            action_item(BarrierId::B5_ActionToOutput, program, node));
    }
    return items;
}

bool BarrierLedger::declare_domain(
    const InputDomain& domain,
    std::vector<PassDiagnostic>* diagnostics) {
    if (domain.barrier == BarrierId::None ||
        !barrier_mode_valid(domain.barrier, domain.id, domain.mode)) {
        return fail(diagnostics, "ledger.domain_invalid",
                    "domain barrier/id/mode is not an instantiated domain");
    }
    if (not_applicable_.find(domain.barrier) != not_applicable_.end()) {
        return fail(diagnostics, "ledger.barrier_not_applicable",
                    "barrier was marked NotApplicable and cannot own a "
                    "domain");
    }
    std::vector<ItemId> items = domain.items;
    std::sort(items.begin(), items.end());
    if (std::unique(items.begin(), items.end()) != items.end()) {
        return fail(diagnostics, "ledger.domain_duplicate_item",
                    "domain contains duplicate items");
    }
    for (const ItemId& item : items) {
        if (item.barrier != domain.barrier) {
            return fail(diagnostics, "ledger.domain_foreign_item",
                        "domain item belongs to another barrier");
        }
        const auto existing = domains_.find({domain.barrier, domain.id});
        if (existing != domains_.end() &&
            existing->second.mode != domain.mode) {
            return fail(diagnostics, "ledger.domain_mode_conflict",
                        "domain redeclared with a different mode");
        }
        for (const auto& [key, other] : domains_) {
            if (key.first != domain.barrier || key.second == domain.id) {
                continue;
            }
            if (std::binary_search(other.items.begin(), other.items.end(),
                                   item)) {
                return fail(diagnostics, "ledger.domain_overlap",
                            "domain item already belongs to another domain");
            }
        }
        const auto entries = entries_.find(domain.barrier);
        if (entries != entries_.end()) {
            const auto it = std::lower_bound(
                entries->second.begin(), entries->second.end(), item,
                [](const CoverageLedgerEntry& entry, const ItemId& key) {
                    return entry.item < key;
                });
            if (it != entries->second.end() && it->item == item) {
                return fail(diagnostics, "ledger.domain_already_committed",
                            "domain item already has a committed disposition");
            }
        }
    }
    auto& stored = domains_[{domain.barrier, domain.id}];
    stored.barrier = domain.barrier;
    stored.id = domain.id;
    stored.mode = domain.mode;
    merge_items(stored.items, items);
    return true;
}

bool BarrierLedger::preflight_append(
    const PassReport& report, const InputDomain* domain,
    std::vector<PassDiagnostic>* diagnostics) const {
    if (!report.ok) {
        return fail(diagnostics, "ledger.report_not_ok",
                    "only a successful PassReport can be committed");
    }
    const PassManifest& manifest = report.manifest;
    if (manifest.barrier == BarrierId::None) {
        if (!report.coverage_items.empty() || !report.drop_decisions.empty() ||
            !report.known_gaps.empty()) {
            return fail(diagnostics, "ledger.barrier_none_with_coverage",
                        "barrier None pass reported coverage/drop/gap items");
        }
        return true;
    }
    if (manifest.coverage.barrier != manifest.barrier) {
        return fail(diagnostics, "ledger.coverage_barrier",
                    "manifest coverage.barrier differs from barrier",
                    manifest.id);
    }
    if (not_applicable_.find(manifest.barrier) != not_applicable_.end()) {
        return fail(diagnostics, "ledger.barrier_not_applicable",
                    "barrier was marked NotApplicable and cannot accept "
                    "coverage",
                    manifest.id);
    }
    if (domain == nullptr) {
        return fail(diagnostics, "ledger.domain_missing",
                    "pass report has no declared input domain", manifest.id);
    }
    if (domain->barrier != manifest.barrier ||
        !barrier_mode_valid(domain->barrier, domain->id, domain->mode)) {
        return fail(diagnostics, "ledger.domain_invalid",
                    "input domain barrier/id/mode is invalid for M1a",
                    manifest.id);
    }
    if (std::find(manifest.coverage.input_domains.begin(),
                  manifest.coverage.input_domains.end(),
                  domain->id) == manifest.coverage.input_domains.end()) {
        return fail(diagnostics, "ledger.domain_undeclared",
                    "input domain is not declared by the manifest",
                    manifest.id);
    }
    std::vector<ItemId> items = domain->items;
    std::sort(items.begin(), items.end());
    if (std::unique(items.begin(), items.end()) != items.end()) {
        return fail(diagnostics, "ledger.domain_duplicate_item",
                    "domain contains duplicate items", manifest.id);
    }
    for (const ItemId& item : items) {
        if (item.barrier != manifest.barrier) {
            return fail(diagnostics, "ledger.domain_foreign_item",
                        "domain item belongs to another barrier", manifest.id);
        }
        const auto entries = entries_.find(manifest.barrier);
        if (entries != entries_.end()) {
            const auto it = std::lower_bound(
                entries->second.begin(), entries->second.end(), item,
                [](const CoverageLedgerEntry& entry, const ItemId& key) {
                    return entry.item < key;
                });
            if (it != entries->second.end() && it->item == item) {
                return fail(diagnostics, "ledger.item_already_committed",
                            "item already has a committed disposition",
                            manifest.id);
            }
        }
        for (const auto& [key, other] : domains_) {
            if (key.first != manifest.barrier || key.second == domain->id) {
                continue;
            }
            if (std::binary_search(other.items.begin(), other.items.end(),
                                   item)) {
                return fail(diagnostics, "ledger.domain_overlap",
                            "item already belongs to another domain",
                            manifest.id);
            }
        }
        const auto existing = domains_.find({manifest.barrier, domain->id});
        if (existing != domains_.end() &&
            existing->second.mode != domain->mode) {
            return fail(diagnostics, "ledger.domain_mode_conflict",
                        "domain mode differs from the declared mode",
                        manifest.id);
        }
    }
    // Obligations: every coverage item kind must be declared for the domain.
    const CoverageObligation* obligation = nullptr;
    for (const CoverageObligation& candidate : manifest.coverage.obligations) {
        if (candidate.domain == domain->id) {
            obligation = &candidate;
            break;
        }
    }
    if (obligation == nullptr || obligation->kinds.empty()) {
        return fail(diagnostics, "ledger.obligation_missing",
                    "manifest has no coverage obligation for the domain",
                    manifest.id);
    }

    std::map<ItemId, const CoverageItem*> by_item;
    for (const CoverageItem& item : report.coverage_items) {
        if (item.item.barrier != manifest.barrier ||
            item.barrier != manifest.barrier ||
            item.kind != item.item.kind) {
            return fail(diagnostics, "ledger.item_barrier_mismatch",
                        "coverage item barrier/kind is inconsistent",
                        manifest.id);
        }
        if (!std::binary_search(items.begin(), items.end(), item.item)) {
            return fail(diagnostics, "ledger.item_not_in_domain",
                        "coverage item is not in the declared input domain",
                        manifest.id);
        }
        if (!by_item.emplace(item.item, &item).second) {
            return fail(diagnostics, "ledger.duplicate_disposition",
                        "duplicate disposition for one input item",
                        manifest.id);
        }
        if (item.disposition == CoverageDisposition::Unaccounted) {
            return fail(diagnostics, "ledger.pass_unaccounted",
                        "a pass may not report Unaccounted", manifest.id);
        }
        if (item.disposer != manifest.id) {
            return fail(diagnostics, "ledger.disposer_mismatch",
                        "coverage disposer is not the reporting pass",
                        manifest.id);
        }
        if (std::find(obligation->kinds.begin(), obligation->kinds.end(),
                      item.kind) == obligation->kinds.end()) {
            return fail(diagnostics, "ledger.item_kind_unobligated",
                        "coverage item kind is not in the obligation",
                        manifest.id);
        }
    }
    for (const ItemId& item : items) {
        if (by_item.find(item) == by_item.end()) {
            return fail(diagnostics, "ledger.item_unaccounted",
                        "declared input item has no disposition", manifest.id);
        }
    }
    if (manifest.coverage.drop_policy == DropPolicy::NoDrop) {
        for (const CoverageItem& item : report.coverage_items) {
            if (item.disposition == CoverageDisposition::ExplicitDrop) {
                return fail(diagnostics, "ledger.drop_not_allowed",
                            "manifest drop_policy is NoDrop", manifest.id);
            }
        }
    }
    for (const CoverageItem& item : report.coverage_items) {
        switch (item.disposition) {
            case CoverageDisposition::Transformed: {
                if (item.outputs.empty()) {
                    return fail(diagnostics, "ledger.transformed_no_output",
                                "Transformed item has no output", manifest.id);
                }
                if (item.drop.has_value() || item.known_gap.has_value() ||
                    item.forward_to.has_value()) {
                    return fail(diagnostics, "ledger.item_extra_fields",
                                "Transformed item carries drop/gap/forward",
                                manifest.id);
                }
                break;
            }
            case CoverageDisposition::Preserved: {
                if (!item.terminal_legal && !item.forward_to.has_value()) {
                    return fail(diagnostics, "ledger.preserved_no_target",
                                "Preserved item needs a forward or terminal "
                                "target",
                                manifest.id);
                }
                if (item.forward_to.has_value() &&
                    !is_later_barrier(manifest.barrier, *item.forward_to)) {
                    return fail(diagnostics, "ledger.preserved_bad_forward",
                                "forward_to is not a later barrier",
                                manifest.id);
                }
                if (item.drop.has_value() || item.known_gap.has_value() ||
                    !item.outputs.empty()) {
                    return fail(diagnostics, "ledger.item_extra_fields",
                                "Preserved item carries unexpected fields",
                                manifest.id);
                }
                break;
            }
            case CoverageDisposition::ExplicitDrop: {
                if (!item.drop.has_value()) {
                    return fail(diagnostics, "ledger.drop_missing",
                                "ExplicitDrop item has no DropDecision",
                                manifest.id);
                }
                const DropDecision& drop = *item.drop;
                std::string why;
                if (!same_drop_policy(drop, &why)) {
                    return fail(diagnostics, "ledger.drop_invalid", why,
                                manifest.id);
                }
                if (drop.barrier != manifest.barrier ||
                    drop.item != item.item ||
                    drop.pass != manifest.id) {
                    return fail(diagnostics, "ledger.drop_identity",
                                "DropDecision barrier/item/pass mismatch",
                                manifest.id);
                }
                if (std::find(manifest.coverage.allowed_drop_reasons.begin(),
                              manifest.coverage.allowed_drop_reasons.end(),
                              drop.reason) ==
                    manifest.coverage.allowed_drop_reasons.end()) {
                    return fail(diagnostics, "ledger.drop_reason_not_allowed",
                                "drop reason is not allowed by the manifest",
                                manifest.id);
                }
                if (item.known_gap.has_value() ||
                    item.forward_to.has_value() ||
                    !item.outputs.empty() || item.terminal_legal) {
                    return fail(diagnostics, "ledger.item_extra_fields",
                                "ExplicitDrop item carries unexpected fields",
                                manifest.id);
                }
                break;
            }
            case CoverageDisposition::KnownGap: {
                if (!item.known_gap.has_value()) {
                    return fail(diagnostics, "ledger.gap_missing",
                                "KnownGap item has no KnownGap record",
                                manifest.id);
                }
                const KnownGap& gap = *item.known_gap;
                std::string why;
                if (!validate_known_gap_policy(gap, &why)) {
                    return fail(diagnostics, "ledger.gap_invalid", why,
                                manifest.id);
                }
                if (gap.recorder != manifest.id ||
                    gap.item != item.item ||
                    gap.item.barrier != manifest.barrier) {
                    return fail(diagnostics, "ledger.gap_identity",
                                "KnownGap recorder/item mismatch", manifest.id);
                }
                if (std::find(manifest.coverage.allowed_gap_reasons.begin(),
                              manifest.coverage.allowed_gap_reasons.end(),
                              gap.reason) ==
                    manifest.coverage.allowed_gap_reasons.end()) {
                    return fail(diagnostics, "ledger.gap_reason_not_allowed",
                                "gap reason is not allowed by the manifest",
                                manifest.id);
                }
                if (item.drop.has_value() || item.forward_to.has_value() ||
                    !item.outputs.empty() || item.terminal_legal) {
                    return fail(diagnostics, "ledger.item_extra_fields",
                                "KnownGap item carries unexpected fields",
                                manifest.id);
                }
                break;
            }
            case CoverageDisposition::Unaccounted:
                return fail(diagnostics, "ledger.pass_unaccounted",
                            "a pass may not report Unaccounted", manifest.id);
        }
    }
    // Canonical drop/gap lists must match the coverage items one-to-one.
    std::set<DropId> matched_drops;
    for (const DropDecision& drop : report.drop_decisions) {
        bool matched = false;
        for (const CoverageItem& item : report.coverage_items) {
            if (item.disposition == CoverageDisposition::ExplicitDrop &&
                item.drop.has_value() && *item.drop == drop) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return fail(diagnostics, "ledger.drop_not_canonical",
                        "drop_decisions entry has no matching ExplicitDrop item",
                        manifest.id);
        }
        if (!matched_drops.insert(drop.id).second) {
            return fail(diagnostics, "ledger.drop_duplicate",
                        "duplicate DropDecision id", manifest.id);
        }
    }
    for (const CoverageItem& item : report.coverage_items) {
        if (item.disposition != CoverageDisposition::ExplicitDrop) {
            continue;
        }
        bool found = false;
        for (const DropDecision& drop : report.drop_decisions) {
            if (item.drop.has_value() && *item.drop == drop) {
                found = true;
                break;
            }
        }
        if (!found) {
            return fail(diagnostics, "ledger.drop_not_canonical",
                        "ExplicitDrop item has no canonical DropDecision",
                        manifest.id);
        }
    }
    std::set<GapId> matched_gaps;
    for (const KnownGap& gap : report.known_gaps) {
        bool matched = false;
        for (const CoverageItem& item : report.coverage_items) {
            if (item.disposition == CoverageDisposition::KnownGap &&
                item.known_gap.has_value() && *item.known_gap == gap) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return fail(diagnostics, "ledger.gap_not_canonical",
                        "known_gaps entry has no matching KnownGap item",
                        manifest.id);
        }
        if (!matched_gaps.insert(gap.id).second) {
            return fail(diagnostics, "ledger.gap_duplicate",
                        "duplicate KnownGap id", manifest.id);
        }
    }
    for (const CoverageItem& item : report.coverage_items) {
        if (item.disposition != CoverageDisposition::KnownGap) {
            continue;
        }
        bool found = false;
        for (const KnownGap& gap : report.known_gaps) {
            if (item.known_gap.has_value() && *item.known_gap == gap) {
                found = true;
                break;
            }
        }
        if (!found) {
            return fail(diagnostics, "ledger.gap_not_canonical",
                        "KnownGap item has no canonical KnownGap record",
                        manifest.id);
        }
    }
    return true;
}

void BarrierLedger::append_preflighted(const PassReport& report,
                                       const InputDomain* domain) {
    const PassManifest& manifest = report.manifest;
    if (manifest.barrier == BarrierId::None) {
        return;
    }
    if (domain != nullptr) {
        auto& stored = domains_[{manifest.barrier, domain->id}];
        stored.barrier = manifest.barrier;
        stored.id = domain->id;
        stored.mode = domain->mode;
        std::vector<ItemId> additions = domain->items;
        std::sort(additions.begin(), additions.end());
        additions.erase(std::unique(additions.begin(), additions.end()),
                        additions.end());
        merge_items(stored.items, additions);
    }
    auto& entries = entries_[manifest.barrier];
    for (const CoverageItem& item : report.coverage_items) {
        CoverageLedgerEntry entry;
        entry.barrier = item.barrier;
        entry.item = item.item;
        entry.function_ea = item.item.function_ea;
        entry.kind = item.kind;
        entry.sources = item.sources;
        entry.disposition = item.disposition;
        entry.disposer = item.disposer;
        entry.outputs = item.outputs;
        if (item.drop.has_value()) {
            entry.drop = item.drop->id;
            entry.drop_lifetime = item.drop->lifetime;
        }
        entry.known_gap = item.known_gap;
        entry.forward_to = item.forward_to;
        entry.terminal_legal = item.terminal_legal;
        entry.reason = item.reason;
        entry.owner = item.owner;
        if (entry.owner == Owner::Unknown) {
            if (item.drop.has_value()) {
                entry.owner = item.drop->owner;
            } else if (item.known_gap.has_value()) {
                entry.owner = item.known_gap->owner;
            }
        }
        const auto position = std::lower_bound(
            entries.begin(), entries.end(), entry.item,
            [](const CoverageLedgerEntry& existing, const ItemId& key) {
                return existing.item < key;
            });
        if (position != entries.end() && position->item == entry.item) {
            return;  // preflight guarantees this cannot happen; never duplicate
        }
        entries.insert(position, std::move(entry));
    }
}

bool BarrierLedger::append_committed_report(
    const PassReport& report, const InputDomain* domain,
    std::vector<PassDiagnostic>* diagnostics) {
    if (!preflight_append(report, domain, diagnostics)) {
        return false;
    }
    append_preflighted(report, domain);
    return true;
}

bool BarrierLedger::append_manager_unaccounted(
    BarrierId barrier, const std::vector<ItemId>& items,
    UnaccountedReason reason, std::vector<PassDiagnostic>* diagnostics) {
    if (barrier != BarrierId::B1_FunctionToMachine &&
        barrier != BarrierId::B2_MachineToAction &&
        barrier != BarrierId::B4_CallSiteAndPlan &&
        barrier != BarrierId::B5_ActionToOutput) {
        return fail(diagnostics, "ledger.unaccounted_barrier",
                    "Unaccounted is only instantiated for a domain barrier");
    }
    if (not_applicable_.find(barrier) != not_applicable_.end()) {
        return fail(diagnostics, "ledger.barrier_not_applicable",
                    "barrier was marked NotApplicable and cannot have "
                    "Unaccounted items");
    }
    if (reason == UnaccountedReason::None) {
        return fail(diagnostics, "ledger.unaccounted_reason",
                    "Unaccounted requires a concrete reason");
    }
    std::vector<ItemId> sorted = items;
    std::sort(sorted.begin(), sorted.end());
    if (std::unique(sorted.begin(), sorted.end()) != sorted.end()) {
        return fail(diagnostics, "ledger.unaccounted_duplicate",
                    "duplicate item in Unaccounted append");
    }
    std::set<ItemId> declared;
    for (const auto& [key, domain] : domains_) {
        if (key.first == barrier) {
            declared.insert(domain.items.begin(), domain.items.end());
        }
    }
    for (const ItemId& item : sorted) {
        if (item.barrier != barrier) {
            return fail(diagnostics, "ledger.unaccounted_foreign_item",
                        "Unaccounted item belongs to another barrier");
        }
        if (declared.count(item) == 0) {
            return fail(diagnostics, "ledger.unaccounted_not_declared",
                        "Unaccounted item is not in a declared domain");
        }
    }
    auto& entries = entries_[barrier];
    for (const ItemId& item : sorted) {
        const auto position = std::lower_bound(
            entries.begin(), entries.end(), item,
            [](const CoverageLedgerEntry& entry, const ItemId& key) {
                return entry.item < key;
            });
        if (position != entries.end() && position->item == item) {
            return fail(diagnostics, "ledger.unaccounted_exists",
                        "item already has a committed disposition");
        }
    }
    for (const ItemId& item : sorted) {
        CoverageLedgerEntry entry;
        entry.barrier = barrier;
        entry.item = item;
        entry.function_ea = item.function_ea;
        entry.kind = item.kind;
        entry.disposition = CoverageDisposition::Unaccounted;
        entry.disposer.clear();
        entry.reason = reason;
        entry.owner = Owner::Unknown;
        const auto position = std::lower_bound(
            entries.begin(), entries.end(), item,
            [](const CoverageLedgerEntry& existing, const ItemId& key) {
                return existing.item < key;
            });
        entries.insert(position, std::move(entry));
    }
    return true;
}

bool BarrierLedger::commit_root_diagnostic_batch(
    const RootDiagnosticBatch& batch,
    std::vector<PassDiagnostic>* diagnostics) {
    if (batch.barrier != BarrierId::B1_FunctionToMachine ||
        batch.domain_id != InputDomainId::B1_FrontendAnalyzeFailedRoots ||
        batch.mode != BarrierDomainMode::RootDiagnosticOnly) {
        return fail(diagnostics, "ledger.root_batch_shape",
                    "root diagnostic batch must be B1/RootDiagnosticOnly");
    }
    std::map<guest_ea, bool> observations;  // root_ea -> failed
    for (const RootFrontendObservation& observation : batch.observations) {
        if (observation.root_ea == 0) {
            return fail(diagnostics, "ledger.root_zero",
                        "root observation has EA 0");
        }
        if (!observations.emplace(observation.root_ea,
                                  observation.analysis_failed)
                 .second) {
            return fail(diagnostics, "ledger.root_duplicate",
                        "duplicate root EA in observation batch");
        }
    }
    std::map<guest_ea, const KnownGap*> gaps_by_root;
    std::vector<ItemId> domain_items;
    for (const KnownGap& gap : batch.gaps) {
        const guest_ea root_ea = gap.item.function_ea;
        std::string why;
        if (!root_gap_canonical(gap, root_ea, &why)) {
            return fail(diagnostics, "ledger.root_gap_invalid", why);
        }
        if (!gaps_by_root.emplace(root_ea, &gap).second) {
            return fail(diagnostics, "ledger.root_gap_duplicate",
                        "duplicate gap for one root EA");
        }
        const auto it = observations.find(root_ea);
        if (it == observations.end()) {
            return fail(diagnostics, "ledger.root_gap_unobserved",
                        "gap root is not in the observed root set");
        }
        if (!it->second) {
            return fail(diagnostics, "ledger.root_gap_success",
                        "successful root must not carry a root KnownGap");
        }
        domain_items.push_back(gap.item);
    }
    for (const auto& [root_ea, failed] : observations) {
        if (!failed) {
            continue;
        }
        if (gaps_by_root.find(root_ea) == gaps_by_root.end()) {
            return fail(diagnostics, "ledger.root_gap_missing",
                        "analysis_failed root has no canonical KnownGap");
        }
    }
    std::sort(domain_items.begin(), domain_items.end());
    if (std::unique(domain_items.begin(), domain_items.end()) !=
        domain_items.end()) {
        return fail(diagnostics, "ledger.root_duplicate_item",
                    "duplicate B1 root domain item");
    }
    // Overlap/duplicate checks against committed state (no mutation yet).
    const auto existing_entries = entries_.find(BarrierId::B1_FunctionToMachine);
    for (const ItemId& item : domain_items) {
        if (existing_entries != entries_.end()) {
            const auto it = std::lower_bound(
                existing_entries->second.begin(), existing_entries->second.end(),
                item, [](const CoverageLedgerEntry& entry, const ItemId& key) {
                    return entry.item < key;
                });
            if (it != existing_entries->second.end() && it->item == item) {
                return fail(diagnostics, "ledger.root_already_committed",
                            "root already has a committed B1 disposition");
            }
        }
        for (const auto& [key, other] : domains_) {
            if (key.first != BarrierId::B1_FunctionToMachine ||
                key.second == batch.domain_id) {
                continue;
            }
            if (std::binary_search(other.items.begin(), other.items.end(),
                                   item)) {
                return fail(diagnostics, "ledger.root_domain_overlap",
                            "root item already belongs to another domain");
            }
        }
    }
    const auto existing_domain =
        domains_.find({BarrierId::B1_FunctionToMachine, batch.domain_id});
    if (existing_domain != domains_.end() &&
        existing_domain->second.mode != BarrierDomainMode::RootDiagnosticOnly) {
        return fail(diagnostics, "ledger.root_mode_conflict",
                    "existing B1 domain mode differs");
    }
    // Atomic commit: no failure path below.
    auto& stored_domain =
        domains_[{BarrierId::B1_FunctionToMachine, batch.domain_id}];
    stored_domain.barrier = BarrierId::B1_FunctionToMachine;
    stored_domain.id = batch.domain_id;
    stored_domain.mode = BarrierDomainMode::RootDiagnosticOnly;
    merge_items(stored_domain.items, domain_items);
    auto& entries = entries_[BarrierId::B1_FunctionToMachine];
    for (const KnownGap& gap : batch.gaps) {
        CoverageLedgerEntry entry;
        entry.barrier = BarrierId::B1_FunctionToMachine;
        entry.item = gap.item;
        entry.function_ea = gap.item.function_ea;
        entry.kind = ItemKind::FunctionRoot;
        entry.sources = gap.sources;
        entry.disposition = CoverageDisposition::KnownGap;
        entry.disposer = gap.recorder;
        entry.known_gap = gap;
        entry.reason = UnaccountedReason::None;
        entry.owner = gap.owner;
        const auto position = std::lower_bound(
            entries.begin(), entries.end(), entry.item,
            [](const CoverageLedgerEntry& existing, const ItemId& key) {
                return existing.item < key;
            });
        entries.insert(position, std::move(entry));
    }
    return true;
}

std::vector<CoverageLedgerEntry> BarrierLedger::query(
    const LedgerQuery& query) const {
    std::vector<CoverageLedgerEntry> result;
    for (const auto& [barrier, entries] : entries_) {
        if (query.barrier.has_value() && *query.barrier != barrier) {
            continue;
        }
        for (const CoverageLedgerEntry& entry : entries) {
            if (query.pass.has_value() && entry.disposer != *query.pass) {
                continue;
            }
            if (query.item.has_value() && !(entry.item == *query.item)) {
                continue;
            }
            if (query.disposition.has_value() &&
                entry.disposition != *query.disposition) {
                continue;
            }
            if (query.drop_reason.has_value()) {
                const auto& drop = entry.drop;
                if (!drop.has_value() ||
                    drop->key.reason != *query.drop_reason) {
                    continue;
                }
            }
            if (query.drop_lifetime.has_value()) {
                if (!entry.drop_lifetime.has_value() ||
                    *entry.drop_lifetime != *query.drop_lifetime) {
                    continue;
                }
            }
            if (query.gap_reason.has_value()) {
                if (!entry.known_gap.has_value() ||
                    entry.known_gap->reason != *query.gap_reason) {
                    continue;
                }
            }
            if (query.unaccounted_reason.has_value()) {
                if (entry.disposition != CoverageDisposition::Unaccounted ||
                    entry.reason != *query.unaccounted_reason) {
                    continue;
                }
            }
            if (query.owner.has_value()) {
                const bool drop_owner =
                    entry.drop.has_value() && entry.owner == *query.owner;
                const bool gap_owner = entry.known_gap.has_value() &&
                                       entry.known_gap->owner == *query.owner;
                if (entry.owner != *query.owner && !drop_owner &&
                    !gap_owner) {
                    continue;
                }
            }
            if (query.target_slice.has_value()) {
                if (!entry.known_gap.has_value() ||
                    entry.known_gap->target_slice != *query.target_slice) {
                    continue;
                }
            }
            if (query.product_behavior.has_value()) {
                if (!entry.known_gap.has_value() ||
                    entry.known_gap->product_behavior !=
                        *query.product_behavior) {
                    continue;
                }
            }
            if (query.gap_id.has_value()) {
                if (!entry.known_gap.has_value() ||
                    !(entry.known_gap->id == *query.gap_id)) {
                    continue;
                }
            }
            if (query.fallback.has_value()) {
                if (!entry.known_gap.has_value() ||
                    entry.known_gap->fallback != *query.fallback) {
                    continue;
                }
            }
            result.push_back(entry);
        }
    }
    return result;
}

std::vector<KnownGap> BarrierLedger::known_gaps(
    const LedgerQuery& query) const {
    std::vector<KnownGap> result;
    for (const CoverageLedgerEntry& entry : this->query(query)) {
        if (entry.known_gap.has_value()) {
            result.push_back(*entry.known_gap);
        }
    }
    return result;
}

const std::vector<CoverageLedgerEntry>& BarrierLedger::entries(
    BarrierId barrier) const {
    const auto it = entries_.find(barrier);
    if (it == entries_.end()) {
        return empty_entries_;
    }
    return it->second;
}

bool BarrierLedger::mark_barrier_not_applicable(
    BarrierId barrier, const std::string& reason,
    std::vector<PassDiagnostic>* diagnostics) {
    if (barrier == BarrierId::None) {
        return fail(diagnostics, "ledger.not_applicable_barrier",
                    "BarrierId::None cannot be marked NotApplicable");
    }
    if (reason.empty()) {
        return fail(diagnostics, "ledger.not_applicable_reason",
                    "NotApplicable requires a non-empty reason");
    }
    if (not_applicable_.find(barrier) != not_applicable_.end()) {
        return fail(diagnostics, "ledger.not_applicable_duplicate",
                    "barrier is already marked NotApplicable");
    }
    for (const auto& [key, domain] : domains_) {
        if (key.first == barrier) {
            return fail(diagnostics, "ledger.not_applicable_in_use",
                        "barrier already has an instantiated domain");
        }
    }
    const auto entries = entries_.find(barrier);
    if (entries != entries_.end() && !entries->second.empty()) {
        return fail(diagnostics, "ledger.not_applicable_in_use",
                    "barrier already has committed entries");
    }
    not_applicable_.emplace(barrier, reason);
    return true;
}

std::optional<std::string> BarrierLedger::not_applicable_reason(
    BarrierId barrier) const {
    const auto it = not_applicable_.find(barrier);
    if (it == not_applicable_.end()) {
        return std::nullopt;
    }
    return it->second;
}

BarrierSummary BarrierLedger::summary(BarrierId barrier) const {
    BarrierSummary summary;
    summary.barrier = barrier;
    bool have_domain = false;
    for (const auto& [key, domain] : domains_) {
        if (key.first != barrier) {
            continue;
        }
        if (!have_domain) {
            summary.domain_mode = domain.mode;
            have_domain = true;
        }
        summary.input_items += domain.items.size();
    }
    const auto it = entries_.find(barrier);
    if (it != entries_.end() && !it->second.empty()) {
        have_domain = true;
        for (const CoverageLedgerEntry& entry : it->second) {
            switch (entry.disposition) {
                case CoverageDisposition::Transformed:
                    ++summary.transformed;
                    break;
                case CoverageDisposition::Preserved:
                    ++summary.preserved;
                    break;
                case CoverageDisposition::ExplicitDrop:
                    ++summary.explicit_drops;
                    if (entry.drop_lifetime.has_value()) {
                        if (*entry.drop_lifetime == DropLifetime::Temporary) {
                            ++summary.temporary_drops;
                        } else {
                            ++summary.permanent_drops;
                        }
                    }
                    break;
                case CoverageDisposition::KnownGap:
                    ++summary.known_gaps;
                    break;
                case CoverageDisposition::Unaccounted:
                    ++summary.unaccounted;
                    break;
            }
        }
    }
    const auto not_applicable = not_applicable_.find(barrier);
    if (have_domain) {
        summary.status = BarrierStatus::Computed;
    } else if (not_applicable != not_applicable_.end()) {
        // Machine-visible NotApplicable/NotEnumerated with a reason; never a
        // zero-valued Computed/Full summary. No domain/entry is created.
        summary.status = BarrierStatus::NotApplicable;
        summary.domain_mode = BarrierDomainMode::NotEnumerated;
        summary.not_applicable_reason = not_applicable->second;
    } else {
        summary.status = BarrierStatus::NotReached;
    }
    summary.covered = summary.transformed + summary.preserved +
                      summary.explicit_drops;
    summary.accounted = summary.covered + summary.known_gaps;
    return summary;
}

}  // namespace age::engine::codegen
