// Module 03 M1a observer assembly (design-03-m1a-action-ir §2/§7.5).
#include "codegen/m1a_observer.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "codegen/action_analysis.h"
#include "codegen/action_extract.h"

namespace age::engine::codegen {

ObserveFunctionResult observe_function_action(
    std::shared_ptr<const FunctionAnalysis> analysis, Revision machine_revision,
    BarrierLedger* ledger, std::shared_ptr<const PolicySnapshot> policy,
    std::shared_ptr<const HelperCatalog> helpers) {
    PipelineInputs inputs;
    inputs.machine = std::move(analysis);
    inputs.machine_revision = machine_revision;
    inputs.module = std::make_shared<const ModuleProgram>(ModuleProgram{});
    inputs.helpers = helpers != nullptr
                         ? std::move(helpers)
                         : std::make_shared<const HelperCatalog>(
                               make_m1a_helper_catalog());
    if (policy != nullptr) {
        inputs.policy = std::move(policy);
    } else {
        inputs.policy =
            std::make_shared<const PolicySnapshot>(PolicySnapshot{});
    }
    inputs.plans = std::make_shared<const PlanView>(PlanView{});
    inputs.ledger = ledger;
    inputs.initial_revision = 0;

    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<P1MachineToActionPass>());
    manager.add_pass(std::make_unique<A1ActionAnalysesPass>());
    PassManagerResult run = manager.run();

    ObserveFunctionResult result;
    result.ok = run.ok;
    result.revision = run.revision;
    result.action = std::move(run.action);
    result.module = std::move(run.module);
    result.executions = std::move(run.executions);
    result.diagnostics = std::move(run.diagnostics);
    result.analyses = manager.analyses();
    // Machine-visible status: this P1/A1 pipeline has no P2/Composite and an
    // empty ModuleProgram, so B3/B7 are NotApplicable/NotEnumerated with an
    // explicit reason. M3a-1 (M1) no longer marks B6 NotApplicable: B6 is
    // observed from the unique writer result. Marking is idempotent for a
    // ledger shared across roots and never overrides a barrier that already
    // owns a domain/entry (mark then fails, status stays whatever the owner
    // recorded).
    if (ledger != nullptr) {
        const auto mark = [ledger](BarrierId barrier, const char* reason) {
            if (ledger->not_applicable_reason(barrier).has_value()) {
                return;
            }
            std::vector<PassDiagnostic> ignored;
            ledger->mark_barrier_not_applicable(barrier, reason, &ignored);
        };
        mark(BarrierId::B3_PrimitiveToComposite,
             "no P2/Composite pass in the M1a/M1b pipeline");
        // M3a-1 (M1): B6 is never marked NotApplicable; it is observed from
        // the unique writer result. B3/B7 stay NotApplicable.
        mark(BarrierId::B7_ModuleData,
             "product ModuleProgram is empty");
    }
    return result;
}

bool observe_frontend_root_observations(
    std::span<const RootFrontendObservation> observations,
    BarrierLedger* ledger, std::vector<PassDiagnostic>* diagnostics) {
    if (ledger == nullptr) {
        if (diagnostics != nullptr) {
            PassDiagnostic diagnostic;
            diagnostic.code = "m1a.root_ledger_missing";
            diagnostic.form = "m1a_observer";
            diagnostic.reason = "root observer requires a BarrierLedger";
            diagnostics->push_back(std::move(diagnostic));
        }
        return false;
    }
    const RootDiagnosticBatch batch =
        make_frontend_inventory_batch(observations);
    return ledger->commit_root_diagnostic_batch(batch, diagnostics);
}

bool observe_frontend_candidate_roots(
    std::span<const guest_ea> roots, BarrierLedger* ledger,
    std::vector<PassDiagnostic>* diagnostics) {
    if (ledger == nullptr) {
        if (diagnostics != nullptr) {
            PassDiagnostic diagnostic;
            diagnostic.code = "m3a.root_candidate_ledger_missing";
            diagnostic.form = "m1a_observer";
            diagnostic.reason = "B0 root observer requires a BarrierLedger";
            diagnostics->push_back(std::move(diagnostic));
        }
        return false;
    }
    const RootCandidateBatch batch = make_frontend_candidate_batch(roots);
    return ledger->commit_root_candidate_batch(batch, diagnostics);
}

namespace {

Owner map_frontend_owner(FrontendOwner owner) {
    switch (owner) {
        case FrontendOwner::Module01: return Owner::Module01;
        case FrontendOwner::Module02: return Owner::Module02;
        case FrontendOwner::Module03: return Owner::Module03;
        case FrontendOwner::Module06: return Owner::Module06;
        case FrontendOwner::Module12: return Owner::Module12;
        case FrontendOwner::Unknown: return Owner::Unknown;
    }
    return Owner::Unknown;
}

BarrierId frontend_barrier_id(FrontendBarrier barrier) {
    return barrier == FrontendBarrier::B0
               ? BarrierId::B0_InstructionToFunction
               : BarrierId::B1_FunctionToMachine;
}

ItemId make_frontend_item(FrontendBarrier barrier, ItemKind kind,
                          guest_ea function_ea, guest_ea source_ea) {
    ItemKey key;
    key.barrier = frontend_barrier_id(barrier);
    key.kind = kind;
    key.function_ea = function_ea;
    key.source_ea = source_ea;
    key.ordinal = 0;
    return key;
}

CoverageItem make_frontend_transformed(
    BarrierId barrier, ItemKind kind, guest_ea function_ea, guest_ea source_ea,
    u16 length, const PassId& disposer, CoverageOutputKind output_kind,
    const ItemId& output_item) {
    CoverageItem item;
    item.barrier = barrier;
    item.kind = kind;
    item.item = ItemKey{barrier, kind, function_ea, source_ea, 0, {}};
    item.sources = {SourceRef{source_ea, length}};
    item.disposition = CoverageDisposition::Transformed;
    item.disposer = disposer;
    item.owner = Owner::Module03;
    CoverageOutputRef ref;
    ref.kind = output_kind;
    ref.item = output_item;
    ref.source = SourceRef{source_ea, length};
    item.output_refs.push_back(std::move(ref));
    return item;
}

struct FrontendDropMap {
    DropReason reason = DropReason::Other;
    EvidenceKind evidence = EvidenceKind::Other;
    EffectProofKind proof = EffectProofKind::NoObservableEffect;
};

bool frontend_drop_map(FrontendPolicy policy, FrontendDropMap* out) {
    switch (policy) {
        case FrontendPolicy::WindowExclusion:
            *out = FrontendDropMap{DropReason::ExcludedWindow,
                                   EvidenceKind::WindowExclusion,
                                   EffectProofKind::NoObservableEffect};
            return true;
        case FrontendPolicy::Padding:
            *out = FrontendDropMap{DropReason::Padding, EvidenceKind::Padding,
                                   EffectProofKind::NoObservableEffect};
            return true;
        case FrontendPolicy::Data:
            *out = FrontendDropMap{DropReason::Data, EvidenceKind::Data,
                                   EffectProofKind::NoObservableEffect};
            return true;
        case FrontendPolicy::Unreachable:
            *out = FrontendDropMap{DropReason::Unreachable,
                                   EvidenceKind::Unreachable,
                                   EffectProofKind::Unreachable};
            return true;
        case FrontendPolicy::Alignment:
            *out = FrontendDropMap{DropReason::Alignment,
                                   EvidenceKind::Alignment,
                                   EffectProofKind::NoObservableEffect};
            return true;
        case FrontendPolicy::EhHandlerOrFunclet:
            *out = FrontendDropMap{DropReason::EhHandlerOrFunclet,
                                   EvidenceKind::Other,
                                   EffectProofKind::NoObservableEffect};
            return true;
        case FrontendPolicy::Other:
            return false;
    }
    return false;
}

bool make_frontend_drop(BarrierId barrier, const ItemId& item,
                        const PassId& pass, FrontendPolicy policy,
                        FrontendOwner owner, guest_ea source_ea, u16 length,
                        const std::string& detail, const std::string& proof,
                        DropDecision* out) {
    if (owner == FrontendOwner::Unknown || detail.empty() || proof.empty()) {
        return false;
    }
    FrontendDropMap mapping;
    if (!frontend_drop_map(policy, &mapping)) {
        return false;
    }
    DropDecision drop;
    drop.barrier = barrier;
    drop.item = item;
    drop.pass = pass;
    drop.reason = mapping.reason;
    drop.lifetime = DropLifetime::Permanent;
    drop.owner = map_frontend_owner(owner);
    drop.sources = {SourceRef{source_ea, length}};
    drop.evidence = Evidence{mapping.evidence, detail};
    drop.effect_proof = EffectProof{mapping.proof, proof};
    drop.policy = PolicyId::M1aDefault;
    DropKey key;
    key.barrier = barrier;
    key.item = item;
    key.pass = pass;
    key.reason = drop.reason;
    drop.id = make_drop_id(key);
    *out = std::move(drop);
    return true;
}

bool make_frontend_gap(BarrierId barrier, const ItemId& item,
                       const PassId& recorder, FrontendOwner owner,
                       guest_ea source_ea, u16 length,
                       const std::string& proof, KnownGap* out) {
    const Owner mapped = map_frontend_owner(owner);
    if (mapped == Owner::Unknown || proof.empty()) {
        return false;
    }
    KnownGap gap;
    gap.item = item;
    gap.recorder = recorder;
    gap.owner = mapped;
    gap.input_revision = 0;
    gap.reason = GapReason::FrontendHandlerNotImplemented;
    gap.target_slice = "D6";
    gap.deferred_plan =
        "frontend handler not implemented; left for a later frontend slice";
    gap.fallback = GapFallback::FailClosed;
    gap.product_behavior = ProductBehavior::FailClosed;
    gap.sources = {SourceRef{source_ea, length}};
    gap.effect_proof = EffectProof{EffectProofKind::FailClosed, proof};
    gap.policy = PolicyId::None;
    GapKey key;
    key.barrier = barrier;
    key.item = item;
    key.reason = gap.reason;
    key.target_slice = gap.target_slice;
    gap.id = make_gap_id(key);
    *out = std::move(gap);
    return true;
}

CoverageItem frontend_item_from_drop(const DropDecision& drop) {
    CoverageItem item;
    item.barrier = drop.barrier;
    item.item = drop.item;
    item.kind = drop.item.kind;
    item.sources = drop.sources;
    item.disposition = CoverageDisposition::ExplicitDrop;
    item.disposer = drop.pass;
    item.drop = drop;
    item.owner = drop.owner;
    return item;
}

CoverageItem frontend_item_from_gap(const KnownGap& gap) {
    CoverageItem item;
    item.barrier = gap.item.barrier;
    item.item = gap.item;
    item.kind = gap.item.kind;
    item.sources = gap.sources;
    item.disposition = CoverageDisposition::KnownGap;
    item.disposer = gap.recorder;
    item.known_gap = gap;
    item.owner = gap.owner;
    return item;
}

UnaccountedReason unaccounted_reason_for_frontend(FrontendReason reason) {
    switch (reason) {
        case FrontendReason::FrontendWindowFailed:
        case FrontendReason::WindowExclusion:
            return UnaccountedReason::FrontendWindowFailed;
        case FrontendReason::FrontendCfgFailed:
            return UnaccountedReason::FrontendCfgFailed;
        case FrontendReason::FrontendStructureFailed:
            return UnaccountedReason::FrontendStructureFailed;
        case FrontendReason::FrontendDataflowFailed:
            return UnaccountedReason::FrontendDataflowFailed;
        case FrontendReason::FrontendReject:
            return UnaccountedReason::FrontendReject;
        case FrontendReason::Other:
        case FrontendReason::HandlerNotImplemented:
        case FrontendReason::Padding:
        case FrontendReason::Data:
        case FrontendReason::Unreachable:
        case FrontendReason::Alignment:
            return UnaccountedReason::FrontendReject;
    }
    return UnaccountedReason::FrontendReject;
}

void frontend_stage_failure(FrontendStage stage, UnaccountedReason* reason,
                            Owner* owner) {
    switch (stage) {
        case FrontendStage::Windows:
            *reason = UnaccountedReason::FrontendWindowFailed;
            *owner = Owner::Module01;
            return;
        case FrontendStage::Decode:
        case FrontendStage::Classify:
            *reason = UnaccountedReason::FrontendReject;
            *owner = Owner::Module03;
            return;
        case FrontendStage::Cfg:
            *reason = UnaccountedReason::FrontendCfgFailed;
            *owner = Owner::Module03;
            return;
        case FrontendStage::Structure:
            *reason = UnaccountedReason::FrontendStructureFailed;
            *owner = Owner::Module03;
            return;
        case FrontendStage::Dataflow:
            *reason = UnaccountedReason::FrontendDataflowFailed;
            *owner = Owner::Module03;
            return;
    }
    *reason = UnaccountedReason::FrontendReject;
    *owner = Owner::Module03;
}

const FrontendPolicyEvidence* find_registered_gap_evidence(
    std::span<const FrontendPolicyEvidence> evidence, guest_ea ea) {
    const FrontendPolicyEvidence* best = nullptr;
    for (const FrontendPolicyEvidence& entry : evidence) {
        if (entry.policy != FrontendPolicy::Other ||
            entry.owner == FrontendOwner::Unknown || entry.begin >= entry.end ||
            !(entry.begin <= ea && ea < entry.end) || entry.detail.empty() ||
            entry.proof.empty()) {
            continue;
        }
        if (best == nullptr ||
            std::tie(entry.begin, entry.end, entry.owner, entry.detail,
                     entry.proof) <
                std::tie(best->begin, best->end, best->owner, best->detail,
                         best->proof)) {
            best = &entry;
        }
    }
    return best;
}

using FrontendUnresolvedKey = std::pair<Owner, UnaccountedReason>;

struct FrontendInventoryAccumulator {
    BarrierId barrier = BarrierId::None;
    InputDomainId domain = InputDomainId::None;
    PassId recorder;
    std::vector<CoverageItem> evaluated;
    std::vector<DropDecision> drops;
    std::vector<KnownGap> gaps;
    std::map<FrontendUnresolvedKey, std::vector<ItemId>> unresolved;
};

FrontendInventoryAccumulator& frontend_accumulator_for(
    std::map<std::pair<BarrierId, InputDomainId>, FrontendInventoryAccumulator>*
        accumulators,
    BarrierId barrier, InputDomainId domain, const PassId& recorder) {
    FrontendInventoryAccumulator& accumulator =
        (*accumulators)[{barrier, domain}];
    accumulator.barrier = barrier;
    accumulator.domain = domain;
    accumulator.recorder = recorder;
    return accumulator;
}

bool commit_frontend_accumulators(
    BarrierLedger* ledger,
    const std::map<std::pair<BarrierId, InputDomainId>,
                   FrontendInventoryAccumulator>& accumulators,
    std::vector<PassDiagnostic>* diagnostics) {
    for (const auto& [key, accumulator] : accumulators) {
        (void)key;
        if (!accumulator.evaluated.empty()) {
            FrontendInventoryBatch batch;
            batch.barrier = accumulator.barrier;
            batch.domain = accumulator.domain;
            batch.mode = BarrierDomainMode::Full;
            for (const CoverageItem& item : accumulator.evaluated) {
                batch.declared_items.push_back(item.item);
            }
            batch.evaluated_items = accumulator.evaluated;
            batch.drops = accumulator.drops;
            batch.gaps = accumulator.gaps;
            batch.owner = Owner::Module03;
            batch.recorder = accumulator.recorder;
            batch.unresolved_reason = UnaccountedReason::FrontendReject;
            if (!ledger->commit_frontend_inventory_batch(batch, diagnostics)) {
                return false;
            }
        } else if (!accumulator.drops.empty() ||
                   !accumulator.gaps.empty()) {
            return false;
        }
        for (const auto& [unresolved_key, items] :
             accumulator.unresolved) {
            if (items.empty()) {
                continue;
            }
            FrontendInventoryBatch batch;
            batch.barrier = accumulator.barrier;
            batch.domain = accumulator.domain;
            batch.mode = BarrierDomainMode::Full;
            batch.declared_items = items;
            batch.unresolved_items = items;
            batch.owner = unresolved_key.first;
            batch.recorder = accumulator.recorder;
            batch.unresolved_reason = unresolved_key.second;
            if (!ledger->commit_frontend_inventory_batch(batch, diagnostics)) {
                return false;
            }
        }
    }
    return true;
}

bool observer_fail(std::vector<PassDiagnostic>* diagnostics, const char* code,
                   std::string reason) {
    if (diagnostics != nullptr) {
        PassDiagnostic diagnostic;
        diagnostic.code = code;
        diagnostic.form = "m1a_observer";
        diagnostic.reason = std::move(reason);
        diagnostics->push_back(std::move(diagnostic));
    }
    return false;
}

bool collect_frontend_inventory(
    const FrontendInventoryObserverInput& input,
    std::map<std::pair<BarrierId, InputDomainId>, FrontendInventoryAccumulator>*
        accumulators,
    std::vector<PassDiagnostic>* diagnostics) {
    if (input.function_ea == 0) {
        return observer_fail(diagnostics, "m3b2.inventory_function_ea",
                             "frontend inventory observer requires a "
                             "non-zero function EA");
    }
    if (input.has_report && input.report.function_ea != input.function_ea) {
        return observer_fail(diagnostics, "m3b2.inventory_report_ea",
                             "frontend inventory observer report belongs to "
                             "another function");
    }
    for (const FrontendCandidateObservation& observation :
         input.observations) {
        if (observation.function_ea != input.function_ea) {
            return observer_fail(
                diagnostics, "m3b2.inventory_observation_ea",
                "inventory observation belongs to another function");
        }
        const bool valid_pair =
            (observation.barrier == FrontendBarrier::B0 &&
             (observation.kind == FrontendCandidateKind::FunctionCandidate ||
              observation.kind == FrontendCandidateKind::CodeCandidate)) ||
            (observation.barrier == FrontendBarrier::B1 &&
             observation.kind ==
                 FrontendCandidateKind::InstructionCandidate);
        if (!valid_pair) {
            return observer_fail(
                diagnostics, "m3b2.inventory_observation_kind",
                "inventory observation barrier/kind pair is not native");
        }
    }
    const bool has_report = input.has_report;
    const bool trusted_success =
        has_report && input.report.analyze_ok && input.report.cfg_completed &&
        input.report.has_reachable_evidence &&
        !input.report.reachable_insn_eas.empty();
    const std::set<guest_ea> reachable(input.report.reachable_insn_eas.begin(),
                                       input.report.reachable_insn_eas.end());
    std::map<guest_ea, u16> instruction_lengths;
    for (const FrontendCandidateObservation& observation :
         input.observations) {
        if (observation.barrier == FrontendBarrier::B1 &&
            observation.kind == FrontendCandidateKind::InstructionCandidate &&
            observation.length != 0) {
            instruction_lengths.emplace(observation.source_ea,
                                        observation.length);
        }
    }

    // ---- B0 FunctionCandidate / CodeCandidate candidate domains ----
    if (input.inventory_ok) {
        for (const FrontendCandidateKind kind :
             {FrontendCandidateKind::FunctionCandidate,
              FrontendCandidateKind::CodeCandidate}) {
            const BarrierId barrier = BarrierId::B0_InstructionToFunction;
            const InputDomainId domain =
                kind == FrontendCandidateKind::FunctionCandidate
                    ? InputDomainId::B0_FunctionCandidates
                    : InputDomainId::B0_CodeCandidates;
            const ItemKind item_kind =
                kind == FrontendCandidateKind::FunctionCandidate
                    ? ItemKind::FunctionCandidate
                    : ItemKind::CodeCandidate;
            const PassId recorder = kPassF0FrontendCandidates;
            const ItemId function_item =
                make_frontend_item(FrontendBarrier::B0,
                                   ItemKind::FunctionCandidate,
                                   input.function_ea, input.function_ea);
            FrontendInventoryAccumulator& accumulator =
                frontend_accumulator_for(accumulators, barrier, domain,
                                         recorder);
            auto& evaluated = accumulator.evaluated;
            auto& drops = accumulator.drops;
            auto& gaps = accumulator.gaps;
            for (const FrontendCandidateObservation& observation :
                 input.observations) {
                if (observation.barrier != FrontendBarrier::B0 ||
                    observation.kind != kind) {
                    continue;
                }
                const ItemId item = make_frontend_item(
                    FrontendBarrier::B0, item_kind, input.function_ea,
                    observation.source_ea);
                switch (observation.assessment) {
                    case FrontendAssessment::TransformedCandidate: {
                        const ItemId output_item =
                            kind == FrontendCandidateKind::CodeCandidate
                                ? function_item
                                : item;
                        evaluated.push_back(make_frontend_transformed(
                            barrier, item_kind, input.function_ea,
                            observation.source_ea, observation.length, recorder,
                            CoverageOutputKind::FunctionSlice, output_item));
                        break;
                    }
                    case FrontendAssessment::PolicyDropCandidate: {
                        DropDecision drop;
                        if (make_frontend_drop(
                                barrier, item, recorder, observation.policy,
                                observation.owner, observation.source_ea,
                                observation.length,
                                observation.evidence_detail, observation.proof,
                                &drop)) {
                            drops.push_back(drop);
                            evaluated.push_back(frontend_item_from_drop(drop));
                        } else {
                            accumulator.unresolved[{Owner::Module03,
                                                    UnaccountedReason::FrontendReject}]
                                .push_back(item);
                        }
                        break;
                    }
                    case FrontendAssessment::KnownGapCandidate: {
                        KnownGap gap;
                        if (make_frontend_gap(
                                barrier, item, recorder, observation.owner,
                                observation.source_ea, observation.length,
                                observation.proof, &gap)) {
                            gaps.push_back(gap);
                            evaluated.push_back(frontend_item_from_gap(gap));
                        } else {
                            accumulator.unresolved[{Owner::Module03,
                                                    UnaccountedReason::FrontendReject}]
                                .push_back(item);
                        }
                        break;
                    }
                    case FrontendAssessment::Unresolved:
                        accumulator.unresolved
                            [{Owner::Module03,
                              unaccounted_reason_for_frontend(
                                  observation.reason)}]
                                .push_back(item);
                        break;
                }
            }
        }
    }

    // ---- B1 InstructionCandidates (machine candidates, not CFG/IR) ----
    if (input.inventory_ok) {
        const BarrierId barrier = BarrierId::B1_FunctionToMachine;
        const InputDomainId domain = InputDomainId::B1_InstructionCandidates;
        const PassId recorder = kPassF1MachineFrontend;
        FrontendInventoryAccumulator& accumulator =
            frontend_accumulator_for(accumulators, barrier, domain, recorder);
        auto& evaluated = accumulator.evaluated;
        auto& drops = accumulator.drops;
        auto& gaps = accumulator.gaps;
        for (const FrontendCandidateObservation& observation :
             input.observations) {
            if (observation.barrier != FrontendBarrier::B1 ||
                observation.kind !=
                    FrontendCandidateKind::InstructionCandidate) {
                continue;
            }
            const ItemId item = make_frontend_item(
                FrontendBarrier::B1, ItemKind::InstructionCandidate,
                input.function_ea, observation.source_ea);
            switch (observation.assessment) {
                case FrontendAssessment::TransformedCandidate: {
                    if (trusted_success &&
                        reachable.count(observation.source_ea) == 0) {
                        DropDecision drop;
                        if (make_frontend_drop(
                                barrier, item, recorder,
                                FrontendPolicy::Unreachable,
                                FrontendOwner::Module03,
                                observation.source_ea, observation.length,
                                "instruction is not in the F1 successful "
                                "reachable set",
                                "F1 analyze_ok && cfg_completed && "
                                "has_reachable_evidence; instruction is not "
                                "reachable",
                                &drop)) {
                            drops.push_back(drop);
                            evaluated.push_back(frontend_item_from_drop(drop));
                        } else {
                            evaluated.push_back(make_frontend_transformed(
                                barrier, ItemKind::InstructionCandidate,
                                input.function_ea, observation.source_ea,
                                observation.length, recorder,
                                CoverageOutputKind::MachineCandidate, item));
                        }
                    } else {
                        evaluated.push_back(make_frontend_transformed(
                            barrier, ItemKind::InstructionCandidate,
                            input.function_ea, observation.source_ea,
                            observation.length, recorder,
                            CoverageOutputKind::MachineCandidate, item));
                    }
                    break;
                }
                case FrontendAssessment::PolicyDropCandidate: {
                    DropDecision drop;
                    if (make_frontend_drop(
                            barrier, item, recorder, observation.policy,
                            observation.owner, observation.source_ea,
                            observation.length, observation.evidence_detail,
                            observation.proof, &drop)) {
                        drops.push_back(drop);
                        evaluated.push_back(frontend_item_from_drop(drop));
                    } else {
                        accumulator.unresolved[{Owner::Module03,
                                                UnaccountedReason::FrontendReject}]
                            .push_back(item);
                    }
                    break;
                }
                case FrontendAssessment::KnownGapCandidate: {
                    KnownGap gap;
                    if (make_frontend_gap(
                            barrier, item, recorder, observation.owner,
                            observation.source_ea, observation.length,
                            observation.proof, &gap)) {
                        gaps.push_back(gap);
                        evaluated.push_back(frontend_item_from_gap(gap));
                    } else {
                        accumulator.unresolved[{Owner::Module03,
                                                UnaccountedReason::FrontendReject}]
                            .push_back(item);
                    }
                    break;
                }
                case FrontendAssessment::Unresolved:
                    accumulator.unresolved
                        [{Owner::Module03,
                          unaccounted_reason_for_frontend(observation.reason)}]
                            .push_back(item);
                    break;
            }
        }
    }

    // ---- B1 FunctionObligation: F1 report bridge (observer-only) ----
    {
        const BarrierId barrier = BarrierId::B1_FunctionToMachine;
        const InputDomainId domain = InputDomainId::B1_CfgIrObligations;
        const PassId recorder = kPassF1MachineFrontend;
        const ItemId obligation_item = make_frontend_item(
            FrontendBarrier::B1, ItemKind::FunctionObligation,
            input.function_ea, input.function_ea);
        FrontendInventoryAccumulator& accumulator =
            frontend_accumulator_for(accumulators, barrier, domain, recorder);
        auto& evaluated = accumulator.evaluated;
        auto& gaps = accumulator.gaps;
        if (trusted_success) {
            evaluated.push_back(make_frontend_transformed(
                barrier, ItemKind::FunctionObligation, input.function_ea,
                input.function_ea, 0, recorder,
                CoverageOutputKind::FunctionObligation, obligation_item));
        } else {
            const FrontendPolicyEvidence* evidence =
                find_registered_gap_evidence(input.evidence,
                                             input.function_ea);
            KnownGap gap;
            if (evidence != nullptr &&
                make_frontend_gap(barrier, obligation_item, recorder,
                                  evidence->owner, input.function_ea, 0,
                                  evidence->proof, &gap)) {
                gaps.push_back(gap);
                evaluated.push_back(frontend_item_from_gap(gap));
            } else {
                UnaccountedReason reason = UnaccountedReason::FrontendReject;
                Owner owner = Owner::Module03;
                if (has_report) {
                    if (!input.report.analyze_ok &&
                        input.report.failed_stage.has_value()) {
                        frontend_stage_failure(*input.report.failed_stage,
                                               &reason, &owner);
                    } else if (!input.report.analyze_ok) {
                        reason = UnaccountedReason::FrontendReject;
                        owner = Owner::Module03;
                    } else {
                        // analyze_ok but cfg_completed/has_reachable_evidence
                        // did not satisfy the strict three-condition contract.
                        reason = UnaccountedReason::FrontendCfgFailed;
                        owner = Owner::Module03;
                    }
                }
                accumulator.unresolved[{owner, reason}]
                    .push_back(obligation_item);
            }
        }
    }

    // ---- B1 CfgIrMembers: observer-only from a trusted F1 success ----
    if (trusted_success) {
        const BarrierId barrier = BarrierId::B1_FunctionToMachine;
        const InputDomainId domain = InputDomainId::B1_CfgIrMembers;
        const PassId recorder = kPassF1MachineFrontend;
        FrontendInventoryAccumulator& accumulator =
            frontend_accumulator_for(accumulators, barrier, domain, recorder);
        auto& evaluated = accumulator.evaluated;
        for (const guest_ea ea : reachable) {
            const u16 length = instruction_lengths.count(ea) != 0
                                   ? instruction_lengths.at(ea)
                                   : 0;
            const ItemId item = make_frontend_item(
                FrontendBarrier::B1, ItemKind::CfgIrMember, input.function_ea,
                ea);
            evaluated.push_back(make_frontend_transformed(
                barrier, ItemKind::CfgIrMember, input.function_ea, ea, length,
                recorder, CoverageOutputKind::MachineIrMember, item));
        }
    }
    return true;
}

}  // namespace

bool observe_frontend_inventory(
    const FrontendInventoryObserverInput& input, BarrierLedger* ledger,
    std::vector<PassDiagnostic>* diagnostics) {
    if (ledger == nullptr) {
        return observer_fail(diagnostics, "m3b2.inventory_ledger_missing",
                             "frontend inventory observer requires a "
                             "BarrierLedger");
    }
    std::map<std::pair<BarrierId, InputDomainId>, FrontendInventoryAccumulator>
        accumulators;
    if (!collect_frontend_inventory(input, &accumulators, diagnostics)) {
        return false;
    }
    return commit_frontend_accumulators(ledger, accumulators, diagnostics);
}

bool observe_frontend_inventory_many(
    std::span<const FrontendInventoryObserverInput> inputs,
    BarrierLedger* ledger, std::vector<PassDiagnostic>* diagnostics) {
    if (ledger == nullptr) {
        return observer_fail(diagnostics, "m3b2.inventory_ledger_missing",
                             "frontend inventory observer requires a "
                             "BarrierLedger");
    }
    std::map<std::pair<BarrierId, InputDomainId>, FrontendInventoryAccumulator>
        accumulators;
    for (const FrontendInventoryObserverInput& input : inputs) {
        if (!collect_frontend_inventory(input, &accumulators, diagnostics)) {
            return false;
        }
    }
    return commit_frontend_accumulators(ledger, accumulators, diagnostics);
}

}  // namespace age::engine::codegen
