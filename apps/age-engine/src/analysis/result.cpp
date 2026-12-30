// Module 03: shared neutral result types and diagnostic codes.
//
// `diagnostic_from_decode_error` is the decode-failure -> shared Diagnostic
// mapping used by cfg.cpp and the retained codegen decode probe. Its body was
// moved verbatim from the legacy classifier in R4a-1 so the legacy classifier
// implementation could be deleted without breaking the main path.
#include "analysis/result.h"
#include "analysis/emit_util.h"

#include <array>
#include <cstdio>
#include <string>
#include <utility>

namespace age::engine::codegen {
namespace {

std::string hex_bytes(const std::array<u8, kMaxInstructionLength>& bytes,
                      u8 count) {
    std::string text;
    text.reserve(static_cast<std::size_t>(count) * 3);
    for (u8 i = 0; i < count && i < kMaxInstructionLength; ++i) {
        char buffer[4];
        std::snprintf(buffer, sizeof(buffer), "%02X", bytes[i]);
        if (i != 0) {
            text.push_back(' ');
        }
        text += buffer;
    }
    return text;
}

Diagnostic base_diagnostic(std::string module, std::optional<guest_ea> fn_ea,
                           guest_ea insn_ea) {
    Diagnostic diagnostic;
    diagnostic.schema_version = 1;
    diagnostic.phase = "analyze";
    diagnostic.severity = "error";
    diagnostic.module = std::move(module);
    diagnostic.fn_ea = fn_ea;
    diagnostic.insn_ea = insn_ea;
    return diagnostic;
}

}  // namespace

Diagnostic diagnostic_from_decode_error(const DecodeError& error,
                                        std::string module,
                                        std::optional<guest_ea> fn_ea) {
    Diagnostic diagnostic =
        base_diagnostic(std::move(module), fn_ea, error.ea);
    if (error.kind == DecodeErrorKind::BackendInitFailed) {
        diagnostic.code = kDiagCodeDecodeErrorBackend;
        diagnostic.severity = "fatal";
    } else {
        diagnostic.code = kDiagCodeDecodeError;
    }
    diagnostic.mnemonic = error.mnemonic;
    diagnostic.form = std::string("decode_error:") +
                      decode_error_kind_name(error.kind);
    diagnostic.reason = "decode error at " + detail::format_ea_upper(error.ea) +
                        " (kind=" + decode_error_kind_name(error.kind) +
                        ", bytes=[" + hex_bytes(error.bytes, error.byte_count) +
                        "], zydis_status=0x";
    diagnostic.reason +=
        detail::format_ea_bare(static_cast<guest_ea>(error.backend_status));
    diagnostic.reason += "): ";
    diagnostic.reason += error.reason;
    return diagnostic;
}

}  // namespace age::engine::codegen
