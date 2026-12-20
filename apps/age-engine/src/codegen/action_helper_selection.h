// Module 03 M1b-1b: P6 HelperSelection candidate pass
// (design-03-m1b-action-lowering §4.5, §6.1/§6.2, H1/P-8/M13/L-7).
//
// Inputs: Machine (only the single legacy support predicate/mnemonic for the
// support gate; never for helper/expression/ABI selection), Action,
// ActionEffectFacts (A1), HelperCatalog, P7TerminalSet v2 and Policy. Output:
// the published ActionLoweringPlan (AnalysisId=5) plus B5 coverage:
//   - support-gate failures -> KnownGap(Unsupported) + support_failure;
//   - Nop with A1 no_effect_proof -> ExplicitDrop(Nop) (the only P6 drop);
//   - terminal-legal + catalog-lowerable -> Preserved(terminal_legal=true)
//     with a Direct/Helper decision from the frozen helper matrix;
//   - everything else -> KnownGap(Unsupported) + Unsupported decision.
// P6 never changes the Action, never writes C++, never emits output and never
// runs P7. It never reads FunctionEntry/FunctionTable/plan/raw bytes.
#pragma once

#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {

class P6HelperSelectionPass final : public Pass {
public:
    PassManifest manifest() const override;
    PassResult run(const PassView& view) override;
};

PassManifest p6_helper_selection_manifest();

}  // namespace age::engine::codegen
