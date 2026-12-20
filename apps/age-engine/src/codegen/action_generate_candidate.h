// Module 03 M1b-1c: test-only lower_via_action candidate driver body.
//
// This is the complete future generate_function body (design §7.1/§7.2):
// shared entry checks -> PlanBundle / FunctionValidationInputs / lowering
// binding / policy / helper catalog / M1b terminal set -> one PassManager
// running P1 -> P4 -> P3 -> P5 -> A1 -> P6 -> P7 -> the single out::writer.
//
// It is compiled only into age_engine_pass while the product still uses the
// single old CfgEmitter. It is not a second emitter/writer/validator: it calls
// the same shared entry checks, validators, passes, lowerer and out::writer
// that the future product entry will use. M1b-2 makes this the implementation
// of generate_function and deletes the old per-instruction path; do not create
// another adapter.
//
// Failure semantics match the old generate_function: on failure *out is
// untouched and *diagnostic is filled (with the old code/form/reason/fn_ea/
// insn_ea/mnemonic); on success *out is replaced and *diagnostic untouched.
#pragma once

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "codegen/function_codegen.h"

namespace age::engine::codegen {

// Runs the full Action pipeline for one analyzed function and renders the
// final LeafCodegenResult through the single out::writer. Test-only in M1b-1c.
bool lower_via_action(const abi::FunctionEntry& entry,
                      const FunctionAnalysis& analysis,
                      const GenerateInputs& inputs, LeafCodegenResult* out,
                      Diagnostic* diagnostic);

}  // namespace age::engine::codegen
