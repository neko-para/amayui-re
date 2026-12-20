// Module 03 M1b-1a (second half): PlanBundle -> PlanView identity builder.
#include "codegen/action_lowering_inputs.h"

#include <algorithm>
#include <utility>

namespace age::engine::codegen {

PlanView make_plan_view(guest_ea function_ea,
                        std::shared_ptr<const PlanBundle> bundle) {
    PlanView view;
    view.bundle = std::move(bundle);
    if (view.bundle == nullptr) {
        return view;
    }
    const PlanBundle& plans = *view.bundle;
    view.revision = plans.revision;
    view.identities.push_back(PlanIdentity{PlanKind::CallPlan, function_ea,
                                           plans.call_plans_revision});
    if (plans.frame_plan.has_value()) {
        view.identities.push_back(
            PlanIdentity{PlanKind::FramePlan, plans.frame_plan->function_ea,
                         plans.frame_plan_revision});
    }
    if (plans.eh_emit_plan.has_value()) {
        view.identities.push_back(
            PlanIdentity{PlanKind::EhEmitPlan,
                         plans.eh_emit_plan->function_entry_ea,
                         plans.eh_plan_revision});
    }
    std::sort(view.identities.begin(), view.identities.end());
    return view;
}

}  // namespace age::engine::codegen
