// Module 03 PassManager / PassView / AnalysisProvider.
#include "codegen/pass_pipeline.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "codegen/action_lowering_inputs.h"

namespace age::engine::codegen {

namespace {

bool contains_ir(const std::vector<IrKind>& kinds, IrKind kind) {
    return std::find(kinds.begin(), kinds.end(), kind) != kinds.end();
}

bool contains_analysis(const std::vector<AnalysisId>& ids, AnalysisId id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

bool requires_kind(const std::vector<RequirementRef>& requirements, InputKind kind) {
    for (const RequirementRef& requirement : requirements) {
        if (requirement.kind == kind) {
            return true;
        }
    }
    return false;
}

bool contains_key(const std::vector<DependencyKey>& keys,
                  const DependencyKey& key) {
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

std::vector<InputDependency> canonical_deps(std::vector<InputDependency> deps) {
    std::sort(deps.begin(), deps.end());
    deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
    return deps;
}

InputVersions build_input_versions(const PipelineState& state) {
    InputVersions versions;
    if (state.machine != nullptr) {
        versions.deps.push_back(
            InputDependency{InputKind::Machine,
                            UnitId{UnitKind::Function, 0,
                                   state.machine->function_ea},
                            state.machine_revision, PlanIdentity{}});
    }
    if (state.action != nullptr) {
        versions.deps.push_back(
            InputDependency{InputKind::Action,
                            UnitId{UnitKind::Function, 0,
                                   state.action->function_ea},
                            state.action->revision, PlanIdentity{}});
    }
    if (state.plans != nullptr) {
        for (const PlanIdentity& plan : state.plans->identities) {
            versions.deps.push_back(
                InputDependency{InputKind::Plan,
                                UnitId{UnitKind::Plan, 0, plan.id}, plan.revision,
                                plan});
        }
    }
    if (state.helpers != nullptr) {
        versions.deps.push_back(
            InputDependency{InputKind::HelperCatalog,
                            UnitId{UnitKind::HelperCatalog, 0, 0},
                            state.helpers->version, PlanIdentity{}});
    }
    if (state.policy != nullptr) {
        versions.deps.push_back(
            InputDependency{InputKind::Policy,
                            UnitId{UnitKind::Policy, 0,
                                   static_cast<u64>(state.policy->id)},
                            state.policy->revision, PlanIdentity{}});
        versions.policy = state.policy->id;
    } else {
        versions.policy = PolicyId::None;
    }
    // CallerAbi is a stamp dependency only when the validation inputs are
    // present; A1-only fixtures therefore keep the M1a stamp.
    if (state.validation != nullptr) {
        versions.deps.push_back(
            InputDependency{InputKind::CallerAbi,
                            UnitId{UnitKind::Function, 0,
                                   state.machine != nullptr
                                       ? state.machine->function_ea
                                       : 0},
                            state.validation->revision, PlanIdentity{}});
    }
    versions.deps = canonical_deps(std::move(versions.deps));
    return versions;
}

UnitId analysis_unit(const PipelineState& state, Scope scope) {
    if (scope == Scope::Module) {
        return UnitId{UnitKind::Module, 0, 0};
    }
    return UnitId{UnitKind::Function, 0,
                  state.machine != nullptr ? state.machine->function_ea : 0};
}

bool requirement_satisfied(const RequirementRef& requirement,
                           const PipelineState& state,
                           const std::set<IrKind>& available_ir) {
    bool satisfied = false;
    switch (requirement.kind) {
        case InputKind::Machine:
            satisfied = available_ir.count(IrKind::Machine) != 0;
            break;
        case InputKind::Action:
            satisfied = available_ir.count(IrKind::Action) != 0;
            break;
        case InputKind::Plan:
            satisfied = state.plans != nullptr;
            break;
        case InputKind::HelperCatalog:
            satisfied = state.helpers != nullptr;
            break;
        case InputKind::Policy:
            satisfied = state.policy != nullptr &&
                        (requirement.unit.id == 0 ||
                         requirement.unit.id ==
                             static_cast<u64>(state.policy->id));
            break;
        case InputKind::TerminalSet:
            satisfied = state.terminal_set != nullptr;
            break;
        case InputKind::ValidationInputs:
            satisfied = state.validation != nullptr;
            break;
        case InputKind::LoweringBinding:
            satisfied = state.binding != nullptr;
            break;
        case InputKind::CallerAbi:
            // Stamp-only dependency kind; if declared as a requirement it is
            // satisfied by the same validation inputs.
            satisfied = state.validation != nullptr;
            break;
    }
    // An optional requirement may be absent (the accessor then returns null
    // and the pass must handle it explicitly).
    if (requirement.optional) {
        return true;
    }
    return satisfied;
}

}  // namespace

bool AnalysisProvider::declared_analysis(AnalysisId id) const {
    if (manifest_ == nullptr) {
        return false;
    }
    return contains_analysis(manifest_->reads_analysis, id);
}

PassView::PassView(const PassManifest& manifest, ReadAudit* audit,
                   const InputVersions& versions, const FunctionAnalysis* machine,
                   const action::ActionProgram* action, const PlanView* plans,
                   const HelperCatalog* helpers, const PolicySnapshot* policy,
                   const FunctionValidationInputs* validation,
                   const FunctionLoweringBinding* binding,
                   const P7TerminalSet* terminal_set, AnalysisStore* store,
                   UnitId unit)
    : manifest_(&manifest),
      audit_(audit),
      versions_(&versions),
      machine_(machine),
      action_(action),
      plans_(plans),
      helpers_(helpers),
      policy_(policy),
      validation_(validation),
      binding_(binding),
      terminal_set_(terminal_set),
      provider_(store, &versions, &manifest, unit, audit) {}

bool PassView::record_undeclared(const char* what) const {
    if (audit_ == nullptr) {
        return false;
    }
    PassDiagnostic diagnostic;
    diagnostic.code = "read.undeclared_ir";
    diagnostic.form = "pass_read";
    diagnostic.reason = std::string("pass read undeclared ") + what;
    if (manifest_ != nullptr) {
        diagnostic.pass = manifest_->id;
    }
    audit_->violations.push_back(std::move(diagnostic));
    return false;
}

const FunctionAnalysis* PassView::machine() const {
    if (manifest_ == nullptr || !contains_ir(manifest_->reads_ir, IrKind::Machine)) {
        record_undeclared("Machine");
        return nullptr;
    }
    return machine_;
}

const action::ActionProgram* PassView::action() const {
    if (manifest_ == nullptr || !contains_ir(manifest_->reads_ir, IrKind::Action)) {
        record_undeclared("Action");
        return nullptr;
    }
    return action_;
}

const PlanView* PassView::plans() const {
    if (manifest_ == nullptr || !requires_kind(manifest_->requirements, InputKind::Plan)) {
        record_undeclared("Plan");
        return nullptr;
    }
    return plans_;
}

const HelperCatalog* PassView::helpers() const {
    if (manifest_ == nullptr ||
        !requires_kind(manifest_->requirements, InputKind::HelperCatalog)) {
        record_undeclared("HelperCatalog");
        return nullptr;
    }
    return helpers_;
}

const PolicySnapshot* PassView::policy() const {
    if (manifest_ == nullptr ||
        !requires_kind(manifest_->requirements, InputKind::Policy)) {
        record_undeclared("Policy");
        return nullptr;
    }
    return policy_;
}

const FunctionValidationInputs* PassView::validation_inputs() const {
    if (manifest_ == nullptr ||
        !requires_kind(manifest_->requirements, InputKind::ValidationInputs)) {
        record_undeclared("ValidationInputs");
        return nullptr;
    }
    return validation_;
}

const FunctionLoweringBinding* PassView::lowering_binding() const {
    if (manifest_ == nullptr ||
        !requires_kind(manifest_->requirements, InputKind::LoweringBinding)) {
        record_undeclared("LoweringBinding");
        return nullptr;
    }
    return binding_;
}

const P7TerminalSet* PassView::terminal_set() const {
    if (manifest_ == nullptr ||
        !requires_kind(manifest_->requirements, InputKind::TerminalSet)) {
        record_undeclared("TerminalSet");
        return nullptr;
    }
    return terminal_set_;
}

PassManager::PassManager(PipelineInputs inputs) {
    state_.machine = std::move(inputs.machine);
    state_.machine_revision = inputs.machine_revision;
    state_.helpers = std::move(inputs.helpers);
    state_.policy = std::move(inputs.policy);
    state_.plans = inputs.plans != nullptr
                       ? std::move(inputs.plans)
                       : std::make_shared<const PlanView>(PlanView{});
    state_.terminal_set = std::move(inputs.terminal_set);
    state_.validation = std::move(inputs.validation);
    state_.binding = std::move(inputs.binding);
    state_.revision = inputs.initial_revision;
}

bool PassManager::add_pass(std::unique_ptr<Pass> pass) {
    if (pass == nullptr) {
        return false;
    }
    manifests_.push_back(pass->manifest());
    passes_.push_back(std::move(pass));
    return true;
}

bool PassManager::validate_pipeline(
    std::vector<PassDiagnostic>* diagnostics) const {
    std::vector<PassDiagnostic> diags;
    auto add_diag = [&](const char* code, std::string reason,
                        const PassId& pass) {
        PassDiagnostic diagnostic;
        diagnostic.code = code;
        diagnostic.form = "pipeline";
        diagnostic.reason = std::move(reason);
        if (!pass.empty()) {
            diagnostic.pass = pass;
        }
        diags.push_back(std::move(diagnostic));
    };
    std::set<PassId> seen_ids;
    std::set<IrKind> available_ir;
    if (state_.machine != nullptr) {
        available_ir.insert(IrKind::Machine);
    }
    if (state_.action != nullptr) {
        available_ir.insert(IrKind::Action);
    }
    std::set<AnalysisId> available_analyses;
    // P-5: at most one PassKind::Lower pass and it must be the final pass.
    std::size_t lower_count = 0;
    std::size_t lower_index = 0;
    for (std::size_t i = 0; i < manifests_.size(); ++i) {
        if (manifests_[i].kind == PassKind::Lower) {
            ++lower_count;
            lower_index = i;
        }
    }
    if (lower_count > 1) {
        add_diag("pipeline.lower_multiple",
                 "pipeline may contain at most one Lower pass",
                 manifests_[lower_index].id);
    } else if (lower_count == 1 && lower_index + 1 != manifests_.size()) {
        add_diag("pipeline.lower_not_last",
                 "the Lower pass must be the final pipeline pass",
                 manifests_[lower_index].id);
    }
    for (const PassManifest& manifest : manifests_) {
        if (manifest.id.empty()) {
            add_diag("pipeline.id_empty", "pass id is empty", manifest.id);
        }
        if (!seen_ids.insert(manifest.id).second) {
            add_diag("pipeline.duplicate_id", "duplicate pass id in pipeline",
                     manifest.id);
        }
        for (const AnalysisId id : manifest.produces_analysis) {
            if (id == AnalysisId::None) {
                add_diag("pipeline.produces_none",
                         "produces_analysis contains AnalysisId::None",
                         manifest.id);
            }
        }
        for (const IrKind kind : manifest.reads_ir) {
            if (available_ir.count(kind) == 0) {
                add_diag("pipeline.reads_ir_unavailable",
                         "reads_ir input is not provided by the pipeline",
                         manifest.id);
            }
        }
        for (const IrKind kind : manifest.writes_ir) {
            available_ir.insert(kind);
        }
        for (const AnalysisId id : manifest.reads_analysis) {
            if (available_analyses.count(id) == 0) {
                add_diag("pipeline.reads_analysis_unavailable",
                         "reads_analysis is not produced by a predecessor",
                         manifest.id);
            }
        }
        for (const AnalysisId id : manifest.preserves) {
            if (available_analyses.count(id) == 0) {
                add_diag("pipeline.preserves_unavailable",
                         "preserves refers to an analysis not produced by a "
                         "predecessor",
                         manifest.id);
            }
        }
        for (const RequirementRef& requirement : manifest.requirements) {
            if (!requirement_satisfied(requirement, state_, available_ir)) {
                add_diag("pipeline.requirement_unavailable",
                         "declared requirement is not provided by the pipeline",
                         manifest.id);
            }
        }
        for (const AnalysisId id : manifest.produces_analysis) {
            available_analyses.insert(id);
        }
    }
    const bool ok = diags.empty();
    if (diagnostics != nullptr) {
        *diagnostics = std::move(diags);
    }
    return ok;
}

PassManagerResult PassManager::run() {
    PassManagerResult manager_result;
    manager_result.revision = state_.revision;
    manager_result.action = state_.action;
    std::vector<PassDiagnostic> pipeline_diagnostics;
    if (!validate_pipeline(&pipeline_diagnostics)) {
        manager_result.ok = false;
        manager_result.diagnostics = std::move(pipeline_diagnostics);
        return manager_result;
    }

    for (std::size_t index = 0; index < passes_.size(); ++index) {
        const PassManifest& manifest = manifests_[index];
        const InputVersions versions = build_input_versions(state_);
        ReadAudit audit;
        const UnitId scope_unit = analysis_unit(state_, manifest.scope);
        PassView view(manifest, &audit, versions, state_.machine.get(),
                      state_.action.get(), state_.plans.get(),
                      state_.helpers.get(), state_.policy.get(),
                      state_.validation.get(), state_.binding.get(),
                      state_.terminal_set.get(), &store_, scope_unit);
        PassExecution execution;
        execution.pass = manifest.id;
        execution.report.manifest = manifest;

        auto fail_execution =
            [&](std::vector<PassDiagnostic> diagnostics) -> PassManagerResult {
            execution.committed = false;
            execution.report.ok = false;
            execution.validation_diagnostics = diagnostics;
            for (const PassDiagnostic& diagnostic : diagnostics) {
                execution.report.diagnostics.push_back(diagnostic);
            }
            manager_result.ok = false;
            manager_result.revision = state_.revision;
            manager_result.action = state_.action;
            manager_result.executions.push_back(std::move(execution));
            manager_result.diagnostics = std::move(diagnostics);
            return manager_result;
        };
        auto make_diag = [&](const char* code, std::string reason) {
            std::vector<PassDiagnostic> diagnostics;
            PassDiagnostic diagnostic;
            diagnostic.code = code;
            diagnostic.form = "pass_commit";
            diagnostic.reason = std::move(reason);
            diagnostic.pass = manifest.id;
            if (state_.machine != nullptr) {
                diagnostic.function_ea = state_.machine->function_ea;
            }
            diagnostics.push_back(std::move(diagnostic));
            return diagnostics;
        };

        PassResult result = passes_[index]->run(view);
        execution.report.rule_hits = result.rule_hits;
        execution.report.produced = result.produced;
        execution.report.diagnostics = result.diagnostics;
        execution.report.analysis_reads = audit.analysis_reads;

        if (!result.ok) {
            execution.committed = false;
            execution.report.ok = false;
            for (const PassDiagnostic& violation : audit.violations) {
                execution.report.diagnostics.push_back(violation);
            }
            execution.validation_diagnostics = audit.violations;
            manager_result.ok = false;
            manager_result.revision = state_.revision;
            manager_result.action = state_.action;
            manager_result.diagnostics = result.diagnostics;
            for (const PassDiagnostic& violation : audit.violations) {
                manager_result.diagnostics.push_back(violation);
            }
            manager_result.executions.push_back(std::move(execution));
            return manager_result;
        }
        if (!audit.ok()) {
            return fail_execution(audit.violations);
        }
        const bool is_lower = manifest.kind == PassKind::Lower;
        if (!is_lower && result.next_output != nullptr) {
            return fail_execution(make_diag(
                "pm.output_not_lower",
                "next_output is only allowed for a PassKind::Lower pass"));
        }
        if (is_lower) {
            if (result.changed || result.next_action.has_value()) {
                return fail_execution(make_diag(
                    "pm.lower_with_action",
                    "a Lower pass must not change/emit Action"));
            }
            if (result.next_output == nullptr) {
                return fail_execution(make_diag(
                    "pm.output_missing",
                    "a successful Lower pass must set next_output"));
            }
        }
        if (result.changed && !result.next_action.has_value()) {
            return fail_execution(make_diag(
                "pm.changed_without_output",
                "changed=true requires next_action"));
        }
        if (!result.changed && result.next_action.has_value()) {
            return fail_execution(make_diag(
                "pm.output_without_changed",
                "next_action requires changed=true"));
        }

        const bool action_changes = result.next_action.has_value();
        const Revision next_revision =
            action_changes ? state_.revision + 1 : state_.revision;
        std::shared_ptr<const action::ActionProgram> committed_action;
        if (action_changes) {
            if (state_.machine == nullptr) {
                return fail_execution(make_diag(
                    "pm.action_without_machine",
                    "next_action requires a Machine snapshot"));
            }
            action::ActionProgramValidation validation_error;
            if (!action::validate_action_program(*result.next_action,
                                                 &validation_error)) {
                return fail_execution(make_diag(
                    "pm.action_invalid",
                    validation_error.code + ": " + validation_error.reason));
            }
            if (result.next_action->function_ea !=
                state_.machine->function_ea) {
                return fail_execution(make_diag(
                    "pm.action_function_mismatch",
                    "ActionProgram function_ea differs from Machine"));
            }
            result.next_action->revision = next_revision;
            committed_action = std::make_shared<const action::ActionProgram>(
                std::move(*result.next_action));
        }

        PipelineState post = state_;
        if (committed_action != nullptr) {
            post.action = committed_action;
        }
        const InputVersions post_versions = build_input_versions(post);

        std::vector<DependencyKey> invalidation;
        if (action_changes) {
            invalidation.push_back(DependencyKey{
                InputKind::Action,
                UnitId{UnitKind::Function, 0, state_.machine->function_ea},
                PlanKind::None, 0});
        }
        std::sort(invalidation.begin(), invalidation.end());
        invalidation.erase(
            std::unique(invalidation.begin(), invalidation.end()),
            invalidation.end());

        for (const AnalysisId id : result.preserved) {
            if (!contains_analysis(manifest.preserves, id)) {
                return fail_execution(make_diag(
                    "pm.preserved_undeclared",
                    "preserved analysis is not declared in manifest.preserves"));
            }
            CacheStamp stamp;
            if (!store_.find_entry_stamp(AnalysisIdentity{id, scope_unit},
                                         &stamp)) {
                return fail_execution(make_diag(
                    "pm.preserved_missing",
                    "preserved analysis has no current store entry"));
            }
            bool stale = false;
            for (const InputDependency& dep : stamp.deps) {
                if (contains_key(invalidation, dependency_key(dep))) {
                    stale = true;
                    break;
                }
            }
            if (stale) {
                return fail_execution(make_diag(
                    "pm.preserved_stale",
                    "preserved analysis depends on an invalidated input key"));
            }
        }

        std::set<AnalysisIdentity> published_identities;
        for (const AnalysisSubmission& submission : result.published_analyses) {
            if (!contains_analysis(manifest.produces_analysis,
                                   submission.id.id)) {
                return fail_execution(make_diag(
                    "pm.published_undeclared",
                    "published analysis is not declared in "
                    "manifest.produces_analysis"));
            }
            if (submission.id.id == AnalysisId::None ||
                !(submission.id.unit == scope_unit)) {
                return fail_execution(make_diag(
                    "pm.published_identity",
                    "published analysis identity is not the pass scope unit"));
            }
            if (!submission.value.has_value() ||
                !analysis_value_type_matches(submission.id.id,
                                             submission.value.type())) {
                return fail_execution(make_diag(
                    "pm.published_type",
                    "published analysis value type does not match AnalysisId"));
            }
            CacheStamp canonical = submission.stamp;
            std::string error;
            if (!canonicalize(&canonical, &error)) {
                return fail_execution(
                    make_diag("pm.published_stamp", std::move(error)));
            }
            if (canonical.policy != post_versions.policy) {
                return fail_execution(make_diag(
                    "pm.published_policy",
                    "published stamp policy differs from current policy"));
            }
            for (const InputDependency& dep : canonical.deps) {
                bool found = false;
                for (const InputDependency& current : post_versions.deps) {
                    if (dependency_key(dep) == dependency_key(current)) {
                        found = (dep == current);
                        break;
                    }
                }
                if (!found) {
                    return fail_execution(make_diag(
                        "pm.published_stamp_mismatch",
                        "published stamp dependency differs from the expected "
                        "post-commit revisions"));
                }
            }
            if (!published_identities.insert(submission.id).second) {
                return fail_execution(make_diag(
                    "pm.published_duplicate",
                    "duplicate published analysis identity"));
            }
        }

        // rule_hits without any declared rule_order is rejected before any
        // store commit.
        if (!result.rule_hits.empty() && manifest.rule_order.empty()) {
            return fail_execution(make_diag(
                "pm.rule_hits_without_rules",
                "rule_hits were reported but manifest.rule_order is empty"));
        }
        if (!manifest.rule_order.empty()) {
            for (const RuleHit& hit : result.rule_hits) {
                if (std::find(manifest.rule_order.begin(),
                              manifest.rule_order.end(),
                              hit.rule) == manifest.rule_order.end()) {
                    return fail_execution(make_diag(
                        "pm.rule_unknown",
                        "rule_hit names a rule outside manifest.rule_order"));
                }
            }
        }
        // NodeId lookups are by ID (sparse-safe), never nodes[id - 1].
        for (const action::NodeId produced : result.produced) {
            if (committed_action == nullptr ||
                action::action_node_by_id(*committed_action, produced) ==
                    nullptr) {
                return fail_execution(make_diag(
                    "pm.produced_missing",
                    "produced NodeId does not exist in the committed Action"));
            }
        }

        AnalysisCommitPlan commit_plan;
        commit_plan.invalidate = invalidation;
        commit_plan.publish = result.published_analyses;
        std::vector<PassDiagnostic> store_diagnostics;
        if (!store_.preflight_commit(commit_plan, &store_diagnostics)) {
            return fail_execution(std::move(store_diagnostics));
        }

        execution.report.ok = true;
        // All preflights passed: no-fail commit.
        store_.commit_preflighted(commit_plan);
        if (committed_action != nullptr) {
            state_.action = committed_action;
        }
        state_.revision = next_revision;
        if (is_lower) {
            manager_result.output = std::move(result.next_output);
        }
        execution.committed = true;
        execution.report.ok = true;
        manager_result.executions.push_back(std::move(execution));
    }
    manager_result.ok = true;
    manager_result.revision = state_.revision;
    manager_result.action = state_.action;
    return manager_result;
}

}  // namespace age::engine::codegen
