// Module 03 M1b-1a (second half): P3 PlanBinding candidate pass.
//
// Validates the FramePlan/EhEmitPlan through the single shared validators
// (guest function EA + FunctionAnalysis, never FunctionEntry): P4 runs before
// P3. The five old-emitter-no-op FrameStructure nodes are removed (absorbed
// into the host frame plan); every other plan-bound node
// (AddressOf/plan-bound Opaque/source-EA frame or LEA facts) is kept for
// later passes and is not interpreted/emitted here. Extra plans for a
// function that does not require one are ignored by the shared validators.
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
