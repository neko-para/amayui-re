// Module 03 R2 S1b: shared generation-input validation over canonical analysis
// facts.
//
// The analyzer records per-instruction flags/local/GPR definedness and
// post-restore use facts in FunctionFacts.insn_definedness and no longer
// rejects those uses itself. This module is the single generation-side check
// that consumes those facts: it reads only FunctionAnalysis (never decodes,
// rebuilds a CFG or reruns dataflow) and returns the first violation in a
// fixed order:
//   1. whole-function constraints via validate_whole_function over canonical
//      facts.exit_writes;
//   2. return_defs contains EAX (when requested);
//   3. per CFG instruction, in instruction order:
//        flags missing -> local read missing -> post-restore use -> GPR read
//        clobbered by an earlier call -> GPR read missing (when
//        enforce_gpr_definedness is on).
//
// M2 (D-M2-4): the former step 4 (F2a call-plan Reg-argument validation) moved
// to P5, which consumes A1's ActionAvailability and the PlanBundle call plans
// directly. This header no longer knows call plans; the shared failure kind
// and diagnostic mapping are retained for P5.
//
// The function only fills `failure` on a violation and never modifies the
// analysis. make_generation_validation_diagnostic maps flags/local/GPR/
// restore/return_defs failures to gen.undef_value_use with a stable form
// category (flags_undefined/local_undefined/gpr_undefined/gpr_clobbered/
// gpr_after_restore/return_defs). Whole-function violations are mapped by the caller (the
// generation entry) to its own code/form vocabulary; the fallback produced
// here is not that mapping.
#pragma once

#include <cstdint>
#include <string>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/validator.h"

namespace age::engine::codegen {

struct GenerationValidationInputs {
    // Null when the caller has no ABI to check against (whole ABI checks that
    // need an ABI are skipped by validate_whole_function, matching its
    // existing contract).
    const abi::GuestAbi* abi = nullptr;
    // Reuses the shared whole-function constraint vocabulary. The generation
    // driver may supply extra whole-function constraints here; whole-function
    // exit-writes checks always use canonical facts.exit_writes.
    WholeFunctionConstraints whole;
    // Function-level check: every normal return path must define EAX.
    bool require_return_defs_contain_eax = false;
    // When true, a missing GPR read byte is a violation unless the register is
    // covered by allowed_entry_live_in. When false, GPR missing bytes are
    // ignored (flags/local/post-restore are still checked).
    bool enforce_gpr_definedness = true;
    // Registers whose incoming bytes may be read before a definition (for
    // example ABI register parameters). The caller derives this from the ABI;
    // EBP/ESP are never allowed by this set (they are ignored here).
    abi::RegSet allowed_entry_live_in;
};

enum class GenerationValidationFailureKind : u8 {
    None,
    WholeFunction,
    FlagsReadBeforeWrite,
    LocalReadBeforeWrite,
    GprReadBeforeWrite,
    GprReadClobbered,
    GprReadAfterRestore,
    GprWriteAfterRestore,
    ReturnDefsMissingEax,
    CallArgReadBeforeWrite,
};

struct GenerationValidationFailure {
    GenerationValidationFailureKind kind = GenerationValidationFailureKind::None;
    guest_ea fn_ea = 0;
    guest_ea insn_ea = 0;  // 0 = function-level failure
    WholeFunctionViolation whole;
    FlagsMask flags_missing = 0;
    abi::Reg reg = abi::Reg::NONE;
    u8 byte_offset = 0;
    u8 missing_mask = 0;  // GPR byte missing / local missing mask
    u8 clobbered_mask = 0;  // call-clobbered bytes of the used GPR
    std::int32_t local_disp = 0;
};

// Returns true when the analysis passes every enabled check. On false fills
// `failure` (when non-null) with the first violation and precise instruction
// EA / register / byte offset / mask; on true `failure` is left untouched.
bool validate_generation_inputs(const FunctionAnalysis& analysis,
                                const GenerationValidationInputs& inputs,
                                GenerationValidationFailure* failure);

// Shared missing-entry-byte allowance predicate (M-6): the single exported
// definition used by validate_generation_inputs step 3 and P5's F2a rule.
// Returns false for NONE/EBP/ESP and otherwise whether `allowed` contains
// `reg`. This is a validation pure function, not a P6/out codegen helper.
bool gpr_missing_allowed(const abi::RegSet& allowed, abi::Reg reg);

// Map a flags/local/GPR/restore/return_defs failure to the shared diagnostic
// code gen.undef_value_use, phase "emit", fn_ea = analysis.function_ea and a
// precise insn_ea (function-level failures leave insn_ea empty). WholeFunction
// failures must be mapped by the caller (the generation entry) to its own
// code/form.
Diagnostic make_generation_validation_diagnostic(
    const FunctionAnalysis& analysis,
    const GenerationValidationFailure& failure);

// Generation-side derived write set (not ABI evidence, not stored in facts):
// exit_writes union every call_sites[].caller_saved_writes union
// prologue_setup_writes. generate_function (the generation entry) derives and
// uses this full view for a return-register coverage check and contract tests;
// it is never written back to exit_writes/AbiFacts/entry.abi and must not be
// compared with ABI writes. The CfgEmitter does not consume it.
abi::RegSet codegen_writes_from_facts(const FunctionFacts& facts);

}  // namespace age::engine::codegen
