// Module 03 M1b-1a (second half): P3 PlanBinding candidate pass.
//
// Validates the FramePlan/EhEmitPlan through the single shared validators
// (guest function EA + FunctionAnalysis, never FunctionEntry): P4 runs before
// P3. Plan-bound Action nodes (FrameStructure/AddressOf/plan-bound Opaque/
// source-EA frame or LEA facts) are the B4_PlanBoundActions domain. Only the
// five old-emitter-no-op FrameStructure nodes are ExplicitDrop'd
// (AbiStructuralAbsorbedIntoFramePlan); every other plan-bound node is
// Preserved forward to B5 and is not interpreted/emitted here. Extra plans for
// a function that does not require one are ignored by the shared validators.
#pragma once

#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {

class P3PlanBindingPass final : public Pass {
public:
    PassManifest manifest() const override;
    PassResult run(const PassView& view) override;
};

PassManifest p3_plan_binding_manifest();

}  // namespace age::engine::codegen
