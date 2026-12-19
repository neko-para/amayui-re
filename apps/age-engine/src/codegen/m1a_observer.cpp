// Module 03 M1a observer assembly (design-03-m1a-action-ir §2/§7.5).
#include "codegen/m1a_observer.h"

#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "codegen/action_analysis.h"
#include "codegen/action_extract.h"

namespace age::engine::codegen {

ObserveFunctionResult observe_function_action(
    std::shared_ptr<const FunctionAnalysis> analysis, Revision machine_revision,
    BarrierLedger* ledger, std::shared_ptr<const PolicySnapshot> policy,
    std::shared_ptr<const HelperCatalog> helpers) {
    PipelineInputs inputs;
    inputs.machine = std::move(analysis);
    inputs.machine_revision = machine_revision;
    inputs.module = std::make_shared<const ModuleProgram>(ModuleProgram{});
    inputs.helpers = helpers != nullptr
                         ? std::move(helpers)
                         : std::make_shared<const HelperCatalog>(
                               make_m1a_helper_catalog());
    if (policy != nullptr) {
        inputs.policy = std::move(policy);
    } else {
        inputs.policy =
            std::make_shared<const PolicySnapshot>(PolicySnapshot{});
    }
    inputs.plans = std::make_shared<const PlanView>(PlanView{});
    inputs.ledger = ledger;
    inputs.initial_revision = 0;

    PassManager manager(std::move(inputs));
    manager.add_pass(std::make_unique<P1MachineToActionPass>());
    manager.add_pass(std::make_unique<A1ActionAnalysesPass>());
    PassManagerResult run = manager.run();

    ObserveFunctionResult result;
    result.ok = run.ok;
    result.revision = run.revision;
    result.action = std::move(run.action);
    result.module = std::move(run.module);
    result.executions = std::move(run.executions);
    result.diagnostics = std::move(run.diagnostics);
    result.analyses = manager.analyses();
    return result;
}

bool observe_frontend_root_observations(
    std::span<const RootFrontendObservation> observations,
    BarrierLedger* ledger, std::vector<PassDiagnostic>* diagnostics) {
    if (ledger == nullptr) {
        if (diagnostics != nullptr) {
            PassDiagnostic diagnostic;
            diagnostic.code = "m1a.root_ledger_missing";
            diagnostic.form = "m1a_observer";
            diagnostic.reason = "root observer requires a BarrierLedger";
            diagnostics->push_back(std::move(diagnostic));
        }
        return false;
    }
    const RootDiagnosticBatch batch =
        make_frontend_inventory_batch(observations);
    return ledger->commit_root_diagnostic_batch(batch, diagnostics);
}

}  // namespace age::engine::codegen
