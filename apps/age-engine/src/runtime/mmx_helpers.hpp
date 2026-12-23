// Portable MMX value semantics for generated bodies.
//
// Generated functions keep the eight MMX registers in plain std::uint64_t
// locals (mm0..mm7).  These helpers implement the packed-lane arithmetic with
// ordinary integer operations only: no MMX/SSE intrinsics, no compiler
// vector extensions, no implementation-defined signed shifts or overflows.
#pragma once

#include <cstdint>

namespace age::generated::rt {

// Sign-extend the low 16 bits without relying on implementation-defined
// narrowing conversions.
inline std::int32_t mmx_sext16(std::uint16_t value) noexcept {
    return static_cast<std::int32_t>(value) -
           ((value & 0x8000u) != 0 ? 0x10000 : 0);
}

inline std::uint64_t mmx_pand(std::uint64_t a, std::uint64_t b) noexcept {
    return a & b;
}

inline std::uint64_t mmx_por(std::uint64_t a, std::uint64_t b) noexcept {
    return a | b;
}

inline std::uint64_t mmx_pxor(std::uint64_t a, std::uint64_t b) noexcept {
    return a ^ b;
}

// (~a) & b over all 64 bits.
inline std::uint64_t mmx_pandn(std::uint64_t a, std::uint64_t b) noexcept {
    return (~a) & b;
}

// Four independent 16-bit lanes; no carry crosses a lane boundary.
inline std::uint64_t mmx_paddw(std::uint64_t a, std::uint64_t b) noexcept {
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t lane = ((a >> (16 * i)) + (b >> (16 * i))) &
                                   0xFFFFu;
        result |= lane << (16 * i);
    }
    return result;
}

inline std::uint64_t mmx_psubw(std::uint64_t a, std::uint64_t b) noexcept {
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t lane =
            ((a >> (16 * i)) + 0x10000u - (b >> (16 * i))) & 0xFFFFu;
        result |= lane << (16 * i);
    }
    return result;
}

inline std::uint64_t mmx_pmullw(std::uint64_t a, std::uint64_t b) noexcept {
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t la = (a >> (16 * i)) & 0xFFFFu;
        const std::uint64_t lb = (b >> (16 * i)) & 0xFFFFu;
        result |= ((la * lb) & 0xFFFFu) << (16 * i);
    }
    return result;
}

// Unsigned saturating add in each 16-bit lane (cap 0xFFFF).
inline std::uint64_t mmx_paddusw(std::uint64_t a, std::uint64_t b) noexcept {
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t la = (a >> (16 * i)) & 0xFFFFu;
        const std::uint64_t lb = (b >> (16 * i)) & 0xFFFFu;
        const std::uint64_t sum = la + lb;
        result |= (sum > 0xFFFFu ? 0xFFFFu : sum) << (16 * i);
    }
    return result;
}

// Signed saturating subtract in each 16-bit lane ([-32768, 32767]).
inline std::uint64_t mmx_psubsw(std::uint64_t a, std::uint64_t b) noexcept {
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::int32_t la = mmx_sext16(
            static_cast<std::uint16_t>((a >> (16 * i)) & 0xFFFFu));
        const std::int32_t lb = mmx_sext16(
            static_cast<std::uint16_t>((b >> (16 * i)) & 0xFFFFu));
        std::int32_t diff = la - lb;
        if (diff > 32767) diff = 32767;
        if (diff < -32768) diff = -32768;
        const std::uint64_t lane =
            static_cast<std::uint64_t>(static_cast<std::uint16_t>(diff));
        result |= lane << (16 * i);
    }
    return result;
}

inline std::uint64_t mmx_psllw(std::uint64_t a,
                               std::uint64_t count) noexcept {
    if (count == 0) return a;
    if (count >= 16) return 0;
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t lane = ((a >> (16 * i)) & 0xFFFFu) << count;
        result |= (lane & 0xFFFFu) << (16 * i);
    }
    return result;
}

inline std::uint64_t mmx_psrlw(std::uint64_t a,
                               std::uint64_t count) noexcept {
    if (count == 0) return a;
    if (count >= 16) return 0;
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t lane = ((a >> (16 * i)) & 0xFFFFu) >> count;
        result |= lane << (16 * i);
    }
    return result;
}

inline std::uint64_t mmx_psraw(std::uint64_t a,
                               std::uint64_t count) noexcept {
    if (count == 0) return a;
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint16_t lane =
            static_cast<std::uint16_t>((a >> (16 * i)) & 0xFFFFu);
        if (count >= 16) {
            result |= static_cast<std::uint64_t>(
                          (lane & 0x8000u) != 0 ? 0xFFFFu : 0x0000u)
                      << (16 * i);
            continue;
        }
        // Logical shift of the sign-extended 32-bit value reproduces the
        // arithmetic right shift without shifting a negative signed value.
        const std::uint32_t extended =
            (lane & 0x8000u) != 0
                ? (0xFFFF0000u | static_cast<std::uint32_t>(lane))
                : static_cast<std::uint32_t>(lane);
        const std::uint64_t shifted =
            static_cast<std::uint64_t>(extended >> count) & 0xFFFFu;
        result |= shifted << (16 * i);
    }
    return result;
}

inline std::uint64_t mmx_psrlq(std::uint64_t a,
                               std::uint64_t count) noexcept {
    if (count == 0) return a;
    if (count >= 64) return 0;
    return a >> count;
}

// Interleave the low four bytes of both operands:
// [a0, b0, a1, b1, a2, b2, a3, b3].
inline std::uint64_t mmx_punpcklbw(std::uint64_t a,
                                   std::uint64_t b) noexcept {
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t ba = (a >> (8 * i)) & 0xFFu;
        const std::uint64_t bb = (b >> (8 * i)) & 0xFFu;
        result |= ba << (16 * i);
        result |= bb << (16 * i + 8);
    }
    return result;
}

// Saturate the four signed 16-bit words of `a` to bytes 0..3 and those of `b`
// to bytes 4..7.
inline std::uint64_t mmx_packuswb(std::uint64_t a,
                                  std::uint64_t b) noexcept {
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::int32_t va = mmx_sext16(
            static_cast<std::uint16_t>((a >> (16 * i)) & 0xFFFFu));
        const std::int32_t vb = mmx_sext16(
            static_cast<std::uint16_t>((b >> (16 * i)) & 0xFFFFu));
        const std::uint64_t sa =
            static_cast<std::uint64_t>(va < 0 ? 0 : (va > 255 ? 255 : va));
        const std::uint64_t sb =
            static_cast<std::uint64_t>(vb < 0 ? 0 : (vb > 255 ? 255 : vb));
        result |= sa << (8 * i);
        result |= sb << (8 * (i + 4));
    }
    return result;
}

// Per-16-bit-lane equality: 0xFFFF where equal, 0x0000 otherwise.
inline std::uint64_t mmx_pcmpeqw(std::uint64_t a,
                                 std::uint64_t b) noexcept {
    std::uint64_t result = 0;
    for (int i = 0; i < 4; ++i) {
        const std::uint64_t la = (a >> (16 * i)) & 0xFFFFu;
        const std::uint64_t lb = (b >> (16 * i)) & 0xFFFFu;
        if (la == lb) {
            result |= static_cast<std::uint64_t>(0xFFFFu) << (16 * i);
        }
    }
    return result;
}

}  // namespace age::generated::rt
