// Module 03 pass-pipeline interfaces (design-03-m1a-action-ir §5.3/§5.4).
//
// M1a-1 provided the P1 adapter subset; M1a-2 appends the full manifest,
// read-audited PassView, AnalysisProvider, PassReport and the fixed-order
// PassManager. Passes receive only a const PassView; the manager owns the
// snapshots, AnalysisStore, revision and ledger. No global/static cache, no
// product/emitter/out dependency.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "codegen/action_ir.h"
#include "codegen/analysis_store.h"
#include "codegen/b3_test_profile.h"
#include "codegen/barrier_ledger.h"
#include "codegen/helper_catalog.h"
#include "codegen/module_data_ir.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

struct FunctionValidationInputs;  // action_lowering_inputs.h
struct FunctionLoweringBinding;   // action_lowering.h

namespace out {
struct Function;  // out_model.h (M1b P-5 output slot, pointer only)
}

enum class RuleOutcome : u8 { Matched, Rejected, Dropped, NoMatch };

struct RuleHit {
    RuleId rule;
    ItemId input;
    RuleOutcome outcome = RuleOutcome::NoMatch;
    std::string reason_code;
    friend bool operator==(const RuleHit&, const RuleHit&) = default;
};

struct IterationSpec {
    IterationKind kind = IterationKind::Once;
    u16 max_iterations = 0;
    friend bool operator==(const IterationSpec&, const IterationSpec&) = default;
};

struct CoverageObligation {
    InputDomainId domain = InputDomainId::None;
    std::vector<ItemKind> kinds;
    friend bool operator==(const CoverageObligation&,
                           const CoverageObligation&) = default;
};

struct PassCoverageContract {
    BarrierId barrier = BarrierId::None;
    std::vector<InputDomainId> input_domains;
    std::vector<CoverageObligation> obligations;
    std::vector<DropReason> allowed_drop_reasons;
    std::vector<GapReason> allowed_gap_reasons;
    DropPolicy drop_policy = DropPolicy::ExplicitDecisionOnly;
    PreservePolicy preserve_policy = PreservePolicy::MustForward;
    std::vector<action::ActionKind> terminal_legal;
    // Optional: required only when terminal_legal is used (manifest set or a
    // terminal_legal item). Manager validates it against the frozen terminal
    // set; no TerminalSet stamp dependency is added by the M1a slice.
    std::optional<TerminalSetVersion> terminal_set_version;
    friend bool operator==(const PassCoverageContract&,
                           const PassCoverageContract&) = default;
};

// Dependency declaration for inputs an accessor may read (Policy/HelperCatalog
// /Plan/ModuleData...). M1a uses this for Policy in A1.
struct RequirementRef {
    InputKind kind = InputKind::Machine;
    UnitId unit;
    Revision revision = 0;
    PlanIdentity plan;
    // M2 additive (D-M2-3): only A1's ValidationInputs requirement uses this.
    // An optional requirement is satisfied when its input is absent; the pass
    // accessor still returns null and the pass must handle that explicitly.
    // All other requirements keep their required semantics.
    bool optional = false;
    friend bool operator==(const RequirementRef&, const RequirementRef&) = default;
};

struct PassManifest {
    PassId id;
    Scope scope = Scope::Function;
    PassKind kind = PassKind::Transform;
    IterationSpec iteration;
    BarrierId barrier = BarrierId::None;
    PassCoverageContract coverage;
    std::vector<RuleId> rule_order;
    std::vector<IrKind> reads_ir;
    std::vector<IrKind> writes_ir;
    std::vector<AnalysisId> reads_analysis;
    std::vector<AnalysisId> produces_analysis;  // H1: manager checks publications
    std::vector<DataKind> reads_data;
    std::vector<DataKind> produces_data;
    std::vector<AnalysisId> preserves;
    std::vector<AnalysisId> invalidates;
    std::vector<RequirementRef> requirements;
    Owner owner = Owner::Unknown;
};

// L-2 shared terminal-use validation (manager + validate_pipeline + tests use
// this single implementation; tests must not copy the rules). Rules:
//  - any manifest terminal_legal kind or terminal_legal item requires a frozen
//    terminal_set, a manifest terminal_set_version equal to its version, every
//    manifest kind legal in the set (not reserved-only);
//  - a terminal_legal Transformed item resolves each output by NodeId
//    (sparse-safe) in effective_action; its node kind must be manifest-legal
//    and terminal-set-legal;
//  - a terminal_legal Preserved item must be ItemKind::ActionNode and resolve
//    to a unique Action node by item.source_ea (same function EA, node sources
//    contain that EA; no NodeId/outputs use); its kind must be legal;
//  - any other terminal_legal disposition fails closed (pm.terminal_illegal);
//  - no terminal use at all never requires a terminal set.
bool validate_terminal_use(const PassManifest& manifest,
                           const std::vector<CoverageItem>& items,
                           const action::ActionProgram* effective_action,
                           const P7TerminalSet* terminal_set,
                           std::vector<PassDiagnostic>* diagnostics);

// Manager-owned audit of declared reads for one pass run.
struct ReadAudit {
    std::vector<PassDiagnostic> violations;
    std::vector<AnalysisId> analysis_reads;
    bool ok() const { return violations.empty(); }
};

// Read-only analysis provider exposed to passes through PassView. get<T>(id,
// expected) requires the declared read, a canonical expected stamp matching
// the manager's current InputVersions (revision/plan/policy), and an exact
// store hit. Miss/mismatch => null (never a "latest entry" shortcut). It never
// mutates the store, never computes lazily and never triggers an analyzer.
class AnalysisProvider {
public:
    template <class T>
    std::shared_ptr<const T> get(AnalysisId id,
                                 const CacheStamp& expected) const {
        if (audit_ != nullptr) {
            audit_->analysis_reads.push_back(id);
        }
        if (!declared_analysis(id)) {
            if (audit_ != nullptr) {
                PassDiagnostic diagnostic;
                diagnostic.code = "read.undeclared_analysis";
                diagnostic.form = "pass_read";
                diagnostic.reason = "pass read an analysis it did not declare";
                diagnostic.pass = manifest_ != nullptr ? manifest_->id : PassId{};
                audit_->violations.push_back(std::move(diagnostic));
            }
            return nullptr;
        }
        CacheStamp canonical = expected;
        std::string error;
        if (!canonicalize(&canonical, &error)) {
            return nullptr;
        }
        if (current_ == nullptr || store_ == nullptr) {
            return nullptr;
        }
        if (canonical.policy != current_->policy) {
            return nullptr;
        }
        for (const InputDependency& dep : canonical.deps) {
            bool found = false;
            for (const InputDependency& cur : current_->deps) {
                if (dependency_key(dep) == dependency_key(cur)) {
                    found = (dep == cur);
                    break;
                }
            }
            if (!found) {
                return nullptr;
            }
        }
        return store_->get<T>(AnalysisIdentity{id, unit_}, canonical);
    }

    const InputVersions& versions() const { return *current_; }

private:
    friend class PassView;
    friend class PassManager;
    AnalysisProvider(AnalysisStore* store, const InputVersions* current,
                     const PassManifest* manifest, UnitId unit,
                     ReadAudit* audit)
        : store_(store),
          current_(current),
          manifest_(manifest),
          unit_(unit),
          audit_(audit) {}

    bool declared_analysis(AnalysisId id) const;

    AnalysisStore* store_ = nullptr;
    const InputVersions* current_ = nullptr;
    const PassManifest* manifest_ = nullptr;
    UnitId unit_;
    ReadAudit* audit_ = nullptr;
};

// Read-only view over the manager's declared snapshots. Constructed only by
// the PassManager; every accessor checks the pass manifest and records an
// undeclared read as a ReadAudit violation (returning null). A pass must treat
// null as an explicit failure, never as an empty success.
class PassView {
public:
    const InputVersions& versions() const { return *versions_; }
    const FunctionAnalysis* machine() const;
    const action::ActionProgram* action() const;
    const ModuleProgram* module() const;
    const PlanView* plans() const;
    const HelperCatalog* helpers() const;
    const PolicySnapshot* policy() const;
    // M1b additive accessors (each guards its manifest requirement).
    const FunctionValidationInputs* validation_inputs() const;
    const FunctionLoweringBinding* lowering_binding() const;
    const P7TerminalSet* terminal_set() const;
    const AnalysisProvider& analyses() const { return provider_; }

private:
    friend class PassManager;
    PassView(const PassManifest& manifest, ReadAudit* audit,
             const InputVersions& versions, const FunctionAnalysis* machine,
             const action::ActionProgram* action, const ModuleProgram* module,
             const PlanView* plans, const HelperCatalog* helpers,
             const PolicySnapshot* policy,
             const FunctionValidationInputs* validation,
             const FunctionLoweringBinding* binding,
             const P7TerminalSet* terminal_set, AnalysisStore* store,
             UnitId unit);
    bool record_undeclared(const char* what) const;

    const PassManifest* manifest_ = nullptr;
    ReadAudit* audit_ = nullptr;
    const InputVersions* versions_ = nullptr;
    const FunctionAnalysis* machine_ = nullptr;
    const action::ActionProgram* action_ = nullptr;
    const ModuleProgram* module_ = nullptr;
    const PlanView* plans_ = nullptr;
    const HelperCatalog* helpers_ = nullptr;
    const PolicySnapshot* policy_ = nullptr;
    const FunctionValidationInputs* validation_ = nullptr;
    const FunctionLoweringBinding* binding_ = nullptr;
    const P7TerminalSet* terminal_set_ = nullptr;
    AnalysisProvider provider_;
};

// M1a PassResult (H8 minimal field subset).
struct PassResult {
    bool ok = false;
    bool changed = false;
    std::optional<action::ActionProgram> next_action;
    // P-5: only a PassKind::Lower pass (unique, last) may set next_output;
    // changed must stay false and no next_action/data_deltas may be set.
    std::shared_ptr<out::Function> next_output;
    std::vector<DataDelta> data_deltas;
    std::vector<AnalysisSubmission> published_analyses;
    std::vector<CoverageItem> coverage_items;
    std::vector<DropDecision> drop_decisions;
    std::vector<KnownGap> known_gaps;
    std::vector<RuleHit> rule_hits;
    std::vector<PassDiagnostic> diagnostics;
    std::vector<AnalysisId> preserved;
    std::vector<action::NodeId> produced;
};

// Manager-generated report for one pass run (committed or failed).
struct PassReport {
    PassManifest manifest;
    bool ok = false;
    std::vector<CoverageItem> coverage_items;
    std::vector<DropDecision> drop_decisions;
    std::vector<KnownGap> known_gaps;
    std::vector<RuleHit> rule_hits;
    std::vector<action::NodeId> produced;
    std::vector<DataId> created_data;
    std::vector<DataId> consumed_data;
    std::vector<PassDiagnostic> diagnostics;
    std::vector<AnalysisId> analysis_reads;  // audited actual reads
};

class Pass {
public:
    virtual PassManifest manifest() const = 0;
    virtual PassResult run(const PassView& view) = 0;
    virtual ~Pass() = default;
};

struct PipelineInputs {
    std::shared_ptr<const FunctionAnalysis> machine;
    Revision machine_revision = 0;
    std::shared_ptr<const ModuleProgram> module;  // may be null/empty
    std::shared_ptr<const HelperCatalog> helpers;
    std::shared_ptr<const PolicySnapshot> policy;
    std::shared_ptr<const PlanView> plans;  // may be null/empty
    std::shared_ptr<const P7TerminalSet> terminal_set;  // may be null
    // M1b additive inputs (P5 validation, P7 binding); may be null when unused.
    std::shared_ptr<const FunctionValidationInputs> validation;
    std::shared_ptr<const FunctionLoweringBinding> binding;
    BarrierLedger* ledger = nullptr;        // borrowed; observer shares per run
    Revision initial_revision = 0;
    // M4 H-1 test-only: stage 2 starts from stage 1's committed Action. The
    // product function_codegen.cpp leaves this null (single-manager product
    // pipeline, P1 first). When set, the initial Action must already be
    // validated/sources-unique, carry a non-zero revision equal to
    // initial_revision, and pair with the same Machine.
    std::shared_ptr<const action::ActionProgram> initial_action;
    // M4 H-4 test-only: inert B3 profile/finalizer. Product leaves this null
    // and keeps the canonical B3 N/A behavior.
    const B3TestProfile* b3_test_profile = nullptr;
};

struct PipelineState {
    std::shared_ptr<const FunctionAnalysis> machine;
    Revision machine_revision = 0;
    std::shared_ptr<const action::ActionProgram> action;
    std::shared_ptr<const ModuleProgram> module;
    std::shared_ptr<const HelperCatalog> helpers;
    std::shared_ptr<const PolicySnapshot> policy;
    std::shared_ptr<const PlanView> plans;
    std::shared_ptr<const P7TerminalSet> terminal_set;
    std::shared_ptr<const FunctionValidationInputs> validation;
    std::shared_ptr<const FunctionLoweringBinding> binding;
    Revision revision = 0;
};

struct PassExecution {
    PassId pass;
    // M3a-1 additive: function identity of the pass run (0 when unknown). Used
    // by the test-only sidecar to attribute empty-domain/owner-batch failures
    // to their root without changing any product value.
    guest_ea function_ea = 0;
    bool committed = false;
    PassReport report;
    std::vector<PassDiagnostic> validation_diagnostics;
    // M3a-1 (H5): manager-declared input domain and the uncommitted failure
    // observation. The manager enumerates the domain from the pass-input
    // snapshot before the pass runs; a failed pass keeps its declared domain
    // and marks every declared item uncommitted (missing items as
    // Unaccounted(PassFailed) with the manifest/owner, never Unknown). Failure
    // reports still never write ledger dispositions.
    std::optional<InputDomain> declared_domain;
    std::vector<CoverageItem> uncommitted_items;
};

struct PassManagerResult {
    bool ok = false;
    Revision revision = 0;
    std::vector<PassExecution> executions;
    std::vector<PassDiagnostic> diagnostics;
    std::shared_ptr<const action::ActionProgram> action;
    std::shared_ptr<const ModuleProgram> module;
    // P-5: set only by a successful terminal PassKind::Lower pass; never set on
    // any failure.
    std::shared_ptr<const out::Function> output;
};

// Fixed-order, single-threaded pass manager. Preflights every commit
// (preserved/published/expected post versions/store/ledger) before any
// state/store/ledger/revision mutation.
class PassManager {
public:
    explicit PassManager(PipelineInputs inputs);
    bool add_pass(std::unique_ptr<Pass> pass);
    bool validate_pipeline(std::vector<PassDiagnostic>* diagnostics) const;
    PassManagerResult run();
    const AnalysisStore& analyses() const { return store_; }
    const BarrierLedger& ledger() const {
        return ledger_ != nullptr ? *ledger_ : owned_ledger_;
    }

private:
    std::vector<std::unique_ptr<Pass>> passes_;
    std::vector<PassManifest> manifests_;
    PipelineState state_;
    AnalysisStore store_;
    BarrierLedger owned_ledger_;
    BarrierLedger* ledger_ = nullptr;
    const B3TestProfile* b3_test_profile_ = nullptr;
};

}  // namespace age::engine::codegen
