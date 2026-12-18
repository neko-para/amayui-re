// Probe-only minimal guest memory read helper for generated V2 memory
// simple-frame code (design 03 §3.6 / 04 §3.4, §4.6).
//
// This is the smallest 04 S5 increment: unchecked 8-bit and 32-bit guest
// memory reads through an arena base passed by the caller. It is NOT the
// complete 04 S5 helper set: no checked (Mode::Full) overloads, no fault site /
// FaultRecord integration with module 07, no page-state/protection checks, no
// writes, 16/64-bit reads, block, volatile or atomic helpers. `rd8`/`rd32` are
// deliberately unchecked: a caller must have initialized the arena and
// committed the guest pages it reads. A missing/unmapped page is a host
// fault until 07 exists; this header does not claim to handle it.
//
// Base passing (design 04 §3.4/§4.6): the generated code holds only a 32-bit
// guest EA and never a host pointer in the guest value domain. The arena base
// is a host pointer supplied by the caller as the FIRST argument of every
// generated guest function and of every helper here; there is no global
// `g_base`/`set_base` and generated code never loads a base from a global.
// The base is not a guest parameter: it is not counted in the guest ABI, does
// not enter guest value/EA arithmetic, and does not change guest parameter
// order, return value or cleanup. The caller owns the base lifetime (it must
// stay valid for the whole call) and should cache it across calls; reloading
// it from a global at every call site would only move the load there. Current
// generated targets are leaves; `base` is only kept in a host argument
// register until a call clobbers it, so future non-leaf codegen must save /
// re-pass it (not rely on the argument register surviving a call). The helper
// adds the zero-extended 32-bit EA to the supplied base exactly where the
// design places the conversion. Guest effective addresses are computed by
// generated code in u32 wrap; host pointer arithmetic never leaks into that
// computation.
//
// These helpers are read-only and take `const std::uint8_t* base`. A future
// guest memory write helper needs a mutable base (`std::uint8_t*`) or an
// explicit write-helper signature decision; no write helper is implemented
// here yet.
//
// Unaligned guest accesses are legal x86 semantics. `rd8`/`rd32` use
// std::memcpy so an unaligned host load is not undefined behavior on hosts
// such as arm64. No host `reinterpret_cast<u32*>` is used on guest memory.
// `rd8` returns the byte value as u8; C++'s u8 -> u32 conversion supplies the
// x86 movzx zero extension at the generated-code read site.
#pragma once

#include <cstdint>
#include <cstring>

#include "age/contracts/types.h"

namespace age::engine::mem {

// Host address of a 32-bit guest EA: base + zero-extended guest EA. The base
// is supplied by the caller (no global binding). A null base is not rejected
// here (minimal unchecked helper only).
inline const std::uint8_t* host(const std::uint8_t* base, g32 ea) noexcept {
    return base + static_cast<std::uint64_t>(static_cast<u32>(ea));
}

// Unchecked 8-bit guest memory read (guest byte; memcpy is used to avoid
// host alignment/aliasing UB). No bounds/state check and no 07 fault bridge:
// this is the probe-only unchecked path. `base` is the first argument, the
// same position as in the generated guest function host signature.
inline u8 rd8(const std::uint8_t* base, g32 ea) noexcept {
    u8 value = 0;
    std::memcpy(&value, host(base, ea), sizeof(value));
    return value;
}

// Unchecked 32-bit guest memory read (little-endian guest bytes; memcpy is
// used to avoid host alignment/aliasing UB). No bounds/state check and no 07
// fault bridge: this is the probe-only unchecked path. `base` is the first
// argument, the same position as in the generated guest function host
// signature.
inline u32 rd32(const std::uint8_t* base, g32 ea) noexcept {
    u32 value = 0;
    std::memcpy(&value, host(base, ea), sizeof(value));
    return value;
}

}  // namespace age::engine::mem
