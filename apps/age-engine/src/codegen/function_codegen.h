// Module 03 R3 S2: the single generation entry (function_codegen).
//
// `generate_function` is the only generation entry for the unified 03 path.
// It consumes a 02 FunctionEntry whose GuestAbi is already attached, one
// successful FunctionAnalysis (produced by analyze_function), the call plans
// resolved by call_plan_resolver, and the caller-supplied shared generation
// validation inputs. It never reads guest bytes, never looks up a
// FunctionTable/FunctionExtent/scope/name/target ABI, never calls
// analyze_function/decode/build_cfg/find_by_ea, and never re-implements the
// shared generation validation.
//
// M1b-2 order (fail closed; unique action pipeline):
//   1. entry checks (shared generation_entry): out == nullptr, entry ABI
//      identity/lowering, caller ABI shape/layout/cleanup/ret_imm, entry/
//      analysis identity/window;
//   2. build per-call PlanBundle/PlanView, FunctionValidationInputs (entry +
//      merged validation), FunctionLoweringBinding (M12, abi_ret_imm_bytes),
//      PolicySnapshot, M1b HelperCatalog and M1b TerminalSet v2;
//   3. one PassManager: P1.MachineToAction -> P4.CallResolution ->
//      P3.PlanBinding -> A1.ActionAnalyses -> P5.EffectValidation ->
//      P6.HelperSelection -> P7.CppLowering (the single ActionLowerer). P5
//      is the single validate_generation_inputs/codegen_writes check (its F2a
//      Reg-argument rule consumes A1's ActionAvailability); P7 is the single
//      lowerer and produces out::Function only;
//   4. the single out::writer renders LeafCodegenResult.
//
// The old per-instruction CfgEmitter path is gone. The first manager failure
// is mapped to the old product Diagnostic (schema=1, phase=emit, severity=error,
// code/form/reason/fn_ea/insn_ea/mnemonic); P7/P6 defensive failures get the
// old mnemonic from analysis.insns by insn_ea. The old first-failure order is
// preserved: entry -> P4 call plans -> P3 frame/EH plans -> P5 shared
// validation + codegen writes -> P6 support -> P7 lowering reason (including
// ret imm).
//
// `GenerateInputs.validation` is owned by the caller/driver for extra
// constraints, but the generic rules merged by merge_generation_validation
// cannot be disabled by it.
//
// No signature/declaration/header string is built here.
//
// Failure semantics: on failure *out is left untouched and *diagnostic is
// filled (phase "emit", fn_ea = entry.ea, form/reason/insn_ea); on success
// *out is replaced and *diagnostic is untouched.
#pragma once

#include <span>
#include <string>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/barrier_ledger.h"
#include "codegen/call_plan.h"
#include "codegen/generation_validation.h"
#include "codegen/out_trace.h"
#include "codegen/pass_pipeline.h"

namespace age::engine::threads {
struct FramePlan;
}

namespace age::engine::eh {
struct EhEmitPlan;
}

namespace age::engine::codegen {

struct LeafCodegenResult;

struct GenerateInputs {
    // One plan per analysis.facts.call_sites entry (matched by call_ea).
    std::span<const CallEmitPlan> calls;
    // Required only when the analysis facts need frame materialization /
    // address formation / LEA / indexed/dynamic/ESP-capture frame accesses
    // (S3 fail-closed); null otherwise. Validated, not consumed by the emitter.
    const threads::FramePlan* frame_plan = nullptr;
    // Required only when the analysis facts show EH/GS/node/FS shape (S3
    // fail-closed); null otherwise. Validated, not consumed by the emitter.
    const eh::EhEmitPlan* eh_emit_plan = nullptr;
    // Driver-supplied shared generation validation inputs. generate_function
    // forces validation.abi = &entry.abi and merges the unconditional generic
    // whole-function/return-defs/allowed-live-in/entry-live-in rules before
    // calling validate_generation_inputs exactly once.
    GenerationValidationInputs validation;
    // M3a-2a additive read-only D15 fallback policy (design-03-m3-coverage
    // §3.5). Default/empty = FailClosed. P6 reads/matches/records rules; a
    // non-default policy's revision/id enters the Policy snapshot and thus the
    // P6 plan stamp. M3a-2a never activates Abort/Trap termination output:
    // those rules fail explicitly and produce no result/marker.
    GenerationFallbackPolicy fallback_policy;
};

bool generate_function(const abi::FunctionEntry& entry,
                       const FunctionAnalysis& analysis,
                       const GenerateInputs& inputs, LeafCodegenResult* out,
                       Diagnostic* diagnostic);

// M3a-1 optional observation snapshot for the same single generation run
// (design-03-m3-coverage §4.5). It is filled only through the internal shared
// core; the public generate_function passes nullptr and its behavior/output/
// first failure is unchanged. The snapshot holds the pass executions (with
// declared domains/uncommitted failure items), the per-run ledger copy and the
// unique writer trace. The test-only observer wrapper adds the B6 owner batch
// / writer-failure observation; product code never consumes this type.
struct GenerationObservation {
    bool entry_ok = false;
    bool binding_ok = false;
    bool manager_ok = false;
    bool output_present = false;
    bool writer_attempted = false;
    bool writer_ok = false;
    std::string writer_error_code;
    std::vector<PassExecution> executions;
    BarrierLedger ledger;
    WriterTrace writer_trace;
    std::vector<PassDiagnostic> diagnostics;
};

// Internal shared core used by the public generate_function and the test-only
// observed wrapper (one implementation, one PassManager, one writer call).
// Failure semantics are those of generate_function.
bool run_generation_core(const abi::FunctionEntry& entry,
                         const FunctionAnalysis& analysis,
                         const GenerateInputs& inputs, LeafCodegenResult* out,
                         Diagnostic* diagnostic,
                         GenerationObservation* observation);

}  // namespace age::engine::codegen
