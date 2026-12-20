// Module 03 M1b-1a (second half): immutable plan/validation inputs for the
// P4/P3/P5 passes (design-03-m1b-action-lowering §3.2; M2 design §3.2/§3.4).
//
// PlanBundle is the driver-built snapshot consumed by P4 (call plans), P3
// (frame/EH plans) and P5 (call plans for the F2a Reg-argument validation).
// FunctionValidationInputs is the merged entry+driver validation input for
// P5 and the A1 availability caller-ABI input; its entry pointer is read only
// by P5/A1 and never enters P7. M1b-2 moves this pass data into the product
// generation library (age_engine_gen).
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

// M2 (D-M2-6/M-4): driver/entry-owned read-only observation of the attached
// GuestAbi, built once with the existing abi_register_parameter_regs helper.
// It is exposure only: A1 copies it into CallerAbiAvailability, P5 never reads
// it, and it drives no ABI/this/stack shape rule. Not a selector/validator.
struct CallerAbiObservation {
    bool present = false;                 // driver/entry observed the attached GuestAbi
    abi::RegSet register_parameter_regs;  // abi_register_parameter_regs result
    bool this_at_index0_ecx = false;
    bool this_unused = false;
    bool has_stack_params = false;
    u16 stack_param_count = 0;
};

struct FunctionValidationInputs {
    // P5 only: the entry supplies abi.ret.regs for the generation-side write
    // coverage check (and mirrors the old entry-owned rule); it never enters
    // P7 and P4/P3 never read it. A1 also copies entry identity/allowed
    // entry live-in from `validation` (never re-deriving/merging them).
    const abi::FunctionEntry* entry = nullptr;
    // Already merged from entry+driver. P5 consumes Reg arguments directly from
    // the PlanBundle call plans; there is no pre-bound calls field.
    GenerationValidationInputs validation;
    // M2 mechanism field (D-M2-3/M-3): the product generate_function builds a
    // fresh FunctionValidationInputs per call, so product revision is always
    // 0. No cross-call invalidation/caching is introduced; mechanism tests may
    // inject a revision to verify the CallerAbi stamp shape.
    Revision revision = 0;
    // M2 additive exposure-only observation (D-M2-6/M-4).
    CallerAbiObservation abi_observation;
};

// Build the pass-input PlanView for one synchronous run: identities for the
// bundle's call/frame/EH plans (canonical sorted) and the shared immutable
// bundle. No cross-call caching, no content fingerprint.
PlanView make_plan_view(guest_ea function_ea,
                        std::shared_ptr<const PlanBundle> bundle);

}  // namespace age::engine::codegen
