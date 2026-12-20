// Module 03 M1a observer assembly (design-03-m1a-action-ir §2/§7.5).
//
// Test/coverage-only thin entry points: they assemble the real P1 -> A1
// PassManager pipeline and the root diagnostic batch. They never call
// generate_function, never write product results/diagnostics and never alter
// the unique product path. No product file includes this header.
#pragma once

#include <memory>
#include <span>
#include <vector>

#include "codegen/action_ir.h"
#include "codegen/analysis_store.h"
#include "codegen/barrier_ledger.h"
#include "codegen/helper_catalog.h"
#include "codegen/module_data_ir.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

struct ObserveFunctionResult {
    bool ok = false;
    Revision revision = 0;
    std::shared_ptr<const action::ActionProgram> action;
    std::shared_ptr<const ModuleProgram> module;
    std::vector<PassExecution> executions;
    std::vector<PassDiagnostic> diagnostics;
    AnalysisStore analyses;  // immutable-value snapshot of the run's store
};

// Runs P1.MachineToAction -> A1.ActionAnalyses through the real fixed-order
// PassManager. The analysis shared_ptr is borrowed only for this synchronous
// call. Defaults: M1a helper catalog, default policy snapshot, empty plan view
// and empty module program. The B2 domain is declared from the Machine
// snapshot; B2 entries are appended to ledger (or the manager's own ledger
// when ledger == nullptr).
ObserveFunctionResult observe_function_action(
    std::shared_ptr<const FunctionAnalysis> analysis, Revision machine_revision,
    BarrierLedger* ledger,
    std::shared_ptr<const PolicySnapshot> policy = nullptr,
    std::shared_ptr<const HelperCatalog> helpers = nullptr);

// Root observer: builds the canonical B1 root-diagnostic batch from real
// analyze_function results and commits it atomically. It is not a pass, does
// not produce a PassReport, does not call an analyzer and does not enumerate
// instructions. Successful roots never enter the B1 root domain.
bool observe_frontend_root_observations(
    std::span<const RootFrontendObservation> observations,
    BarrierLedger* ledger, std::vector<PassDiagnostic>* diagnostics);

// M3a-1 B0 root observer: builds the canonical B0 root-candidate batch (every
// selected closure root is a FunctionCandidate KnownGap) and commits it
// atomically. It is not a pass, never enumerates code/instruction candidates
// and never fabricates per-item coverage.
bool observe_frontend_candidate_roots(
    std::span<const guest_ea> roots, BarrierLedger* ledger,
    std::vector<PassDiagnostic>* diagnostics);

// M3b-2 frontend inventory observer (test/coverage-only, design §3.6/§5.2).
// It is the ONLY place that turns frontend-native inventory observations plus
// the F1 FrontendReport into coverage items and commits them through the single
// FrontendInventoryBatch owner path. The inventory itself never receives the
// F1 report, never runs the CFG and never produces CfgIr/MachineIr members or
// signed ExplicitDrop/KnownGap/Unaccounted items. CfgIr/MachineIr items are
// assembled here only from a trusted F1 success report
// (analyze_ok && cfg_completed && has_reachable_evidence). Failures map to a
// B1 FunctionObligation Unaccounted reason/owner; unreachable candidates are
// only dropped with that reachable-set evidence. `evidence` is the same
// F0/F1/01/06 native evidence used for the inventory scan (needed for a
// registered handler gap at the function obligation).
struct FrontendInventoryObserverInput {
    guest_ea function_ea = 0;
    bool inventory_ok = false;
    std::vector<FrontendCandidateObservation> observations;
    std::vector<FrontendPolicyEvidence> evidence;
    FrontendReport report;
    bool has_report = false;
};

bool observe_frontend_inventory(
    const FrontendInventoryObserverInput& input, BarrierLedger* ledger,
    std::vector<PassDiagnostic>* diagnostics);

// Batched form of the same observer: it accumulates the same per-domain
// owner batches across inputs and commits each (barrier, domain, unresolved
// owner/reason) group once. Semantics per input are identical; this only
// avoids per-root domain/entry vector rewrites during the real-root probe.
// All inputs are collected/validated before the first commit. Each group
// commit is individually atomic; the many call itself is not a global
// transaction, so a commit-time failure leaves earlier group batches committed
// (the normal path has no such failure).
bool observe_frontend_inventory_many(
    std::span<const FrontendInventoryObserverInput> inputs,
    BarrierLedger* ledger, std::vector<PassDiagnostic>* diagnostics);

}  // namespace age::engine::codegen
