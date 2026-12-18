// Module 03 S0a: closed-table classification and flags facts for V1.
//
// Only the S0a allowed table is accepted; everything else is a structured
// build-time Diagnostic using the shared age/contracts/diagnostic.h shape.
// S0a has no CFG/SSA, no ABI facts, no lowering, and no function discovery.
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

struct InsnFacts {
    InsnRole role = InsnRole::Abort;
    StructuralKind structure = StructuralKind::None;
    FlagsFacts flags;
};

struct ClassifyResult {
    std::optional<InsnFacts> facts;
    std::optional<Diagnostic> diagnostic;

    bool ok() const noexcept { return facts.has_value(); }
};

// Map a decode failure to the shared Diagnostic (phase="analyze",
// code=gen.decode_error). Backend init failure gets its own tool/config code
// rather than pretending the guest instruction was invalid.
Diagnostic diagnostic_from_decode_error(const DecodeError& error,
                                        std::string module = {},
                                        std::optional<guest_ea> fn_ea = std::nullopt);

// Classify a decoded instruction against the S0a V1 closed table and produce
// flags read/write/undefined facts. Failure is Diagnostic with
// gen.op_unclassified, gen.form_unsupported, or gen.esp_unsupported
// (phase="analyze").
ClassifyResult classify_v1(const DecodedInsn& insn,
                           std::string module = {},
                           std::optional<guest_ea> fn_ea = std::nullopt);

// Probe-only V2 simple-frame closed table. This is a distinct, narrower scope
// from V1, not a relaxation of it: V1 behavior is unchanged. V2 accepts only
// a standard EBP frame (push ebp; mov ebp,esp; ...; pop ebp; ret/ret imm16),
// 32-bit GPR mov/add/sub/and/or/xor, nop, 32-bit stack-argument reads of the
// form mov r32,[ebp+disp] / div [ebp+disp] with a positive, 4-byte-aligned
// displacement, and a 32-bit div whose divisor is such a stack-argument read.
// Everything else (memory writes, locals, other memory bases, cmp/test,
// branches, calls, narrow/wide/x87/SSE/MMX, prefixes, non-standard frames,
// 64-bit dividend forms) is a Diagnostic, never a no-op.
ClassifyResult classify_v2_simple_frame(const DecodedInsn& insn,
                                        std::string module = {},
                                        std::optional<guest_ea> fn_ea = std::nullopt);

// True iff `operand` is the V2 simple-frame stack-argument memory operand
// [ebp+disp] with a 32-bit element width, no index register, and a positive
// 4-byte-aligned displacement of at least 8 (EBP+4 is the return address).
// Explicit segment overrides are rejected by classify_v2_simple_frame before
// this predicate is applied; the predicate checks only the normalized memory
// shape. `ebp_disp` (when non-null) receives the positive displacement.
bool v2_simple_frame_arg_slot(const Operand& operand, u32* ebp_disp = nullptr);

}  // namespace age::engine::codegen
