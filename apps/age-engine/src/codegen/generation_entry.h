// Module 03 M1b-1c: shared generation-entry checks (design §7.1/§7.2).
//
// These are the exact pre-pass checks of the single old generate_function
// entry, extracted so the M1b-1c test-only candidate body and the old product
// entry ran the same implementation; since M1b-2 they are the pre-pass checks
// of the single action-pipeline generate_function:
//   1. out == nullptr -> gen.form_unsupported / function_result;
//   2. entry ABI identity (abi_id/abi.id) and lowering of the base-first
//      U32 host signature -> gen.abi_missing / function_abi;
//   3. caller ABI support contract (shape/layout/cleanup/ret_imm)
//      -> gen.abi_missing / function_abi or gen.layout_mismatch /
//         function_stack_arg / function_ret_imm;
//   4. entry/analysis identity and window binding
//      -> gen.layout_mismatch / function_identity / function_window.
//
// It does not decode, validate whole-function facts, read guest bytes, or
// choose a pass/emitter. merge_generation_validation is the same pure merge of
// entry.abi-derived generic rules with the driver's extra constraints that the
// old generate_function applied before validate_generation_inputs. Both are
// neutral gen sources: no pass/action/out-writer include and no static state.
// M1b-2 made the action pipeline the generate_function implementation and
// deleted the old per-instruction path; this file stays the single entry-check
// implementation.
#pragma once

#include <string>

#include "abi/abi_lowering.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/generation_validation.h"

namespace age::engine::codegen {

struct LeafCodegenResult;  // result.h

// Runs the old entry checks 1-4 in order. On failure returns false and fills
// *diagnostic; on success fills *host_signature and leaves *diagnostic and
// *out untouched.
bool check_generation_entry(const abi::FunctionEntry& entry,
                            const FunctionAnalysis& analysis,
                            LeafCodegenResult* out,
                            abi::HostSignature* host_signature,
                            Diagnostic* diagnostic);

// The exact old merge_generation_validation: forces validation.abi to the
// entry ABI and applies the unconditional entry-derived whole-function,
// return-defs, gpr-definedness and allowed entry live-in rules. The driver's
// extra constraints are preserved.
GenerationValidationInputs merge_generation_validation(
    const abi::FunctionEntry& entry, const GenerationValidationInputs& driver);

// M2: the single ABI register-parameter interpretation. Used by the merge
// above and by the driver when it fills the exposure-only
// CallerAbiObservation. EBP/ESP/NONE are never included; RegPair adds both.
abi::RegSet abi_register_parameter_regs(const abi::GuestAbi& abi);

}  // namespace age::engine::codegen
