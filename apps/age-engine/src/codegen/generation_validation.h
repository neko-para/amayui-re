// Module 03 R2 S1b: shared generation-input validation over canonical analysis
// facts.
//
// The analyzer records per-instruction flags/local/GPR definedness and
// post-restore use facts in FunctionFacts.insn_definedness and no longer
// rejects those uses itself. This module is the single generation-side check
// that consumes those facts: it reads only FunctionAnalysis (never decodes,
// rebuilds a CFG or reruns dataflow) and returns the first violation in a
// fixed order:
//   1. whole-function constraints via validate_whole_function (using
//      exit_writes_view when supplied, otherwise canonical facts.exit_writes);
//   2. return_defs contains EAX (when requested);
//   3. per CFG instruction, in instruction order:
//        flags missing -> local read missing -> post-restore use -> GPR read
//        missing (when enforce_gpr_definedness is on).
//
// The function only fills `failure` on a violation and never modifies the
// analysis. make_generation_validation_diagnostic maps flags/local/GPR/
// restore/return_defs failures to gen.undef_value_use with a stable form
// category (flags_undefined/local_undefined/gpr_undefined/gpr_after_restore/
// return_defs). Whole-function violations are mapped by the caller/adapter to
// its existing code/form vocabulary; the fallback produced here is not the
// adapter mapping.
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
    // Reuses the shared whole-function constraint vocabulary. The legacy
    // direct-call adapter supplies entry_live_in, exit-writes and
    // stack-arg-mapping constraints here.
    WholeFunctionConstraints whole;
    // Function-level check: every normal return path must define EAX.
    bool require_return_defs_contain_eax = false;
    // Null = canonical facts.exit_writes. A non-null view is used only for the
    // whole-function exit-writes checks; the caller owns that storage.
    const abi::RegSet* exit_writes_view = nullptr;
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
    GprReadAfterRestore,
    GprWriteAfterRestore,
    ReturnDefsMissingEax,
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
    std::int32_t local_disp = 0;
};

// Returns true when the analysis passes every enabled check. On false fills
// `failure` (when non-null) with the first violation and precise instruction
// EA / register / byte offset / mask; on true `failure` is left untouched.
bool validate_generation_inputs(const FunctionAnalysis& analysis,
                                const GenerationValidationInputs& inputs,
                                GenerationValidationFailure* failure);

// Map a flags/local/GPR/restore/return_defs failure to the shared diagnostic
// code gen.undef_value_use, phase "emit", fn_ea = analysis.function_ea and a
// precise insn_ea (function-level failures leave insn_ea empty). WholeFunction
// failures must be mapped by the caller/adapter to its existing code/form.
Diagnostic make_generation_validation_diagnostic(
    const FunctionAnalysis& analysis,
    const GenerationValidationFailure& failure);

// Generation-side derived write set (not ABI evidence, not stored in facts):
// exit_writes union every call_sites[].caller_saved_writes union
// prologue_setup_writes. generate_function (the generation entry) derives and
// uses this full view for a return-register coverage check and contract tests;
// it is never written back to exit_writes/AbiFacts/entry.abi and must not be
// compared with ABI writes. The legacy direct-call adapter does not use it;
// the CfgEmitter does not consume it in R3.
abi::RegSet codegen_writes_from_facts(const FunctionFacts& facts);

}  // namespace age::engine::codegen
