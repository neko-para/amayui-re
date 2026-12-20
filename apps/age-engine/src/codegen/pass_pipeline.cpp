// Module 03 M1a-2 PassManager / PassView / AnalysisProvider
// (design-03-m1a-action-ir §5.3/§5.4; M-2 preflight + no-fail commit).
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

bool contains_data(const std::vector<DataKind>& kinds, DataKind kind) {
    return std::find(kinds.begin(), kinds.end(), kind) != kinds.end();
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
    if (state.module != nullptr) {
        versions.deps.push_back(
            InputDependency{InputKind::ModuleFacts,
                            UnitId{UnitKind::Module, 0, 0},
                            state.module->revision, PlanIdentity{}});
        for (const ModuleDataObject& object : state.module->data) {
            versions.deps.push_back(
                InputDependency{InputKind::ModuleData,
                                UnitId{UnitKind::DataObject, 0, object.id.value},
                                object.revision, PlanIdentity{}});
        }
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
    // M2 (D-M2-3): CallerAbi is a stamp dependency only when the validation
    // inputs are present; A1-only fixtures therefore keep the M1a stamp.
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
        case InputKind::ModuleFacts:
            satisfied = state.module != nullptr;
            break;
        case InputKind::ModuleData:
            satisfied = state.module != nullptr &&
                        find_module_data(*state.module,
                                         DataId{requirement.unit.id}) != nullptr;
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
            // M2: stamp-only dependency kind; if declared as a requirement it
            // is satisfied by the same validation inputs (H-1).
            satisfied = state.validation != nullptr;
            break;
    }
    // M2 (D-M2-3): an optional requirement may be absent (the accessor then
    // returns null and the pass must handle it explicitly).
    if (requirement.optional) {
        return true;
    }
    return satisfied;
}

Owner manifest_owner(const PassManifest& manifest) {
    if (manifest.owner != Owner::Unknown) {
        return manifest.owner;
    }
    const BarrierSpec* spec = find_barrier_spec(manifest.barrier);
    if (spec != nullptr && spec->default_owner != Owner::Unknown) {
        return spec->default_owner;
    }
    return Owner::Module03;
}

// H5: on any failure after the manager declared the pass input domain, retain
// that domain and expose every declared item as an uncommitted observation.
// Pass-reported items keep their reported disposition (marked uncommitted by
// the execution state); missing declared items become Unaccounted(PassFailed)
// with a concrete owner. The report is unchanged except where the manager
// already staged missing items; the ledger is never mutated.
void stage_uncommitted(PassExecution* execution, Owner owner) {
    if (execution == nullptr || !execution->declared_domain.has_value()) {
        return;
    }
    const InputDomain& domain = *execution->declared_domain;
    std::vector<CoverageItem> items = execution->report.coverage_items;
    for (CoverageItem& item : items) {
        if (item.owner == Owner::Unknown) {
            if (item.drop.has_value()) {
                item.owner = item.drop->owner;
            } else if (item.known_gap.has_value()) {
                item.owner = item.known_gap->owner;
            }
        }
        if (item.owner == Owner::Unknown) {
            item.owner = owner;
        }
    }
    for (const ItemId& domain_item : domain.items) {
        bool present = false;
        for (const CoverageItem& item : items) {
            if (item.item == domain_item) {
                present = true;
                break;
            }
        }
        if (present) {
            continue;
        }
        CoverageItem unaccounted;
        unaccounted.barrier = domain.barrier;
        unaccounted.item = domain_item;
        unaccounted.kind = domain_item.kind;
        unaccounted.disposition = CoverageDisposition::Unaccounted;
        unaccounted.disposer.clear();
        unaccounted.reason = UnaccountedReason::PassFailed;
        unaccounted.owner = owner;
        items.push_back(std::move(unaccounted));
    }
    execution->uncommitted_items = std::move(items);
}

}  // namespace

bool validate_terminal_use(const PassManifest& manifest,
                           const std::vector<CoverageItem>& items,
                           const action::ActionProgram* effective_action,
                           const P7TerminalSet* terminal_set,
                           std::vector<PassDiagnostic>* diagnostics) {
    const auto fail = [&](const char* code, std::string reason) {
        if (diagnostics != nullptr) {
            PassDiagnostic diagnostic;
            diagnostic.code = code;
            diagnostic.form = "pass_commit";
            diagnostic.reason = std::move(reason);
            diagnostic.pass = manifest.id;
            diagnostics->push_back(std::move(diagnostic));
        }
        return false;
    };
    bool any_terminal = !manifest.coverage.terminal_legal.empty();
    for (const CoverageItem& item : items) {
        if (item.terminal_legal) {
            any_terminal = true;
            break;
        }
    }
    if (!any_terminal) {
        return true;  // no terminal use: a terminal set is not required
    }
    if (terminal_set == nullptr) {
        return fail("pm.terminal_set_missing",
                    "terminal use requires a frozen P7TerminalSet");
    }
    if (!manifest.coverage.terminal_set_version.has_value()) {
        return fail("pm.terminal_set_version_missing",
                    "terminal use requires manifest terminal_set_version");
    }
    if (!(*manifest.coverage.terminal_set_version == terminal_set->version)) {
        return fail("pm.terminal_set_mismatch",
                    "manifest terminal_set_version differs from the terminal "
                    "set version");
    }
    const auto legal_kind = [&](action::ActionKind kind) {
        return terminal_set->is_legal_action(kind) &&
               !terminal_set->is_reserved_action(kind);
    };
    const auto manifest_has_kind = [&](action::ActionKind kind) {
        return std::find(manifest.coverage.terminal_legal.begin(),
                         manifest.coverage.terminal_legal.end(),
                         kind) != manifest.coverage.terminal_legal.end();
    };
    for (const action::ActionKind kind : manifest.coverage.terminal_legal) {
        if (!legal_kind(kind)) {
            return fail("pm.terminal_illegal",
                        "manifest terminal_legal kind is not legal in the "
                        "frozen terminal set");
        }
    }
    for (const CoverageItem& item : items) {
        if (!item.terminal_legal) {
            continue;
        }
        switch (item.disposition) {
            case CoverageDisposition::Transformed: {
                for (const action::NodeId output : item.outputs) {
                    const action::ActionNode* node =
                        effective_action != nullptr
                            ? action::action_node_by_id(*effective_action,
                                                        output)
                            : nullptr;
                    if (node == nullptr) {
                        return fail("pm.terminal_illegal",
                                    "terminal Transformed output NodeId does "
                                    "not exist in the Action snapshot");
                    }
                    if (!manifest_has_kind(node->kind) ||
                        !legal_kind(node->kind)) {
                        return fail("pm.terminal_illegal",
                                    "terminal Transformed output kind is not "
                                    "legal in the manifest/terminal set");
                    }
                }
                break;
            }
            case CoverageDisposition::Preserved: {
                if (item.kind != ItemKind::ActionNode) {
                    return fail("pm.terminal_illegal",
                                "terminal Preserved item must be ActionNode");
                }
                if (effective_action == nullptr ||
                    item.item.function_ea != effective_action->function_ea) {
                    return fail("pm.terminal_illegal",
                                "terminal Preserved item has no matching "
                                "Action snapshot/function EA");
                }
                const action::ActionNode* match = nullptr;
                std::size_t matches = 0;
                for (const action::ActionNode& node :
                     effective_action->nodes) {
                    for (const SourceRef& source : node.sources) {
                        if (source.ea == item.item.source_ea) {
                            match = &node;
                            ++matches;
                            break;
                        }
                    }
                }
                if (matches != 1 || match == nullptr) {
                    return fail("pm.terminal_illegal",
                                "terminal Preserved source EA does not resolve "
                                "to a unique Action node");
                }
                if (!manifest_has_kind(match->kind) ||
                    !legal_kind(match->kind)) {
                    return fail("pm.terminal_illegal",
                                "terminal Preserved node kind is not legal in "
                                "the manifest/terminal set");
                }
                break;
            }
            default:
                return fail("pm.terminal_illegal",
                            "terminal_legal item has an unsupported "
                            "disposition");
        }
    }
    return true;
}

bool AnalysisProvider::declared_analysis(AnalysisId id) const {
    if (manifest_ == nullptr) {
        return false;
    }
    return contains_analysis(manifest_->reads_analysis, id);
}

PassView::PassView(const PassManifest& manifest, ReadAudit* audit,
                   const InputVersions& versions, const FunctionAnalysis* machine,
                   const action::ActionProgram* action,
                   const ModuleProgram* module, const PlanView* plans,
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
      module_(module),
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

const ModuleProgram* PassView::module() const {
    if (manifest_ == nullptr || !contains_ir(manifest_->reads_ir, IrKind::Module)) {
        record_undeclared("Module");
        return nullptr;
    }
    return module_;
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
    state_.module = inputs.module != nullptr
                        ? std::move(inputs.module)
                        : std::make_shared<const ModuleProgram>(ModuleProgram{});
    state_.helpers = std::move(inputs.helpers);
    state_.policy = std::move(inputs.policy);
    state_.plans = inputs.plans != nullptr
                       ? std::move(inputs.plans)
                       : std::make_shared<const PlanView>(PlanView{});
    state_.terminal_set = std::move(inputs.terminal_set);
    state_.validation = std::move(inputs.validation);
    state_.binding = std::move(inputs.binding);
    state_.revision = inputs.initial_revision;
    // M4 H-1: test-only initial Action seam. Null keeps the old product path.
    state_.action = std::move(inputs.initial_action);
    // M4 H-4: test-only B3 profile; the product leaves it null.
    b3_test_profile_ = inputs.b3_test_profile;
    ledger_ = inputs.ledger != nullptr ? inputs.ledger : &owned_ledger_;
    if (inputs.ledger == nullptr) {
        owned_ledger_.set_b3_test_profile(b3_test_profile_);
    }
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
    // M4 H-1 test-only initial Action preflight. state_.action is non-null
    // only through PipelineInputs.initial_action (the product starts from an
    // empty state and P1 writes it during run). Validate structure/sources and
    // require a non-zero revision consistent with initial_revision plus the
    // same Machine function identity (L-7).
    if (state_.action != nullptr) {
        action::ActionProgramValidation action_validation;
        if (!action::validate_action_program(*state_.action,
                                             &action_validation)) {
            add_diag("pm.initial_action_invalid",
                     action_validation.code + ": " +
                         action_validation.reason,
                     "");
        }
        if (!action::action_sources_unique(*state_.action)) {
            add_diag("pm.initial_action_invalid",
                     "initial Action source EAs are not globally unique", "");
        }
        if (state_.action->revision == 0 || state_.revision == 0 ||
            state_.action->revision != state_.revision) {
            add_diag("pm.initial_action_revision",
                     "initial_action revision must be non-zero and equal "
                     "initial_revision",
                     "");
        }
        if (state_.machine == nullptr) {
            add_diag("pm.initial_action_machine_missing",
                     "initial_action requires the same Machine snapshot", "");
        } else if (state_.action->function_ea !=
                   state_.machine->function_ea) {
            add_diag("pm.initial_action_machine_mismatch",
                     "initial_action function_ea differs from Machine", "");
        }
    }
    // M4 H-4/L-9: test-only B3 profile/ledger consistency. Both must hold the
    // same profile pointer (or both null for the product default).
    if (b3_test_profile_ != nullptr &&
        b3_test_profile_->b3_spec() == nullptr) {
        add_diag("pipeline.b3_profile_invalid",
                 "B3 test profile has no B3 spec", "");
    }
    if (ledger_->b3_test_profile() != b3_test_profile_) {
        add_diag("pipeline.b3_profile_mismatch",
                 "PassManager and BarrierLedger must hold the same B3 test "
                 "profile",
                 "");
    }
    std::set<PassId> seen_ids;
    std::set<IrKind> available_ir;
    if (state_.machine != nullptr) {
        available_ir.insert(IrKind::Machine);
    }
    if (state_.action != nullptr) {
        available_ir.insert(IrKind::Action);
    }
    if (state_.module != nullptr) {
        available_ir.insert(IrKind::Module);
    }
    std::set<AnalysisId> available_analyses;
    std::set<DataKind> available_data;
    if (state_.module != nullptr) {
        for (const ModuleDataObject& object : state_.module->data) {
            available_data.insert(object.kind);
        }
    }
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
        if (manifest.coverage.barrier != manifest.barrier) {
            add_diag("pipeline.coverage_barrier",
                     "coverage.barrier differs from manifest.barrier",
                     manifest.id);
        }
        if (manifest.barrier == BarrierId::None) {
            if (!manifest.coverage.input_domains.empty()) {
                add_diag("pipeline.coverage_domain",
                         "barrier None cannot declare an input domain",
                         manifest.id);
            }
        } else if (manifest.coverage.input_domains.empty()) {
            add_diag("pipeline.coverage_domain",
                     "coverage barrier requires an input domain", manifest.id);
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
        for (const DataKind kind : manifest.reads_data) {
            if (available_data.count(kind) == 0) {
                add_diag("pipeline.reads_data_unavailable",
                         "reads_data kind is not produced by a predecessor",
                         manifest.id);
            }
        }
        for (const DataKind kind : manifest.produces_data) {
            available_data.insert(kind);
        }
        // L-2 preflight at pipeline validation: a manifest that uses
        // terminal_legal must name a frozen terminal set/version/legal kind.
        std::vector<PassDiagnostic> terminal_diagnostics;
        if (!validate_terminal_use(manifest, {},
                                   state_.action.get(),
                                   state_.terminal_set.get(),
                                   &terminal_diagnostics)) {
            for (PassDiagnostic& diagnostic : terminal_diagnostics) {
                diagnostic.form = "pipeline";
                if (!diagnostic.pass.has_value() ||
                    diagnostic.pass->empty()) {
                    diagnostic.pass = manifest.id;
                }
                diags.push_back(std::move(diagnostic));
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
    manager_result.module = state_.module;
    std::vector<PassDiagnostic> pipeline_diagnostics;
    if (!validate_pipeline(&pipeline_diagnostics)) {
        manager_result.ok = false;
        manager_result.diagnostics = std::move(pipeline_diagnostics);
        return manager_result;
    }

    for (std::size_t index = 0; index < passes_.size(); ++index) {
        const PassManifest& manifest = manifests_[index];
        // H4: domain enumeration uses the pass-input Action snapshot; outputs,
        // produced and terminal kinds use the post-commit Action below.
        const action::ActionProgram* pass_input_action = state_.action.get();
        const InputVersions versions = build_input_versions(state_);
        ReadAudit audit;
        const UnitId scope_unit = analysis_unit(state_, manifest.scope);
        PassView view(manifest, &audit, versions, state_.machine.get(),
                      state_.action.get(), state_.module.get(),
                      state_.plans.get(), state_.helpers.get(),
                      state_.policy.get(), state_.validation.get(),
                      state_.binding.get(), state_.terminal_set.get(),
                      &store_, scope_unit);
        PassExecution execution;
        execution.pass = manifest.id;
        execution.function_ea =
            state_.machine != nullptr ? state_.machine->function_ea : 0;
        execution.report.manifest = manifest;

        auto fail_execution =
            [&](std::vector<PassDiagnostic> diagnostics) -> PassManagerResult {
            execution.committed = false;
            execution.report.ok = false;
            execution.validation_diagnostics = diagnostics;
            for (const PassDiagnostic& diagnostic : diagnostics) {
                execution.report.diagnostics.push_back(diagnostic);
            }
            stage_uncommitted(&execution, manifest_owner(manifest));
            manager_result.ok = false;
            manager_result.revision = state_.revision;
            manager_result.action = state_.action;
            manager_result.module = state_.module;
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

        // M3a-1 H5: enumerate and declare the pass input domain from the
        // pass-input snapshots BEFORE the pass runs. A failing pass keeps this
        // declared domain; missing items become uncommitted Unaccounted.
        if (manifest.barrier != BarrierId::None) {
            if (manifest.coverage.input_domains.size() != 1) {
                return fail_execution(make_diag(
                    "pm.domain_missing",
                    "pass must declare exactly one input domain"));
            }
            const InputDomainId domain_id =
                manifest.coverage.input_domains.front();
            BarrierId expected_barrier = barrier_for_input_domain(domain_id);
            if (b3_test_profile_ != nullptr) {
                const BarrierId mapped =
                    b3_test_profile_->barrier_for_b3_domain(domain_id);
                if (mapped != BarrierId::None) {
                    expected_barrier = mapped;
                }
            }
            const BarrierSpec* spec =
                expected_barrier != BarrierId::None
                    ? find_barrier_spec(expected_barrier)
                    : nullptr;
            if (expected_barrier == BarrierId::B3_PrimitiveToComposite &&
                b3_test_profile_ != nullptr) {
                const BarrierSpec* test_spec =
                    b3_test_profile_->b3_spec();
                if (test_spec != nullptr) {
                    spec = test_spec;
                }
            }
            // M3a-1 L-5: the manager only enumerates the Action barriers
            // (B2/B4/B5, from BarrierSpec.uses_action_outputs). Non-Action
            // barriers (B0/B1/B6/B7) are owner-batch observations, not
            // PassManager passes; a pass declaring one is rejected here.
            if (expected_barrier == BarrierId::None || spec == nullptr ||
                !spec->uses_action_outputs) {
                return fail_execution(make_diag(
                    "pm.domain_unsupported",
                    "manager does not enumerate this input domain"));
            }
            if (manifest.barrier != expected_barrier) {
                return fail_execution(make_diag(
                    "pm.domain_barrier_mismatch",
                    "declared input domain does not belong to the pass "
                    "barrier"));
            }
            InputDomain built_domain;
            built_domain.barrier = expected_barrier;
            built_domain.id = domain_id;
            built_domain.mode = BarrierDomainMode::Full;
            if (domain_id ==
                InputDomainId::B2_FunctionMachineInstructions) {
                if (state_.machine == nullptr) {
                    return fail_execution(make_diag(
                        "pm.domain_machine_missing",
                        "B2 domain requires a Machine snapshot"));
                }
                built_domain.items =
                    enumerate_b2_machine_domain(*state_.machine);
            } else if (domain_id == InputDomainId::B4_CallActions) {
                if (state_.machine == nullptr || pass_input_action == nullptr) {
                    return fail_execution(make_diag(
                        "pm.domain_action_missing",
                        "B4 domain requires Machine and pass-input Action "
                        "snapshots"));
                }
                built_domain.items =
                    enumerate_b4_call_action_domain(*pass_input_action);
            } else if (domain_id == InputDomainId::B4_PlanBoundActions) {
                if (state_.machine == nullptr || pass_input_action == nullptr) {
                    return fail_execution(make_diag(
                        "pm.domain_action_missing",
                        "B4 plan-bound domain requires Machine and pass-input "
                        "Action snapshots"));
                }
                built_domain.items = enumerate_b4_plan_bound_domain(
                    *state_.machine, *pass_input_action);
            } else if (domain_id == InputDomainId::B5_LowerableActions) {
                if (pass_input_action == nullptr) {
                    return fail_execution(make_diag(
                        "pm.domain_action_missing",
                        "B5 domain requires a pass-input Action snapshot"));
                }
                built_domain.items =
                    enumerate_b5_lowerable_domain(*pass_input_action);
            } else if (domain_id == InputDomainId::B3_PrimitiveActions) {
                if (b3_test_profile_ == nullptr) {
                    return fail_execution(make_diag(
                        "pm.domain_unsupported",
                        "B3 domain is only enumerated by a test B3 profile"));
                }
                if (pass_input_action == nullptr) {
                    return fail_execution(make_diag(
                        "pm.domain_action_missing",
                        "B3 domain requires a pass-input Action snapshot"));
                }
                built_domain.items =
                    enumerate_b3_primitive_actions_domain(*pass_input_action);
            } else {
                return fail_execution(make_diag(
                    "pm.domain_unsupported",
                    "manager does not enumerate this input domain"));
            }
            std::sort(built_domain.items.begin(), built_domain.items.end());
            built_domain.items.erase(
                std::unique(built_domain.items.begin(),
                            built_domain.items.end()),
                built_domain.items.end());
            execution.declared_domain = std::move(built_domain);
        }

        PassResult result = passes_[index]->run(view);
        execution.report.rule_hits = result.rule_hits;
        execution.report.produced = result.produced;
        execution.report.drop_decisions = result.drop_decisions;
        execution.report.known_gaps = result.known_gaps;
        execution.report.coverage_items = result.coverage_items;
        execution.report.diagnostics = result.diagnostics;
        execution.report.analysis_reads = audit.analysis_reads;
        for (const DataDelta& delta : result.data_deltas) {
            if (delta.kind == DataUpdateKind::Insert) {
                execution.report.created_data.push_back(delta.id);
            } else {
                execution.report.consumed_data.push_back(delta.id);
            }
        }

        if (!result.ok) {
            execution.committed = false;
            execution.report.ok = false;
            for (const PassDiagnostic& violation : audit.violations) {
                execution.report.diagnostics.push_back(violation);
            }
            execution.validation_diagnostics = audit.violations;
            stage_uncommitted(&execution, manifest_owner(manifest));
            manager_result.ok = false;
            manager_result.revision = state_.revision;
            manager_result.action = state_.action;
            manager_result.module = state_.module;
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
            if (result.changed || result.next_action.has_value() ||
                !result.data_deltas.empty()) {
                return fail_execution(make_diag(
                    "pm.lower_with_action",
                    "a Lower pass must not change/emit Action or data"));
            }
            if (result.next_output == nullptr) {
                return fail_execution(make_diag(
                    "pm.output_missing",
                    "a successful Lower pass must set next_output"));
            }
        }
        if (result.changed && !result.next_action.has_value() &&
            result.data_deltas.empty()) {
            return fail_execution(make_diag(
                "pm.changed_without_output",
                "changed=true requires next_action or data_deltas"));
        }
        if (!result.changed &&
            (result.next_action.has_value() || !result.data_deltas.empty())) {
            return fail_execution(make_diag(
                "pm.output_without_changed",
                "next_action/data_deltas require changed=true"));
        }

        // M4 H-4: test-only B3 owner finalizer. It runs after the P2 run
        // returned success and before coverage/terminal validation and the
        // ledger preflight/commit. It sees only the pass-input Action, the
        // pending (uncommitted) next_action and the current Machine (test-side
        // verification); it may only fill B3 Preserved forward_to. Any other
        // report change fails the pass; no preflight/commit happens.
        if (b3_test_profile_ != nullptr &&
            manifest.barrier == BarrierId::B3_PrimitiveToComposite) {
            PassReport pending;
            pending.manifest = manifest;
            pending.ok = true;
            pending.coverage_items = result.coverage_items;
            pending.drop_decisions = result.drop_decisions;
            pending.known_gaps = result.known_gaps;
            pending.rule_hits = result.rule_hits;
            pending.produced = result.produced;
            pending.diagnostics = result.diagnostics;
            pending.analysis_reads = audit.analysis_reads;
            std::vector<PassDiagnostic> finalizer_diagnostics;
            bool finalize_ok = pass_input_action != nullptr;
            if (!finalize_ok) {
                PassDiagnostic diagnostic;
                diagnostic.code = "pm.b3_finalizer_input";
                diagnostic.form = "pass_commit";
                diagnostic.reason =
                    "B3 finalizer requires a pass-input Action snapshot";
                diagnostic.pass = manifest.id;
                finalizer_diagnostics.push_back(std::move(diagnostic));
            } else {
                const action::ActionProgram* pending_next =
                    result.next_action.has_value()
                        ? &result.next_action.value()
                        : nullptr;
                finalize_ok = b3_test_profile_->finalize_b3(
                    pending, *pass_input_action, pending_next,
                    state_.machine.get(), &finalizer_diagnostics);
            }
            if (!finalize_ok) {
                if (finalizer_diagnostics.empty()) {
                    PassDiagnostic diagnostic;
                    diagnostic.code = "pm.b3_finalizer_failed";
                    diagnostic.form = "pass_commit";
                    diagnostic.reason =
                        "B3 finalizer rejected the pending report";
                    diagnostic.pass = manifest.id;
                    finalizer_diagnostics.push_back(std::move(diagnostic));
                }
                return fail_execution(std::move(finalizer_diagnostics));
            }
            const auto same_diag = [](const PassDiagnostic& a,
                                      const PassDiagnostic& b) {
                return a.code == b.code && a.form == b.form &&
                       a.reason == b.reason &&
                       a.function_ea == b.function_ea &&
                       a.insn_ea == b.insn_ea &&
                       a.mnemonic == b.mnemonic && a.pass == b.pass;
            };
            bool mutation_ok =
                pending.coverage_items.size() ==
                    result.coverage_items.size() &&
                pending.drop_decisions == result.drop_decisions &&
                pending.known_gaps == result.known_gaps &&
                pending.rule_hits == result.rule_hits &&
                pending.produced == result.produced &&
                pending.diagnostics.size() ==
                    result.diagnostics.size();
            if (mutation_ok) {
                for (std::size_t i = 0;
                     i < pending.diagnostics.size(); ++i) {
                    if (!same_diag(pending.diagnostics[i],
                                   result.diagnostics[i])) {
                        mutation_ok = false;
                        break;
                    }
                }
            }
            if (mutation_ok) {
                for (std::size_t i = 0; i < pending.coverage_items.size();
                     ++i) {
                    const CoverageItem& before = result.coverage_items[i];
                    const CoverageItem& after = pending.coverage_items[i];
                    CoverageItem before_cmp = before;
                    CoverageItem after_cmp = after;
                    before_cmp.forward_to.reset();
                    after_cmp.forward_to.reset();
                    if (!(before_cmp == after_cmp)) {
                        mutation_ok = false;
                        break;
                    }
                    if (before.forward_to.has_value()) {
                        if (!(after.forward_to == before.forward_to)) {
                            mutation_ok = false;
                            break;
                        }
                    } else if (after.forward_to.has_value()) {
                        if (after.barrier !=
                                BarrierId::B3_PrimitiveToComposite ||
                            after.disposition !=
                                CoverageDisposition::Preserved) {
                            mutation_ok = false;
                            break;
                        }
                    }
                }
            }
            if (!mutation_ok) {
                return fail_execution(make_diag(
                    "pm.b3_finalizer_mutation",
                    "B3 finalizer changed more than B3 Preserved forward_to"));
            }
            result.coverage_items = std::move(pending.coverage_items);
            result.diagnostics.insert(result.diagnostics.end(),
                                      finalizer_diagnostics.begin(),
                                      finalizer_diagnostics.end());
            execution.report.coverage_items = result.coverage_items;
            execution.report.diagnostics = result.diagnostics;
        }

        const bool action_changes = result.next_action.has_value();
        const bool data_changes = !result.data_deltas.empty();
        const Revision next_revision =
            (action_changes || data_changes) ? state_.revision + 1
                                             : state_.revision;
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

        std::shared_ptr<const ModuleProgram> committed_module;
        if (data_changes) {
            const ModuleProgram base_module =
                state_.module != nullptr ? *state_.module : ModuleProgram{};
            ModuleProgram new_module;
            std::vector<PassDiagnostic> data_diagnostics;
            if (!apply_data_deltas(base_module, result.data_deltas,
                                   manifest.id, next_revision, &new_module,
                                   &data_diagnostics)) {
                return fail_execution(std::move(data_diagnostics));
            }
            committed_module = std::make_shared<const ModuleProgram>(
                std::move(new_module));
        }

        PipelineState post = state_;
        if (committed_action != nullptr) {
            post.action = committed_action;
        }
        if (committed_module != nullptr) {
            post.module = committed_module;
        }
        const InputVersions post_versions = build_input_versions(post);

        std::vector<DependencyKey> invalidation;
        if (action_changes) {
            invalidation.push_back(DependencyKey{
                InputKind::Action,
                UnitId{UnitKind::Function, 0, state_.machine->function_ea},
                PlanKind::None, 0});
        }
        if (data_changes) {
            for (const DataDelta& delta : result.data_deltas) {
                invalidation.push_back(DependencyKey{
                    InputKind::ModuleData,
                    UnitId{UnitKind::DataObject, 0, delta.id.value},
                    PlanKind::None, 0});
            }
            invalidation.push_back(DependencyKey{
                InputKind::ModuleFacts, UnitId{UnitKind::Module, 0, 0},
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

        const action::ActionProgram* effective_action =
            committed_action != nullptr ? committed_action.get()
                                        : state_.action.get();
        // L-4: rule_hits without any declared rule_order is rejected before
        // any store/ledger commit.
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
        for (const CoverageItem& item : result.coverage_items) {
            if (item.disposition != CoverageDisposition::Transformed) {
                continue;
            }
            if (effective_action == nullptr) {
                return fail_execution(make_diag(
                    "pm.coverage_output_without_action",
                    "Transformed coverage output has no Action snapshot"));
            }
            for (const action::NodeId output : item.outputs) {
                if (action::action_node_by_id(*effective_action, output) ==
                    nullptr) {
                    return fail_execution(make_diag(
                        "pm.coverage_output_missing",
                        "Transformed coverage output NodeId does not exist in "
                        "the Action snapshot"));
                }
            }
        }
        // L-2: terminal_legal use is validated against the frozen terminal
        // set (shared helper) before any store/ledger commit.
        std::vector<PassDiagnostic> terminal_diagnostics;
        if (!validate_terminal_use(manifest, result.coverage_items,
                                   effective_action, state_.terminal_set.get(),
                                   &terminal_diagnostics)) {
            return fail_execution(std::move(terminal_diagnostics));
        }

        AnalysisCommitPlan commit_plan;
        commit_plan.invalidate = invalidation;
        commit_plan.publish = result.published_analyses;
        std::vector<PassDiagnostic> store_diagnostics;
        if (!store_.preflight_commit(commit_plan, &store_diagnostics)) {
            return fail_execution(std::move(store_diagnostics));
        }

        const InputDomain* domain_ptr =
            execution.declared_domain.has_value()
                ? &*execution.declared_domain
                : nullptr;

        // Manager-computed Unaccounted: declared-domain items without any pass
        // disposition are staged into the failure report and fail the commit.
        // M3a-1: the missing items are Unaccounted(PassFailed) with a concrete
        // owner; they stay uncommitted (the ledger is never mutated).
        if (domain_ptr != nullptr) {
            bool missing = false;
            for (const ItemId& domain_item : domain_ptr->items) {
                bool covered = false;
                for (const CoverageItem& item : result.coverage_items) {
                    if (item.item == domain_item) {
                        covered = true;
                        break;
                    }
                }
                if (covered) {
                    continue;
                }
                missing = true;
                CoverageItem unaccounted;
                unaccounted.barrier = domain_ptr->barrier;
                unaccounted.item = domain_item;
                unaccounted.kind = domain_item.kind;
                unaccounted.disposition = CoverageDisposition::Unaccounted;
                unaccounted.disposer.clear();
                unaccounted.reason = UnaccountedReason::PassFailed;
                unaccounted.owner = manifest_owner(manifest);
                execution.report.coverage_items.push_back(
                    std::move(unaccounted));
            }
            if (missing) {
                execution.report.ok = false;
                return fail_execution(make_diag(
                    "pm.coverage_missing",
                    "pass left declared input items unaccounted"));
            }
        }

        execution.report.ok = true;
        std::vector<PassDiagnostic> ledger_diagnostics;
        if (!ledger_->preflight_append(execution.report, domain_ptr,
                                       &ledger_diagnostics)) {
            return fail_execution(std::move(ledger_diagnostics));
        }

        // All preflights passed: no-fail commit.
        store_.commit_preflighted(commit_plan);
        if (committed_action != nullptr) {
            state_.action = committed_action;
        }
        if (committed_module != nullptr) {
            state_.module = committed_module;
        }
        state_.revision = next_revision;
        ledger_->append_preflighted(execution.report, domain_ptr);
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
    manager_result.module = state_.module;
    return manager_result;
}

}  // namespace age::engine::codegen
