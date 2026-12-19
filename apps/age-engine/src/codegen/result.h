// Module 03: shared neutral result types and diagnostic codes for the
// analysis/generation path.
//
// Extracted from leaf_codegen.h / classify.h in R4a-1 so the main path
// (cfg, validator, function_codegen, CfgEmitter, direct-call adapter) no longer
// includes the legacy probe headers. The legacy headers include this one to
// keep old probe/tool sources compiling.
#pragma once

#include <optional>
#include <string>

#include "age/contracts/diagnostic.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

// Stable diagnostic codes recommended by design 03 §5.1; module 12 may
// unify/publish the final spelling later.
inline constexpr const char* kDiagCodeDecodeError = "gen.decode_error";
inline constexpr const char* kDiagCodeDecodeErrorBackend = "gen.decode_backend_unavailable";
inline constexpr const char* kDiagCodeOpUnclassified = "gen.op_unclassified";
inline constexpr const char* kDiagCodeFormUnsupported = "gen.form_unsupported";
inline constexpr const char* kDiagCodeEspUnsupported = "gen.esp_unsupported";
// Diagnostic codes used by the codegen slices that were not declared by
// classify.h. They are the design 03 §5.1 spellings, not a new error family.
inline constexpr const char* kDiagCodeUndefValueUse = "gen.undef_value_use";
inline constexpr const char* kDiagCodeAbiMissing = "gen.abi_missing";
inline constexpr const char* kDiagCodeLayoutMismatch = "gen.layout_mismatch";

struct LeafCodegenResult {
    // Fully-qualified host symbol, e.g.
    // "age::engine::generated::lift_fn_42_1234abcd".
    std::string symbol;
    // Declaration snippet, placed by 12 inside namespace
    // age::engine::generated, e.g.
    // "u32 lift_fn_42_1234abcd(std::uint8_t* base);".
    std::string declaration;
    // Definition snippet, placed by 12 inside the same namespace. Contains
    // the straight-line SSA body and the final `return <EAX value>;`.
    std::string definition;
};

// Map a decode failure to the shared Diagnostic (phase="analyze",
// code=gen.decode_error). Backend init failure gets its own tool/config code
// rather than pretending the guest instruction was invalid.
Diagnostic diagnostic_from_decode_error(const DecodeError& error,
                                        std::string module = {},
                                        std::optional<guest_ea> fn_ea = std::nullopt);

}  // namespace age::engine::codegen
