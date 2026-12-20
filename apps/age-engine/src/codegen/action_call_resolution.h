// Module 03 M1b-1a (second half): P4 CallResolution candidate pass.
//
// Consumes only the immutable driver CallEmitPlan (PlanBundle.call_plans) and
// the single shared validate_call_plans; never reads FunctionTable/target ABI/
// FunctionEntry and never calls the resolver. Direct CallSite + legal plan
// become an AbiCall (same NodeId/source EA, effects/inputs/outputs preserved);
// claimed CallArgPush/CallCleanup nodes are removed with a shared-reference
// guard. Non-Direct CallSite, unclaimed CallArgPush/CallCleanup and shared
// nodes are preserved for B5/P6 (unclaimed AddEsp is never dropped, H1).
#pragma once

#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {

class P4CallResolutionPass final : public Pass {
public:
    PassManifest manifest() const override;
    PassResult run(const PassView& view) override;
};

PassManifest p4_call_resolution_manifest();

}  // namespace age::engine::codegen
