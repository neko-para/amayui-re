// Module 03 M1a-2 pass data/store/manager probe (pure synthetic tier).
//
// Synthetic bytes only, no AGE asset, no product generate_function call, no
// aggregate/real-EA pins. Covers AnalysisStore invalidation/commit, the
// PassManager/PassView read audit + preflight atomicity, A1 analyses, provider
// stamps, the ModuleData seam and HelperCatalog dependency invalidation.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/action_analysis.h"
#include "codegen/action_cpp_lowering.h"
#include "codegen/action_extract.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_binding.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/analysis_store.h"
#include "codegen/barrier_ledger.h"
#include "codegen/helper_catalog.h"
#include "codegen/m1a_observer.h"
#include "codegen/module_data_ir.h"
#include "codegen/out_model.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace {

using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
using age::engine::Diagnostic;
using age::engine::codegen::kFlagCf;
using age::engine::codegen::kFlagOf;
using age::engine::codegen::kFlagSf;
using age::engine::codegen::kFlagZf;
using age::engine::codegen::CacheStamp;
using age::engine::codegen::CallEmitPlan;
using age::engine::codegen::ActionAvailabilityFacts;
using age::engine::codegen::ActionEffectFacts;
using age::engine::codegen::ActionFlagsLiveness;
using age::engine::codegen::ActionLoweringFlags;
using age::engine::codegen::ActionLoweringPlan;
using age::engine::codegen::AnalysisCommitPlan;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisIdentity;
using age::engine::codegen::AnalysisStore;
using age::engine::codegen::AnalysisSubmission;
using age::engine::codegen::BarrierId;
using age::engine::codegen::BarrierLedger;
using age::engine::codegen::BarrierStatus;
using age::engine::codegen::BarrierSummary;
using age::engine::codegen::DataDelta;
using age::engine::codegen::DataId;
using age::engine::codegen::DataKind;
using age::engine::codegen::DataUpdateKind;
using age::engine::codegen::DependencyKey;
using age::engine::codegen::FlagsMask;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::FunctionLoweringBinding;
using age::engine::codegen::build_function_lowering_binding;
using age::engine::codegen::FunctionValidationInputs;
using age::engine::codegen::HelperCatalog;
using age::engine::codegen::InputDependency;
using age::engine::codegen::InputKind;
using age::engine::codegen::InputVersions;
using age::engine::codegen::IrKind;
using age::engine::codegen::ModuleDataObject;
using age::engine::codegen::ModuleProgram;
using age::engine::codegen::ObserveFunctionResult;
using age::engine::codegen::Owner;
using age::engine::codegen::Pass;
using age::engine::codegen::PassDiagnostic;
using age::engine::codegen::PassManifest;
using age::engine::codegen::PassManager;
using age::engine::codegen::PassManagerResult;
using age::engine::codegen::PassReport;
using age::engine::codegen::PassResult;
using age::engine::codegen::PassView;
using age::engine::codegen::PlanIdentity;
using age::engine::codegen::PlanKind;
using age::engine::codegen::PlanBundle;
using age::engine::codegen::PlanView;
using age::engine::codegen::RequirementRef;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::PipelineInputs;
using age::engine::codegen::Revision;
using age::engine::codegen::PipelineState;
using age::engine::codegen::Scope;
using age::engine::codegen::UnitId;
using age::engine::codegen::UnitKind;

using Bytes = std::vector<u8>;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

std::span<const u8> bytes_span(const Bytes& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

bool analyze_bytes(const Bytes& bytes, guest_ea ea, FunctionAnalysis* out) {
    Diagnostic diagnostic;
    if (!age::engine::codegen::analyze_function(bytes_span(bytes), ea, out,
                                                &diagnostic)) {
        std::fprintf(stderr, "analyze failed: %s %s\n",
                     diagnostic.code.c_str(), diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

std::shared_ptr<const FunctionAnalysis> share(const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
}

std::shared_ptr<const PolicySnapshot> default_policy(Revision revision = 0,
                                                     FlagsMask flags =
                                                         (kFlagCf | kFlagZf |
                                                          kFlagSf | kFlagOf)) {
    return std::make_shared<const PolicySnapshot>(
        PolicySnapshot{PolicyId::M1aDefault, revision, flags});
}

PipelineInputs base_inputs(std::shared_ptr<const FunctionAnalysis> machine,
                           std::shared_ptr<const PolicySnapshot> policy = {}) {
    PipelineInputs inputs;
    inputs.machine = std::move(machine);
    inputs.policy =
        policy != nullptr ? std::move(policy) : default_policy();
    inputs.helpers =
        std::make_shared<const HelperCatalog>(age::engine::codegen::make_m1a_helper_catalog());
    inputs.plans = std::make_shared<const PlanView>(PlanView{});
    return inputs;
}

UnitId function_unit(guest_ea ea) { return UnitId{UnitKind::Function, 0, ea}; }
AnalysisIdentity identity(AnalysisId id, guest_ea ea) {
    return AnalysisIdentity{id, function_unit(ea)};
}

InputDependency action_dep(guest_ea ea, Revision revision) {
    return InputDependency{InputKind::Action, function_unit(ea), revision,
                           PlanIdentity{}};
}
InputDependency machine_dep(guest_ea ea, Revision revision) {
    return InputDependency{InputKind::Machine, function_unit(ea), revision,
                           PlanIdentity{}};
}
InputDependency policy_dep(Revision revision) {
    return InputDependency{
        InputKind::Policy,
        UnitId{UnitKind::Policy, 0, static_cast<u64>(PolicyId::M1aDefault)},
        revision, PlanIdentity{}};
}

CacheStamp stamp_of(std::vector<InputDependency> deps, PolicyId policy) {
    CacheStamp stamp;
    stamp.deps = std::move(deps);
    stamp.policy = policy;
    std::string error;
    CHECK(age::engine::codegen::canonicalize(&stamp, &error));
    return stamp;
}

class LambdaPass final : public Pass {
public:
    using Fn = std::function<PassResult(const PassView&)>;
    LambdaPass(PassManifest manifest, Fn fn)
        : manifest_(std::move(manifest)), fn_(std::move(fn)) {}
    PassManifest manifest() const override { return manifest_; }
    PassResult run(const PassView& view) override { return fn_(view); }

private:
    PassManifest manifest_;
    Fn fn_;
};

PassManifest manifest_of(const char* id) {
    PassManifest manifest;
    manifest.id = id;
    manifest.owner = Owner::Module03;
    return manifest;
}

bool has_diag(const std::vector<PassDiagnostic>& diagnostics,
              const char* code) {
    for (const PassDiagnostic& diagnostic : diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

void test_canonicalize_and_stamp() {
    const guest_ea fn = 0x401000;
    const InputDependency action = action_dep(fn, 3);
    const InputDependency policy = policy_dep(2);
    std::string error;
    CacheStamp a;
    a.deps = {action, policy};
    a.policy = PolicyId::M1aDefault;
    CacheStamp b;
    b.deps = {policy, action};
    b.policy = PolicyId::M1aDefault;
    CHECK(age::engine::codegen::canonicalize(&a, &error));
    CHECK(age::engine::codegen::canonicalize(&b, &error));
    CHECK(a == b);
    // Identical duplicate merges.
    CacheStamp merged = a;
    merged.deps.push_back(action);
    CHECK(age::engine::codegen::canonicalize(&merged, &error));
    CHECK(merged == a);
    // Same key with a different revision is a conflict.
    CacheStamp conflict;
    conflict.deps = {action, action_dep(fn, 4), policy};
    conflict.policy = PolicyId::M1aDefault;
    CHECK(!age::engine::codegen::canonicalize(&conflict, &error));
    // L-1: a non-None policy stamp requires a Policy dependency; Policy dep
    // without a policy stamp / multiple Policy deps stay rejected.
    CacheStamp non_none_without_policy;
    non_none_without_policy.deps = {action};
    non_none_without_policy.policy = PolicyId::M1aDefault;
    CHECK(!age::engine::codegen::canonicalize(&non_none_without_policy,
                                              &error));
    CacheStamp multiple_policy;
    multiple_policy.deps = {policy, policy_dep(3)};
    multiple_policy.policy = PolicyId::M1aDefault;
    CHECK(!age::engine::codegen::canonicalize(&multiple_policy, &error));
    // Policy dependency must match stamp.policy.
    CacheStamp bad_policy;
    bad_policy.deps = {policy};
    bad_policy.policy = PolicyId::None;
    CHECK(!age::engine::codegen::canonicalize(&bad_policy, &error));
    CacheStamp wrong_id;
    wrong_id.deps = {InputDependency{
        InputKind::Policy,
        UnitId{UnitKind::Policy, 0, 99}, 1, PlanIdentity{}}};
    wrong_id.policy = PolicyId::M1aDefault;
    CHECK(!age::engine::codegen::canonicalize(&wrong_id, &error));
    // Bad unit shape.
    CacheStamp bad_shape;
    bad_shape.deps = {InputDependency{InputKind::Machine,
                                      UnitId{UnitKind::Module, 0, 1}, 1,
                                      PlanIdentity{}}};
    bad_shape.policy = PolicyId::None;
    CHECK(!age::engine::codegen::canonicalize(&bad_shape, &error));

    InputVersions versions;
    versions.deps = {action, policy};
    versions.policy = PolicyId::M1aDefault;
    CacheStamp stamp;
    CHECK(age::engine::codegen::make_cache_stamp(
        versions, {InputKind::Action, InputKind::Policy}, &stamp, &error));
    CHECK(stamp.deps.size() == 2);
    CHECK(stamp.policy == PolicyId::M1aDefault);
    const auto has_kind = [](const CacheStamp& s, InputKind kind) {
        for (const InputDependency& dep : s.deps) {
            if (dep.kind == kind) {
                return true;
            }
        }
        return false;
    };
    // L-1: kind list without Policy still pulls in the matching Policy dep;
    // listing Policy explicitly does not duplicate it.
    CacheStamp action_only;
    CHECK(age::engine::codegen::make_cache_stamp(
        versions, {InputKind::Action}, &action_only, &error));
    CHECK(action_only.policy == PolicyId::M1aDefault);
    CHECK(has_kind(action_only, InputKind::Action));
    CHECK(has_kind(action_only, InputKind::Policy));
    CHECK(action_only == stamp);
    CHECK(!has_kind(stamp_of({action}, PolicyId::None), InputKind::Policy));
    // Current policy None: machine-only stamp stays legal and never gains a
    // Policy dep; explicitly requesting Policy fails when none is provided.
    InputVersions none_versions;
    none_versions.deps = {machine_dep(fn, 0)};
    none_versions.policy = PolicyId::None;
    CacheStamp none_stamp;
    CHECK(age::engine::codegen::make_cache_stamp(
        none_versions, {InputKind::Machine}, &none_stamp, &error));
    CHECK(none_stamp.policy == PolicyId::None);
    CHECK(!has_kind(none_stamp, InputKind::Policy));
    CacheStamp none_policy_missing;
    CHECK(!age::engine::codegen::make_cache_stamp(
        none_versions, {InputKind::Policy}, &none_policy_missing, &error));
    // Non-None policy with no/multiple/mismatched Policy dep fails closed.
    InputVersions no_policy_dep;
    no_policy_dep.deps = {machine_dep(fn, 0)};
    no_policy_dep.policy = PolicyId::M1aDefault;
    CacheStamp no_policy_stamp;
    CHECK(!age::engine::codegen::make_cache_stamp(
        no_policy_dep, {InputKind::Machine}, &no_policy_stamp, &error));
    InputVersions two_policy_deps;
    two_policy_deps.deps = {machine_dep(fn, 0), policy_dep(0), policy_dep(1)};
    two_policy_deps.policy = PolicyId::M1aDefault;
    CacheStamp two_policy_stamp;
    CHECK(!age::engine::codegen::make_cache_stamp(
        two_policy_deps, {InputKind::Machine}, &two_policy_stamp, &error));
    InputVersions wrong_policy_dep;
    wrong_policy_dep.deps = {
        machine_dep(fn, 0),
        InputDependency{InputKind::Policy,
                        UnitId{UnitKind::Policy, 0, 99}, 0, PlanIdentity{}}};
    wrong_policy_dep.policy = PolicyId::M1aDefault;
    CacheStamp wrong_policy_stamp;
    CHECK(!age::engine::codegen::make_cache_stamp(
        wrong_policy_dep, {InputKind::Machine}, &wrong_policy_stamp, &error));
    CacheStamp missing;
    CHECK(!age::engine::codegen::make_cache_stamp(
        versions, {InputKind::Action, InputKind::HelperCatalog}, &missing,
        &error));

    // DependencyKey ignores revision and plan revision.
    CHECK(age::engine::codegen::dependency_key(action) ==
          age::engine::codegen::dependency_key(action_dep(fn, 9)));
    const InputDependency plan{
        InputKind::Plan, UnitId{UnitKind::Plan, 0, 7}, 1,
        PlanIdentity{PlanKind::FramePlan, 7, 1}};
    InputDependency plan2 = plan;
    plan2.revision = 2;
    plan2.plan.revision = 2;
    CHECK(age::engine::codegen::dependency_key(plan) ==
          age::engine::codegen::dependency_key(plan2));
}

void test_store_invalidation_and_commit() {
    AnalysisStore store;
    const guest_ea fn = 0x401000;
    const CacheStamp stamp = stamp_of({action_dep(fn, 1), policy_dep(1)},
                                      PolicyId::M1aDefault);
    auto value = std::make_shared<const ActionEffectFacts>(ActionEffectFacts{});
    CHECK(store.publish<ActionEffectFacts>(
        identity(AnalysisId::ActionEffectFacts, fn), stamp, value));
    CHECK(store.size() == 1);
    auto hit = store.get<ActionEffectFacts>(
        identity(AnalysisId::ActionEffectFacts, fn), stamp);
    CHECK(hit != nullptr && hit.get() == value.get());
    // Dependency order does not affect the hit.
    const CacheStamp reordered =
        stamp_of({policy_dep(1), action_dep(fn, 1)}, PolicyId::M1aDefault);
    CHECK(store.get<ActionEffectFacts>(
              identity(AnalysisId::ActionEffectFacts, fn), reordered) !=
          nullptr);
    // Revision / policy changes miss.
    CHECK(store.get<ActionEffectFacts>(
              identity(AnalysisId::ActionEffectFacts, fn),
              stamp_of({action_dep(fn, 2), policy_dep(1)},
                       PolicyId::M1aDefault)) == nullptr);
    CacheStamp policy_changed = stamp;
    policy_changed.policy = PolicyId::None;
    CHECK(store.get<ActionEffectFacts>(
              identity(AnalysisId::ActionEffectFacts, fn),
              policy_changed) == nullptr);
    // Type mismatch and wrong identity type.
    CHECK(!store.publish<ActionFlagsLiveness>(
        identity(AnalysisId::ActionEffectFacts, fn), stamp,
        std::make_shared<const ActionFlagsLiveness>(ActionFlagsLiveness{})));
    CHECK(store.get<ActionFlagsLiveness>(
              identity(AnalysisId::ActionFlagsLiveness, fn), stamp) == nullptr);
    // get_or_compute hit does not re-compute; miss computes and publishes.
    int calls = 0;
    auto computed_hit = store.get_or_compute<ActionEffectFacts>(
        identity(AnalysisId::ActionEffectFacts, fn), stamp,
        [&]() {
            ++calls;
            return ActionEffectFacts{};
        });
    CHECK(calls == 0 && computed_hit.get() == value.get());
    const CacheStamp newer = stamp_of(
        {action_dep(fn, 5), policy_dep(1)}, PolicyId::M1aDefault);
    auto computed_miss = store.get_or_compute<ActionEffectFacts>(
        identity(AnalysisId::ActionEffectFacts, fn), newer,
        [&]() {
            ++calls;
            return ActionEffectFacts{};
        });
    CHECK(calls == 1 && computed_miss != nullptr);
    // Key invalidation ignores revision; old shared_ptr stays valid.
    const DependencyKey action_key{InputKind::Action, function_unit(fn),
                                   PlanKind::None, 0};
    store.invalidate_dependents(action_key);
    CHECK(store.size() == 0);
    CHECK(computed_miss != nullptr);
    // Invalidate-then-publish keeps the new entry (same key, new revision).
    const CacheStamp post = stamp_of(
        {action_dep(fn, 6), policy_dep(1)}, PolicyId::M1aDefault);
    CHECK(store.publish<ActionEffectFacts>(
        identity(AnalysisId::ActionEffectFacts, fn), post, value));
    AnalysisCommitPlan plan;
    plan.invalidate = {action_key};
    AnalysisSubmission submission;
    submission.id = identity(AnalysisId::ActionEffectFacts, fn);
    submission.stamp = post;
    submission.value = value;
    plan.publish = {submission};
    std::vector<PassDiagnostic> diagnostics;
    CHECK(store.preflight_commit(plan, &diagnostics));
    CHECK(store.size() == 1);
    store.commit_preflighted(plan);
    CHECK(store.get<ActionEffectFacts>(
              identity(AnalysisId::ActionEffectFacts, fn), post) != nullptr);
    // An unrelated dependency key is preserved.
    const CacheStamp machine_only =
        stamp_of({machine_dep(fn, 0)}, PolicyId::None);
    auto liveness =
        std::make_shared<const ActionFlagsLiveness>(ActionFlagsLiveness{});
    CHECK(store.publish<ActionFlagsLiveness>(
        identity(AnalysisId::ActionFlagsLiveness, fn), machine_only,
        liveness));
    store.invalidate_dependents(action_key);
    CHECK(store.get<ActionFlagsLiveness>(
              identity(AnalysisId::ActionFlagsLiveness, fn), machine_only) !=
          nullptr);
    store.invalidate_all();
    CHECK(store.size() == 0);
    // Duplicate publish identity / wrong-type submission rejected.
    AnalysisCommitPlan duplicate_plan;
    duplicate_plan.publish = {submission, submission};
    CHECK(!store.preflight_commit(duplicate_plan, &diagnostics));
    AnalysisSubmission wrong_type;
    wrong_type.id = identity(AnalysisId::ActionEffectFacts, fn);
    wrong_type.stamp = post;
    wrong_type.value =
        std::make_shared<const ActionFlagsLiveness>(ActionFlagsLiveness{});
    AnalysisCommitPlan wrong_plan;
    wrong_plan.publish = {wrong_type};
    CHECK(!store.preflight_commit(wrong_plan, &diagnostics));
    // Empty store/stamp boundaries.
    AnalysisStore empty;
    CacheStamp empty_stamp;
    CHECK(empty.get<ActionEffectFacts>(
              identity(AnalysisId::ActionEffectFacts, fn), empty_stamp) ==
          nullptr);
    CHECK(!empty.publish<ActionEffectFacts>(
        identity(AnalysisId::ActionEffectFacts, fn), empty_stamp, nullptr));
}

void test_a1_pipeline_and_analyses() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x39, 0xC8,        // cmp eax,ecx
        0x74, 0x02,        // je -> second return
        0x5D, 0xC3,        // pop ebp; ret
        0x5D, 0xC3,        // pop ebp; ret
    };
    const guest_ea fn = 0x70010000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    BarrierLedger ledger;
    ObserveFunctionResult observed = age::engine::codegen::observe_function_action(
        share(analysis), 0, &ledger);
    CHECK(observed.ok);
    CHECK(observed.revision == 1);
    CHECK(observed.action != nullptr && observed.action->revision == 1);
    CHECK(observed.executions.size() == 2);
    if (observed.executions.size() == 2) {
        CHECK(observed.executions[0].pass == "P1.MachineToAction" &&
              observed.executions[0].committed);
        CHECK(observed.executions[1].pass == "A1.ActionAnalyses" &&
              observed.executions[1].committed);
        CHECK(observed.executions[0].report.coverage_items.size() ==
              analysis.insns.size());
    }
    const UnitId unit = function_unit(fn);
    const CacheStamp liveness_stamp =
        stamp_of({action_dep(fn, 1), policy_dep(0)}, PolicyId::M1aDefault);
    auto liveness = observed.analyses.get<ActionFlagsLiveness>(
        AnalysisIdentity{AnalysisId::ActionFlagsLiveness, unit},
        liveness_stamp);
    CHECK(liveness != nullptr);
    if (liveness != nullptr) {
        CHECK(liveness->tracked == (kFlagCf | kFlagZf | kFlagSf | kFlagOf));
        CHECK((liveness->materialized & kFlagZf) != 0);
        CHECK(!liveness->has_unknown_barrier);
        CHECK(liveness->blocks.size() == observed.action->blocks.size());
        CHECK(liveness->live_after_by_node.size() ==
              observed.action->nodes.size());
    }
    const CacheStamp availability_stamp = stamp_of(
        {machine_dep(fn, 0), action_dep(fn, 1), policy_dep(0)},
        PolicyId::M1aDefault);
    auto availability = observed.analyses.get<ActionAvailabilityFacts>(
        AnalysisIdentity{AnalysisId::ActionAvailability, unit},
        availability_stamp);
    CHECK(availability != nullptr);
    if (availability != nullptr) {
        CHECK(!availability->entry_abi_allowance_applied);
        CHECK(availability->function_ea == fn);
        CHECK(availability->nodes.size() == observed.action->nodes.size());
    }
    auto effects = observed.analyses.get<ActionEffectFacts>(
        AnalysisIdentity{AnalysisId::ActionEffectFacts, unit}, liveness_stamp);
    CHECK(effects != nullptr);

    // B2 ledger: one Transformed per instruction, Opaque counted once.
    const auto& entries =
        ledger.entries(BarrierId::B2_MachineToAction);
    CHECK(entries.size() == analysis.insns.size());
    for (const auto& entry : entries) {
        CHECK(entry.disposition ==
              age::engine::codegen::CoverageDisposition::Transformed);
        CHECK(entry.outputs.size() == 1);
        CHECK(!entry.known_gap.has_value());
        CHECK(!entry.drop.has_value());
    }
    const BarrierSummary summary =
        ledger.summary(BarrierId::B2_MachineToAction);
    CHECK(summary.status == BarrierStatus::Computed);
    CHECK(summary.domain_mode == age::engine::codegen::BarrierDomainMode::Full);
    CHECK(summary.known_gaps == 0 && summary.unaccounted == 0);
    CHECK(summary.input_items == entries.size());
    CHECK(summary.covered ==
          summary.transformed + summary.preserved + summary.explicit_drops);
    CHECK(summary.accounted == summary.covered + summary.known_gaps);
    // B0 is never fabricated.
    CHECK(ledger.entries(BarrierId::B0_InstructionToFunction).empty());
    const BarrierSummary b0 =
        ledger.summary(BarrierId::B0_InstructionToFunction);
    CHECK(b0.status == BarrierStatus::NotReached);
    CHECK(b0.domain_mode ==
          age::engine::codegen::BarrierDomainMode::NotEnumerated);
    CHECK(b0.input_items == 0);

    // Policy revision changes: old stamp does not hit; new run publishes a new
    // revision; changed tracked flags change the liveness result.
    auto policy_rev1 =
        default_policy(1, kFlagCf | kFlagZf | kFlagSf | kFlagOf);
    auto policy_zf = default_policy(1, kFlagZf);
    BarrierLedger ledger2;
    ObserveFunctionResult observed2 =
        age::engine::codegen::observe_function_action(share(analysis), 0,
                                                      &ledger2, policy_rev1);
    CHECK(observed2.ok);
    const CacheStamp liveness_stamp_rev1 =
        stamp_of({action_dep(fn, 1), policy_dep(1)}, PolicyId::M1aDefault);
    CHECK(observed.analyses.get<ActionFlagsLiveness>(
              AnalysisIdentity{AnalysisId::ActionFlagsLiveness, unit},
              liveness_stamp_rev1) == nullptr);
    CHECK(observed2.analyses.get<ActionFlagsLiveness>(
              AnalysisIdentity{AnalysisId::ActionFlagsLiveness, unit},
              liveness_stamp_rev1) != nullptr);
    ObserveFunctionResult observed3 =
        age::engine::codegen::observe_function_action(share(analysis), 0,
                                                      nullptr, policy_zf);
    CHECK(observed3.ok);
    auto liveness_zf = observed3.analyses.get<ActionFlagsLiveness>(
        AnalysisIdentity{AnalysisId::ActionFlagsLiveness, unit},
        liveness_stamp_rev1);
    CHECK(liveness_zf != nullptr && liveness_zf->tracked == kFlagZf);
}

void test_action_analysis_boundaries() {
    // Unknown barrier + liveness conservatism on a call.
    const Bytes call_code = {
        0x55, 0x8B, 0xEC,
        0xE8, 0x00, 0x10, 0x00, 0x00,  // call direct outside the function
        0x39, 0xC8,                    // cmp eax,ecx
        0x74, 0x02,                    // je
        0x5D, 0xC3,
        0x5D, 0xC3,
    };
    FunctionAnalysis call_analysis;
    if (analyze_bytes(call_code, 0x70011000u, &call_analysis)) {
        const auto extracted =
            age::engine::codegen::extract_actions_m1a(call_analysis);
        CHECK(extracted.ok);
        if (extracted.ok) {
            const FlagsMask tracked = kFlagCf | kFlagZf | kFlagSf | kFlagOf;
            const auto liveness =
                age::engine::codegen::compute_action_flags_liveness(
                    extracted.program, tracked);
            CHECK(liveness.has_unknown_barrier);
            CHECK(liveness.blocks.size() == extracted.program.blocks.size());
            if (!liveness.blocks.empty()) {
                CHECK((liveness.blocks[0].live_in & tracked) == tracked);
            }
            const auto effect_facts =
                age::engine::codegen::compute_action_effect_facts(
                    extracted.program, PolicySnapshot{});
            bool saw_barrier = false;
            for (size_t i = 0; i < extracted.program.nodes.size(); ++i) {
                if (extracted.program.nodes[i].kind ==
                    age::engine::codegen::action::ActionKind::CallSite) {
                    CHECK(i < effect_facts.nodes.size());
                    if (i < effect_facts.nodes.size()) {
                        CHECK(effect_facts.nodes[i].barrier);
                        CHECK(effect_facts.nodes[i].unknown);
                        CHECK(effect_facts.nodes[i].has_control_effect);
                        saw_barrier = true;
                    }
                }
            }
            CHECK(saw_barrier);
        }
    }
    // Loop liveness fixpoint: a back edge at the cmp converges and keeps the
    // branch flags live.
    {
        const Bytes loop_code = {
            0x55, 0x8B, 0xEC,
            0x39, 0xC8,        // cmp eax,ecx
            0x75, 0xFC,        // jne -> cmp (back edge)
            0x5D, 0xC3,
        };
        FunctionAnalysis loop_analysis;
        if (analyze_bytes(loop_code, 0x70011500u, &loop_analysis)) {
            const auto extracted =
                age::engine::codegen::extract_actions_m1a(loop_analysis);
            CHECK(extracted.ok);
            if (extracted.ok) {
                const FlagsMask tracked =
                    kFlagCf | kFlagZf | kFlagSf | kFlagOf;
                const auto liveness =
                    age::engine::codegen::compute_action_flags_liveness(
                        extracted.program, tracked);
                CHECK(!liveness.has_unknown_barrier);
                CHECK(liveness.blocks.size() ==
                      extracted.program.blocks.size());
                CHECK((liveness.materialized & kFlagZf) != 0);
                CHECK(liveness.live_after_by_node.size() ==
                      extracted.program.nodes.size());
            }
        }
    }
    // The only no-effect proof is a structurally effect-free Nop.
    {
        const Bytes nop_code = {0x55, 0x8B, 0xEC, 0x90, 0x5D, 0xC3};
        FunctionAnalysis nop_analysis;
        if (analyze_bytes(nop_code, 0x70012500u, &nop_analysis)) {
            const auto extracted =
                age::engine::codegen::extract_actions_m1a(nop_analysis);
            CHECK(extracted.ok);
            if (extracted.ok) {
                const auto facts =
                    age::engine::codegen::compute_action_effect_facts(
                        extracted.program, PolicySnapshot{});
                bool saw_nop_proof = false;
                for (size_t i = 0;
                     i < extracted.program.nodes.size() &&
                     i < facts.nodes.size();
                     ++i) {
                    if (extracted.program.nodes[i].kind ==
                        age::engine::codegen::action::ActionKind::Nop) {
                        CHECK(facts.nodes[i].no_effect_proof);
                        CHECK(!facts.nodes[i].has_side_effect);
                        saw_nop_proof = true;
                    } else {
                        CHECK(!facts.nodes[i].no_effect_proof);
                        CHECK(facts.nodes[i].has_side_effect);
                    }
                }
                CHECK(saw_nop_proof);
            }
        }
    }
    // Availability projection: copied F1 fact for a read, NoTrackedInputs for
    // an immediate move, UnknownProvenance for a missing/multi source.
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0xB8, 0x07, 0x00, 0x00, 0x00,  // mov eax,7
        0x89, 0xC8,                    // mov eax,ecx
        0x5D, 0xC3,
    };
    const guest_ea fn = 0x70012000u;
    FunctionAnalysis analysis;
    if (analyze_bytes(code, fn, &analysis)) {
        const auto extracted =
            age::engine::codegen::extract_actions_m1a(analysis);
        CHECK(extracted.ok);
        if (extracted.ok) {
            const auto availability =
                age::engine::codegen::compute_action_availability(
                    analysis, extracted.program, PolicySnapshot{});
            CHECK(!availability.entry_abi_allowance_applied);
            CHECK(availability.function_ea == fn);
            CHECK(availability.function_entry_live_in ==
                  analysis.facts.entry_live_in);
            bool saw_projected = false;
            bool saw_no_inputs = false;
            for (const auto& node : availability.nodes) {
                const auto* found =
                    age::engine::codegen::action::action_node_by_id(
                        extracted.program, node.node);
                if (found == nullptr) {
                    continue;
                }
                const auto& action_node = *found;
                if (action_node.sources.empty()) {
                    continue;
                }
                const guest_ea ea = action_node.sources.front().ea;
                if (ea == fn + 8) {  // mov eax,ecx reads ecx
                    CHECK(node.status ==
                          age::engine::codegen::AvailabilityStatus::FactsProjected);
                    CHECK(!node.gpr_reads.empty());
                    saw_projected = true;
                }
                if (ea == fn + 3) {  // mov eax,7 has no tracked input
                    CHECK(node.status == age::engine::codegen::AvailabilityStatus::
                                             NoTrackedInputs);
                    saw_no_inputs = true;
                }
            }
            CHECK(saw_projected && saw_no_inputs);
            // Missing/multi-source provenance => UnknownProvenance.
            auto broken = extracted.program;
            bool changed = false;
            for (auto& node : broken.nodes) {
                if (!node.sources.empty() && node.sources.front().ea == fn + 8) {
                    node.sources.push_back(
                        age::engine::codegen::SourceRef{fn + 0x1000, 2});
                    changed = true;
                    break;
                }
            }
            CHECK(changed);
            const auto broken_availability =
                age::engine::codegen::compute_action_availability(
                    analysis, broken, PolicySnapshot{});
            bool saw_unknown = false;
            for (const auto& node : broken_availability.nodes) {
                if (node.status ==
                    age::engine::codegen::AvailabilityStatus::UnknownProvenance) {
                    saw_unknown = true;
                }
            }
            CHECK(saw_unknown);
            // Effect facts: Nop has the only no-effect proof; aliases.
            const auto facts =
                age::engine::codegen::compute_action_effect_facts(
                    extracted.program, PolicySnapshot{});
            for (const auto& node_facts : facts.nodes) {
                if (node_facts.no_effect_proof) {
                    CHECK(!node_facts.has_side_effect);
                }
            }
            using age::engine::codegen::action::MemoryRef;
            using age::engine::codegen::action::MemoryKind;
            MemoryRef a;
            a.kind = MemoryKind::StackLocal;
            a.has_base = true;
            a.base = age::engine::codegen::Gpr32::Ebp;
            a.disp = -4;
            a.width_bits = 32;
            a.may_alias_unknown = false;
            MemoryRef b = a;
            b.disp = -8;
            MemoryRef c = a;
            c.disp = -2;  // overlaps [-4,0)
            MemoryRef arg = a;
            arg.kind = MemoryKind::StackArg;
            arg.disp = 8;
            MemoryRef general = a;
            general.kind = MemoryKind::General;
            MemoryRef indexed = a;
            indexed.has_index = true;
            indexed.index = age::engine::codegen::Gpr32::Ecx;
            CHECK(!age::engine::codegen::may_alias(a, b));
            CHECK(!age::engine::codegen::may_alias(a, arg));
            CHECK(age::engine::codegen::may_alias(a, c));
            CHECK(age::engine::codegen::may_alias(a, general));
            CHECK(age::engine::codegen::may_alias(a, indexed));
        }
    }
}

void test_manager_audit_and_failures() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x39, 0xC8,
        0x74, 0x02,
        0x5D, 0xC3,
        0x5D, 0xC3,
    };
    const guest_ea fn = 0x70013000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    // Undeclared IR read => audit violation, pass fails, nothing commits.
    {
        PassManifest manifest = manifest_of("T.Undeclared");
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView& view) {
                PassResult result;
                result.ok = true;
                CHECK(view.machine() == nullptr);  // not declared
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.executions.size() == 1 && !run.executions[0].committed);
        CHECK(!run.diagnostics.empty());
    }
    // Undeclared analysis read => provider violation + null.
    {
        PassManifest manifest = manifest_of("T.UndeclaredAnalysis");
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                const bool made = age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::Machine}, &stamp, &error);
                CHECK(made);
                auto value = view.analyses().get<ActionEffectFacts>(
                    AnalysisId::ActionEffectFacts, stamp);
                CHECK(value == nullptr);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.executions.size() == 1 && !run.executions[0].committed);
    }
    // changed/next_action consistency.
    auto build_p1 = [&](PipelineInputs inputs) {
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<
                         age::engine::codegen::P1MachineToActionPass>());
        return manager;
    };
    (void)build_p1;
    {
        PassManifest manifest = manifest_of("T.BadChanged");
        manifest.reads_ir = {IrKind::Action};
        manifest.writes_ir = {IrKind::Action};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;  // no next_action/data
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.revision == 1);
        CHECK(run.action != nullptr && run.action->revision == 1);
        CHECK(run.executions.size() == 2 &&
              run.executions[0].committed && !run.executions[1].committed);
    }
    {
        PassManifest manifest = manifest_of("T.OutputWithoutChanged");
        manifest.reads_ir = {IrKind::Action};
        manifest.writes_ir = {IrKind::Action};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView& view) {
                PassResult result;
                result.ok = true;
                result.changed = false;
                result.next_action = *view.action();
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.revision == 1);
    }
    // ok=false with outputs/published: nothing commits (fail atomicity).
    {
        PassManifest manifest = manifest_of("T.FailedWithOutputs");
        manifest.reads_ir = {IrKind::Action};
        manifest.writes_ir = {IrKind::Action};
        manifest.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView& view) {
                PassResult result;
                result.ok = false;
                result.changed = true;
                result.next_action = *view.action();
                DataDelta delta;
                delta.kind = DataUpdateKind::Insert;
                delta.id = DataId{77};
                ModuleDataObject object;
                object.id = DataId{77};
                object.producer_pass = "T.FailedWithOutputs";
                delta.data = object;
                result.data_deltas.push_back(delta);
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(0)};
                submission.stamp = CacheStamp{};
                submission.value = std::make_shared<const ActionEffectFacts>(
                    ActionEffectFacts{});
                result.published_analyses.push_back(submission);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.revision == 1);
        CHECK(run.action != nullptr && run.action->revision == 1);
        CHECK(run.module != nullptr && run.module->data.empty());
        CHECK(manager.analyses().size() == 0);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .size() == analysis.insns.size());
    }
    // preserved stale => preflight fails, store/action/ledger unchanged.
    {
        PassManifest manifest = manifest_of("T.BadPreserve");
        manifest.reads_ir = {IrKind::Action};
        manifest.writes_ir = {IrKind::Action};
        manifest.preserves = {AnalysisId::ActionEffectFacts};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView& view) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                result.next_action = *view.action();
                result.preserved = {AnalysisId::ActionEffectFacts};
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.revision == 1);
        CHECK(run.action != nullptr && run.action->revision == 1);
        // A1 publishes its four analyses (existence/contract, not a count pin).
        for (const AnalysisId id :
             {AnalysisId::ActionFlagsLiveness,
              AnalysisId::ActionAvailability,
              AnalysisId::ActionEffectFacts,
              AnalysisId::ActionLoweringFlags}) {
            CacheStamp entry_stamp;
            CHECK(manager.analyses().find_entry_stamp(
                AnalysisIdentity{id, function_unit(fn)}, &entry_stamp));
        }
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .size() == analysis.insns.size());
    }
    // Unaffected preserved analysis survives an Action-changing pass; the
    // affected A1 analyses are invalidated by default.
    {
        PassManifest producer = manifest_of("T.MachineProducer");
        producer.reads_ir = {IrKind::Machine};
        producer.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManifest transform = manifest_of("T.ActionRewrite");
        transform.reads_ir = {IrKind::Action};
        transform.writes_ir = {IrKind::Action};
        transform.preserves = {AnalysisId::ActionEffectFacts};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        manager.add_pass(std::make_unique<LambdaPass>(
            producer, [fn](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                const bool made = age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::Machine}, &stamp, &error);
                CHECK(made);
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(fn)};
                submission.stamp = stamp;
                submission.value = std::make_shared<const ActionEffectFacts>(
                    ActionEffectFacts{});
                result.published_analyses.push_back(submission);
                return result;
            }));
        manager.add_pass(std::make_unique<LambdaPass>(
            transform, [](const PassView& view) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                result.next_action = *view.action();
                result.preserved = {AnalysisId::ActionEffectFacts};
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.revision == 2);
        CHECK(run.action != nullptr && run.action->revision == 2);
        // Contract assertions instead of a count pin: the producer's
        // {Machine,Policy} ActionEffectFacts survives (it is preserved and
        // has no Action dependency), A1's ActionLoweringFlags {Machine,Policy}
        // also survives the Action change, while the Action-dependent
        // ActionFlagsLiveness/ActionAvailability were invalidated.
        const CacheStamp machine_policy =
            stamp_of({machine_dep(fn, 0), policy_dep(0)},
                     PolicyId::M1aDefault);
        CHECK(manager.analyses().get<ActionEffectFacts>(
                  identity(AnalysisId::ActionEffectFacts, fn),
                  machine_policy) != nullptr);
        CHECK(manager.analyses().get<ActionLoweringFlags>(
                  identity(AnalysisId::ActionLoweringFlags, fn),
                  machine_policy) != nullptr);
        CacheStamp ignored;
        CHECK(!manager.analyses().find_entry_stamp(
            identity(AnalysisId::ActionFlagsLiveness, fn), &ignored));
        CHECK(!manager.analyses().find_entry_stamp(
            identity(AnalysisId::ActionAvailability, fn), &ignored));
    }
    // Undeclared published analysis: rejected before any store/ledger/state
    // change.
    {
        PassManifest manifest = manifest_of("T.UndeclaredPublish");
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                CHECK(age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::Machine}, &stamp, &error));
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(0)};
                submission.stamp = stamp;
                submission.value = std::make_shared<const ActionEffectFacts>(
                    ActionEffectFacts{});
                result.published_analyses.push_back(submission);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.published_undeclared"));
        CHECK(manager.analyses().size() == 0);
        CHECK(run.revision == 0);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
    }
    // Manager-level wrong stamp: manifest correctly declares produces_analysis
    // so the failure is pm.published_stamp_mismatch (not undeclared). A prior
    // valid entry and the old store/ledger/state/revision stay intact.
    {
        PassManifest producer = manifest_of("T.StampProducer");
        producer.reads_ir = {IrKind::Machine};
        producer.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManifest bad = manifest_of("T.WrongStamp");
        bad.reads_ir = {IrKind::Machine};
        bad.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            producer, [fn](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                CHECK(age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::Machine}, &stamp, &error));
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(fn)};
                submission.stamp = stamp;
                submission.value = std::make_shared<const ActionEffectFacts>(
                    ActionEffectFacts{});
                result.published_analyses.push_back(submission);
                return result;
            }));
        manager.add_pass(std::make_unique<LambdaPass>(
            bad, [fn](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                CHECK(age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::Machine}, &stamp, &error));
                CHECK(!stamp.deps.empty());
                if (!stamp.deps.empty()) {
                    stamp.deps[0].revision += 5;  // not the current revision
                }
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(fn)};
                submission.stamp = stamp;
                submission.value = std::make_shared<const ActionEffectFacts>(
                    ActionEffectFacts{});
                result.published_analyses.push_back(submission);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.published_stamp_mismatch"));
        CHECK(run.revision == 0);
        CHECK(run.action == nullptr);
        CHECK(run.executions.size() == 2 &&
              run.executions[0].committed && !run.executions[1].committed);
        CHECK(manager.analyses().size() == 1);
        const CacheStamp machine_only =
            stamp_of({machine_dep(fn, 0), policy_dep(0)},
                     PolicyId::M1aDefault);
        CHECK(manager.analyses().get<ActionEffectFacts>(
                  identity(AnalysisId::ActionEffectFacts, fn),
                  machine_only) != nullptr);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
    }
    // Manager-level wrong analysis type under the declared id: rejected by
    // pm.published_type; the prior entry and state stay intact.
    {
        PassManifest producer = manifest_of("T.TypeProducer");
        producer.reads_ir = {IrKind::Machine};
        producer.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManifest bad = manifest_of("T.WrongType");
        bad.reads_ir = {IrKind::Machine};
        bad.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            producer, [fn](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                CHECK(age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::Machine}, &stamp, &error));
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(fn)};
                submission.stamp = stamp;
                submission.value = std::make_shared<const ActionEffectFacts>(
                    ActionEffectFacts{});
                result.published_analyses.push_back(submission);
                return result;
            }));
        manager.add_pass(std::make_unique<LambdaPass>(
            bad, [fn](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                CHECK(age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::Machine}, &stamp, &error));
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(fn)};
                submission.stamp = stamp;
                submission.value = std::make_shared<const ActionFlagsLiveness>(
                    ActionFlagsLiveness{});  // wrong type for the id
                result.published_analyses.push_back(submission);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.published_type"));
        CHECK(run.revision == 0);
        CHECK(run.action == nullptr);
        CHECK(manager.analyses().size() == 1);
        const CacheStamp machine_only =
            stamp_of({machine_dep(fn, 0), policy_dep(0)},
                     PolicyId::M1aDefault);
        CHECK(manager.analyses().get<ActionEffectFacts>(
                  identity(AnalysisId::ActionEffectFacts, fn),
                  machine_only) != nullptr);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
    }
    // Preserved analysis missing from the store (the pass declares preserves,
    // and its predecessor declares the analysis as produced but never
    // publishes it): rejected by pm.preserved_missing.
    {
        PassManifest declare = manifest_of("T.DeclareOnly");
        declare.reads_ir = {IrKind::Machine};
        declare.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManifest preserve = manifest_of("T.PreserveMissing");
        preserve.preserves = {AnalysisId::ActionEffectFacts};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            declare, [](const PassView&) {
                PassResult result;
                result.ok = true;  // changed=false, no publication
                return result;
            }));
        manager.add_pass(std::make_unique<LambdaPass>(
            preserve, [](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = false;
                result.preserved = {AnalysisId::ActionEffectFacts};
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.preserved_missing"));
        CHECK(run.revision == 0);
        CHECK(run.action == nullptr);
        CHECK(manager.analyses().size() == 0);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
    }
    // Preserved id not declared in manifest.preserves: rejected by
    // pm.preserved_undeclared.
    {
        PassManifest preserve = manifest_of("T.PreserveUndeclared");
        preserve.reads_ir = {IrKind::Machine};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            preserve, [](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = false;
                result.preserved = {AnalysisId::ActionEffectFacts};
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.preserved_undeclared"));
        CHECK(run.revision == 0);
        CHECK(manager.analyses().size() == 0);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
    }
    // L-4: rule_hits without any declared rule_order fails before commit;
    // a hit naming a rule outside a non-empty rule_order keeps pm.rule_unknown.
    {
        PassManifest manifest = manifest_of("T.RuleHitsWithoutRules");
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView&) {
                PassResult result;
                result.ok = true;
                age::engine::codegen::RuleHit hit;
                hit.rule = "P1.Fallback.Opaque";
                hit.outcome = age::engine::codegen::RuleOutcome::Matched;
                hit.reason_code = "probe";
                result.rule_hits.push_back(hit);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.rule_hits_without_rules"));
        CHECK(run.revision == 0);
        CHECK(run.action == nullptr);
        CHECK(run.executions.size() == 1 &&
              !run.executions[0].committed);
        CHECK(manager.analyses().size() == 0);
        CHECK(manager.ledger()
                  .entries(BarrierId::B2_MachineToAction)
                  .empty());
    }
    {
        PassManifest manifest = manifest_of("T.RuleUnknown");
        manifest.rule_order = {"T.Rule.Known"};
        PassManager manager(base_inputs(share(analysis)));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView&) {
                PassResult result;
                result.ok = true;
                age::engine::codegen::RuleHit hit;
                hit.rule = "T.Rule.Unknown";
                hit.outcome = age::engine::codegen::RuleOutcome::Matched;
                result.rule_hits.push_back(hit);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.rule_unknown"));
        CHECK(run.revision == 0);
        CHECK(manager.analyses().size() == 0);
    }
    // pm.published_identity: a pass publishing a unit other than its scope
    // unit fails while the predecessor's store entry, state and ledger remain.
    {
        auto expect_identity_failure = [&](const UnitId& wrong_unit,
                                           const char* label) {
            PassManifest producer = manifest_of("T.IdentityProducer");
            producer.reads_ir = {IrKind::Machine};
            producer.produces_analysis = {AnalysisId::ActionEffectFacts};
            PassManifest bad = manifest_of("T.IdentityBad");
            bad.reads_ir = {IrKind::Machine};
            bad.produces_analysis = {AnalysisId::ActionEffectFacts};
            PassManager manager(base_inputs(share(analysis)));
            manager.add_pass(std::make_unique<LambdaPass>(
                producer, [fn](const PassView& view) {
                    PassResult result;
                    result.ok = true;
                    CacheStamp stamp;
                    std::string error;
                    CHECK(age::engine::codegen::make_cache_stamp(
                        view.versions(), {InputKind::Machine}, &stamp,
                        &error));
                    AnalysisSubmission submission;
                    submission.id = AnalysisIdentity{
                        AnalysisId::ActionEffectFacts, function_unit(fn)};
                    submission.stamp = stamp;
                    submission.value =
                        std::make_shared<const ActionEffectFacts>(
                            ActionEffectFacts{});
                    result.published_analyses.push_back(submission);
                    return result;
                }));
            manager.add_pass(std::make_unique<LambdaPass>(
                bad, [wrong_unit](const PassView& view) {
                    PassResult result;
                    result.ok = true;
                    CacheStamp stamp;
                    std::string error;
                    CHECK(age::engine::codegen::make_cache_stamp(
                        view.versions(), {InputKind::Machine}, &stamp,
                        &error));
                    AnalysisSubmission submission;
                    submission.id = AnalysisIdentity{
                        AnalysisId::ActionEffectFacts, wrong_unit};
                    submission.stamp = stamp;
                    submission.value =
                        std::make_shared<const ActionEffectFacts>(
                            ActionEffectFacts{});
                    result.published_analyses.push_back(submission);
                    return result;
                }));
            PassManagerResult run = manager.run();
            if (run.ok ||
                !has_diag(run.diagnostics, "pm.published_identity")) {
                std::fprintf(stderr, "%s: expected pm.published_identity\n",
                             label);
                ++g_failures;
            }
            CHECK(run.revision == 0);
            CHECK(run.action == nullptr);
            CHECK(run.executions.size() == 2 &&
                  run.executions[0].committed &&
                  !run.executions[1].committed);
            const CacheStamp old_stamp = stamp_of(
                {machine_dep(fn, 0), policy_dep(0)}, PolicyId::M1aDefault);
            CHECK(manager.analyses().get<ActionEffectFacts>(
                      identity(AnalysisId::ActionEffectFacts, fn),
                      old_stamp) != nullptr);
            CHECK(manager.ledger()
                      .entries(BarrierId::B2_MachineToAction)
                      .empty());
        };
        expect_identity_failure(UnitId{UnitKind::Module, 0, 0},
                                "module_unit_for_function_scope");
        expect_identity_failure(UnitId{UnitKind::Function, 0, fn + 0x10},
                                "wrong_function_ea_unit");
    }
    // Missing Policy requirement fails pipeline validation before any run.
    {
        PipelineInputs inputs = base_inputs(share(analysis));
        inputs.policy = nullptr;
        PassManager manager(std::move(inputs));
        manager.add_pass(
            std::make_unique<age::engine::codegen::P1MachineToActionPass>());
        manager.add_pass(std::make_unique<
                         age::engine::codegen::A1ActionAnalysesPass>());
        std::vector<PassDiagnostic> diagnostics;
        CHECK(!manager.validate_pipeline(&diagnostics));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.executions.empty());
    }
    // Empty pipeline is valid and a no-op.
    {
        PassManager manager(PipelineInputs{});
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.revision == 0);
        CHECK(run.executions.empty());
    }
}

void test_provider_stamps() {
    const Bytes code = {
        0x55, 0x8B, 0xEC, 0x39, 0xC8, 0x74, 0x02, 0x5D, 0xC3, 0x5D, 0xC3,
    };
    const guest_ea fn = 0x70014000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    bool hit_ok = false;
    bool tampered_miss = false;
    PassManifest consumer = manifest_of("T.Consumer");
    consumer.reads_analysis = {AnalysisId::ActionEffectFacts};
    PassManager manager(base_inputs(share(analysis)));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(std::make_unique<LambdaPass>(
        consumer, [&](const PassView& view) {
            PassResult result;
            result.ok = true;
            CacheStamp expected;
            std::string error;
            const bool made = age::engine::codegen::make_cache_stamp(
                view.versions(), {InputKind::Action, InputKind::Policy},
                &expected, &error);
            CHECK(made);
            auto value = view.analyses().get<ActionEffectFacts>(
                AnalysisId::ActionEffectFacts, expected);
            hit_ok = value != nullptr;
            CacheStamp tampered = expected;
            if (!tampered.deps.empty()) {
                tampered.deps[0].revision += 1;
            }
            auto miss = view.analyses().get<ActionEffectFacts>(
                AnalysisId::ActionEffectFacts, tampered);
            tampered_miss = miss == nullptr;
            return result;
        }));
    PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(hit_ok);
    CHECK(tampered_miss);
}

void test_module_data_seam() {
    const DataId id1{11};
    auto insert_pass = [&](const char* pass_id, bool root,
                           ModuleDataObject* out) {
        PassManifest manifest = manifest_of(pass_id);
        manifest.produces_data = {DataKind::Constant};
        ModuleDataObject object;
        object.id = id1;
        object.display_name = "probe";
        object.kind = DataKind::Constant;
        object.owner = Owner::Module03;
        object.producer_pass = pass_id;
        object.root = root;
        *out = object;
        return manifest;
    };
    ModuleDataObject insert_object;
    {
        PassManifest manifest =
            insert_pass("T.DataProducer", false, &insert_object);
        PassManager manager(PipelineInputs{});
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [insert_object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Insert;
                delta.id = insert_object.id;
                delta.data = insert_object;
                result.data_deltas.push_back(delta);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.revision == 1);
        CHECK(run.module != nullptr && run.module->revision == 1);
        CHECK(run.module != nullptr && run.module->data.size() == 1);
        if (run.module != nullptr && run.module->data.size() == 1) {
            CHECK(run.module->data.front().revision == 1);
            CHECK(run.module->data.front().producer_pass == "T.DataProducer");
        }
        // Duplicate insert in a second pass fails and leaves module untouched.
        PassManifest duplicate = manifest_of("T.DuplicateInsert");
        duplicate.produces_data = {DataKind::Constant};
        PassManager manager2(std::move(PipelineInputs{}));
        manager2.add_pass(std::make_unique<LambdaPass>(
            manifest, [insert_object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Insert;
                delta.id = insert_object.id;
                delta.data = insert_object;
                result.data_deltas.push_back(delta);
                return result;
            }));
        manager2.add_pass(std::make_unique<LambdaPass>(
            duplicate, [insert_object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Insert;
                delta.id = insert_object.id;
                ModuleDataObject object = insert_object;
                object.producer_pass = "T.DuplicateInsert";
                delta.data = object;
                result.data_deltas.push_back(delta);
                return result;
            }));
        PassManagerResult dup_run = manager2.run();
        CHECK(!dup_run.ok);
        CHECK(dup_run.revision == 1);
        CHECK(dup_run.module != nullptr && dup_run.module->data.size() == 1);
    }
    // Update: a second pipeline from the committed module with the same
    // producer id updates the object; old revision stops resolving.
    {
        ModuleDataObject object;
        insert_pass("T.DataProducer", false, &object);
        ModuleProgram base;
        base.revision = 1;
        object.revision = 1;
        base.data = {object};
        auto module = std::make_shared<const ModuleProgram>(base);
        PassManifest manifest = manifest_of("T.DataProducer");
        manifest.reads_data = {DataKind::Constant};
        manifest.produces_data = {DataKind::Constant};
        PipelineInputs inputs;
        inputs.module = module;
        inputs.initial_revision = base.revision;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Update;
                delta.id = object.id;
                delta.old_revision = 1;
                ModuleDataObject updated = object;
                updated.display_name = "updated";
                delta.data = updated;
                result.data_deltas.push_back(delta);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.revision == 2);
        CHECK(run.module != nullptr && run.module->revision == 2);
        if (run.module != nullptr) {
            CHECK(run.module->data.size() == 1);
            const ModuleDataObject* current =
                age::engine::codegen::find_module_data(*run.module, id1);
            CHECK(current != nullptr &&
                  current->revision == 2 &&
                  current->display_name == "updated");
            const ModuleDataObject* old = nullptr;
            CHECK(!age::engine::codegen::resolve_module_data(
                *run.module, id1, 1, &old));
            CHECK(age::engine::codegen::resolve_module_data(
                *run.module, id1, 2, &old));
        }
        // Wrong old_revision fails (also covers updating an absent object).
        PassManager bad(PipelineInputs{});
        bad.add_pass(std::make_unique<LambdaPass>(
            manifest, [object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Update;
                delta.id = object.id;
                delta.old_revision = 0;
                delta.data = object;
                result.data_deltas.push_back(delta);
                return result;
            }));
        // The manager above has no module input, so an update of an absent
        // object also fails without changing state.
        PassManagerResult bad_run = bad.run();
        CHECK(!bad_run.ok);
        CHECK(bad_run.module != nullptr && bad_run.module->data.empty());
    }
    // Non-producer update is rejected.
    {
        ModuleDataObject object;
        insert_pass("T.DataProducer", false, &object);
        ModuleProgram base;
        base.revision = 1;
        object.revision = 1;
        base.data = {object};
        PassManifest manifest = manifest_of("T.OtherProducer");
        manifest.produces_data = {DataKind::Constant};
        PipelineInputs inputs;
        inputs.module = std::make_shared<const ModuleProgram>(base);
        inputs.initial_revision = base.revision;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Update;
                delta.id = object.id;
                delta.old_revision = 1;
                ModuleDataObject updated = object;
                updated.producer_pass = "T.OtherProducer";
                delta.data = updated;
                result.data_deltas.push_back(delta);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.module != nullptr && run.module->revision == 1);
    }
    // Retire: producer removes a non-root object; root retire is rejected.
    {
        ModuleDataObject object;
        insert_pass("T.DataProducer", false, &object);
        ModuleProgram base;
        base.revision = 2;
        object.revision = 2;
        base.data = {object};
        PassManifest manifest = manifest_of("T.DataProducer");
        manifest.reads_data = {DataKind::Constant};
        manifest.produces_data = {DataKind::Constant};
        PipelineInputs inputs;
        inputs.module = std::make_shared<const ModuleProgram>(base);
        inputs.initial_revision = base.revision;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Retire;
                delta.id = object.id;
                delta.old_revision = 2;
                result.data_deltas.push_back(delta);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.revision == 3);
        CHECK(run.module != nullptr && run.module->data.empty());
        if (run.module != nullptr) {
            const ModuleDataObject* old = nullptr;
            CHECK(!age::engine::codegen::resolve_module_data(
                *run.module, id1, 2, &old));
        }
        ModuleDataObject root_object;
        insert_pass("T.DataProducer", true, &root_object);
        ModuleProgram root_base;
        root_base.revision = 2;
        root_object.revision = 2;
        root_base.data = {root_object};
        PipelineInputs root_inputs;
        root_inputs.module = std::make_shared<const ModuleProgram>(root_base);
        root_inputs.initial_revision = root_base.revision;
        PassManager root_manager(std::move(root_inputs));
        root_manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [root_object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Retire;
                delta.id = root_object.id;
                delta.old_revision = 2;
                result.data_deltas.push_back(delta);
                return result;
            }));
        PassManagerResult root_run = root_manager.run();
        CHECK(!root_run.ok);
        CHECK(root_run.module != nullptr && root_run.module->data.size() == 1);
    }
    // Invalidation on ModuleData update: a prior analysis depending on the
    // old ModuleData entry is removed; unrelated ModuleData keys survive.
    {
        ModuleDataObject object;
        insert_pass("T.Pre", false, &object);
        object.producer_pass = "T.Pre";
        object.revision = 1;
        ModuleProgram base;
        base.revision = 1;
        base.data = {object};
        const DataId id2{12};
        auto publish_manifest = manifest_of("T.PublishDataAnalysis");
        publish_manifest.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManifest update_manifest = manifest_of("T.Pre");
        update_manifest.reads_data = {DataKind::Constant};
        update_manifest.produces_data = {DataKind::Constant};
        PipelineInputs inputs;
        inputs.module = std::make_shared<const ModuleProgram>(base);
        inputs.initial_revision = base.revision;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<LambdaPass>(
            publish_manifest, [](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                CHECK(age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::ModuleData}, &stamp, &error));
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(0)};
                submission.stamp = stamp;
                submission.value = std::make_shared<const ActionEffectFacts>(
                    ActionEffectFacts{});
                result.published_analyses.push_back(submission);
                return result;
            }));
        manager.add_pass(std::make_unique<LambdaPass>(
            update_manifest, [object](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Update;
                delta.id = object.id;
                delta.old_revision = 1;
                ModuleDataObject updated = object;
                updated.revision = 0;
                delta.data = updated;
                result.data_deltas.push_back(delta);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(manager.analyses().size() == 0);
        (void)id2;
    }
    // Insert of an unrelated DataId does not invalidate a ModuleData-keyed
    // analysis for another id (ModuleFacts has no dependency in that stamp).
    {
        ModuleDataObject object;
        insert_pass("T.Pre", false, &object);
        object.producer_pass = "T.Pre";
        object.revision = 1;
        ModuleProgram base;
        base.revision = 1;
        base.data = {object};
        auto publish_manifest = manifest_of("T.PublishDataAnalysis");
        publish_manifest.produces_analysis = {AnalysisId::ActionEffectFacts};
        PassManifest insert_manifest = manifest_of("T.InsertSecond");
        insert_manifest.produces_data = {DataKind::Constant};
        PipelineInputs inputs;
        inputs.module = std::make_shared<const ModuleProgram>(base);
        inputs.initial_revision = base.revision;
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<LambdaPass>(
            publish_manifest, [](const PassView& view) {
                PassResult result;
                result.ok = true;
                CacheStamp stamp;
                std::string error;
                CHECK(age::engine::codegen::make_cache_stamp(
                    view.versions(), {InputKind::ModuleData}, &stamp, &error));
                AnalysisSubmission submission;
                submission.id = AnalysisIdentity{
                    AnalysisId::ActionEffectFacts, function_unit(0)};
                submission.stamp = stamp;
                submission.value = std::make_shared<const ActionEffectFacts>(
                    ActionEffectFacts{});
                result.published_analyses.push_back(submission);
                return result;
            }));
        manager.add_pass(std::make_unique<LambdaPass>(
            insert_manifest, [](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                DataDelta delta;
                delta.kind = DataUpdateKind::Insert;
                delta.id = DataId{99};
                ModuleDataObject second;
                second.id = DataId{99};
                second.kind = DataKind::Constant;
                second.owner = Owner::Module03;
                second.producer_pass = "T.InsertSecond";
                delta.data = second;
                result.data_deltas.push_back(delta);
                return result;
            }));
        PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(manager.analyses().size() == 1);
    }
}

void test_plan_catalog_policy_invalidation() {
    const guest_ea fn = 0x401000;
    auto value = std::make_shared<const ActionEffectFacts>(ActionEffectFacts{});
    // Plan key invalidation (ignore revision), new entry retained.
    {
        AnalysisStore store;
        const CacheStamp stamp = stamp_of(
            {InputDependency{InputKind::Plan, UnitId{UnitKind::Plan, 0, 7}, 1,
                             PlanIdentity{PlanKind::FramePlan, 7, 1}}},
            PolicyId::None);
        CHECK(store.publish<ActionEffectFacts>(identity(
                  AnalysisId::ActionEffectFacts, fn), stamp, value));
        const DependencyKey plan_key{InputKind::Plan,
                                     UnitId{UnitKind::Plan, 0, 7},
                                     PlanKind::FramePlan, 7};
        store.invalidate_dependents(plan_key);
        CHECK(store.size() == 0);
        const CacheStamp new_stamp = stamp_of(
            {InputDependency{InputKind::Plan, UnitId{UnitKind::Plan, 0, 7}, 2,
                             PlanIdentity{PlanKind::FramePlan, 7, 2}}},
            PolicyId::None);
        CHECK(store.publish<ActionEffectFacts>(identity(
                  AnalysisId::ActionEffectFacts, fn), new_stamp, value));
        AnalysisCommitPlan plan;
        plan.invalidate = {plan_key};
        AnalysisSubmission submission;
        submission.id = identity(AnalysisId::ActionEffectFacts, fn);
        submission.stamp = new_stamp;
        submission.value = value;
        plan.publish = {submission};
        std::vector<PassDiagnostic> diagnostics;
        CHECK(store.preflight_commit(plan, &diagnostics));
        store.commit_preflighted(plan);
        CHECK(store.get<ActionEffectFacts>(
                  identity(AnalysisId::ActionEffectFacts, fn), new_stamp) !=
              nullptr);
    }
    // HelperCatalog version key invalidation.
    {
        AnalysisStore store;
        const CacheStamp stamp = stamp_of(
            {InputDependency{InputKind::HelperCatalog,
                             UnitId{UnitKind::HelperCatalog, 0, 0}, 1,
                             PlanIdentity{}}},
            PolicyId::None);
        CHECK(store.publish<ActionEffectFacts>(identity(
                  AnalysisId::ActionEffectFacts, fn), stamp, value));
        const DependencyKey catalog_key{
            InputKind::HelperCatalog, UnitId{UnitKind::HelperCatalog, 0, 0},
            PlanKind::None, 0};
        store.invalidate_dependents(catalog_key);
        CHECK(store.size() == 0);
    }
    // Policy revision key invalidation (stamp.policy matches the Policy dep).
    {
        AnalysisStore store;
        const CacheStamp stamp = stamp_of({policy_dep(1)},
                                          PolicyId::M1aDefault);
        CHECK(store.publish<ActionEffectFacts>(identity(
                  AnalysisId::ActionEffectFacts, fn), stamp, value));
        const DependencyKey policy_key{
            InputKind::Policy,
            UnitId{UnitKind::Policy, 0,
                   static_cast<u64>(PolicyId::M1aDefault)},
            PlanKind::None, 0};
        store.invalidate_dependents(policy_key);
        CHECK(store.size() == 0);
        const CacheStamp new_stamp = stamp_of({policy_dep(2)},
                                              PolicyId::M1aDefault);
        CHECK(store.publish<ActionEffectFacts>(identity(
                  AnalysisId::ActionEffectFacts, fn), new_stamp, value));
        CHECK(store.get<ActionEffectFacts>(
                  identity(AnalysisId::ActionEffectFacts, fn), new_stamp) !=
              nullptr);
    }
}

void test_m1b_inputs_and_output_slot() {
    // PlanBundle -> PlanView identities + shared immutable bundle.
    const guest_ea fn = 0x70020000u;
    auto bundle = std::make_shared<PlanBundle>();
    bundle->call_plans_revision = 3;
    bundle->frame_plan_revision = 4;
    bundle->eh_plan_revision = 5;
    CallEmitPlan plan;
    plan.call_ea = fn + 1;
    bundle->call_plans.push_back(plan);
    age::engine::threads::FramePlan frame;
    frame.function_ea = fn;
    bundle->frame_plan = frame;
    age::engine::eh::EhEmitPlan eh;
    eh.function_entry_ea = fn;
    bundle->eh_emit_plan = eh;
    const PlanView view = age::engine::codegen::make_plan_view(fn, bundle);
    CHECK(view.bundle == bundle);
    CHECK(view.revision == bundle->revision);
    CHECK(view.identities.size() == 3);
    bool saw_call = false;
    bool saw_frame = false;
    bool saw_eh = false;
    for (const PlanIdentity& identity : view.identities) {
        if (identity.kind == PlanKind::CallPlan) {
            saw_call = identity.id == fn && identity.revision == 3;
        } else if (identity.kind == PlanKind::FramePlan) {
            saw_frame = identity.id == fn && identity.revision == 4;
        } else if (identity.kind == PlanKind::EhEmitPlan) {
            saw_eh = identity.id == fn && identity.revision == 5;
        }
    }
    CHECK(saw_call && saw_frame && saw_eh);
    for (std::size_t i = 1; i < view.identities.size(); ++i) {
        CHECK(view.identities[i - 1] <= view.identities[i]);
    }
    const PlanView empty_view =
        age::engine::codegen::make_plan_view(fn, nullptr);
    CHECK(empty_view.bundle == nullptr);
    CHECK(empty_view.identities.empty());

    // FunctionLoweringBinding data (H2 abi_ret_imm_bytes), no P7 consumer yet.
    FunctionLoweringBinding binding;
    binding.symbol = "age::engine::generated::lift_fn_1_70020000";
    binding.function_name = "lift_fn_1_70020000";
    binding.local_registers = {0, 1, 2};
    binding.saved_slot_registers = {3};
    binding.abi_ret_imm_bytes = 8;
    CHECK(binding.abi_ret_imm_bytes == 8);
    CHECK(binding.local_registers.size() == 3);

    // M1b-1b ActionLoweringPlan (AnalysisId=5) is a typed store value: the
    // P6 stamp is {Action, Machine, HelperCatalog, Policy} and the value
    // carries the explicit terminal-set/helper-catalog versions.
    {
        CHECK(age::engine::codegen::analysis_value_type_matches(
            AnalysisId::ActionLoweringPlan,
            typeid(std::shared_ptr<const ActionLoweringPlan>)));
        AnalysisStore store;
        CacheStamp stamp;
        stamp.policy = PolicyId::M1aDefault;
        stamp.deps = {
            InputDependency{InputKind::Action,
                            UnitId{UnitKind::Function, 0, fn}, 7, PlanIdentity{}},
            InputDependency{InputKind::Machine,
                            UnitId{UnitKind::Function, 0, fn}, 2, PlanIdentity{}},
            InputDependency{InputKind::HelperCatalog,
                            UnitId{UnitKind::HelperCatalog, 0, 0}, 1,
                            PlanIdentity{}},
            InputDependency{InputKind::Policy,
                            UnitId{UnitKind::Policy, 0,
                                   static_cast<u64>(PolicyId::M1aDefault)},
                            0, PlanIdentity{}},
        };
        std::string error;
        CHECK(age::engine::codegen::canonicalize(&stamp, &error));
        ActionLoweringPlan plan;
        plan.action_revision = 7;
        plan.terminal_set_version =
            age::engine::codegen::kM1bTerminalSetVersion;
        plan.helper_catalog_version = 1;
        age::engine::codegen::LoweringDecision decision;
        decision.node = age::engine::codegen::action::NodeId{3};
        decision.kind = age::engine::codegen::LoweringKind::Helper;
        decision.helper = age::engine::codegen::HelperId::MemRd32;
        plan.decisions.push_back(decision);
        PassDiagnostic failure;
        failure.code = "gen.form_unsupported";
        failure.form = "function_structure";
        failure.reason = "sentinel support failure";
        plan.support_failure = failure;
        const AnalysisIdentity plan_identity{
            AnalysisId::ActionLoweringPlan,
            UnitId{UnitKind::Function, 0, fn}};
        CHECK(store.publish<ActionLoweringPlan>(
            plan_identity, stamp,
            std::make_shared<const ActionLoweringPlan>(plan)));
        const auto loaded =
            store.get<ActionLoweringPlan>(plan_identity, stamp);
        CHECK(loaded != nullptr);
        if (loaded != nullptr) {
            CHECK(loaded->action_revision == 7);
            CHECK(loaded->terminal_set_version ==
                  age::engine::codegen::kM1bTerminalSetVersion);
            CHECK(loaded->helper_catalog_version == 1);
            CHECK(loaded->decisions.size() == 1);
            CHECK(loaded->support_failure.has_value());
            if (loaded->support_failure.has_value()) {
                CHECK(loaded->support_failure->code == "gen.form_unsupported");
            }
        }
        CacheStamp miss = stamp;
        for (InputDependency& dep : miss.deps) {
            if (dep.kind == InputKind::HelperCatalog) {
                dep.revision += 1;
            }
        }
        CHECK(store.get<ActionLoweringPlan>(plan_identity, miss) == nullptr);
    }

    // Declared PassView accessors expose validation/binding/terminal/plan.
    {
        PipelineInputs inputs;
        inputs.validation =
            std::make_shared<const FunctionValidationInputs>(
                FunctionValidationInputs{});
        inputs.binding =
            std::make_shared<const FunctionLoweringBinding>(binding);
        inputs.terminal_set =
            std::make_shared<const age::engine::codegen::P7TerminalSet>(
                age::engine::codegen::make_m1b_terminal_set());
        inputs.plans =
            std::make_shared<const PlanView>(PlanView{});
        PassManifest manifest = manifest_of("T.M1bAccessors");
        manifest.kind = age::engine::codegen::PassKind::Analysis;
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        RequirementRef validation_requirement;
        validation_requirement.kind = InputKind::ValidationInputs;
        RequirementRef binding_requirement;
        binding_requirement.kind = InputKind::LoweringBinding;
        RequirementRef terminal_requirement;
        terminal_requirement.kind = InputKind::TerminalSet;
        RequirementRef plan_requirement;
        plan_requirement.kind = InputKind::Plan;
        manifest.requirements = {validation_requirement, binding_requirement,
                                 terminal_requirement, plan_requirement};
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView& v) {
                PassResult result;
                result.ok = v.validation_inputs() != nullptr &&
                            v.lowering_binding() != nullptr &&
                            v.terminal_set() != nullptr &&
                            v.plans() != nullptr;
                return result;
            }));
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
    }
    // Undeclared read of an additive accessor is an audit violation.
    {
        PassManifest manifest = manifest_of("T.M1bUndeclared");
        manifest.kind = age::engine::codegen::PassKind::Analysis;
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        PassManager manager(PipelineInputs{});
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView& v) {
                (void)v.validation_inputs();
                PassResult result;
                result.ok = true;
                return result;
            }));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "read.undeclared_ir"));
    }

    // P-5 output slot: a successful terminal Lower pass sets output and keeps
    // revision; failure never sets output.
    auto lower_manifest = [](const char* id) {
        PassManifest manifest = manifest_of(id);
        manifest.kind = age::engine::codegen::PassKind::Lower;
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        return manifest;
    };
    {
        PassManager manager(PipelineInputs{});
        manager.add_pass(std::make_unique<LambdaPass>(
            lower_manifest("T.LowerOk"), [](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = false;
                result.next_output =
                    std::make_shared<age::engine::codegen::out::Function>();
                return result;
            }));
        const PassManagerResult run = manager.run();
        CHECK(run.ok);
        CHECK(run.output != nullptr);
        CHECK(run.action == nullptr);
        CHECK(run.revision == 0);
    }
    {
        PassManager manager(PipelineInputs{});
        manager.add_pass(std::make_unique<LambdaPass>(
            lower_manifest("T.LowerFail"), [](const PassView&) {
                PassResult result;
                result.ok = false;
                result.next_output =
                    std::make_shared<age::engine::codegen::out::Function>();
                return result;
            }));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(run.output == nullptr);
    }
    {
        PassManager manager(PipelineInputs{});
        manager.add_pass(std::make_unique<LambdaPass>(
            lower_manifest("T.LowerMissing"), [](const PassView&) {
                PassResult result;
                result.ok = true;
                return result;
            }));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.output_missing"));
    }
    {
        PassManager manager(PipelineInputs{});
        manager.add_pass(std::make_unique<LambdaPass>(
            lower_manifest("T.LowerAction"), [](const PassView&) {
                PassResult result;
                result.ok = true;
                result.changed = true;
                result.next_action =
                    age::engine::codegen::action::ActionProgram{};
                return result;
            }));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.lower_with_action"));
    }
    {
        PassManifest manifest = manifest_of("T.OutputNotLower");
        manifest.barrier = BarrierId::None;
        manifest.coverage.barrier = BarrierId::None;
        PassManager manager(PipelineInputs{});
        manager.add_pass(std::make_unique<LambdaPass>(
            manifest, [](const PassView&) {
                PassResult result;
                result.ok = true;
                result.next_output =
                    std::make_shared<age::engine::codegen::out::Function>();
                return result;
            }));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.output_not_lower"));
    }
    // Lower must be unique and last (pipeline validation).
    {
        PassManager manager(PipelineInputs{});
        manager.add_pass(std::make_unique<LambdaPass>(
            lower_manifest("T.LowerFirst"), [](const PassView&) {
                PassResult result;
                result.ok = true;
                result.next_output =
                    std::make_shared<age::engine::codegen::out::Function>();
                return result;
            }));
        PassManifest after = manifest_of("T.AfterLower");
        after.barrier = BarrierId::None;
        after.coverage.barrier = BarrierId::None;
        manager.add_pass(std::make_unique<LambdaPass>(
            after, [](const PassView&) {
                PassResult result;
                result.ok = true;
                return result;
            }));
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pipeline.lower_not_last"));
    }
    {
        PassManager manager(PipelineInputs{});
        for (const char* id : {"T.LowerA", "T.LowerB"}) {
            manager.add_pass(std::make_unique<LambdaPass>(
                lower_manifest(id), [](const PassView&) {
                    PassResult result;
                    result.ok = true;
                    result.next_output = std::make_shared<
                        age::engine::codegen::out::Function>();
                    return result;
                }));
        }
        const PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pipeline.lower_multiple"));
    }
}

void test_p7_lowering_data_layer() {
    // M12 binding builder (driver/candidate data layer): same reg/param/stack
    // predicates as the old emitter, H2 ret_imm retained, no product link.
    using namespace age::engine::abi;
    GuestAbi abi;
    abi.arg_area_mode = ArgAreaMode::Direct;
    {
        GuestParam param;
        param.index = 0;
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Reg;
        param.loc.reg = Reg::ECX;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.size = 4;
        abi.params.push_back(param);
    }
    {
        GuestParam param;
        param.index = 1;
        param.cls = AbiClass::I32;
        param.size = 4;
        param.loc.kind = Location::Kind::Stack;
        param.loc.reg = Reg::NONE;
        param.loc.reg_hi = Reg::NONE;
        param.loc.reg_width = 32;
        param.loc.stack_off = 0;
        param.loc.size = 4;
        abi.params.push_back(param);
    }
    abi.params_count = 2;
    abi.ret.kind = RetKind::I32;
    abi.ret.value_cls = AbiClass::I32;
    abi.ret.regs = RegSet::of(Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;

    HostSignature host;
    AbiLoweringError lowering_error;
    CHECK(lower_guest_abi(abi, HostAbiContract{}, &host, &lowering_error));
    CHECK(host.params.size() == 3);
    abi.cleanup.ret_imm_bytes = 6;

    age::engine::codegen::FunctionLoweringBindingConfig config;
    config.symbol = "age::engine::generated::lift_fn_1_70020000";
    config.function_name = "lift_fn_1_70020000";
    config.local_registers = {0, 1};
    FunctionLoweringBinding binding;
    std::string error;
    CHECK(build_function_lowering_binding(abi, host, config, &binding,
                                          &error));
    CHECK(binding.host_signature.params.size() == 3);
    CHECK(binding.reg_params.size() == 1);
    if (binding.reg_params.size() == 1) {
        CHECK(binding.reg_params[0].guest_gpr == 1);
        CHECK(binding.reg_params[0].host_param_index == 1);
    }
    CHECK(binding.stack_args.size() == 1);
    if (binding.stack_args.size() == 1) {
        CHECK(binding.stack_args[0].stack_disp == 8);
        CHECK(binding.stack_args[0].host_param_index == 2);
        CHECK(binding.stack_args[0].mapped);
    }
    CHECK(binding.abi_ret_imm_bytes == 6);
    CHECK(binding.return_shape ==
          age::engine::codegen::LoweringReturnShape::I32);

    // P7 declaration (test-only Lower pass; Action + flags/plan only; no
    // Machine IR read; HelperCatalog/TerminalSet/Policy/LoweringBinding).
    const PassManifest manifest =
        age::engine::codegen::p7_cpp_lowering_manifest();
    CHECK(manifest.id == "P7.CppLowering");
    CHECK(manifest.kind == age::engine::codegen::PassKind::Lower);
    CHECK(manifest.reads_ir == std::vector<IrKind>{IrKind::Action});
    CHECK((manifest.reads_analysis ==
           std::vector<AnalysisId>{AnalysisId::ActionLoweringFlags,
                                   AnalysisId::ActionLoweringPlan}));
    CHECK(manifest.produces_analysis.empty());
    bool saw_helpers = false;
    bool saw_terminal = false;
    bool saw_policy = false;
    bool saw_binding = false;
    for (const RequirementRef& requirement : manifest.requirements) {
        saw_helpers |= requirement.kind == InputKind::HelperCatalog;
        saw_terminal |= requirement.kind == InputKind::TerminalSet;
        saw_policy |= requirement.kind == InputKind::Policy;
        saw_binding |= requirement.kind == InputKind::LoweringBinding;
    }
    CHECK(saw_helpers && saw_terminal && saw_policy && saw_binding);
}

}  // namespace

int main() {
    test_canonicalize_and_stamp();
    test_store_invalidation_and_commit();
    test_a1_pipeline_and_analyses();
    test_action_analysis_boundaries();
    test_manager_audit_and_failures();
    test_provider_stamps();
    test_module_data_seam();
    test_plan_catalog_policy_invalidation();
    test_m1b_inputs_and_output_slot();
    test_p7_lowering_data_layer();
    if (g_failures != 0) {
        std::fprintf(stderr, "pass_data_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("pass_data_probe: %d checks passed\n", g_checks);
    return 0;
}
