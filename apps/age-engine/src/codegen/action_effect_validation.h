// Module 03 M1b-1a (second half) + M2: P5 EffectValidation pass.
//
// The single validate_generation_inputs call (strictly once, steps 1-3), then
// the M2 F2a Reg-argument rule consuming A1's ActionAvailability and the
// PlanBundle call plans directly, then the single generation-side
// codegen_writes return-register coverage check. P5 declares
// reads_analysis={ActionAvailability}; it does not declare Policy, does not
// read the caller ABI observation/frame exposure fields, and does not build a
// second validation/analyzer.
#pragma once

#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {

class P5EffectValidationPass final : public Pass {
public:
    PassManifest manifest() const override;
    PassResult run(const PassView& view) override;
};

PassManifest p5_effect_validation_manifest();

}  // namespace age::engine::codegen
