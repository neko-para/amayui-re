// Unified Constraint Dataflow (v2.1) - Bidirectional monotone solver.
//
// Implements the stratified two-pass global immutable data axiom (design.md §3.2):
//   - Pass 1: readonly PE slots only + complete written_global_slots collection
//             (Store(Top, ...) never injects Any into written_global_slots).
//   - Pass 2: inject unwritten .data Const / bounded StridedRange slots; on any
//             newly discovered Store hitting an injected .data slot, retract it
//             and cleanly re-run Pass 2 from the Pass 1 baseline snapshot.
//   - Post-fixpoint read-only pass: emits all 9 diagnostic codes deterministically.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "dataflow/unified_constraint.h"

namespace age::engine::dataflow::unified {

enum class DiagnosticCode : u8 {
    FnPtrArithmetic = 0,
    StridedPtrLoop,
    IndexedAccessUnknown,
    AbiConflict,
    MutableGlobalSlot,
    MissingPromotedRegArg,
    PtrSetOverflow,
    TargetsOverflow,
    RoundLimitReached,
};

const char* diagnostic_code_name(DiagnosticCode code) noexcept;

struct Diagnostic {
    DiagnosticCode code = DiagnosticCode::RoundLimitReached;
    guest_ea func_ea = 0;
    guest_ea ea = 0;
    std::string region;
    std::string offset;
    std::string detail;
};

struct CallSiteAbiResult {
    guest_ea site_ea = 0;
    guest_ea func_ea = 0;
    std::string target_kind;
    VarId target_var = kInvalidVar;
    std::vector<guest_ea> targets;
    AbiSummary abi;
    emit::RecordSource source = emit::RecordSource::Auto;
};

struct SolverResult {
    std::vector<AbstractValue> var_vals;
    std::vector<Demand> var_dems;
    std::map<RegionId, RegionStorage> regions;
    std::map<guest_ea, AbiSummary> func_abis;
    std::map<guest_ea, ReturnSummary> return_summaries;
    std::vector<AccessOffset> written_global_slots;
    std::set<std::int64_t> retracted_global_slots;
    std::vector<CallSiteAbiResult> call_sites;
    std::vector<Diagnostic> diagnostics;
    bool converged = false;
    std::size_t pass1_iters = 0;
    std::size_t pass2_rounds = 0;
    std::size_t pass2_iters = 0;
};

// Phase 1.5: pre-solve static parameterized return summary inference.
std::map<guest_ea, ReturnSummary> compute_return_summaries(
    const UnifiedProgram& program,
    const SolverConfig& cfg = {});

SolverResult solve_unified(const UnifiedProgram& program,
                           const GlobalMemoryOracle& oracle,
                           const SolverConfig& cfg = {});

}  // namespace age::engine::dataflow::unified
