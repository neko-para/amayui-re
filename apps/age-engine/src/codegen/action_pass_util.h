// M1b-1a (second half) tiny pass-diagnostic mapping helper. This is not a
// validator: it only copies the shared Diagnostic fields into the pass-layer
// PassDiagnostic (including the additive mnemonic) for P4/P3/P5 failures.
#pragma once

#include <utility>

#include "age/contracts/diagnostic.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen {

inline PassDiagnostic pass_diagnostic_from_generation(const Diagnostic& source,
                                                      const PassId& pass) {
    PassDiagnostic diagnostic;
    diagnostic.code = source.code;
    diagnostic.form = source.form.value_or("");
    diagnostic.reason = source.reason;
    diagnostic.function_ea = source.fn_ea;
    diagnostic.insn_ea = source.insn_ea;
    diagnostic.mnemonic = source.mnemonic;
    diagnostic.pass = pass;
    return diagnostic;
}

}  // namespace age::engine::codegen
