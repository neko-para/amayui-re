// Module 03 P1 MachineToAction (design-03-m1a-action-ir §4).
//
// Total extraction over the single FunctionAnalysis: every F1-accepted
// instruction produces exactly one ActionNode (typed action or Opaque with a
// structured reason). P1 never re-decodes, re-classifies, re-runs dataflow,
// calls the analyzer/generator or selects ABI/helper/emitter behavior.
#pragma once

#include <string>
#include <vector>

#include "codegen/action_ir.h"
#include "codegen/barrier_ledger.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

struct P1ExtractionResult {
    bool ok = false;
    bool changed = true;  // success always produces a new ActionProgram
    action::ActionProgram program;             // empty/undefined when !ok
    std::vector<CoverageItem> coverage_items;  // one B2 Transformed per input
    std::vector<RuleHit> rule_hits;            // one per input, rule/instruction order
    std::vector<PassDiagnostic> diagnostics;   // internal invariant failures only
};

P1ExtractionResult extract_actions_m1a(const FunctionAnalysis& analysis);

// Pass adapter: run() calls extract_actions_m1a exactly once and maps the
// extraction result 1:1; it never re-extracts or recomputes rule_hits.
class P1MachineToActionPass final : public Pass {
public:
    PassManifest manifest() const override;
    PassResult run(const PassView& view) override;
};

PassManifest p1_machine_to_action_manifest();

}  // namespace age::engine::codegen
