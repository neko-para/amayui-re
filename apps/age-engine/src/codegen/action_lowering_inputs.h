// Module 03 M1b-1a (second half): immutable plan/validation inputs for the
// P4/P3/P5 candidate passes (design-03-m1b-action-lowering §3.2).
//
// PlanBundle is the driver-built snapshot consumed by P4 (call plans), P3
// (frame/EH plans) and P5 (call plans for the F2a Reg-argument validation).
// FunctionValidationInputs is the merged entry+driver validation input for P5;
// its entry pointer is read only by P5 and never enters P7. M1b-2 moves this
// pass data into the product generation library (age_engine_gen).
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "codegen/call_plan.h"
#include "codegen/generation_validation.h"
#include "codegen/pass_types.h"
#include "eh/eh_emit_plan.h"
#include "threads/frame_plan.h"

namespace age::engine::codegen {

struct PlanBundle {
    Revision revision = 0;
    std::vector<CallEmitPlan> call_plans;
    std::optional<threads::FramePlan> frame_plan;
    std::optional<eh::EhEmitPlan> eh_emit_plan;
    Revision call_plans_revision = 0;
    Revision frame_plan_revision = 0;
    Revision eh_plan_revision = 0;
};

struct FunctionValidationInputs {
    // P5 only: the entry supplies abi.ret.regs for the generation-side write
    // coverage check (and mirrors the old entry-owned rule); it never enters
    // P7 and P4/P3 never read it.
    const abi::FunctionEntry* entry = nullptr;
    // Already merged from entry+driver. P5 binds validation.calls locally from
    // the PlanBundle call plans (never pre-bound in this value).
    GenerationValidationInputs validation;
};

// Build the pass-input PlanView for one synchronous run: identities for the
// bundle's call/frame/EH plans (canonical sorted) and the shared immutable
// bundle. No cross-call caching, no content fingerprint.
PlanView make_plan_view(guest_ea function_ea,
                        std::shared_ptr<const PlanBundle> bundle);

}  // namespace age::engine::codegen
