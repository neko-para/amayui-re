// Probe-only minimal guest memory read/write helpers for generated V2
// simple-frame/memory/write code (design 03 §3.6 / 04 §3.4, §4.6).
//
// This is the smallest 04 S5 increment: unchecked 8-bit and 32-bit guest
// memory reads plus an unchecked 32-bit guest memory write through an arena
// base passed by the caller. It is NOT the complete 04 S5 helper set: no
// checked (Mode::Full) overloads, no fault site / FaultRecord integration with
// module 07, no page-state/protection checks, no 8/16-bit writes, 16/64-bit
// reads, block, volatile or atomic helpers. `rd8`/`rd32`/`wr32` are
// deliberately unchecked: a caller must have initialized the arena and
// committed the guest pages it accesses. A missing/unmapped page is a host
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
// Read helpers accept `const std::uint8_t* base`; a mutable base (`std::uint8_t*`,
// as used by generated function host signatures) converts implicitly, so the
// read semantics are unchanged. `wr32` takes a mutable `std::uint8_t* base`
// and writes the guest u32 value at the 32-bit guest EA; no host pointer ever
// enters the guest value domain. There is still no global base.
//
// Unaligned guest accesses are legal x86 semantics. `rd8`/`rd32`/`wr32` use
// std::memcpy so an unaligned host access is not undefined behavior on hosts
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

// Mutable-base overload for the unchecked write helper. Same address rule as
// the const overload above; generated functions now take a mutable base.
inline std::uint8_t* host(std::uint8_t* base, g32 ea) noexcept {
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

// Unchecked 32-bit guest memory write (little-endian guest bytes; memcpy is
// used to avoid host alignment/aliasing UB). No bounds/state check and no 07
// fault bridge: this is the probe-only unchecked path. `base` is the first
// argument, the same position as in the generated guest function host
// signature. No host pointer is written into guest memory; `value` is the
// guest u32 value. `wr8`/`wr16` are not provided yet (only the V2 write leaf
// needs a 32-bit store).
inline void wr32(std::uint8_t* base, g32 ea, u32 value) noexcept {
    std::memcpy(host(base, ea), &value, sizeof(value));
}

}  // namespace age::engine::mem
