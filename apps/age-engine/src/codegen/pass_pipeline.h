// Module 03 pass-pipeline shared pass interfaces (design-03-m1a-action-ir §5.3/§5.4).
//
// M1a-1 provides only the pass-interface subset needed by the P1 adapter:
// RuleHit/PassManifest/PassView/PassResult/Pass. The PassManager, ReadAudit,
// AnalysisProvider, PassInput and the full PassResult/PassReport field sets are
// appended by the M1a-2 slice; no manager/store/analysis/ledger state lives
// here yet.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "codegen/action_ir.h"
#include "codegen/barrier_ledger.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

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
    friend bool operator==(const CoverageObligation&, const CoverageObligation&) = default;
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
    friend bool operator==(const PassCoverageContract&, const PassCoverageContract&) = default;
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
    std::vector<AnalysisId> produces_analysis;
    Owner owner = Owner::Unknown;
    // M1a-2 appends reads_data/produces_data/preserves/invalidates/requires.
};

// Minimal M1a-1 view: the P1 adapter reads only the declared Machine snapshot.
// The M1a-2 PassManager adds the declared-snapshot constructor, the other
// read accessors and the ReadAudit violation path; no mutable access is
// exposed here and a null machine() is always an explicit failure to the pass.
class PassView {
public:
    explicit PassView(const FunctionAnalysis* machine = nullptr) : machine_(machine) {}
    const FunctionAnalysis* machine() const { return machine_; }

private:
    const FunctionAnalysis* machine_ = nullptr;
};

// Minimal M1a-1 result shape. M1a-2 appends data_deltas/published_analyses/
// drop_decisions/known_gaps/preserved/produced; P1 only uses these fields.
struct PassResult {
    bool ok = false;
    bool changed = false;
    std::optional<action::ActionProgram> next_action;
    std::vector<CoverageItem> coverage_items;
    std::vector<RuleHit> rule_hits;
    std::vector<PassDiagnostic> diagnostics;
};

class Pass {
public:
    virtual PassManifest manifest() const = 0;
    virtual PassResult run(const PassView& view) = 0;
    virtual ~Pass() = default;
};

}  // namespace age::engine::codegen
