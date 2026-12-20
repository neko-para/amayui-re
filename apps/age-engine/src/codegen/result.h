// Module 03: shared neutral result types and diagnostic codes for the
// analysis/generation path.
//
// Extracted from the former legacy probe headers in R4a-1 so the main path
// (cfg, validator, function_codegen, CfgEmitter) includes only this neutral
// header. Those legacy headers were removed in R4b-1a.
#pragma once

#include <optional>
#include <string>

#include "age/contracts/diagnostic.h"
#include "codegen/generation_fallback.h"
#include "codegen/ir.h"

namespace age::engine::codegen {

// Stable diagnostic codes recommended by design 03 §5.1; module 12 may
// unify/publish the final spelling later.
inline constexpr const char* kDiagCodeDecodeError = "gen.decode_error";
inline constexpr const char* kDiagCodeDecodeErrorBackend = "gen.decode_backend_unavailable";
inline constexpr const char* kDiagCodeOpUnclassified = "gen.op_unclassified";
inline constexpr const char* kDiagCodeFormUnsupported = "gen.form_unsupported";
inline constexpr const char* kDiagCodeEspUnsupported = "gen.esp_unsupported";
// Diagnostic codes used by the codegen slices; they are the design 03 §5.1
// spellings, not a new error family.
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
    // M3a-2a additive D15 outcome/marker. A product success is always the
    // clean Generated outcome with no marker; failure never produces a
    // result (the old failure atomicity is unchanged). The
    // GeneratedWithKnownGapFallback outcome/marker is type-level contract
    // only until M3a-2b; result.h reaches the neutral value header through
    // generation_fallback.h and does not include pass/barrier headers.
    GenerationOutcome outcome = GenerationOutcome::Generated;
    std::optional<KnownGapFallbackMarker> known_gap_fallback;
};

// Map a decode failure to the shared Diagnostic (phase="analyze",
// code=gen.decode_error). Backend init failure gets its own tool/config code
// rather than pretending the guest instruction was invalid.
Diagnostic diagnostic_from_decode_error(const DecodeError& error,
                                        std::string module = {},
                                        std::optional<guest_ea> fn_ea = std::nullopt);

}  // namespace age::engine::codegen
