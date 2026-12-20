// Module 03 M1a corrective slice: ActionLoweringFlags legacy-view probe (pure).
//
// Synthetic bytes only. For a set of existing supported/flag shapes it checks
// that A1's ActionLoweringFlags is a verbatim projection of the single old
// analyze_cfg_flags(machine.cfg) plan by F1 source EA, that the conservative
// ActionFlagsLiveness is retained, and that A1 fails closed on malformed input
// without publishing any analysis. This proves ONLY view-vs-plan equivalence;
// it does NOT claim P7 output zero-diff (that is M1b-1's hard gate).
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/action_analysis.h"
#include "codegen/action_extract.h"
#include "codegen/action_ir.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_flags.h"
#include "codegen/analysis_store.h"
#include "codegen/barrier_ledger.h"
#include "codegen/cfg_emitter.h"
#include "codegen/helper_catalog.h"
#include "codegen/m1a_observer.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace {

using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;
using age::engine::Diagnostic;
using age::engine::codegen::ActionAvailabilityFacts;
using age::engine::codegen::ActionEffectFacts;
using age::engine::codegen::ActionFlagsLiveness;
using age::engine::codegen::ActionLoweringFlags;
using age::engine::codegen::ActionLoweringPlan;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisIdentity;
using age::engine::codegen::CacheStamp;
using age::engine::codegen::CfgFlagsPlan;
using age::engine::codegen::FlagsMask;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::InputDependency;
using age::engine::codegen::InputKind;
using age::engine::codegen::InputVersions;
using age::engine::codegen::IrKind;
using age::engine::codegen::Pass;
using age::engine::codegen::PassDiagnostic;
using age::engine::codegen::PassManifest;
using age::engine::codegen::PassManager;
using age::engine::codegen::PassManagerResult;
using age::engine::codegen::PassResult;
using age::engine::codegen::PassView;
using age::engine::codegen::PipelineInputs;
using age::engine::codegen::PlanIdentity;
using age::engine::codegen::PolicyId;
using age::engine::codegen::PolicySnapshot;
using age::engine::codegen::Revision;
using age::engine::codegen::UnitId;
using age::engine::codegen::UnitKind;
using age::engine::codegen::action::ActionKind;
using age::engine::codegen::action::ActionNode;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::action::FrameStructureKind;
using age::engine::codegen::action::FrameStructurePayload;
using age::engine::codegen::action::NodeId;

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

std::shared_ptr<const PolicySnapshot> policy_of(Revision revision,
                                                FlagsMask flags) {
    return std::make_shared<const PolicySnapshot>(
        PolicySnapshot{PolicyId::M1aDefault, revision, flags});
}

UnitId function_unit(guest_ea ea) {
    return UnitId{UnitKind::Function, 0, ea};
}

CacheStamp expected_stamp(guest_ea fn, bool with_action, Revision action_rev,
                          Revision machine_rev, Revision policy_rev,
                          std::initializer_list<InputKind> kinds) {
    InputVersions versions;
    versions.deps.push_back(InputDependency{
        InputKind::Machine, function_unit(fn), machine_rev, PlanIdentity{}});
    if (with_action) {
        versions.deps.push_back(InputDependency{
            InputKind::Action, function_unit(fn), action_rev, PlanIdentity{}});
    }
    versions.deps.push_back(InputDependency{
        InputKind::Policy,
        UnitId{UnitKind::Policy, 0, static_cast<u64>(PolicyId::M1aDefault)},
        policy_rev, PlanIdentity{}});
    versions.policy = PolicyId::M1aDefault;
    CacheStamp stamp;
    std::string error;
    CHECK(age::engine::codegen::make_cache_stamp(versions, kinds, &stamp,
                                                 &error));
    return stamp;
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

bool has_kind(const ActionProgram& program, ActionKind kind) {
    for (const ActionNode& node : program.nodes) {
        if (node.kind == kind) {
            return true;
        }
    }
    return false;
}

const ActionNode* node_at(const ActionProgram& program, guest_ea ea) {
    for (const ActionNode& node : program.nodes) {
        if (!node.sources.empty() && node.sources.front().ea == ea) {
            return &node;
        }
    }
    return nullptr;
}

class CommitPass final : public Pass {
public:
    CommitPass(ActionProgram program, bool publish_nothing = true)
        : program_(std::move(program)), publish_nothing_(publish_nothing) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.CommitAction";
        manifest.owner = age::engine::codegen::Owner::Module03;
        manifest.scope = age::engine::codegen::Scope::Function;
        manifest.barrier = age::engine::codegen::BarrierId::None;
        manifest.writes_ir = {IrKind::Action};
        return manifest;
    }
    PassResult run(const PassView&) override {
        (void)publish_nothing_;
        PassResult result;
        result.ok = true;
        result.changed = true;
        result.next_action = program_;
        return result;
    }

private:
    ActionProgram program_;
    bool publish_nothing_ = true;
};

void compare_fixture(const char* label, const Bytes& code, guest_ea fn,
                     std::vector<ActionKind> expected_kinds,
                     bool expect_unknown_barrier, bool expect_differs) {
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    const auto extracted =
        age::engine::codegen::extract_actions_m1a(analysis);
    if (!extracted.ok) {
        std::fprintf(stderr, "%s: P1 extraction failed\n", label);
        ++g_failures;
        return;
    }
    const age::engine::codegen::ObserveFunctionResult observed =
        age::engine::codegen::observe_function_action(share(analysis), 0,
                                                      nullptr);
    if (!observed.ok || observed.action == nullptr) {
        std::fprintf(stderr, "%s: P1/A1 pipeline failed\n", label);
        ++g_failures;
        return;
    }
    for (const ActionKind kind : expected_kinds) {
        CHECK(has_kind(*observed.action, kind));
    }
    const CacheStamp lowering_stamp = expected_stamp(
        fn, false, 0, 0, 0, {InputKind::Machine, InputKind::Policy});
    const auto view = observed.analyses.get<ActionLoweringFlags>(
        AnalysisIdentity{AnalysisId::ActionLoweringFlags, function_unit(fn)},
        lowering_stamp);
    CHECK(view != nullptr);
    const CfgFlagsPlan plan = age::engine::codegen::analyze_cfg_flags(analysis.cfg);
    if (view != nullptr) {
        CHECK(view->function_ea == analysis.function_ea);
        CHECK(view->tracked == age::engine::codegen::kLegacyFlagsLoweringMask);
        CHECK(view->entry_live == plan.entry_live);
        CHECK(view->materialized == plan.materialized);
        CHECK(view->live_after_by_ea.size() == analysis.cfg.insns.size());
        for (std::size_t i = 0; i < analysis.cfg.insns.size(); ++i) {
            const guest_ea ea = analysis.cfg.insns[i].insn.ea;
            const std::optional<FlagsMask> value = view->live_after(ea);
            CHECK(value.has_value());
            if (value.has_value()) {
                CHECK(*value == plan.live_after[i]);
            }
        }
        // Every surviving P1 node (single source) resolves through the F1 EA
        // projection and matches the old plan.
        for (const ActionNode& node : observed.action->nodes) {
            CHECK(node.sources.size() == 1);
            if (node.sources.size() == 1) {
                CHECK(view->live_after(node.sources.front().ea).has_value());
            }
        }
        const FlagsMask tracked =
            age::engine::codegen::kFlagCf | age::engine::codegen::kFlagZf |
            age::engine::codegen::kFlagSf | age::engine::codegen::kFlagOf;
        CHECK(view->compatible_with(PolicySnapshot{PolicyId::M1aDefault, 0,
                                                   tracked}));
        CHECK(!view->compatible_with(
            PolicySnapshot{PolicyId::M1aDefault, 0,
                           age::engine::codegen::kFlagZf}));
        CHECK(!view->compatible_with(PolicySnapshot{PolicyId::None, 0, tracked}));
    }
    // Conservative ActionFlagsLiveness remains published and unchanged.
    const CacheStamp liveness_stamp = expected_stamp(
        fn, true, observed.revision, 0, 0,
        {InputKind::Action, InputKind::Policy});
    const auto conservative = observed.analyses.get<ActionFlagsLiveness>(
        AnalysisIdentity{AnalysisId::ActionFlagsLiveness, function_unit(fn)},
        liveness_stamp);
    CHECK(conservative != nullptr);
    if (conservative != nullptr) {
        CHECK(conservative->tracked ==
              (age::engine::codegen::kFlagCf |
               age::engine::codegen::kFlagZf |
               age::engine::codegen::kFlagSf |
               age::engine::codegen::kFlagOf));
        CHECK(conservative->has_unknown_barrier == expect_unknown_barrier);
        CHECK(conservative->blocks.size() == observed.action->blocks.size());
    }
    bool differs = false;
    if (view != nullptr && conservative != nullptr) {
        for (const ActionNode& node : observed.action->nodes) {
            if (node.sources.size() != 1) {
                continue;
            }
            const auto cons = conservative->live_after(node.id);
            const auto precise = view->live_after(node.sources.front().ea);
            if (cons.has_value() && precise.has_value() &&
                *cons != *precise) {
                differs = true;
            }
        }
    }
    CHECK(differs == expect_differs);
}

void test_fixture_equivalence() {
    using K = ActionKind;
    // AnalysisId space contract: 4 is the legacy view, 5 is the M1b
    // ActionLoweringPlan (P6 publishes it; never reused for 4). M1b-1b enables
    // the ID=5 type mapping; the M1a ActionLoweringFlags mapping stays intact.
    CHECK(static_cast<int>(AnalysisId::ActionLoweringFlags) == 4);
    CHECK(static_cast<int>(AnalysisId::ActionLoweringPlan) == 5);
    CHECK(age::engine::codegen::analysis_value_type_matches(
        AnalysisId::ActionLoweringFlags,
        typeid(std::shared_ptr<const ActionLoweringFlags>)));
    CHECK(age::engine::codegen::analysis_value_type_matches(
        AnalysisId::ActionLoweringPlan,
        typeid(std::shared_ptr<const ActionLoweringPlan>)));
    CHECK(!age::engine::codegen::analysis_value_type_matches(
        AnalysisId::ActionLoweringPlan,
        typeid(std::shared_ptr<const ActionLoweringFlags>)));
    compare_fixture(
        "branch_ret",
        {0x55, 0x8B, 0xEC, 0x39, 0xC8, 0x74, 0x02, 0x5D, 0xC3, 0x5D, 0xC3},
        0x70060000u, {K::Compare, K::Branch, K::Return, K::FrameStructure},
        false, false);
    compare_fixture(
        "call_cleanup",
        {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x51, 0x50,
         0xE8, 0xF0, 0x0F, 0x00, 0x00, 0x83, 0xC4, 0x08, 0x5D, 0xC3},
        0x70061000u, {K::CallSite, K::CallArgPush, K::CallCleanup},
        true, true);
    compare_fixture(
        "body_sub_esp",
        {0x55, 0x8B, 0xEC, 0x39, 0xC9, 0x83, 0xEC, 0x08, 0x7C, 0x02, 0x5D,
         0xC3, 0x90, 0x5D, 0xC3},
        0x70062000u, {K::Compare, K::FrameStructure, K::Branch}, false, false);
    compare_fixture(
        "ret_imm",
        {0x55, 0x8B, 0xEC, 0x5D, 0xC2, 0x08, 0x00}, 0x70063000u,
        {K::Return}, false, false);
    compare_fixture(
        "structural_noop", {0x55, 0x8B, 0xEC, 0x5D, 0xC3}, 0x70064000u,
        {K::FrameStructure, K::Return}, false, false);
    compare_fixture(
        "eight_bit_compare",
        {0x55, 0x8B, 0xEC, 0x38, 0xC8, 0x74, 0x02, 0x5D, 0xC3, 0x5D, 0xC3},
        0x70065000u, {K::Compare, K::Branch}, false, false);
    compare_fixture(
        "loop_branch",
        {0x55, 0x8B, 0xEC, 0x39, 0xC8, 0x75, 0xFC, 0x5D, 0xC3}, 0x70066000u,
        {K::Compare, K::Branch}, false, false);
    compare_fixture(
        "opaque_16bit_test",
        {0x55, 0x8B, 0xEC, 0x66, 0x85, 0xC0, 0x5D, 0xC3}, 0x70067000u,
        {K::Opaque}, true, true);
    compare_fixture(
        "indirect_call",
        {0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3}, 0x70068000u,
        {K::CallSite}, true, true);
    compare_fixture(
        "call_no_cleanup",
        {0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x10, 0x00, 0x00, 0x39, 0xC8, 0x74, 0x02,
         0x5D, 0xC3, 0x5D, 0xC3},
        0x70068100u, {K::CallSite, K::Compare, K::Branch, K::Return}, true,
        true);
}

void test_deletion_projection() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x39, 0xC9, 0x83, 0xEC, 0x08,
                        0x7C, 0x02, 0x5D, 0xC3, 0x90, 0x5D, 0xC3};
    const guest_ea fn = 0x70069000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    const auto extracted =
        age::engine::codegen::extract_actions_m1a(analysis);
    CHECK(extracted.ok);
    if (!extracted.ok) {
        return;
    }
    const ActionProgram& full = extracted.program;
    const ActionNode* sub_esp = node_at(full, fn + 5);
    const ActionNode* compare = node_at(full, fn + 3);
    CHECK(sub_esp != nullptr && sub_esp->kind == ActionKind::FrameStructure);
    CHECK(compare != nullptr && compare->kind == ActionKind::Compare);
    if (sub_esp == nullptr || compare == nullptr) {
        return;
    }
    CHECK(std::get<FrameStructurePayload>(sub_esp->payload).kind ==
          FrameStructureKind::SubEspImm);
    const NodeId removed = sub_esp->id;
    const guest_ea removed_ea = sub_esp->sources.front().ea;
    ActionProgram sparse = full;
    sparse.nodes.erase(
        std::remove_if(sparse.nodes.begin(), sparse.nodes.end(),
                       [removed](const ActionNode& node) {
                           return node.id == removed;
                       }),
        sparse.nodes.end());
    for (age::engine::codegen::action::ActionBlock& block : sparse.blocks) {
        block.nodes.erase(
            std::remove(block.nodes.begin(), block.nodes.end(), removed),
            block.nodes.end());
    }
    age::engine::codegen::action::ActionProgramValidation validation;
    CHECK(age::engine::codegen::action::validate_action_program(sparse,
                                                                &validation));
    // The old plan (full F1 CFG) still contains the deleted EA.
    const CfgFlagsPlan plan =
        age::engine::codegen::analyze_cfg_flags(analysis.cfg);
    // Simulate a P3/P4-like deletion (commit sparse Action), then run A1.
    PipelineInputs inputs;
    inputs.machine = share(analysis);
    inputs.policy = policy_of(0, age::engine::codegen::kFlagCf |
                                     age::engine::codegen::kFlagZf |
                                     age::engine::codegen::kFlagSf |
                                     age::engine::codegen::kFlagOf);
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<CommitPass>(sparse));
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    PassManagerResult run = manager.run();
    CHECK(run.ok);
    const CacheStamp lowering_stamp =
        expected_stamp(fn, false, 0, 0, 0,
                       {InputKind::Machine, InputKind::Policy});
    const auto view = manager.analyses().get<ActionLoweringFlags>(
        AnalysisIdentity{AnalysisId::ActionLoweringFlags, function_unit(fn)},
        lowering_stamp);
    CHECK(view != nullptr);
    if (view != nullptr) {
        // Deleted EA is still in the view with the full-plan value.
        for (std::size_t i = 0; i < analysis.cfg.insns.size(); ++i) {
            if (analysis.cfg.insns[i].insn.ea == removed_ea ||
                analysis.cfg.insns[i].insn.ea == compare->sources.front().ea) {
                const auto value = view->live_after(
                    analysis.cfg.insns[i].insn.ea);
                CHECK(value.has_value());
                if (value.has_value()) {
                    CHECK(*value == plan.live_after[i]);
                }
            }
        }
    }
    // Recomputing liveness on the post-removal sparse program differs at the
    // surviving compare node (the sub esp kill is gone).
    const FlagsMask tracked =
        age::engine::codegen::kFlagCf | age::engine::codegen::kFlagZf |
        age::engine::codegen::kFlagSf | age::engine::codegen::kFlagOf;
    const ActionFlagsLiveness full_liveness =
        age::engine::codegen::compute_action_flags_liveness(full, tracked);
    const ActionFlagsLiveness sparse_liveness =
        age::engine::codegen::compute_action_flags_liveness(sparse, tracked);
    const auto full_after = full_liveness.live_after(compare->id);
    const auto sparse_after = sparse_liveness.live_after(compare->id);
    CHECK(full_after.has_value() && sparse_after.has_value());
    if (full_after.has_value() && sparse_after.has_value()) {
        CHECK(*full_after != *sparse_after);
    }
    CHECK(!sparse_liveness.live_after(removed).has_value());
}

class ConsumerPass final : public Pass {
public:
    explicit ConsumerPass(bool* hit, bool* machine_tamper_miss,
                          bool* policy_tamper_miss, bool* policy_none_miss,
                          bool* versions_ok)
        : hit_(hit),
          machine_tamper_miss_(machine_tamper_miss),
          policy_tamper_miss_(policy_tamper_miss),
          policy_none_miss_(policy_none_miss),
          versions_ok_(versions_ok) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.FlagsConsumer";
        manifest.owner = age::engine::codegen::Owner::Module03;
        manifest.scope = age::engine::codegen::Scope::Function;
        manifest.barrier = age::engine::codegen::BarrierId::None;
        manifest.reads_ir = {IrKind::Action};
        manifest.reads_analysis = {AnalysisId::ActionLoweringFlags};
        age::engine::codegen::RequirementRef policy;
        policy.kind = InputKind::Policy;
        policy.unit = UnitId{UnitKind::Policy, 0,
                             static_cast<u64>(PolicyId::M1aDefault)};
        manifest.requirements = {policy};
        return manifest;
    }
    PassResult run(const PassView& view) override {
        PassResult result;
        result.ok = true;
        const auto* action = view.action();
        const auto* policy = view.policy();
        CacheStamp expected;
        std::string error;
        const bool made = age::engine::codegen::make_cache_stamp(
            view.versions(), {InputKind::Machine, InputKind::Policy},
            &expected, &error);
        *versions_ok_ = made;
        if (!made || action == nullptr || policy == nullptr) {
            result.ok = false;
            return result;
        }
        const auto value = view.analyses().get<ActionLoweringFlags>(
            AnalysisId::ActionLoweringFlags, expected);
        *hit_ = value != nullptr;
        if (value != nullptr) {
            CHECK(value->function_ea == action->function_ea);
            CHECK(value->compatible_with(*policy));
        }
        CacheStamp machine_tampered = expected;
        for (InputDependency& dep : machine_tampered.deps) {
            if (dep.kind == InputKind::Machine) {
                dep.revision += 1;
            }
        }
        *machine_tamper_miss_ =
            view.analyses().get<ActionLoweringFlags>(
                AnalysisId::ActionLoweringFlags, machine_tampered) == nullptr;
        CacheStamp policy_tampered = expected;
        for (InputDependency& dep : policy_tampered.deps) {
            if (dep.kind == InputKind::Policy) {
                dep.revision += 1;
            }
        }
        *policy_tamper_miss_ =
            view.analyses().get<ActionLoweringFlags>(
                AnalysisId::ActionLoweringFlags, policy_tampered) == nullptr;
        CacheStamp policy_none = expected;
        policy_none.policy = PolicyId::None;
        *policy_none_miss_ =
            view.analyses().get<ActionLoweringFlags>(
                AnalysisId::ActionLoweringFlags, policy_none) == nullptr;
        return result;
    }

private:
    bool* hit_;
    bool* machine_tamper_miss_;
    bool* policy_tamper_miss_;
    bool* policy_none_miss_;
    bool* versions_ok_;
};

void test_provider_versions_and_stamps() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x39, 0xC8, 0x74, 0x02,
                        0x5D, 0xC3, 0x5D, 0xC3};
    const guest_ea fn = 0x7006A000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    bool hit = false;
    bool machine_tamper_miss = false;
    bool policy_tamper_miss = false;
    bool policy_none_miss = false;
    bool versions_ok = false;
    PipelineInputs inputs;
    inputs.machine = share(analysis);
    inputs.policy = policy_of(0, age::engine::codegen::kFlagCf |
                                     age::engine::codegen::kFlagZf |
                                     age::engine::codegen::kFlagSf |
                                     age::engine::codegen::kFlagOf);
    inputs.helpers = std::make_shared<const age::engine::codegen::HelperCatalog>(
        age::engine::codegen::make_m1a_helper_catalog());
    inputs.plans = std::make_shared<const age::engine::codegen::PlanView>(
        age::engine::codegen::PlanView{});
    PassManager manager(std::move(inputs));
    manager.add_pass(
        std::make_unique<age::engine::codegen::P1MachineToActionPass>());
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    manager.add_pass(std::make_unique<ConsumerPass>(
        &hit, &machine_tamper_miss, &policy_tamper_miss, &policy_none_miss,
        &versions_ok));
    PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(versions_ok);
    CHECK(hit);
    CHECK(machine_tamper_miss);
    CHECK(policy_tamper_miss);
    CHECK(policy_none_miss);
    CHECK(run.executions.size() == 3 && run.executions.back().committed);
    bool saw_read = false;
    if (!run.executions.empty()) {
        for (const AnalysisId id : run.executions.back().report.analysis_reads) {
            if (id == AnalysisId::ActionLoweringFlags) {
                saw_read = true;
            }
        }
    }
    CHECK(saw_read);
    // Policy revision change misses the old stamp and hits the new one.
    const CacheStamp old_stamp = expected_stamp(
        fn, false, 0, 0, 0, {InputKind::Machine, InputKind::Policy});
    const age::engine::codegen::ObserveFunctionResult old_policy =
        age::engine::codegen::observe_function_action(share(analysis), 0,
                                                      nullptr);
    CHECK(old_policy.ok);
    CHECK(old_policy.analyses.get<ActionLoweringFlags>(
              AnalysisIdentity{AnalysisId::ActionLoweringFlags,
                               function_unit(fn)},
              old_stamp) != nullptr);
    const CacheStamp new_stamp = expected_stamp(
        fn, false, 0, 0, 1, {InputKind::Machine, InputKind::Policy});
    CHECK(old_policy.analyses.get<ActionLoweringFlags>(
              AnalysisIdentity{AnalysisId::ActionLoweringFlags,
                               function_unit(fn)},
              new_stamp) == nullptr);
    const age::engine::codegen::ObserveFunctionResult new_policy =
        age::engine::codegen::observe_function_action(
            share(analysis), 0, nullptr,
            policy_of(1, age::engine::codegen::kFlagCf |
                             age::engine::codegen::kFlagZf |
                             age::engine::codegen::kFlagSf |
                             age::engine::codegen::kFlagOf));
    CHECK(new_policy.ok);
    CHECK(new_policy.analyses.get<ActionLoweringFlags>(
              AnalysisIdentity{AnalysisId::ActionLoweringFlags,
                               function_unit(fn)},
              new_stamp) != nullptr);
}

void expect_no_a1_entries(const age::engine::codegen::AnalysisStore& store,
                          guest_ea fn) {
    for (const AnalysisId id :
         {AnalysisId::ActionFlagsLiveness, AnalysisId::ActionAvailability,
          AnalysisId::ActionEffectFacts, AnalysisId::ActionLoweringFlags}) {
        CacheStamp stamp;
        CHECK(!store.find_entry_stamp(AnalysisIdentity{id, function_unit(fn)},
                                      &stamp));
    }
}

void test_a1_failure_paths() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea fn = 0x7006B000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, fn, &analysis)) {
        return;
    }
    const auto extracted =
        age::engine::codegen::extract_actions_m1a(analysis);
    CHECK(extracted.ok);
    if (!extracted.ok) {
        return;
    }
    // (a) malformed Machine (cfg/insns EA mismatch) => a1.flags_lowering_failed.
    {
        FunctionAnalysis bad_machine = analysis;
        bad_machine.cfg.insns.front().insn.ea += 1;
        PipelineInputs inputs;
        inputs.machine = share(bad_machine);
        inputs.policy = policy_of(0, age::engine::codegen::kFlagCf |
                                         age::engine::codegen::kFlagZf |
                                         age::engine::codegen::kFlagSf |
                                         age::engine::codegen::kFlagOf);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<CommitPass>(extracted.program));
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "a1.flags_lowering_failed"));
        CHECK(run.executions.size() == 2 &&
              run.executions[0].committed &&
              !run.executions.back().committed);
        expect_no_a1_entries(manager.analyses(), fn);
    }
    // (a2) empty Machine cfg.insns => a1.flags_lowering_failed.
    {
        FunctionAnalysis bad_machine = analysis;
        bad_machine.cfg.insns.clear();
        PipelineInputs inputs;
        inputs.machine = share(bad_machine);
        inputs.policy = policy_of(0, age::engine::codegen::kFlagCf |
                                         age::engine::codegen::kFlagZf |
                                         age::engine::codegen::kFlagSf |
                                         age::engine::codegen::kFlagOf);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<CommitPass>(extracted.program));
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "a1.flags_lowering_failed"));
        CHECK(run.executions.size() == 2 &&
              run.executions[0].committed &&
              !run.executions.back().committed);
        expect_no_a1_entries(manager.analyses(), fn);
    }
    // (b) duplicate global source EA (structurally valid) => a1.invalid_action.
    {
        ActionProgram duplicate = extracted.program;
        CHECK(duplicate.nodes.size() >= 2);
        duplicate.nodes[1].sources.front().ea =
            duplicate.nodes[0].sources.front().ea;
        age::engine::codegen::action::ActionProgramValidation validation;
        CHECK(age::engine::codegen::action::validate_action_program(duplicate,
                                                                    &validation));
        CHECK(!age::engine::codegen::action::action_sources_unique(duplicate));
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        inputs.policy = policy_of(0, age::engine::codegen::kFlagCf |
                                         age::engine::codegen::kFlagZf |
                                         age::engine::codegen::kFlagSf |
                                         age::engine::codegen::kFlagOf);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<CommitPass>(duplicate));
        manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "a1.invalid_action"));
        CHECK(run.executions.size() == 2 &&
              run.executions[0].committed &&
              !run.executions.back().committed);
        expect_no_a1_entries(manager.analyses(), fn);
    }
    // (c) structural malformation / dangling block ref is rejected by the A1
    // ActionProgram precondition helper (manager commit validation itself
    // cannot deliver such a program to A1).
    {
        std::string reason;
        CHECK(age::engine::codegen::validate_a1_action_program(
            extracted.program, &reason));
        ActionProgram dangling = extracted.program;
        dangling.blocks.front().nodes.push_back(NodeId{9999});
        CHECK(!age::engine::codegen::action::validate_action_program(dangling,
                                                                     nullptr));
        reason.clear();
        CHECK(!age::engine::codegen::validate_a1_action_program(dangling,
                                                                 &reason));
        CHECK(!reason.empty());
        ActionProgram duplicate = extracted.program;
        duplicate.nodes[1].sources.front().ea =
            duplicate.nodes[0].sources.front().ea;
        reason.clear();
        CHECK(!age::engine::codegen::validate_a1_action_program(duplicate,
                                                                 &reason));
        CHECK(!reason.empty());
    }
}

}  // namespace

int main() {
    test_fixture_equivalence();
    test_deletion_projection();
    test_provider_versions_and_stamps();
    test_a1_failure_paths();
    if (g_failures != 0) {
        std::fprintf(stderr,
                     "m1a_flags_lowering_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1a_flags_lowering_probe: %d checks passed\n", g_checks);
    return 0;
}
