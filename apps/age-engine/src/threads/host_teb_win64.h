#ifndef AGE_ENGINE_HOST_TEB_WIN64_H
#define AGE_ENGINE_HOST_TEB_WIN64_H

// Module 05 (stack/threads/TLS): Windows x64 HOST TEB stack-bound offsets and
// helpers. These are the host OS TEB fields accessed through GS, NOT the
// guest x86 TEB (GuestTebOffsets +0x04/+0x08 in stack_desc.h). The two tables
// are deliberately separate: guest stack bounds are 32-bit guest values in
// arena memory; host stack bounds are 64-bit host addresses. Never write the
// guest StackDesc.top/usable_low into the host TEB.
//
// The offsets are exposed as preprocessor macros so the win64 assembly stub
// (host_stack_switch_win64.S, which defines AGE_ENGINE_HOST_TEB_OFFSETS_ONLY)
// and the C++ table below share one source of truth.
//
// Field roles (design 05 §3.3.3):
//   GS:[0x08] StackBase          - stack.host_top
//   GS:[0x10] StackLimit         - stack.host_base + stack.guard_bytes
//   GS:[0x1478] DeallocationStack - stack.host_base (W10 pending: undocumented;
//                                    kept in makeHostStackBounds below as the
//                                    single place to change it)
#define AGE_ENGINE_HOST_TEB_STACK_BASE_OFFSET 0x08
#define AGE_ENGINE_HOST_TEB_STACK_LIMIT_OFFSET 0x10
#define AGE_ENGINE_HOST_TEB_DEALLOCATION_STACK_OFFSET 0x1478

#if !defined(AGE_ENGINE_HOST_TEB_OFFSETS_ONLY)

#include <cstddef>
#include <cstdint>

#include "threads/stack_desc.h"

#if defined(_WIN32) && defined(_M_X64)
#include <intrin.h>
#endif

namespace age::engine::threads {

// Host TEB offsets as a typed table. Keep these equal to the shared macros
// (asserted below) so the .S and C++ views cannot drift.
struct HostTebOffsets {
    static constexpr std::uint32_t StackBase =
        AGE_ENGINE_HOST_TEB_STACK_BASE_OFFSET;
    static constexpr std::uint32_t StackLimit =
        AGE_ENGINE_HOST_TEB_STACK_LIMIT_OFFSET;
    static constexpr std::uint32_t DeallocationStack =
        AGE_ENGINE_HOST_TEB_DEALLOCATION_STACK_OFFSET;
};

static_assert(HostTebOffsets::StackBase == 0x08,
              "host TEB StackBase offset (GS:[0x08])");
static_assert(HostTebOffsets::StackLimit == 0x10,
              "host TEB StackLimit offset (GS:[0x10])");
static_assert(HostTebOffsets::DeallocationStack == 0x1478,
              "host TEB DeallocationStack offset (GS:[0x1478])");

// Values written to the host TEB around the stack switch. Layout is shared
// with host_stack_switch_win64.S: three 64-bit fields at byte offsets
// 0/8/16 (asserted below).
struct HostStackBounds {
    std::uintptr_t stack_base = 0;           // +0:  host_top
    std::uintptr_t stack_limit = 0;          // +8:  host_base + guard_bytes
    std::uintptr_t deallocation_stack = 0;   // +16: host_base (W10 pending)
};

static_assert(offsetof(HostStackBounds, stack_base) == 0,
              "HostStackBounds.stack_base layout for the win64 stub");
static_assert(offsetof(HostStackBounds, stack_limit) == 8,
              "HostStackBounds.stack_limit layout for the win64 stub");
static_assert(offsetof(HostStackBounds, deallocation_stack) == 16,
              "HostStackBounds.deallocation_stack layout for the win64 stub");
static_assert(sizeof(HostStackBounds) == 24,
              "HostStackBounds size for the win64 stub");

// Snapshot of the current host TEB stack fields (read-only helper). Only
// compiled on Windows x64. The C++ side never writes these fields: the stub
// saves/writes/restores them while the stack is switched.
struct HostTebStackFields {
    std::uintptr_t stack_base = 0;
    std::uintptr_t stack_limit = 0;
    std::uintptr_t deallocation_stack = 0;
};

// Builds the host bounds written by the win64 stub. This is the single place
// that fills the three host TEB values (design 05 §3.3.3). DeallocationStack
// is undocumented and its value is pending the W10 check; this slice writes
// host_base per the parent ruling. Changing the W10 decision changes only
// this helper.
inline HostStackBounds makeHostStackBounds(const StackDesc& stack) noexcept {
    HostStackBounds bounds;
    bounds.stack_base = stack.host_top;
    bounds.stack_limit =
        stack.host_base + static_cast<std::uintptr_t>(stack.guard_bytes);
    bounds.deallocation_stack = stack.host_base;  // W10 待核
    return bounds;
}

#if defined(_WIN32) && defined(_M_X64)
inline HostTebStackFields readHostTebStackFields() noexcept {
    HostTebStackFields fields;
    fields.stack_base = static_cast<std::uintptr_t>(
        __readgsqword(AGE_ENGINE_HOST_TEB_STACK_BASE_OFFSET));
    fields.stack_limit = static_cast<std::uintptr_t>(
        __readgsqword(AGE_ENGINE_HOST_TEB_STACK_LIMIT_OFFSET));
    fields.deallocation_stack = static_cast<std::uintptr_t>(
        __readgsqword(AGE_ENGINE_HOST_TEB_DEALLOCATION_STACK_OFFSET));
    return fields;
}
#endif

}  // namespace age::engine::threads

#endif  // AGE_ENGINE_HOST_TEB_OFFSETS_ONLY

#endif  // AGE_ENGINE_HOST_TEB_WIN64_H
