// Module 03 M1a-2 BarrierLedger / B1 root batch / B2 domain / D15 policy
// (design-03-m1a-action-ir §7).
#include "codegen/barrier_ledger.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string>
#include <tuple>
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

KnownGap make_root_gap(BarrierId barrier, guest_ea root_ea) {
    KnownGap gap;
    gap.item.barrier = barrier;
    gap.item.kind = barrier == BarrierId::B0_InstructionToFunction
                        ? ItemKind::FunctionCandidate
                        : ItemKind::FunctionRoot;
    gap.item.function_ea = root_ea;
    gap.item.source_ea = root_ea;
    gap.item.ordinal = 0;
    gap.recorder = barrier == BarrierId::B0_InstructionToFunction
                       ? kPassF0FrontendCandidates
                       : kPassF1MachineFrontend;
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
    key.barrier = barrier;
    key.item = gap.item;
    key.reason = gap.reason;
    key.target_slice = gap.target_slice;
    gap.id = make_gap_id(key);
    return gap;
}

KnownGap make_frontend_inventory_gap(guest_ea root_ea) {
    return make_root_gap(BarrierId::B1_FunctionToMachine, root_ea);
}

bool root_gap_canonical(const KnownGap& gap, BarrierId barrier,
                        guest_ea root_ea, std::string* why) {
    const auto bad = [&](const char* message) {
        if (why != nullptr) {
            *why = message;
        }
        return false;
    };
    const ItemKind expected_kind =
        barrier == BarrierId::B0_InstructionToFunction
            ? ItemKind::FunctionCandidate
            : ItemKind::FunctionRoot;
    const PassId expected_recorder =
        barrier == BarrierId::B0_InstructionToFunction
            ? kPassF0FrontendCandidates
            : kPassF1MachineFrontend;
    if (gap.item.barrier != barrier || gap.item.kind != expected_kind ||
        gap.item.function_ea != root_ea || gap.item.source_ea != root_ea ||
        gap.item.ordinal != 0 || !gap.item.path.empty()) {
        return bad("root gap item key is not the canonical root item");
    }
    if (gap.recorder != expected_recorder) {
        return bad("root gap recorder is not the barrier frontend recorder");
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
    key.barrier = barrier;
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

std::string hex16(u64 value) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%016llx",
                  static_cast<unsigned long long>(value));
    return std::string(buffer);
}

const BarrierSpec kBarrierSpecs[] = {
    {BarrierId::B0_InstructionToFunction,
     "B0",
     Scope::Function,
     {kPassF0FrontendCandidates},
     {"CoverageObserver"},
     InputDomainId::B0_FunctionCandidates,
     {InputDomainId::B0_CodeCandidates},
     "selected closure roots as FunctionCandidate items",
     {BarrierDomainMode::RootDiagnosticOnly},
     true,
     true,
     false,
     false,
     false,
     false,
     "",
     Owner::Module03,
     {DropReason::Padding, DropReason::Data, DropReason::Unreachable,
      DropReason::Alignment, DropReason::ExcludedWindow,
      DropReason::EhHandlerOrFunclet, DropReason::DuplicateOrMidEntry},
     {GapReason::FrontendInventoryNotImplemented,
      GapReason::FrontendHandlerNotImplemented},
     {},
     {{InputDomainId::B0_FunctionCandidates,
       BarrierDomainMode::RootDiagnosticOnly},
      {InputDomainId::B0_FunctionCandidates, BarrierDomainMode::Full},
      {InputDomainId::B0_CodeCandidates, BarrierDomainMode::Full}}},
    {BarrierId::B1_FunctionToMachine,
     "B1",
     Scope::Function,
     {kPassF1MachineFrontend},
     {"CoverageObserver"},
     InputDomainId::B1_FrontendAnalyzeFailedRoots,
     {InputDomainId::B1_InstructionCandidates,
      InputDomainId::B1_CfgIrObligations,
      InputDomainId::B1_CfgIrMembers},
     "roots whose real analyze_function failed",
     {BarrierDomainMode::RootDiagnosticOnly},
     true,
     true,
     false,
     false,
     false,
     false,
     "",
     Owner::Module03,
     {DropReason::Padding, DropReason::Data, DropReason::Unreachable,
      DropReason::Alignment, DropReason::ExcludedWindow,
      DropReason::EhHandlerOrFunclet},
     {GapReason::FrontendInventoryNotImplemented,
      GapReason::FrontendHandlerNotImplemented},
     {},
     {{InputDomainId::B1_FrontendAnalyzeFailedRoots,
       BarrierDomainMode::RootDiagnosticOnly},
      {InputDomainId::B1_InstructionCandidates, BarrierDomainMode::Full},
      {InputDomainId::B1_CfgIrObligations, BarrierDomainMode::Full},
      {InputDomainId::B1_CfgIrMembers, BarrierDomainMode::Full}}},
    {BarrierId::B2_MachineToAction,
     "B2",
     Scope::Function,
     {kPassP1MachineToAction},
     {"CoverageObserver"},
     InputDomainId::B2_FunctionMachineInstructions,
     {},
     "F1 accepted function machine instructions (CFG block/instruction order)",
     {BarrierDomainMode::Full},
     false,
     false,
     false,
     true,
     false,
     true,
     "",
     Owner::Module03,
     {DropReason::Padding, DropReason::Data, DropReason::Unreachable,
      DropReason::Alignment, DropReason::ExcludedWindow,
      DropReason::EhHandlerOrFunclet, DropReason::DuplicateOrMidEntry,
      DropReason::DeadCode, DropReason::NoObservableEffect, DropReason::Nop,
      DropReason::DeadDef, DropReason::AbiStructuralAbsorbedIntoFramePlan,
      DropReason::ConsumedIntoAbiCall, DropReason::Other},
     {GapReason::ActionLoweringNotImplemented, GapReason::Other},
     {}},
    {BarrierId::B3_PrimitiveToComposite,
     "B3",
     Scope::Function,
     {},
     {},
     InputDomainId::None,
     {},
     "no P2/Composite pass in the pipeline",
     {BarrierDomainMode::NotEnumerated},
     false,
     false,
     false,
     false,
     true,
     false,
     "no P2/Composite pass in the M1b pipeline",
     Owner::Module03,
     {},
     {},
     {}},
    {BarrierId::B4_CallSiteAndPlan,
     "B4",
     Scope::Function,
     {kPassP4CallResolution, kPassP3PlanBinding},
     {"CoverageObserver"},
     InputDomainId::B4_CallActions,
     {InputDomainId::B4_PlanBoundActions},
     "pass-input CallSite/CallArgPush/CallCleanup and plan-bound actions",
     {BarrierDomainMode::Full},
     false,
     false,
     false,
     true,
     false,
     true,
     "",
     Owner::Module03,
     {DropReason::Padding, DropReason::Data, DropReason::Unreachable,
      DropReason::Alignment, DropReason::ExcludedWindow,
      DropReason::DuplicateOrMidEntry, DropReason::Other},
     {GapReason::CallResolutionNotImplemented, GapReason::Other},
     {}},
    {BarrierId::B5_ActionToOutput,
     "B5",
     Scope::Function,
     {kPassP6HelperSelection, kPassP7CppLowering},
     {"CoverageObserver"},
     InputDomainId::B5_LowerableActions,
     {},
     "every remaining Action node at the P6 input snapshot",
     {BarrierDomainMode::Full},
     false,
     false,
     false,
     true,
     false,
     true,
     "",
     Owner::Module03,
     {DropReason::Padding, DropReason::Data, DropReason::Unreachable,
      DropReason::Alignment, DropReason::ExcludedWindow,
      DropReason::EhHandlerOrFunclet, DropReason::Other},
     {GapReason::ActionLoweringNotImplemented,
      GapReason::EhConsumeNotImplemented, GapReason::Other},
     {}},
    {BarrierId::B6_OutputToText,
     "B6",
     Scope::Function,
     {kStageP8OutWriter},
     {"CoverageObserver", kStageP8OutWriter},
     InputDomainId::B6_OutNodes,
     {},
     "all printed out::Function syntax nodes; canonical structural path",
     {BarrierDomainMode::Full},
     false,
     false,
     true,
     false,
     false,
     false,
     "",
     Owner::Module03,
     {},
     {},
     {}},
    {BarrierId::B7_ModuleData,
     "B7",
     Scope::Module,
     {},
     {},
     InputDomainId::None,
     {InputDomainId::B7_DataObjects},
     "no ModuleProgram/ModuleData/Import (M6 not implemented)",
     {BarrierDomainMode::NotEnumerated},
     false,
     false,
     false,
     false,
     true,
     false,
     "no ModuleProgram/ModuleData; M6 not implemented",
     Owner::Module03,
     {},
     {},
     {}},
};

}  // namespace

std::span<const BarrierSpec> barrier_specs() {
    return std::span<const BarrierSpec>(kBarrierSpecs);
}

const BarrierSpec* find_barrier_spec(BarrierId barrier) {
    for (const BarrierSpec& spec : kBarrierSpecs) {
        if (spec.id == barrier) {
            return &spec;
        }
    }
    return nullptr;
}

bool barrier_mode_allowed(const BarrierSpec& spec, BarrierDomainMode mode) {
    return std::find(spec.allowed_modes.begin(), spec.allowed_modes.end(),
                     mode) != spec.allowed_modes.end();
}

namespace {

bool spec_has_mode(const BarrierSpec* spec, InputDomainId domain,
                   BarrierDomainMode mode) {
    if (spec == nullptr || domain == InputDomainId::None) {
        return false;
    }
    bool has_domain = spec->domain == domain;
    if (!has_domain) {
        has_domain =
            std::find(spec->extra_domains.begin(), spec->extra_domains.end(),
                      domain) != spec->extra_domains.end();
    }
    if (!has_domain) {
        return false;
    }
    // M3b-2: a domain with explicit per-domain modes only allows those modes.
    bool has_domain_modes = false;
    bool mode_allowed = false;
    for (const auto& [domain_id, allowed] : spec->domain_modes) {
        if (domain_id != domain) {
            continue;
        }
        has_domain_modes = true;
        if (allowed == mode) {
            mode_allowed = true;
        }
    }
    if (has_domain_modes) {
        return mode_allowed;
    }
    return barrier_mode_allowed(*spec, mode);
}

}  // namespace

bool barrier_spec_has_mode(BarrierId barrier, InputDomainId domain,
                           BarrierDomainMode mode) {
    return spec_has_mode(find_barrier_spec(barrier), domain, mode);
}

const BarrierSpec* BarrierLedger::effective_spec(BarrierId barrier) const {
    if (barrier == BarrierId::B3_PrimitiveToComposite &&
        b3_test_profile_ != nullptr) {
        const BarrierSpec* spec = b3_test_profile_->b3_spec();
        if (spec != nullptr) {
            return spec;
        }
    }
    return find_barrier_spec(barrier);
}

BarrierId barrier_for_input_domain(InputDomainId domain) {
    if (domain == InputDomainId::None) {
        return BarrierId::None;
    }
    for (const BarrierSpec& spec : kBarrierSpecs) {
        if (spec.domain == domain ||
            std::find(spec.extra_domains.begin(), spec.extra_domains.end(),
                      domain) != spec.extra_domains.end()) {
            return spec.id;
        }
    }
    return BarrierId::None;
}

const char* barrier_name(BarrierId barrier) {
    const BarrierSpec* spec = find_barrier_spec(barrier);
    return spec != nullptr ? spec->name : "";
}

const char* barrier_scope_name(Scope scope) {
    switch (scope) {
        case Scope::Function: return "Function";
        case Scope::Module: return "Module";
        case Scope::Both: return "Both";
    }
    return "";
}

const char* barrier_status_name(BarrierStatus status) {
    switch (status) {
        case BarrierStatus::Computed: return "computed";
        case BarrierStatus::NotReached: return "not_reached";
        case BarrierStatus::NotApplicable: return "not_applicable";
    }
    return "";
}

const char* barrier_domain_mode_name(BarrierDomainMode mode) {
    switch (mode) {
        case BarrierDomainMode::Full: return "full";
        case BarrierDomainMode::RootDiagnosticOnly:
            return "root_diagnostic_only";
        case BarrierDomainMode::NotEnumerated: return "not_enumerated";
    }
    return "";
}

const char* item_kind_name(ItemKind kind) {
    switch (kind) {
        case ItemKind::FunctionRoot: return "FunctionRoot";
        case ItemKind::MachineInstruction: return "MachineInstruction";
        case ItemKind::ActionNode: return "ActionNode";
        case ItemKind::DataObject: return "DataObject";
        case ItemKind::Other: return "Other";
        case ItemKind::FunctionCandidate: return "FunctionCandidate";
        case ItemKind::CodeCandidate: return "CodeCandidate";
        case ItemKind::FunctionObligation: return "FunctionObligation";
        case ItemKind::InstructionCandidate: return "InstructionCandidate";
        case ItemKind::CfgIrMember: return "CfgIrMember";
        case ItemKind::OutNode: return "OutNode";
    }
    return "";
}

const char* gap_reason_name(GapReason reason) {
    switch (reason) {
        case GapReason::EhConsumeNotImplemented:
            return "EhConsumeNotImplemented";
        case GapReason::ActionLoweringNotImplemented:
            return "ActionLoweringNotImplemented";
        case GapReason::CallResolutionNotImplemented:
            return "CallResolutionNotImplemented";
        case GapReason::FrontendInventoryNotImplemented:
            return "FrontendInventoryNotImplemented";
        case GapReason::UnknownTargetPolicyPending:
            return "UnknownTargetPolicyPending";
        case GapReason::Other: return "Other";
        case GapReason::FrontendHandlerNotImplemented:
            return "FrontendHandlerNotImplemented";
    }
    return "";
}

const char* unaccounted_reason_name(UnaccountedReason reason) {
    switch (reason) {
        case UnaccountedReason::None: return "None";
        case UnaccountedReason::FrontendReject: return "FrontendReject";
        case UnaccountedReason::FrontendCfgFailed: return "FrontendCfgFailed";
        case UnaccountedReason::NoRuleForMachineForm:
            return "NoRuleForMachineForm";
        case UnaccountedReason::NoTargetAbi: return "NoTargetAbi";
        case UnaccountedReason::NoRoute: return "NoRoute";
        case UnaccountedReason::TargetNotCallable: return "TargetNotCallable";
        case UnaccountedReason::TargetAbiWritesNotSupported:
            return "TargetAbiWritesNotSupported";
        case UnaccountedReason::PlanMissing: return "PlanMissing";
        case UnaccountedReason::PlanMismatch: return "PlanMismatch";
        case UnaccountedReason::HelperMissing: return "HelperMissing";
        case UnaccountedReason::HelperCapabilityMissing:
            return "HelperCapabilityMissing";
        case UnaccountedReason::ImportUnresolved: return "ImportUnresolved";
        case UnaccountedReason::ImportMaterializationMissing:
            return "ImportMaterializationMissing";
        case UnaccountedReason::DataBindingMissing: return "DataBindingMissing";
        case UnaccountedReason::UnconsumedData: return "UnconsumedData";
        case UnaccountedReason::ValidationFailed: return "ValidationFailed";
        case UnaccountedReason::MeasurementError: return "MeasurementError";
        case UnaccountedReason::Other: return "Other";
        case UnaccountedReason::OutputWriterFailed:
            return "OutputWriterFailed";
        case UnaccountedReason::PassFailed: return "PassFailed";
        case UnaccountedReason::FrontendWindowFailed:
            return "FrontendWindowFailed";
        case UnaccountedReason::FrontendStructureFailed:
            return "FrontendStructureFailed";
        case UnaccountedReason::FrontendDataflowFailed:
            return "FrontendDataflowFailed";
    }
    return "";
}

const char* drop_reason_name(DropReason reason) {
    switch (reason) {
        case DropReason::Padding: return "Padding";
        case DropReason::Data: return "Data";
        case DropReason::Unreachable: return "Unreachable";
        case DropReason::Alignment: return "Alignment";
        case DropReason::ExcludedWindow: return "ExcludedWindow";
        case DropReason::EhHandlerOrFunclet: return "EhHandlerOrFunclet";
        case DropReason::DuplicateOrMidEntry: return "DuplicateOrMidEntry";
        case DropReason::DeadCode: return "DeadCode";
        case DropReason::NoObservableEffect: return "NoObservableEffect";
        case DropReason::Nop: return "Nop";
        case DropReason::DeadDef: return "DeadDef";
        case DropReason::AbiStructuralAbsorbedIntoFramePlan:
            return "AbiStructuralAbsorbedIntoFramePlan";
        case DropReason::ConsumedIntoAbiCall: return "ConsumedIntoAbiCall";
        case DropReason::Other: return "Other";
    }
    return "";
}

const char* drop_lifetime_name(DropLifetime lifetime) {
    switch (lifetime) {
        case DropLifetime::Permanent: return "Permanent";
        case DropLifetime::Temporary: return "Temporary";
    }
    return "";
}

const char* coverage_disposition_name(CoverageDisposition disposition) {
    switch (disposition) {
        case CoverageDisposition::Transformed: return "Transformed";
        case CoverageDisposition::Preserved: return "Preserved";
        case CoverageDisposition::ExplicitDrop: return "ExplicitDrop";
        case CoverageDisposition::KnownGap: return "KnownGap";
        case CoverageDisposition::Unaccounted: return "Unaccounted";
    }
    return "";
}

const char* coverage_output_kind_name(CoverageOutputKind kind) {
    switch (kind) {
        case CoverageOutputKind::ActionNode: return "ActionNode";
        case CoverageOutputKind::MachineCandidate:
            return "MachineCandidate";
        case CoverageOutputKind::MachineIrMember: return "MachineIrMember";
        case CoverageOutputKind::FunctionObligation:
            return "FunctionObligation";
        case CoverageOutputKind::FunctionSlice: return "FunctionSlice";
        case CoverageOutputKind::OutNode: return "OutNode";
        case CoverageOutputKind::TextRange: return "TextRange";
        case CoverageOutputKind::DataObject: return "DataObject";
        case CoverageOutputKind::OutputRoot: return "OutputRoot";
    }
    return "";
}

const char* owner_name(Owner owner) {
    switch (owner) {
        case Owner::Unknown: return "Unknown";
        case Owner::Module01: return "Module01";
        case Owner::Module02: return "Module02";
        case Owner::Module03: return "Module03";
        case Owner::Module04: return "Module04";
        case Owner::Module05: return "Module05";
        case Owner::Module06: return "Module06";
        case Owner::Module10: return "Module10";
        case Owner::Module11: return "Module11";
        case Owner::Module12: return "Module12";
    }
    return "Unknown";
}

const char* gap_fallback_name(GapFallback fallback) {
    switch (fallback) {
        case GapFallback::FailClosed: return "FailClosed";
        case GapFallback::Abort: return "Abort";
        case GapFallback::Trap: return "Trap";
        case GapFallback::Unsupported: return "Unsupported";
    }
    return "";
}

bool is_default_generation_fallback_policy(
    const GenerationFallbackPolicy& policy) {
    return policy.id == PolicyId::None && policy.revision == 0 &&
           policy.rules.empty();
}

bool validate_generation_fallback_policy(const GenerationFallbackPolicy& policy,
                                         std::string* reason) {
    const auto bad = [&](const char* message) {
        if (reason != nullptr) {
            *reason = message;
        }
        return false;
    };
    if (policy.id == PolicyId::None) {
        if (policy.revision != 0) {
            return bad("fallback policy id is None but revision is not 0");
        }
    } else if (policy.revision == 0) {
        return bad("non-default fallback policy requires a non-zero revision");
    }
    if (!policy.rules.empty() && policy.id == PolicyId::None) {
        return bad("fallback policy with rules requires a non-None id");
    }
    std::set<std::tuple<GapReason, Owner, std::string, PolicyId>> keys;
    for (const GenerationFallbackRule& rule : policy.rules) {
        if (rule.owner == Owner::Unknown) {
            return bad("fallback rule owner is Unknown");
        }
        if (rule.target_slice.empty()) {
            return bad("fallback rule target_slice is empty");
        }
        if (rule.policy == PolicyId::None) {
            return bad("fallback rule policy is None");
        }
        if (rule.policy != policy.id) {
            return bad("fallback rule policy differs from the policy id");
        }
        if (rule.proof.detail.empty()) {
            return bad("fallback rule proof detail is empty");
        }
        switch (rule.fallback) {
            case GapFallback::FailClosed:
                if (rule.proof.kind != EffectProofKind::FailClosed) {
                    return bad(
                        "FailClosed fallback rule requires a FailClosed proof");
                }
                break;
            case GapFallback::Unsupported:
                if (rule.proof.kind != EffectProofKind::UnsupportedProof) {
                    return bad(
                        "Unsupported fallback rule requires an UnsupportedProof");
                }
                break;
            case GapFallback::Abort:
            case GapFallback::Trap:
                if (rule.proof.kind != EffectProofKind::SafetyProof) {
                    return bad(
                        "Abort/Trap fallback rule requires a SafetyProof");
                }
                break;
        }
        if (!keys.emplace(rule.reason, rule.owner, rule.target_slice,
                          rule.policy)
                 .second) {
            return bad("duplicate/conflicting fallback rule key");
        }
    }
    return true;
}

const GenerationFallbackRule* match_generation_fallback_rule(
    const GenerationFallbackPolicy& policy, GapReason reason, Owner owner,
    const std::string& target_slice, PolicyId policy_id) {
    for (const GenerationFallbackRule& rule : policy.rules) {
        if (rule.reason == reason && rule.owner == owner &&
            rule.target_slice == target_slice && rule.policy == policy_id) {
            return &rule;
        }
    }
    return nullptr;
}

GapFallback effective_generation_fallback(GapFallback requested) {
    switch (requested) {
        case GapFallback::FailClosed:
        case GapFallback::Unsupported:
            return requested;
        case GapFallback::Abort:
        case GapFallback::Trap:
            // M3a-2a does not activate Abort/Trap termination output (the
            // 07/12 termination runtime is not ready). The recorded product
            // behavior and failure are Unsupported.
            return GapFallback::Unsupported;
    }
    return GapFallback::Unsupported;
}

std::string item_id_text(const ItemId& item) {
    return "itemv1;b=" + std::string(barrier_name(item.barrier)) +
           ";k=" + std::string(item_kind_name(item.kind)) +
           ";fn=" + hex16(item.function_ea) +
           ";src=" + hex16(item.source_ea) +
           ";ord=" + std::to_string(item.ordinal) +
           ";plen=" + std::to_string(item.path.size()) + ":" + item.path;
}

std::string drop_id_text(const DropId& id) {
    return "dropv1;item=" + item_id_text(id.key.item) +
           ";plen=" + std::to_string(id.key.pass.size()) + ":" +
           id.key.pass +
           ";r=" + std::string(drop_reason_name(id.key.reason));
}

std::string gap_id_text(const GapId& id) {
    const GapKey& key = id.key;
    return "gapv1;b=" + std::string(barrier_name(key.barrier)) +
           ";ib=" + std::string(barrier_name(key.item.barrier)) +
           ";k=" + std::string(item_kind_name(key.item.kind)) +
           ";fn=" + hex16(key.item.function_ea) +
           ";src=" + hex16(key.item.source_ea) +
           ";ord=" + std::to_string(key.item.ordinal) +
           ";plen=" + std::to_string(key.item.path.size()) + ":" +
           key.item.path +
           ";r=" + std::string(gap_reason_name(key.reason)) +
           ";tlen=" + std::to_string(key.target_slice.size()) + ":" +
           key.target_slice;
}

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

RootCandidateBatch make_frontend_candidate_batch(
    std::span<const guest_ea> roots) {
    RootCandidateBatch batch;
    batch.barrier = BarrierId::B0_InstructionToFunction;
    batch.domain_id = InputDomainId::B0_FunctionCandidates;
    batch.mode = BarrierDomainMode::RootDiagnosticOnly;
    batch.roots.assign(roots.begin(), roots.end());
    for (const guest_ea root_ea : roots) {
        batch.gaps.push_back(
            make_root_gap(BarrierId::B0_InstructionToFunction, root_ea));
    }
    return batch;
}

ItemId make_out_node_item(guest_ea function_ea, const OutNodePath& path) {
    ItemKey key;
    key.barrier = BarrierId::B6_OutputToText;
    key.kind = ItemKind::OutNode;
    key.function_ea = function_ea;
    key.source_ea = 0;
    key.ordinal = 0;
    key.path = path;
    return key;
}

std::vector<ItemId> out_node_items_from_paths(
    guest_ea function_ea, std::span<const OutNodePath> paths) {
    std::vector<ItemId> items;
    items.reserve(paths.size());
    for (const OutNodePath& path : paths) {
        items.push_back(make_out_node_item(function_ea, path));
    }
    return items;
}

std::vector<CoverageItem> make_output_writer_failed_items(
    guest_ea function_ea, std::span<const OutNodePath> declared_paths) {
    std::vector<CoverageItem> items;
    items.reserve(declared_paths.size());
    for (const OutNodePath& path : declared_paths) {
        CoverageItem item;
        item.barrier = BarrierId::B6_OutputToText;
        item.item = make_out_node_item(function_ea, path);
        item.kind = ItemKind::OutNode;
        item.disposition = CoverageDisposition::Unaccounted;
        item.disposer.clear();
        item.reason = UnaccountedReason::OutputWriterFailed;
        item.owner = Owner::Module03;
        items.push_back(std::move(item));
    }
    return items;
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

std::vector<ItemId> enumerate_b3_primitive_actions_domain(
    const action::ActionProgram& program) {
    std::vector<ItemId> items;
    for (const action::ActionNode& node : program.nodes) {
        items.push_back(action_item(BarrierId::B3_PrimitiveToComposite, program,
                                    node));
    }
    return items;
}

bool BarrierLedger::declare_domain(
    const InputDomain& domain,
    std::vector<PassDiagnostic>* diagnostics) {
    if (domain.barrier == BarrierId::None ||
        !spec_has_mode(effective_spec(domain.barrier), domain.id, domain.mode)) {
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
        !spec_has_mode(effective_spec(domain->barrier), domain->id,
                       domain->mode)) {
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
                const BarrierSpec* spec = effective_spec(manifest.barrier);
                const bool action_outputs =
                    spec != nullptr && spec->uses_action_outputs;
                if (action_outputs) {
                    if (item.outputs.empty()) {
                        return fail(diagnostics,
                                    "ledger.transformed_no_output",
                                    "Transformed Action item has no output",
                                    manifest.id);
                    }
                    if (!item.output_refs.empty()) {
                        return fail(diagnostics, "ledger.item_extra_fields",
                                    "Action Transformed item carries "
                                    "output_refs",
                                    manifest.id);
                    }
                } else {
                    if (item.output_refs.empty()) {
                        return fail(diagnostics,
                                    "ledger.transformed_no_output",
                                    "Transformed non-Action item has no "
                                    "output_refs",
                                    manifest.id);
                    }
                    if (!item.outputs.empty()) {
                        return fail(diagnostics, "ledger.item_extra_fields",
                                    "non-Action Transformed item carries "
                                    "Action outputs",
                                    manifest.id);
                    }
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
                    !item.outputs.empty() || !item.output_refs.empty()) {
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
                    !item.outputs.empty() || !item.output_refs.empty() ||
                    item.terminal_legal) {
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
                    !item.outputs.empty() || !item.output_refs.empty() ||
                    item.terminal_legal) {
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
        entry.output_refs = item.output_refs;
        if (item.drop.has_value()) {
            entry.drop = item.drop->id;
            entry.drop_decision = item.drop;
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
    UnaccountedReason reason, Owner owner,
    std::vector<PassDiagnostic>* diagnostics) {
    const BarrierSpec* spec = effective_spec(barrier);
    if (spec == nullptr || !spec->supports_manager_unaccounted) {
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
    if (owner == Owner::Unknown) {
        return fail(diagnostics, "ledger.unaccounted_owner",
                    "Unaccounted owner must not be Unknown");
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
        entry.owner = owner;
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
    const BarrierSpec* spec = find_barrier_spec(batch.barrier);
    if (batch.barrier != BarrierId::B1_FunctionToMachine || spec == nullptr ||
        !spec->supports_root_batch ||
        batch.domain_id != spec->domain ||
        batch.mode != BarrierDomainMode::RootDiagnosticOnly ||
        !barrier_mode_allowed(*spec, batch.mode)) {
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
        if (!root_gap_canonical(gap, batch.barrier, root_ea, &why)) {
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

bool BarrierLedger::commit_root_candidate_batch(
    const RootCandidateBatch& batch,
    std::vector<PassDiagnostic>* diagnostics) {
    const BarrierSpec* spec = find_barrier_spec(batch.barrier);
    if (batch.barrier != BarrierId::B0_InstructionToFunction ||
        spec == nullptr || !spec->supports_root_batch ||
        batch.domain_id != spec->domain ||
        batch.mode != BarrierDomainMode::RootDiagnosticOnly ||
        !barrier_mode_allowed(*spec, batch.mode)) {
        return fail(diagnostics, "ledger.root_candidate_batch_shape",
                    "root candidate batch must be B0/RootDiagnosticOnly");
    }
    std::map<guest_ea, bool> roots;
    for (const guest_ea root_ea : batch.roots) {
        if (root_ea == 0) {
            return fail(diagnostics, "ledger.root_zero",
                        "root candidate has EA 0");
        }
        if (!roots.emplace(root_ea, true).second) {
            return fail(diagnostics, "ledger.root_duplicate",
                        "duplicate root EA in candidate batch");
        }
    }
    std::map<guest_ea, const KnownGap*> gaps_by_root;
    std::vector<ItemId> domain_items;
    for (const KnownGap& gap : batch.gaps) {
        const guest_ea root_ea = gap.item.function_ea;
        std::string why;
        if (!root_gap_canonical(gap, BarrierId::B0_InstructionToFunction,
                                root_ea, &why)) {
            return fail(diagnostics, "ledger.root_candidate_gap_invalid", why);
        }
        if (!gaps_by_root.emplace(root_ea, &gap).second) {
            return fail(diagnostics, "ledger.root_candidate_gap_duplicate",
                        "duplicate gap for one root EA");
        }
        if (roots.find(root_ea) == roots.end()) {
            return fail(diagnostics, "ledger.root_candidate_gap_unobserved",
                        "gap root is not in the candidate root set");
        }
        domain_items.push_back(gap.item);
    }
    for (const auto& [root_ea, unused] : roots) {
        if (gaps_by_root.find(root_ea) == gaps_by_root.end()) {
            return fail(diagnostics, "ledger.root_candidate_gap_missing",
                        "candidate root has no canonical KnownGap");
        }
    }
    std::sort(domain_items.begin(), domain_items.end());
    if (std::unique(domain_items.begin(), domain_items.end()) !=
        domain_items.end()) {
        return fail(diagnostics, "ledger.root_duplicate_item",
                    "duplicate B0 root domain item");
    }
    const auto existing_entries =
        entries_.find(BarrierId::B0_InstructionToFunction);
    for (const ItemId& item : domain_items) {
        if (existing_entries != entries_.end()) {
            const auto it = std::lower_bound(
                existing_entries->second.begin(), existing_entries->second.end(),
                item, [](const CoverageLedgerEntry& entry, const ItemId& key) {
                    return entry.item < key;
                });
            if (it != existing_entries->second.end() && it->item == item) {
                return fail(diagnostics, "ledger.root_already_committed",
                            "root already has a committed B0 disposition");
            }
        }
        for (const auto& [key, other] : domains_) {
            if (key.first != BarrierId::B0_InstructionToFunction ||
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
    const auto existing_domain = domains_.find(
        {BarrierId::B0_InstructionToFunction, batch.domain_id});
    if (existing_domain != domains_.end() &&
        existing_domain->second.mode != BarrierDomainMode::RootDiagnosticOnly &&
        existing_domain->second.mode != BarrierDomainMode::Full) {
        return fail(diagnostics, "ledger.root_mode_conflict",
                    "existing B0 domain mode differs");
    }
    auto& stored_domain = domains_[
        {BarrierId::B0_InstructionToFunction, batch.domain_id}];
    stored_domain.barrier = BarrierId::B0_InstructionToFunction;
    stored_domain.id = batch.domain_id;
    // M3b-2 skip-only mode join: the root batch is diagnostic-only. If a full
    // candidate domain already existed for other roots, the shared B0 domain
    // is conservatively RootDiagnosticOnly (some roots remain root-diagnostic).
    stored_domain.mode = BarrierDomainMode::RootDiagnosticOnly;
    merge_items(stored_domain.items, domain_items);
    auto& entries = entries_[BarrierId::B0_InstructionToFunction];
    for (const KnownGap& gap : batch.gaps) {
        CoverageLedgerEntry entry;
        entry.barrier = BarrierId::B0_InstructionToFunction;
        entry.item = gap.item;
        entry.function_ea = gap.item.function_ea;
        entry.kind = ItemKind::FunctionCandidate;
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

namespace {

bool frontend_inventory_domain_info(InputDomainId domain, BarrierId* barrier,
                                    ItemKind* kind) {
    switch (domain) {
        case InputDomainId::B0_FunctionCandidates:
            *barrier = BarrierId::B0_InstructionToFunction;
            *kind = ItemKind::FunctionCandidate;
            return true;
        case InputDomainId::B0_CodeCandidates:
            *barrier = BarrierId::B0_InstructionToFunction;
            *kind = ItemKind::CodeCandidate;
            return true;
        case InputDomainId::B1_InstructionCandidates:
            *barrier = BarrierId::B1_FunctionToMachine;
            *kind = ItemKind::InstructionCandidate;
            return true;
        case InputDomainId::B1_CfgIrObligations:
            *barrier = BarrierId::B1_FunctionToMachine;
            *kind = ItemKind::FunctionObligation;
            return true;
        case InputDomainId::B1_CfgIrMembers:
            *barrier = BarrierId::B1_FunctionToMachine;
            *kind = ItemKind::CfgIrMember;
            return true;
        default:
            return false;
    }
}

bool frontend_output_ref_kind(ItemKind kind, CoverageOutputKind* out) {
    switch (kind) {
        case ItemKind::FunctionCandidate:
        case ItemKind::CodeCandidate:
            *out = CoverageOutputKind::FunctionSlice;
            return true;
        case ItemKind::InstructionCandidate:
            *out = CoverageOutputKind::MachineCandidate;
            return true;
        case ItemKind::FunctionObligation:
            *out = CoverageOutputKind::FunctionObligation;
            return true;
        case ItemKind::CfgIrMember:
            *out = CoverageOutputKind::MachineIrMember;
            return true;
        default:
            return false;
    }
}

}  // namespace

bool BarrierLedger::commit_frontend_inventory_batch(
    const FrontendInventoryBatch& batch,
    std::vector<PassDiagnostic>* diagnostics) {
    BarrierId domain_barrier = BarrierId::None;
    ItemKind expected_kind = ItemKind::Other;
    const BarrierSpec* spec = find_barrier_spec(batch.barrier);
    if (spec == nullptr || !spec->supports_inventory_batch ||
        batch.mode != BarrierDomainMode::Full ||
        !frontend_inventory_domain_info(batch.domain, &domain_barrier,
                                        &expected_kind) ||
        domain_barrier != batch.barrier ||
        !barrier_spec_has_mode(batch.barrier, batch.domain, batch.mode)) {
        return fail(diagnostics, "ledger.inventory_batch_shape",
                    "frontend inventory batch must be a B0/B1 candidate "
                    "domain with mode Full");
    }
    if (batch.owner == Owner::Unknown || batch.recorder.empty()) {
        return fail(diagnostics, "ledger.inventory_batch_owner",
                    "frontend inventory batch requires owner and recorder");
    }
    if (std::find(spec->pass_group.begin(), spec->pass_group.end(),
                  batch.recorder) == spec->pass_group.end()) {
        return fail(diagnostics, "ledger.inventory_batch_recorder",
                    "frontend inventory recorder is not in the barrier "
                    "pass_group");
    }
    if (batch.unresolved_reason == UnaccountedReason::None) {
        return fail(diagnostics, "ledger.inventory_unresolved_reason",
                    "frontend inventory Unaccounted requires a reason");
    }
    std::vector<ItemId> declared = batch.declared_items;
    std::sort(declared.begin(), declared.end());
    if (std::unique(declared.begin(), declared.end()) != declared.end()) {
        return fail(diagnostics, "ledger.inventory_duplicate_item",
                    "duplicate declared frontend inventory item");
    }
    for (const ItemId& item : declared) {
        if (item.barrier != batch.barrier || item.kind != expected_kind ||
            item.function_ea == 0 || !item.path.empty()) {
            return fail(diagnostics, "ledger.inventory_item",
                        "declared item is not a canonical frontend inventory "
                        "item");
        }
    }
    std::set<DropId> batch_drop_ids;
    for (const DropDecision& drop : batch.drops) {
        std::string why;
        if (drop.barrier != batch.barrier ||
            !same_drop_policy(drop, &why)) {
            return fail(diagnostics, "ledger.inventory_drop_invalid",
                        why.empty() ? "drop belongs to another barrier" : why);
        }
        if (std::find(spec->allowed_drops.begin(), spec->allowed_drops.end(),
                      drop.reason) == spec->allowed_drops.end()) {
            return fail(diagnostics, "ledger.inventory_drop_reason",
                        "DropDecision reason is not allowed by the barrier "
                        "spec");
        }
        if (!batch_drop_ids.insert(drop.id).second) {
            return fail(diagnostics, "ledger.inventory_drop_duplicate",
                        "duplicate DropDecision in inventory batch");
        }
    }
    std::set<GapId> batch_gap_ids;
    for (const KnownGap& gap : batch.gaps) {
        std::string why;
        if (!validate_known_gap_policy(gap, &why)) {
            return fail(diagnostics, "ledger.inventory_gap_invalid", why);
        }
        if (gap.item.barrier != batch.barrier ||
            gap.item.kind != expected_kind ||
            gap.recorder != batch.recorder) {
            return fail(diagnostics, "ledger.inventory_gap_item",
                        "KnownGap item/recorder does not match the inventory "
                        "batch");
        }
        if (std::find(spec->allowed_gaps.begin(), spec->allowed_gaps.end(),
                      gap.reason) == spec->allowed_gaps.end()) {
            return fail(diagnostics, "ledger.inventory_gap_reason",
                        "KnownGap reason is not allowed by the barrier spec");
        }
        if (!batch_gap_ids.insert(gap.id).second) {
            return fail(diagnostics, "ledger.inventory_gap_duplicate",
                        "duplicate KnownGap in inventory batch");
        }
    }
    std::set<ItemId> evaluated_set;
    std::set<DropId> matched_drop_ids;
    std::set<GapId> matched_gap_ids;
    CoverageOutputKind expected_output_kind = CoverageOutputKind::OutNode;
    const bool has_output_kind =
        frontend_output_ref_kind(expected_kind, &expected_output_kind);
    for (const CoverageItem& item : batch.evaluated_items) {
        if (item.barrier != batch.barrier || item.kind != expected_kind ||
            item.item.barrier != batch.barrier ||
            item.item.kind != expected_kind ||
            item.reason != UnaccountedReason::None ||
            item.owner == Owner::Unknown ||
            !std::binary_search(declared.begin(), declared.end(),
                                item.item)) {
            return fail(diagnostics, "ledger.inventory_evaluated_item",
                        "evaluated item is malformed or outside the declared "
                        "inventory domain");
        }
        if (!evaluated_set.insert(item.item).second) {
            return fail(diagnostics, "ledger.inventory_duplicate_eval",
                        "duplicate evaluated frontend inventory item");
        }
        switch (item.disposition) {
            case CoverageDisposition::Transformed:
                if (item.disposer != batch.recorder || !item.outputs.empty() ||
                    item.output_refs.empty() || item.drop.has_value() ||
                    item.known_gap.has_value() ||
                    item.forward_to.has_value() || item.terminal_legal ||
                    !has_output_kind) {
                    return fail(diagnostics, "ledger.inventory_transformed",
                                "transformed frontend item is malformed");
                }
                for (const CoverageOutputRef& ref : item.output_refs) {
                    if (ref.kind != expected_output_kind ||
                        !ref.out_node_path.empty() ||
                        ref.text_range.has_value()) {
                        return fail(
                            diagnostics, "ledger.inventory_output_ref",
                            "frontend output ref has an unsupported kind or "
                            "out path/TextRange");
                    }
                }
                break;
            case CoverageDisposition::Preserved:
                if (item.drop.has_value() || item.known_gap.has_value() ||
                    !item.outputs.empty() || !item.output_refs.empty() ||
                    (!item.forward_to.has_value() && !item.terminal_legal)) {
                    return fail(diagnostics, "ledger.inventory_preserved",
                                "preserved frontend item is malformed");
                }
                break;
            case CoverageDisposition::ExplicitDrop:
                if (item.disposer != batch.recorder ||
                    !item.drop.has_value() || item.known_gap.has_value() ||
                    item.forward_to.has_value() || item.terminal_legal ||
                    !item.outputs.empty() || !item.output_refs.empty()) {
                    return fail(diagnostics, "ledger.inventory_drop",
                                "explicit drop frontend item is malformed");
                }
                if (item.drop->barrier != batch.barrier ||
                    item.drop->item != item.item ||
                    item.drop->pass != batch.recorder ||
                    batch_drop_ids.count(item.drop->id) == 0 ||
                    !matched_drop_ids.insert(item.drop->id).second) {
                    return fail(diagnostics, "ledger.inventory_drop",
                                "explicit drop has no matching canonical "
                                "DropDecision in the inventory batch");
                }
                break;
            case CoverageDisposition::KnownGap:
                if (item.disposer != batch.recorder ||
                    !item.known_gap.has_value() || item.drop.has_value() ||
                    item.forward_to.has_value() || item.terminal_legal ||
                    !item.outputs.empty() || !item.output_refs.empty()) {
                    return fail(diagnostics, "ledger.inventory_known_gap",
                                "known gap frontend item is malformed");
                }
                if (item.known_gap->item != item.item ||
                    item.known_gap->recorder != batch.recorder ||
                    batch_gap_ids.count(item.known_gap->id) == 0 ||
                    !matched_gap_ids.insert(item.known_gap->id).second) {
                    return fail(diagnostics, "ledger.inventory_known_gap",
                                "known gap has no matching canonical KnownGap "
                                "in the inventory batch");
                }
                break;
            case CoverageDisposition::Unaccounted:
                return fail(diagnostics, "ledger.inventory_unaccounted",
                            "inventory/observer must not self-report "
                            "Unaccounted");
        }
    }
    if (matched_drop_ids.size() != batch_drop_ids.size() ||
        matched_gap_ids.size() != batch_gap_ids.size()) {
        return fail(diagnostics, "ledger.inventory_unmatched",
                    "inventory batch drop/gap list has entries not referenced "
                    "by evaluated items");
    }
    std::set<ItemId> unresolved_set;
    for (const ItemId& item : batch.unresolved_items) {
        if (!std::binary_search(declared.begin(), declared.end(), item) ||
            evaluated_set.count(item) != 0) {
            return fail(diagnostics, "ledger.inventory_unresolved_item",
                        "unresolved item is not an unevaluated declared item");
        }
        if (!unresolved_set.insert(item).second) {
            return fail(diagnostics, "ledger.inventory_unresolved_duplicate",
                        "duplicate unresolved inventory item");
        }
    }
    std::vector<ItemId> unaccounted_items;
    for (const ItemId& item : declared) {
        if (evaluated_set.count(item) == 0) {
            unaccounted_items.push_back(item);
        }
    }
    // Overlap/duplicate checks against committed state (no mutation yet).
    const auto existing_entries = entries_.find(batch.barrier);
    for (const ItemId& item : declared) {
        if (existing_entries != entries_.end()) {
            const auto it = std::lower_bound(
                existing_entries->second.begin(), existing_entries->second.end(),
                item, [](const CoverageLedgerEntry& entry, const ItemId& key) {
                    return entry.item < key;
                });
            if (it != existing_entries->second.end() && it->item == item) {
                return fail(diagnostics, "ledger.inventory_already_committed",
                            "inventory item already has a committed "
                            "disposition");
            }
        }
        for (const auto& [key, other] : domains_) {
            if (key.first != batch.barrier || key.second == batch.domain) {
                continue;
            }
            if (std::binary_search(other.items.begin(), other.items.end(),
                                   item)) {
                return fail(diagnostics, "ledger.inventory_domain_overlap",
                            "inventory item already belongs to another domain");
            }
        }
    }
    const auto existing_domain =
        domains_.find({batch.barrier, batch.domain});
    if (existing_domain != domains_.end() &&
        existing_domain->second.mode != BarrierDomainMode::Full &&
        existing_domain->second.mode != BarrierDomainMode::RootDiagnosticOnly) {
        return fail(diagnostics, "ledger.inventory_mode_conflict",
                    "existing inventory domain mode differs");
    }
    const bool merge_root_diagnostic =
        existing_domain != domains_.end() &&
        existing_domain->second.mode == BarrierDomainMode::RootDiagnosticOnly;
    // Atomic commit: no failure path below.
    auto& stored_domain = domains_[{batch.barrier, batch.domain}];
    stored_domain.barrier = batch.barrier;
    stored_domain.id = batch.domain;
    // Skip-only mode join: an existing root-diagnostic domain for the same
    // domain id stays RootDiagnosticOnly while the full inventory items join
    // it; a fresh full-only domain is Full.
    stored_domain.mode = merge_root_diagnostic
                             ? BarrierDomainMode::RootDiagnosticOnly
                             : BarrierDomainMode::Full;
    merge_items(stored_domain.items, declared);
    // Merge the new committed entries into the sorted ledger entry vector in
    // one linear pass (no per-item insert shifts). The batch declared/evaluated
    // checks above guarantee new entries do not overlap existing ones.
    std::vector<CoverageLedgerEntry> new_entries;
    new_entries.reserve(batch.evaluated_items.size() +
                        unaccounted_items.size());
    for (const CoverageItem& item : batch.evaluated_items) {
        CoverageLedgerEntry entry;
        entry.barrier = batch.barrier;
        entry.item = item.item;
        entry.function_ea = item.item.function_ea;
        entry.kind = expected_kind;
        entry.sources = item.sources;
        entry.disposition = item.disposition;
        entry.disposer = item.disposer;
        entry.outputs = item.outputs;
        entry.output_refs = item.output_refs;
        if (item.drop.has_value()) {
            entry.drop = item.drop->id;
            entry.drop_decision = item.drop;
            entry.drop_lifetime = item.drop->lifetime;
        }
        entry.known_gap = item.known_gap;
        entry.forward_to = item.forward_to;
        entry.terminal_legal = item.terminal_legal;
        entry.reason = item.reason;
        entry.owner = item.owner;
        new_entries.push_back(std::move(entry));
    }
    for (const ItemId& item : unaccounted_items) {
        CoverageLedgerEntry entry;
        entry.barrier = batch.barrier;
        entry.item = item;
        entry.function_ea = item.function_ea;
        entry.kind = expected_kind;
        entry.sources = {SourceRef{
            item.source_ea != 0 ? item.source_ea : item.function_ea, 0}};
        entry.disposition = CoverageDisposition::Unaccounted;
        entry.disposer.clear();
        entry.reason = batch.unresolved_reason;
        entry.owner = batch.owner;
        new_entries.push_back(std::move(entry));
    }
    std::sort(new_entries.begin(), new_entries.end(),
              [](const CoverageLedgerEntry& a, const CoverageLedgerEntry& b) {
                  return a.item < b.item;
              });
    auto& entries = entries_[batch.barrier];
    if (entries.empty()) {
        entries = std::move(new_entries);
    } else if (!new_entries.empty()) {
        std::vector<CoverageLedgerEntry> merged;
        merged.reserve(entries.size() + new_entries.size());
        std::merge(entries.begin(), entries.end(), new_entries.begin(),
                   new_entries.end(), std::back_inserter(merged),
                   [](const CoverageLedgerEntry& a,
                      const CoverageLedgerEntry& b) {
                       return a.item < b.item;
                   });
        entries.swap(merged);
    }
    return true;
}

bool BarrierLedger::commit_output_to_text_batch(
    const OutputToTextBatch& batch,
    std::vector<PassDiagnostic>* diagnostics) {
    const BarrierSpec* spec = find_barrier_spec(batch.barrier);
    if (batch.barrier != BarrierId::B6_OutputToText || spec == nullptr ||
        !spec->supports_output_batch ||
        batch.domain_id != spec->domain ||
        batch.mode != BarrierDomainMode::Full ||
        !barrier_mode_allowed(*spec, batch.mode)) {
        return fail(diagnostics, "ledger.output_batch_shape",
                    "output-to-text batch must be B6/Full");
    }
    if (batch.recorder.empty() || batch.owner == Owner::Unknown) {
        return fail(diagnostics, "ledger.output_batch_owner",
                    "output-to-text batch requires recorder and owner");
    }
    std::vector<ItemId> declared = batch.declared_items;
    std::sort(declared.begin(), declared.end());
    if (std::unique(declared.begin(), declared.end()) != declared.end()) {
        return fail(diagnostics, "ledger.output_batch_duplicate_item",
                    "duplicate OutNode item in declared domain");
    }
    if (declared.empty()) {
        return fail(diagnostics, "ledger.output_batch_empty",
                    "output-to-text batch has no declared OutNode items");
    }
    for (const ItemId& item : declared) {
        if (item.barrier != BarrierId::B6_OutputToText ||
            item.kind != ItemKind::OutNode ||
            item.function_ea != batch.function_ea ||
            item.function_ea == 0 || item.source_ea != 0 ||
            item.ordinal != 0 || item.path.empty()) {
            return fail(diagnostics, "ledger.output_batch_item",
                        "declared item is not a canonical B6 OutNode item");
        }
    }
    std::map<ItemId, const CoverageItem*> transformed;
    for (const CoverageItem& item : batch.transformed_items) {
        if (item.barrier != BarrierId::B6_OutputToText ||
            item.kind != ItemKind::OutNode ||
            item.kind != item.item.kind ||
            item.item.barrier != BarrierId::B6_OutputToText ||
            !std::binary_search(declared.begin(), declared.end(),
                                item.item)) {
            return fail(diagnostics, "ledger.output_batch_item",
                        "transformed item is not in the declared B6 domain");
        }
        if (!transformed.emplace(item.item, &item).second) {
            return fail(diagnostics, "ledger.output_batch_duplicate_item",
                        "duplicate transformed B6 item");
        }
        if (item.disposition != CoverageDisposition::Transformed ||
            item.disposer != batch.recorder ||
            item.owner == Owner::Unknown ||
            !item.outputs.empty() || item.output_refs.empty() ||
            item.drop.has_value() || item.known_gap.has_value() ||
            item.forward_to.has_value() || item.terminal_legal) {
            return fail(diagnostics, "ledger.output_batch_item",
                        "B6 transformed item is malformed");
        }
        for (const CoverageOutputRef& ref : item.output_refs) {
            if (ref.kind != CoverageOutputKind::TextRange ||
                !ref.text_range.has_value() ||
                ref.out_node_path != item.item.path ||
                ref.text_range->path != item.item.path ||
                ref.text_range->document > kOutputDocumentDefinition ||
                ref.text_range->byte_begin > ref.text_range->byte_end) {
                return fail(diagnostics, "ledger.output_batch_range",
                            "B6 output_ref is not a canonical TextRange for "
                            "its OutNode path");
            }
        }
    }
    for (const ItemId& item : declared) {
        if (transformed.find(item) == transformed.end()) {
            return fail(diagnostics, "ledger.output_batch_missing",
                        "declared OutNode has no transformed TextRange");
        }
    }
    // Overlap/duplicate checks against committed state (no mutation yet).
    const auto existing_entries =
        entries_.find(BarrierId::B6_OutputToText);
    for (const ItemId& item : declared) {
        if (existing_entries != entries_.end()) {
            const auto it = std::lower_bound(
                existing_entries->second.begin(), existing_entries->second.end(),
                item, [](const CoverageLedgerEntry& entry, const ItemId& key) {
                    return entry.item < key;
                });
            if (it != existing_entries->second.end() && it->item == item) {
                return fail(diagnostics, "ledger.output_already_committed",
                            "OutNode already has a committed B6 disposition");
            }
        }
        for (const auto& [key, other] : domains_) {
            if (key.first != BarrierId::B6_OutputToText ||
                key.second == batch.domain_id) {
                continue;
            }
            if (std::binary_search(other.items.begin(), other.items.end(),
                                   item)) {
                return fail(diagnostics, "ledger.output_domain_overlap",
                            "OutNode already belongs to another domain");
            }
        }
    }
    const auto existing_domain =
        domains_.find({BarrierId::B6_OutputToText, batch.domain_id});
    if (existing_domain != domains_.end() &&
        existing_domain->second.mode != BarrierDomainMode::Full) {
        return fail(diagnostics, "ledger.output_mode_conflict",
                    "existing B6 domain mode differs");
    }
    // Atomic commit: no failure path below.
    auto& stored_domain =
        domains_[{BarrierId::B6_OutputToText, batch.domain_id}];
    stored_domain.barrier = BarrierId::B6_OutputToText;
    stored_domain.id = batch.domain_id;
    stored_domain.mode = BarrierDomainMode::Full;
    merge_items(stored_domain.items, declared);
    auto& entries = entries_[BarrierId::B6_OutputToText];
    for (const ItemId& item_key : declared) {
        const CoverageItem& item = *transformed.at(item_key);
        CoverageLedgerEntry entry;
        entry.barrier = BarrierId::B6_OutputToText;
        entry.item = item.item;
        entry.function_ea = item.item.function_ea;
        entry.kind = ItemKind::OutNode;
        entry.sources = item.sources;
        entry.disposition = CoverageDisposition::Transformed;
        entry.disposer = item.disposer;
        entry.output_refs = item.output_refs;
        entry.reason = UnaccountedReason::None;
        entry.owner = item.owner;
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
    const BarrierSpec* spec = effective_spec(barrier);
    if (spec == nullptr || !spec->supports_not_applicable) {
        return fail(diagnostics, "ledger.not_applicable_barrier",
                    "barrier has an implemented pass/domain and cannot be "
                    "marked NotApplicable");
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
    summary.domain_complete =
        summary.status == BarrierStatus::Computed &&
        summary.domain_mode == BarrierDomainMode::Full &&
        summary.input_items == summary.covered + summary.known_gaps +
                                   summary.unaccounted;
    return summary;
}

std::vector<BarrierSummary> BarrierLedger::all_summaries() const {
    std::vector<BarrierSummary> result;
    for (const BarrierSpec& spec : barrier_specs()) {
        result.push_back(summary(spec.id));
    }
    return result;
}

std::vector<CoverageLedgerEntry> BarrierLedger::all_entries() const {
    std::vector<CoverageLedgerEntry> result;
    for (const auto& [barrier, entries] : entries_) {
        for (const CoverageLedgerEntry& entry : entries) {
            result.push_back(entry);
        }
    }
    return result;
}

std::vector<InputDomain> BarrierLedger::domains() const {
    std::vector<InputDomain> result;
    for (const auto& [key, domain] : domains_) {
        result.push_back(domain);
    }
    return result;
}

}  // namespace age::engine::codegen
