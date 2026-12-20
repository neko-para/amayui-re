// Module 03 M1b-1a (second half): P5 EffectValidation candidate pass.
//
// The single validate_generation_inputs call (strictly once) plus the
// generation-side codegen_writes return-register coverage check. P5 binds
// validation.calls locally from the immutable PlanBundle call plans for the
// duration of the call (M4; no dangling span) and retains the FunctionEntry
// rule for abi.ret.regs. It never reads Action/A1 ActionAvailability and does
// not build a second validation/analyzer.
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
