// Probe-only minimal guest memory read helper for generated V2 memory
// simple-frame code (design 03 §3.6 / 04 §3.4, §4.6).
//
// This is the smallest 04 S5 increment: unchecked 8-bit and 32-bit guest
// memory reads through the global arena base. It is NOT the complete 04 S5
// helper set: no checked (Mode::Full) overloads, no fault site / FaultRecord
// integration with module 07, no page-state/protection checks, no writes,
// 16/64-bit reads, block, volatile or atomic helpers. `rd8`/`rd32` are
// deliberately unchecked: a caller must have initialized the arena and
// committed the guest pages it reads. A missing/unmapped page is a host
// fault until 07 exists; this header does not claim to handle it.
//
// Base binding (design 04 §3.4/§4.6): the generated code holds only a 32-bit
// guest EA and never a host pointer in the guest value domain. The global
// `g_base` is set once at startup (probe-only single-threaded contract; no
// thread_local, no per-thread base, no second page table/arena). The helper
// adds the zero-extended 32-bit EA to the base exactly where the design
// places the conversion. Guest effective addresses are computed by generated
// code in u32 wrap; host pointer arithmetic never leaks into that computation.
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

// Global arena base (design 04 §3.4: set at startup, immutable afterwards).
// Probe-only: setting it is not synchronized; this is for single-threaded
// probe/generated-code tests, not the final runtime/thread model.
inline std::uint8_t* g_base = nullptr;

// Bind the current arena base. Call once after Arena::init, before generated
// code runs. A null base is not rejected here (minimal helper only).
inline void set_base(std::uint8_t* base) noexcept { g_base = base; }

// Host address of a 32-bit guest EA: base + zero-extended guest EA.
inline std::uint8_t* host(g32 ea) noexcept {
    return g_base + static_cast<std::uint64_t>(static_cast<u32>(ea));
}

// Unchecked 8-bit guest memory read (guest byte; memcpy is used to avoid
// host alignment/aliasing UB). No bounds/state check and no 07 fault bridge:
// this is the probe-only unchecked path.
inline u8 rd8(g32 ea) noexcept {
    u8 value = 0;
    std::memcpy(&value, host(ea), sizeof(value));
    return value;
}

// Unchecked 32-bit guest memory read (little-endian guest bytes; memcpy is
// used to avoid host alignment/aliasing UB). No bounds/state check and no 07
// fault bridge: this is the probe-only unchecked path.
inline u32 rd32(g32 ea) noexcept {
    u32 value = 0;
    std::memcpy(&value, host(ea), sizeof(value));
    return value;
}

}  // namespace age::engine::mem
