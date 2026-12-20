// Module 03 M1a corrective slice: NodeId sparsity probe (pure synthetic).
//
// Covers sparse ActionProgram validation/lookup, map+optional ActionFlagsLiveness,
// global source-EA uniqueness, A1 fail-closed on malformed input, and manager
// produced-NodeId lookups on high sparse NodeIds. No asset, no count/real-EA
// pins.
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
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace {

using age::engine::guest_ea;
using age::engine::u64;
using age::engine::u8;
using age::engine::Diagnostic;
using age::engine::codegen::ActionFlagsLiveness;
using age::engine::codegen::AnalysisId;
using age::engine::codegen::AnalysisIdentity;
using age::engine::codegen::CacheStamp;
using age::engine::codegen::FlagsMask;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::InputDependency;
using age::engine::codegen::InputKind;
using age::engine::codegen::InputVersions;
using age::engine::codegen::IrKind;
using age::engine::codegen::Owner;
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
using age::engine::codegen::action::ActionProgramValidation;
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

std::shared_ptr<const PolicySnapshot> default_policy() {
    return std::make_shared<const PolicySnapshot>(PolicySnapshot{
        PolicyId::M1aDefault, 0,
        age::engine::codegen::kFlagCf | age::engine::codegen::kFlagZf |
            age::engine::codegen::kFlagSf | age::engine::codegen::kFlagOf});
}

UnitId function_unit(guest_ea ea) {
    return UnitId{UnitKind::Function, 0, ea};
}

CacheStamp stamp_for(guest_ea fn, bool with_action, Revision action_rev,
                     std::initializer_list<InputKind> kinds) {
    InputVersions versions;
    versions.deps.push_back(InputDependency{
        InputKind::Machine, function_unit(fn), 0, PlanIdentity{}});
    if (with_action) {
        versions.deps.push_back(InputDependency{
            InputKind::Action, function_unit(fn), action_rev, PlanIdentity{}});
    }
    versions.deps.push_back(InputDependency{
        InputKind::Policy,
        UnitId{UnitKind::Policy, 0, static_cast<u64>(PolicyId::M1aDefault)}, 0,
        PlanIdentity{}});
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

ActionProgram without_node(const ActionProgram& full, NodeId removed) {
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
    return sparse;
}

const ActionNode* node_at(const ActionProgram& program, guest_ea ea) {
    for (const ActionNode& node : program.nodes) {
        if (!node.sources.empty() && node.sources.front().ea == ea) {
            return &node;
        }
    }
    return nullptr;
}

PassManifest sparse_manifest(const char* id) {
    PassManifest manifest;
    manifest.id = id;
    manifest.owner = Owner::Module03;
    manifest.scope = age::engine::codegen::Scope::Function;
    manifest.reads_ir = {IrKind::Machine};
    manifest.writes_ir = {IrKind::Action};
    return manifest;
}

class CommitPass final : public Pass {
public:
    explicit CommitPass(ActionProgram program) : program_(std::move(program)) {}
    PassManifest manifest() const override {
        PassManifest manifest;
        manifest.id = "T.CommitSparseAction";
        manifest.owner = Owner::Module03;
        manifest.scope = age::engine::codegen::Scope::Function;
        manifest.writes_ir = {IrKind::Action};
        return manifest;
    }
    PassResult run(const PassView&) override {
        PassResult result;
        result.ok = true;
        result.changed = true;
        result.next_action = program_;
        return result;
    }

private:
    ActionProgram program_;
};

class SparseInjectPass final : public Pass {
public:
    SparseInjectPass(PassManifest manifest, ActionProgram program,
                     std::vector<NodeId> produced = {})
        : manifest_(std::move(manifest)),
          program_(std::move(program)),
          produced_(std::move(produced)) {}
    PassManifest manifest() const override { return manifest_; }
    PassResult run(const PassView&) override {
        PassResult result;
        result.ok = true;
        result.changed = true;
        result.next_action = program_;
        result.produced = produced_;
        return result;
    }

private:
    PassManifest manifest_;
    ActionProgram program_;
    std::vector<NodeId> produced_;
};

void test_sparse_liveness_and_a1() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x90, 0x5D, 0xC3};
    const guest_ea fn = 0x70070000u;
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
    const ActionNode* nop = node_at(full, fn + 3);
    CHECK(nop != nullptr && nop->kind == ActionKind::Nop);
    if (nop == nullptr) {
        return;
    }
    const NodeId removed = nop->id;
    const ActionProgram sparse = without_node(full, removed);
    ActionProgramValidation validation;
    CHECK(age::engine::codegen::action::validate_action_program(sparse,
                                                                &validation));
    CHECK(sparse.nodes.size() == full.nodes.size() - 1);
    CHECK(age::engine::codegen::action::action_node_by_id(sparse, removed) ==
          nullptr);
    for (const ActionNode& node : sparse.nodes) {
        CHECK(age::engine::codegen::action::action_node_by_id(sparse,
                                                              node.id) ==
              &node);
    }
    CHECK(sparse.nodes.front().id == full.nodes.front().id);
    CHECK(sparse.nodes.back().id == full.nodes.back().id);
    // Global source-EA uniqueness.
    CHECK(age::engine::codegen::action::action_sources_unique(sparse));
    ActionProgram duplicate = sparse;
    if (duplicate.nodes.size() >= 2) {
        duplicate.nodes[1].sources.front().ea =
            duplicate.nodes[0].sources.front().ea;
        CHECK(age::engine::codegen::action::action_sources_unique(duplicate) ==
              false);
        CHECK(age::engine::codegen::action::validate_action_program(
                  duplicate, &validation));
    }
    // Pure liveness map + optional on dense and sparse programs.
    const FlagsMask tracked =
        age::engine::codegen::kFlagCf | age::engine::codegen::kFlagZf |
        age::engine::codegen::kFlagSf | age::engine::codegen::kFlagOf;
    const ActionFlagsLiveness full_liveness =
        age::engine::codegen::compute_action_flags_liveness(full, tracked);
    CHECK(full_liveness.live_after_by_node.size() == full.nodes.size());
    for (const ActionNode& node : full.nodes) {
        CHECK(full_liveness.live_after(node.id).has_value());
    }
    CHECK(!full_liveness.live_after(NodeId{0}).has_value());
    CHECK(!full_liveness.live_after(NodeId{9999}).has_value());
    const ActionFlagsLiveness sparse_liveness =
        age::engine::codegen::compute_action_flags_liveness(sparse, tracked);
    CHECK(sparse_liveness.live_after_by_node.size() == sparse.nodes.size());
    CHECK(!sparse_liveness.live_after(removed).has_value());
    FlagsMask materialized = sparse_liveness.entry_live;
    for (const auto& [id, mask] : sparse_liveness.live_after_by_node) {
        (void)id;
        materialized |= mask;
    }
    CHECK(materialized == sparse_liveness.materialized);
    for (const ActionNode& node : sparse.nodes) {
        const auto after = sparse_liveness.live_after(node.id);
        CHECK(after.has_value());
        if (after.has_value()) {
            const auto full_after = full_liveness.live_after(node.id);
            CHECK(full_after.has_value() && *full_after == *after);
        }
    }
    // A1 through the real manager on a committed sparse Action.
    PipelineInputs inputs;
    inputs.machine = share(analysis);
    inputs.policy = default_policy();
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<CommitPass>(sparse));
    manager.add_pass(
        std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
    PassManagerResult run = manager.run();
    CHECK(run.ok);
    CHECK(run.revision == 1);
    CHECK(run.action != nullptr &&
          age::engine::codegen::action::action_node_by_id(*run.action,
                                                          removed) == nullptr);
    const CacheStamp liveness_stamp = stamp_for(
        fn, true, 1, {InputKind::Action, InputKind::Policy});
    const auto liveness = manager.analyses().get<ActionFlagsLiveness>(
        AnalysisIdentity{AnalysisId::ActionFlagsLiveness, function_unit(fn)},
        liveness_stamp);
    CHECK(liveness != nullptr);
    if (liveness != nullptr) {
        CHECK(!liveness->live_after(removed).has_value());
        CHECK(liveness->live_after_by_node.size() == sparse.nodes.size());
        for (const ActionNode& node : sparse.nodes) {
            CHECK(liveness->live_after(node.id).has_value());
        }
    }
    // A1 validates the ActionProgram precondition itself; a duplicate global
    // source EA is structurally valid but A1 must fail closed and publish none.
    {
        ActionProgram dup = sparse;
        dup.nodes[1].sources.front().ea = dup.nodes[0].sources.front().ea;
        CHECK(age::engine::codegen::action::validate_action_program(
            dup, &validation));
        PipelineInputs bad_inputs;
        bad_inputs.machine = share(analysis);
        bad_inputs.policy = default_policy();
        PassManager bad_manager(std::move(bad_inputs));
        bad_manager.add_pass(std::make_unique<CommitPass>(dup));
        bad_manager.add_pass(
            std::make_unique<age::engine::codegen::A1ActionAnalysesPass>());
        PassManagerResult bad_run = bad_manager.run();
        CHECK(!bad_run.ok);
        CHECK(has_diag(bad_run.diagnostics, "a1.invalid_action"));
        CHECK(bad_run.executions.size() == 2 &&
              bad_run.executions[0].committed &&
              !bad_run.executions.back().committed);
        for (const AnalysisId id :
             {AnalysisId::ActionFlagsLiveness,
              AnalysisId::ActionAvailability,
              AnalysisId::ActionEffectFacts,
              AnalysisId::ActionLoweringFlags}) {
            CacheStamp stamp;
            CHECK(!bad_manager.analyses().find_entry_stamp(
                AnalysisIdentity{id, function_unit(fn)}, &stamp));
        }
        std::string reason;
        CHECK(!age::engine::codegen::validate_a1_action_program(dup, &reason));
        CHECK(!reason.empty());
    }
}

struct SparseManagerScenario {
    ActionProgram program;
    std::vector<NodeId> produced;
    PassManifest manifest;
};

SparseManagerScenario build_sparse_scenario(const ActionProgram& full,
                                            NodeId removed,
                                            const char* pass_id) {
    SparseManagerScenario scenario;
    scenario.program = without_node(full, removed);
    scenario.manifest = sparse_manifest(pass_id);
    scenario.produced.push_back(full.nodes.back().id);
    return scenario;
}

void test_sparse_manager_lookups() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x90, 0x5D, 0xC3};
    const guest_ea fn = 0x70071000u;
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
    const ActionNode* nop = node_at(extracted.program, fn + 3);
    CHECK(nop != nullptr);
    if (nop == nullptr) {
        return;
    }
    const NodeId removed = nop->id;
    const NodeId surviving = extracted.program.nodes.back().id;
    // Success: high surviving NodeId in produced resolves by ID, not index.
    {
        SparseManagerScenario scenario = build_sparse_scenario(
            extracted.program, removed, "T.SparseSuccess");
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<SparseInjectPass>(
            scenario.manifest, scenario.program, scenario.produced));
        PassManagerResult run = manager.run();
        if (!run.ok) {
            for (const PassDiagnostic& diagnostic : run.diagnostics) {
                std::fprintf(stderr, "sparse success diag: %s %s\n",
                             diagnostic.code.c_str(),
                             diagnostic.reason.c_str());
            }
        }
        CHECK(run.ok);
        CHECK(run.revision == 1);
        CHECK(run.action != nullptr && run.action->revision == 1);
        CHECK(run.action != nullptr &&
              age::engine::codegen::action::action_node_by_id(
                  *run.action, removed) == nullptr);
        CHECK(run.action != nullptr &&
              age::engine::codegen::action::action_node_by_id(
                  *run.action, surviving) != nullptr);
        CHECK(run.executions.size() == 1 && run.executions[0].committed);
    }
    // Missing produced NodeId (deleted id) fails before commit.
    {
        SparseManagerScenario scenario = build_sparse_scenario(
            extracted.program, removed, "T.SparseProduced");
        scenario.produced = {removed};
        PipelineInputs inputs;
        inputs.machine = share(analysis);
        PassManager manager(std::move(inputs));
        manager.add_pass(std::make_unique<SparseInjectPass>(
            scenario.manifest, scenario.program, scenario.produced));
        PassManagerResult run = manager.run();
        CHECK(!run.ok);
        CHECK(has_diag(run.diagnostics, "pm.produced_missing"));
        CHECK(run.revision == 0);
        CHECK(run.executions.size() == 1 &&
              !run.executions[0].committed);
    }
}

}  // namespace

int main() {
    test_sparse_liveness_and_a1();
    test_sparse_manager_lookups();
    if (g_failures != 0) {
        std::fprintf(stderr, "m1a_sparse_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("m1a_sparse_probe: %d checks passed\n", g_checks);
    return 0;
}
