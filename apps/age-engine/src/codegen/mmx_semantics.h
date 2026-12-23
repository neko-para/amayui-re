// Shared MMX mnemonic semantics (keyed by decoded mnemonic).
//
// The body emitter consumes this table to recognize the 18 integer MMX
// instructions (plus EMMS).  Recognition is mnemonic-based; the emitter also
// requires an MMX register operand (except for the operandless EMMS) so SSE
// encodings that reuse the same mnemonic (`pand xmm0, xmm1`, ...) stay on the
// existing fail-closed FpOrVector path.
#pragma once

#include <string>

#include "age/contracts/types.h"

namespace age::engine::codegen {

enum class MmxKind : u8 {
    Movq,
    Movd,
    Pand,
    Por,
    Pxor,
    Pandn,
    Paddw,
    Psubw,
    Paddusw,
    Psubsw,
    Pmullw,
    Psllw,
    Psrlw,
    Psraw,
    Psrlq,
    Punpcklbw,
    Packuswb,
    Pcmpeqw,
    Emms,
};

struct MmxDesc {
    const char* mnemonic = nullptr;
    MmxKind kind = MmxKind::Emms;
};

inline const MmxDesc* find_mmx_desc(const std::string& mnemonic) {
    static const MmxDesc kTable[] = {
        {"movq", MmxKind::Movq},
        {"movd", MmxKind::Movd},
        {"pand", MmxKind::Pand},
        {"por", MmxKind::Por},
        {"pxor", MmxKind::Pxor},
        {"pandn", MmxKind::Pandn},
        {"paddw", MmxKind::Paddw},
        {"psubw", MmxKind::Psubw},
        {"paddusw", MmxKind::Paddusw},
        {"psubsw", MmxKind::Psubsw},
        {"pmullw", MmxKind::Pmullw},
        {"psllw", MmxKind::Psllw},
        {"psrlw", MmxKind::Psrlw},
        {"psraw", MmxKind::Psraw},
        {"psrlq", MmxKind::Psrlq},
        {"punpcklbw", MmxKind::Punpcklbw},
        {"packuswb", MmxKind::Packuswb},
        {"pcmpeqw", MmxKind::Pcmpeqw},
        {"emms", MmxKind::Emms},
    };
    for (const MmxDesc& desc : kTable) {
        if (mnemonic == desc.mnemonic) return &desc;
    }
    return nullptr;
}

}  // namespace age::engine::codegen
