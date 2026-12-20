// Module 03 M4 test-only concrete B3 profile (age_engine_pass).
#include "codegen/b3_test_profile_impl.h"

#include <optional>
#include <string>
#include <utility>

#include "codegen/action_ir.h"
#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {

TestB3Profile::TestB3Profile(B3OwnershipPolicy policy)
    : policy_(std::move(policy)) {
    const BarrierSpec* canonical =
        find_barrier_spec(BarrierId::B3_PrimitiveToComposite);
    if (canonical != nullptr) {
        spec_ = *canonical;
    } else {
        spec_.id = BarrierId::B3_PrimitiveToComposite;
        spec_.name = "B3";
        spec_.scope = Scope::Function;
        spec_.default_owner = Owner::Module03;
    }
    // Derive from canonical B3 and override only the B3 test-side fields.
    spec_.pass_group = {kPassP2IdiomRewrites};
    spec_.domain = InputDomainId::B3_PrimitiveActions;
    spec_.extra_domains.clear();
    spec_.input_domain_rule =
        "P2 pass-input Action nodes (test-only B3 domain)";
    spec_.allowed_modes = {BarrierDomainMode::Full};
    spec_.domain_modes.clear();
    spec_.supports_manager_unaccounted = true;
    spec_.uses_action_outputs = true;
    // supports_not_applicable stays the canonical value: the design's test
    // profile override list does not include it.
}

const BarrierSpec* TestB3Profile::b3_spec() const {
    return &spec_;
}

BarrierId TestB3Profile::barrier_for_b3_domain(InputDomainId domain) const {
    return domain == InputDomainId::B3_PrimitiveActions
               ? BarrierId::B3_PrimitiveToComposite
               : BarrierId::None;
}

bool TestB3Profile::finalize_b3(
    PassReport& pending_report,
    const action::ActionProgram& pass_input_action,
    const action::ActionProgram* pending_next_action,
    const FunctionAnalysis* machine_for_verification,
    std::vector<PassDiagnostic>* diagnostics) const {
    const auto fail = [&](const char* code, std::string reason) {
        if (diagnostics != nullptr) {
            PassDiagnostic diagnostic;
            diagnostic.code = code;
            diagnostic.form = "b3_finalizer";
            diagnostic.reason = std::move(reason);
            diagnostic.function_ea = pass_input_action.function_ea;
            diagnostic.pass = std::string(kPassP2IdiomRewrites);
            diagnostics->push_back(std::move(diagnostic));
        }
        return false;
    };
    if (!pending_report.ok) {
        return fail("b3.finalizer_report_not_ok",
                    "B3 finalizer requires an ok pending report");
    }
    if (pass_input_action.function_ea == 0) {
        return fail("b3.finalizer_input",
                    "B3 finalizer requires a pass-input Action");
    }
    if (pending_next_action != nullptr &&
        pending_next_action->function_ea != pass_input_action.function_ea) {
        return fail("b3.finalizer_next_action",
                    "pending next_action function_ea differs from the "
                    "pass-input Action");
    }
    // Machine is used for test-side verification only, never to compute the
    // ownership/forward target.
    if (machine_for_verification != nullptr &&
        machine_for_verification->function_ea !=
            pass_input_action.function_ea) {
        return fail("b3.finalizer_machine_mismatch",
                    "current Machine function_ea differs from the pass-input "
                    "Action");
    }
    for (CoverageItem& item : pending_report.coverage_items) {
        if (item.barrier != BarrierId::B3_PrimitiveToComposite) {
            continue;
        }
        if (item.disposition != CoverageDisposition::Preserved) {
            continue;
        }
        if (item.forward_to.has_value()) {
            return fail("b3.finalizer_forward_present",
                        "B3 Preserved item already carries forward_to");
        }
        if (item.item.kind != ItemKind::ActionNode ||
            item.item.barrier != BarrierId::B3_PrimitiveToComposite) {
            return fail("b3.finalizer_item_shape",
                        "B3 Preserved item is not an ActionNode item");
        }
        bool found = false;
        for (const action::ActionNode& node : pass_input_action.nodes) {
            for (const SourceRef& source : node.sources) {
                if (source.ea == item.item.source_ea &&
                    item.item.function_ea ==
                        pass_input_action.function_ea) {
                    found = true;
                    break;
                }
            }
            if (found) {
                break;
            }
        }
        if (!found) {
            return fail("b3.finalizer_item_missing",
                        "B3 Preserved item source EA is not in the pass-input "
                        "Action");
        }
        item.forward_to = policy_.b4_items.count(item.item) != 0
                              ? BarrierId::B4_CallSiteAndPlan
                              : BarrierId::B5_ActionToOutput;
    }
    if (pending_next_action != nullptr) {
        for (const CoverageItem& item : pending_report.coverage_items) {
            if (item.barrier != BarrierId::B3_PrimitiveToComposite ||
                item.disposition != CoverageDisposition::Transformed) {
                continue;
            }
            for (const action::NodeId output : item.outputs) {
                if (action::action_node_by_id(*pending_next_action, output) ==
                    nullptr) {
                    return fail("b3.finalizer_output_missing",
                                "B3 Transformed output is not in the pending "
                                "next_action");
                }
            }
        }
    }
    return true;
}

}  // namespace age::engine::codegen
