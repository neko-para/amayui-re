// Module 03 S0a: x86-32 decode into the normalized IR.
//
// Pure build-time API; the Zydis backend is an implementation detail and is
// not visible through this header. Guest bytes are supplied by the caller as a
// span starting at `ea`; no runtime page state or block cache is involved.
#pragma once

#include <optional>
#include <span>

#include "analysis/ir.h"

namespace age::engine::codegen {

struct DecodeResult {
    std::optional<DecodedInsn> insn;
    std::optional<DecodeError> error;

    bool ok() const noexcept { return insn.has_value(); }
};

// Decode exactly one instruction at `ea` from `bytes`.
//
// Zydis machine mode is ZYDIS_MACHINE_MODE_LEGACY_32 with stack width 32
// (true 32-bit protected mode), fixed in decode.cpp. Failures are structured:
// empty input, truncated/insufficient bytes, invalid encoding, instruction
// longer than 15 bytes, or more than 3 visible operands. Bytes are never
// zero-filled and operands are never truncated.
DecodeResult decode_instruction(std::span<const u8> bytes, guest_ea ea);

}  // namespace age::engine::codegen
