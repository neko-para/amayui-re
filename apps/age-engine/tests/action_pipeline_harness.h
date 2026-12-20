// Module 03 M1b-2 test-only harness for the migrated direct fixtures (M8).
//
// These helpers run the product action pipeline (P1 -> P4 -> P3 -> A1 -> P6 ->
// P7, plus the single out::writer) without a FunctionEntry, because the direct
// fixtures historically bypassed the generate_function entry checks and P5
// validation. They call only the single product passes/lowerer/writer; they are
// never part of any product target. Nothing here selects helpers, recomputes
// flags or builds a second emitter.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "age/contracts/types.h"
#include "codegen/action_analysis.h"
#include "codegen/action_call_resolution.h"
#include "codegen/action_cpp_lowering.h"
#include "codegen/action_extract.h"
#include "codegen/action_helper_selection.h"
#include "codegen/action_lowering.h"
#include "codegen/action_lowering_binding.h"
#include "codegen/action_lowering_inputs.h"
#include "codegen/action_plan_binding.h"
#include "codegen/helper_catalog.h"
#include "codegen/out_model.h"
#include "codegen/out_writer.h"
#include "codegen/pass_pipeline.h"
#include "codegen/result.h"
#include "codegen/validator.h"

namespace age::engine::codegen::test_harness {

inline bool build_direct_binding(
    const FunctionAnalysis& analysis, const abi::GuestAbi& abi,
    const abi::HostSignature& host, const std::string& symbol,
    const std::string& fn_name,
    const std::vector<out::CommentLine>& comments,
    FunctionLoweringBinding* out, std::string* error = nullptr) {
    FunctionLoweringBindingConfig config;
    config.symbol = symbol;
    config.function_name = fn_name;
    config.header_comments = comments;
    config.local_registers = {
        static_cast<u8>(Gpr32::Eax), static_cast<u8>(Gpr32::Ecx),
        static_cast<u8>(Gpr32::Edx), static_cast<u8>(Gpr32::Ebx),
        static_cast<u8>(Gpr32::Esi), static_cast<u8>(Gpr32::Edi),
    };
    for (const SavedRestored& saved : analysis.facts.saved_restored) {
        switch (saved.reg) {
            case abi::Reg::EBX:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Ebx));
                break;
            case abi::Reg::ESI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Esi));
                break;
            case abi::Reg::EDI:
                config.saved_slot_registers.push_back(
                    static_cast<u8>(Gpr32::Edi));
                break;
            default:
                break;
        }
    }
    for (const LocalSlotFact& local : analysis.facts.local_slots) {
        LoweringLocalSlot slot;
        slot.ebp_disp = local.ebp_disp;
        slot.width_bits = local.width_bits;
        config.local_slots.push_back(slot);
    }
    return build_function_lowering_binding(abi, host, config, out, error);
}

inline std::shared_ptr<const FunctionAnalysis> share_analysis(
    const FunctionAnalysis& analysis) {
    return std::shared_ptr<const FunctionAnalysis>(
        &analysis, [](const FunctionAnalysis*) {});
}

inline std::shared_ptr<const PlanView> make_empty_plan_view(guest_ea function_ea) {
    return std::make_shared<const PlanView>(make_plan_view(
        function_ea, std::make_shared<const PlanBundle>(PlanBundle{})));
}

// Test-only P1 -> A1 run through the real fixed-order PassManager. The
// returned store snapshot outlives the manager.
struct P1A1Result {
    bool ok = false;
    Revision revision = 0;
    std::shared_ptr<const action::ActionProgram> action;
    std::vector<PassExecution> executions;
    std::vector<PassDiagnostic> diagnostics;
    AnalysisStore analyses;
};

inline P1A1Result run_p1_a1(
    std::shared_ptr<const FunctionAnalysis> analysis,
    Revision machine_revision = 0,
    std::shared_ptr<const PolicySnapshot> policy = nullptr,
    std::shared_ptr<const HelperCatalog> helpers = nullptr) {
    PipelineInputs inputs;
    inputs.machine = std::move(analysis);
    inputs.machine_revision = machine_revision;
    inputs.helpers = helpers != nullptr
                         ? std::move(helpers)
                         : std::make_shared<const HelperCatalog>(
                               make_m1a_helper_catalog());
    inputs.policy = policy != nullptr
                        ? std::move(policy)
                        : std::make_shared<const PolicySnapshot>(
                              PolicySnapshot{});
    inputs.plans = std::make_shared<const PlanView>(PlanView{});
    inputs.initial_revision = 0;
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<P1MachineToActionPass>());
    manager.add_pass(std::make_unique<A1ActionAnalysesPass>());
    PassManagerResult run = manager.run();
    P1A1Result result;
    result.ok = run.ok;
    result.revision = run.revision;
    result.action = std::move(run.action);
    result.executions = std::move(run.executions);
    result.diagnostics = std::move(run.diagnostics);
    result.analyses = manager.analyses();
    return result;
}

// Runs the pre-lowering prefix P1 -> P4 -> P3 (no P5/entry) for direct fixture
// tests that need the post-P3 ActionProgram (e.g. direct lowerer error fields).
inline PassManagerResult run_direct_prefix(
    const FunctionAnalysis& analysis, const FunctionLoweringBinding& binding,
    const PlanBundle& bundle) {
    PipelineInputs inputs;
    inputs.machine = share_analysis(analysis);
    inputs.machine_revision = 0;
    inputs.helpers = std::make_shared<const HelperCatalog>(
        make_m1a_helper_catalog());
    inputs.policy = std::make_shared<const PolicySnapshot>(PolicySnapshot{});
    inputs.plans = std::make_shared<const PlanView>(make_plan_view(
        analysis.function_ea,
        std::make_shared<const PlanBundle>(bundle)));
    inputs.terminal_set = std::make_shared<const P7TerminalSet>(
        make_m1b_terminal_set());
    inputs.binding =
        std::make_shared<const FunctionLoweringBinding>(binding);
    inputs.initial_revision = 0;
    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<P1MachineToActionPass>());
    manager.add_pass(std::make_unique<P4CallResolutionPass>());
    manager.add_pass(std::make_unique<P3PlanBindingPass>());
    return manager.run();
}

// Runs P1 -> P4 -> P3 -> A1 -> P6 -> P7 (no P5/entry) for a direct fixture.
// On success renders through the single out::writer and replaces *out; on
// failure leaves *out untouched, fills *diagnostics when given and returns
// false. *run_out, when given, receives the full manager result.
inline bool run_direct_pipeline(
    const FunctionAnalysis& analysis, const FunctionLoweringBinding& binding,
    const PlanBundle& bundle, LeafCodegenResult* out,
    std::vector<PassDiagnostic>* diagnostics = nullptr,
    PassManagerResult* run_out = nullptr) {
    PipelineInputs inputs;
    inputs.machine = share_analysis(analysis);
    inputs.machine_revision = 0;
    inputs.helpers = std::make_shared<const HelperCatalog>(
        make_m1a_helper_catalog());
    inputs.policy = std::make_shared<const PolicySnapshot>(PolicySnapshot{});
    inputs.plans = std::make_shared<const PlanView>(make_plan_view(
        analysis.function_ea,
        std::make_shared<const PlanBundle>(bundle)));
    inputs.terminal_set = std::make_shared<const P7TerminalSet>(
        make_m1b_terminal_set());
    inputs.binding =
        std::make_shared<const FunctionLoweringBinding>(binding);
    inputs.initial_revision = 0;

    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<P1MachineToActionPass>());
    manager.add_pass(std::make_unique<P4CallResolutionPass>());
    manager.add_pass(std::make_unique<P3PlanBindingPass>());
    manager.add_pass(std::make_unique<A1ActionAnalysesPass>());
    manager.add_pass(std::make_unique<P6HelperSelectionPass>());
    manager.add_pass(std::make_unique<P7CppLoweringPass>());
    PassManagerResult run = manager.run();
    if (run_out != nullptr) {
        *run_out = run;
    }
    if (!run.ok || run.output == nullptr) {
        if (diagnostics != nullptr) {
            *diagnostics = run.diagnostics;
        }
        return false;
    }
    out::RenderedFunction rendered;
    out::WriterError writer_error;
    if (!out::write_function(*run.output, &rendered, &writer_error)) {
        if (diagnostics != nullptr) {
            diagnostics->clear();
            PassDiagnostic diagnostic;
            diagnostic.code = "gen.form_unsupported";
            diagnostic.form = "function_emit";
            diagnostic.reason = "out::writer failed";
            diagnostic.pass = std::string(kPassP7CppLowering);
            diagnostics->push_back(std::move(diagnostic));
        }
        return false;
    }
    LeafCodegenResult result;
    result.symbol = std::move(rendered.symbol);
    result.declaration = std::move(rendered.declaration);
    result.definition = std::move(rendered.definition);
    *out = std::move(result);
    return true;
}

}  // namespace age::engine::codegen::test_harness
