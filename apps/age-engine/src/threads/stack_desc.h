#pragma once

// Module 05 (stack/threads/TLS): the 05 StackDesc consumes the 04 StackRegion
// and the guest x86 TEB layout table.
//
// This header owns the descriptor mapping and the single guest x86 TEB offset
// table. Actual TEB/TLS page allocation and guest-memory writes live in
// guest_thread_ctx.{h,cpp}; host SP switching, thread entry, TLS/FLS APIs/PTD
// and host TEB fields are not part of these slices. The offsets below are the
// x86 guest TEB fields (+0x04 StackBase, +0x08 StackLimit), never the host TEB
// fields (+0x08/+0x10/+0x1478) from design 05 §3.3.3.
//
// A8/P4 mapping: StackDesc.region_low = StackRegion.base (guard start),
// StackDesc.usable_low = StackRegion.usable_low (= base + guard_bytes, NOT
// base), top/host_base/host_top come from StackRegion. Guard is not usable
// stack. TEB StackLimit = usable_low; TEB StackBase = top.

#include <cstdint>

#include "memory/arena.h"

namespace age::engine::threads {

// Guest x86 TEB (arena object, not host TEB) layout, design 05 §3.9.2/§4.1.6.
// This is the single offset table; the two stack-field aliases below keep the
// first-slice API stable. Host TEB offsets belong in a separate table/type.
struct GuestTebOffsets {
    static constexpr std::uint32_t ExceptionList = 0x00;
    static constexpr std::uint32_t StackBase = 0x04;
    static constexpr std::uint32_t StackLimit = 0x08;
    static constexpr std::uint32_t SubSystemTib = 0x0C;
    static constexpr std::uint32_t FiberData = 0x10;
    static constexpr std::uint32_t ArbitraryUserPointer = 0x14;
    static constexpr std::uint32_t Self = 0x18;
    static constexpr std::uint32_t EnvironmentPointer = 0x1C;
    static constexpr std::uint32_t UniqueProcess = 0x20;
    static constexpr std::uint32_t UniqueThread = 0x24;
    static constexpr std::uint32_t ActiveRpcHandle = 0x28;
    static constexpr std::uint32_t ThreadLocalStoragePointer = 0x2C;
    static constexpr std::uint32_t ProcessEnvironmentBlock = 0x30;
    static constexpr std::uint32_t LastErrorValue = 0x34;
    static constexpr std::uint32_t FieldsEnd = 0x38;
};

inline constexpr std::uint32_t kGuestTebStackBaseOffset =
    GuestTebOffsets::StackBase;
inline constexpr std::uint32_t kGuestTebStackLimitOffset =
    GuestTebOffsets::StackLimit;

// Defined in guest_thread_ctx.h (this slice); referenced only as a diagnostic
// owner pointer by StackDesc.
struct GuestThreadCtx;

// Design 05 §4.1.1. Fields not derived from StackRegion: guarantee_bytes is
// the per-thread SetThreadStackGuarantee record (0 here; that API is not in
// this slice) and owner is diagnostic only.
struct StackDesc {
    std::uint32_t region_low = 0;    // StackRegion.base (guard start)
    std::uint32_t guard_bytes = 0;   // StackRegion.guard_bytes
    std::uint32_t usable_low = 0;    // StackRegion.usable_low (not region_low)
    std::uint32_t top = 0;           // StackRegion.top
    std::uint32_t usable_bytes = 0;  // StackRegion.usable_bytes (guard excluded)
    std::uint32_t guarantee_bytes = 0;
    std::uintptr_t host_base = 0;    // host-only; never guest-visible data
    std::uintptr_t host_top = 0;
    mem::RegionKind region_kind = mem::RegionKind::Stack;
    GuestThreadCtx* owner = nullptr;
};

struct GuestTebStackFields {
    std::uint32_t stack_base = 0;   // guest TEB +0x04: top
    std::uint32_t stack_limit = 0;  // guest TEB +0x08: usable_low
};

// Structural validation of a 05 StackDesc before host stack switching or a
// guest-stack call: RegionKind::Stack, non-zero guard/usable, usable_low ==
// region_low + guard_bytes (not region_low), top == usable_low + usable_bytes,
// host bounds match guard+usable, and both top addresses are 16-byte aligned.
// This is the single implementation shared by HostStackSwitch and
// run_on_guest_stack; it only checks the descriptor, not arena page state.
bool isValidStackDesc(const StackDesc& stack) noexcept;

// Consumes a 04 StackRegion. Returns false (and leaves *out untouched) when
// the region is structurally inconsistent. Does not infer usable_low from
// base: it copies StackRegion.usable_low.
bool makeStackDesc(const mem::StackRegion& region, StackDesc* out) noexcept;

// Semantic guest x86 TEB mapping only; this does not write TEB memory.
// StackBase = desc.top; StackLimit = desc.usable_low (guard excluded).
GuestTebStackFields makeGuestTebStackFields(const StackDesc& desc) noexcept;

}  // namespace age::engine::threads
