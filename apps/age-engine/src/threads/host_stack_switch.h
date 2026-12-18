#pragma once

// Module 05 (stack/threads/TLS): host SP switching primitive for the
// thread-entry / callback boundary described in design 05 §3.3.
//
// Scope: macOS arm64 only. `HostStackSwitch::enter` switches the host SP to
// StackDesc.host_top (the host address of the guest StackDesc.top), saves and
// restores the AAPCS64 host callee-saved state via the macOS arm64 assembly
// stub in host_stack_switch_arm64.S, and calls a host C++ callback with the
// AAPCS64 ABI. It does NOT implement a guest entry ABI, OS threads or thread
// entry, ThreadControl, TLS/FLS services/PTD, host TEB fields (win64 GS),
// exception handling, guard-fault handling, or a second stack/page table.
//
// Every non-macOS-arm64 target returns HostStackSwitchStatus::Unsupported
// (compile-time constant kHostStackSwitchSupported is false); there is no C++
// fallback that pretends to switch stacks.
//
// Boundary: the entry callback is a terminate boundary. A host/guest C++
// exception (or longjmp) must NOT cross the manual stack switch, and the
// switch must not be placed inside a catch/cleanup/unwind path. The stub has
// no unwind metadata across the switch (design 05 §3.3.2/§5.4; verified
// experiment: exceptions crossing a manual switch abort with exit 134).
// Normal return from the callback restores the old SP and all saved state.

#include <cstdint>

#include "threads/stack_desc.h"

#if defined(__APPLE__) && \
    (defined(__arm64__) || defined(__aarch64__))
#define AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64 1
#else
#define AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64 0
#endif

namespace age::engine::threads {

// Compile-time platform gate; false means HostStackSwitch::enter always
// returns Unsupported and never calls the entry pointer.
inline constexpr bool kHostStackSwitchSupported =
    AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64 != 0;

enum class HostStackSwitchStatus : std::uint8_t {
    Ok = 0,
    Unsupported = 1,
    InvalidStack = 2,
    InvalidEntry = 3,
};

struct HostStackSwitchResult {
    HostStackSwitchStatus status = HostStackSwitchStatus::Unsupported;
    std::uintptr_t value = 0;
};

// Host C++ callback entry. The return value (a pointer-sized integer in x0 on
// macOS arm64) is propagated back by enter(). It must not throw/longjmp across
// the switch.
using HostStackEntry = std::uintptr_t (*)(void*);

class HostStackSwitch {
public:
    // Validates the StackDesc (structure, 16-byte top alignment, host bounds),
    // saves the host callee-saved state (x19-x28, x29/x30, d8-d15), switches
    // SP to stack.host_top, calls entry(arg) with SP 16-byte aligned, then
    // restores SP and the callee-saved state. Caller-saved registers are not
    // preserved. Returns the entry's return value. The entry runs on the
    // arena stack; no host TEB fields are written (macOS has no host TEB).
    static HostStackSwitchResult enter(const StackDesc& stack,
                                       HostStackEntry entry,
                                       void* arg) noexcept;
};

}  // namespace age::engine::threads
