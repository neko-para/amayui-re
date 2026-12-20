// Module 03 M4 test-only P2 IdiomRewrites pass (design-03-m4-idiom §4/§5).
//
// P2 reads only the ActionProgram, the A1 ActionFlagsLiveness /
// ActionAvailability / ActionEffectFacts analyses, the Policy snapshot and
// versions metadata. It never reads Machine/FunctionAnalysis, helpers, plans,
// ABI, ModuleData or output; it never calls an analyzer/resolver/lowerer/writer
// and never matches by EA/name. It reports only Transformed/Preserved for each
// B3 pass-input Action node and never fills forward_to (the test-only B3 owner
// finalizer does, after P2 returns).
#pragma once

#include <string>

#include "codegen/action_analysis.h"
#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {

// Pure ZeroIdiom precondition result. pattern=true means the node matches the
// shared XOR/SUB same-GPR zeroing predicate; reject_reason is empty iff every
// precondition (single source, dead flags, safe effects, projected
// availability) holds. Tests use this to pin per-node Preserved vs fail-closed
// semantics without a second analysis producer.
struct ZeroIdiomMatch {
    bool pattern = false;
    std::string reject_reason;
    bool accepted() const { return pattern && reject_reason.empty(); }
};

ZeroIdiomMatch match_zero_idiom(const action::ActionNode& node,
                                const ActionFlagsLiveness& liveness,
                                const ActionAvailabilityFacts& availability,
                                const ActionEffectFacts& effects,
                                const PolicySnapshot& policy);

class P2IdiomRewritesPass final : public Pass {
public:
    PassManifest manifest() const override;
    PassResult run(const PassView& view) override;
};

PassManifest p2_idiom_rewrites_manifest();

}  // namespace age::engine::codegen
