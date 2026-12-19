// Shared Diagnostic construction/failure helpers for the generation path.
//
// Single inline implementation used by function_codegen and the shared
// function validators, so every diagnostic keeps the same shape (schema 1,
// phase "emit", severity "error") without a second factory.
#pragma once

#include <optional>
#include <string>
#include <utility>

#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"

namespace age::engine::codegen::detail {

inline Diagnostic make_diag(const char* code, std::string form,
                            std::string reason, guest_ea fn_ea,
                            std::optional<guest_ea> insn_ea,
                            std::optional<std::string> mnemonic) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "emit";
    diagnostic.code = code;
    diagnostic.severity = "error";
    diagnostic.fn_ea = fn_ea;
    diagnostic.insn_ea = insn_ea;
    if (mnemonic.has_value() && !mnemonic->empty()) {
        diagnostic.mnemonic = std::move(mnemonic);
    }
    if (!form.empty()) {
        diagnostic.form = std::move(form);
    }
    diagnostic.reason = std::move(reason);
    return diagnostic;
}

inline bool fail(Diagnostic* diagnostic, Diagnostic value) {
    if (diagnostic != nullptr) {
        *diagnostic = std::move(value);
    }
    return false;
}

}  // namespace age::engine::codegen::detail
