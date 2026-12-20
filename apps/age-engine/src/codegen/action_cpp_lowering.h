// Module 03 M1b-1b: P7 CppLowering candidate pass (design §4.6).
//
// Thin pass adapter around the pure ActionLowerer: it gates the P7 inputs
// (support_failure first, flags view, plan/terminal/catalog versions, binding,
// decision coverage, per-node source/live_after) and produces the out::Function
// in PassResult.next_output. It never reads Machine content (Machine only
// appears in the expected {Machine,Policy}/{Action,Machine,HelperCatalog,Policy}
// stamps built from view.versions() metadata), never reads plan/validation
// content, never calls view.helpers() to re-select helpers and never calls the
// old per-instruction path are retired; M1b-2 makes this the product lowerer.
#pragma once

#include "codegen/action_lowering.h"
#include "codegen/pass_pipeline.h"

namespace age::engine::codegen {

class P7CppLoweringPass final : public Pass {
public:
    PassManifest manifest() const override;
    PassResult run(const PassView& view) override;
};

PassManifest p7_cpp_lowering_manifest();

// Single old-map_emit_error-compatible mapping (code/form/reason/fn_ea/
// insn_ea/mnemonic). P7 uses it for emitter-style failures; generate_function
// fills mnemonic from analysis.insns by insn_ea in M1b-2 and maps the manager's
// first PassDiagnostic with the same fields.
PassDiagnostic lowering_error_to_pass_diagnostic(const LoweringError& error,
                                                 guest_ea function_ea,
                                                 const PassId& pass);

}  // namespace age::engine::codegen
