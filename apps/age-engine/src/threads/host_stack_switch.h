#pragma once

// Module 05 (stack/threads/TLS): host SP switching primitive for the
// thread-entry / callback boundary described in design 05 §3.3.
//
// Scope: macOS arm64 and Windows x64. `HostStackSwitch::enter` switches the
// host SP to StackDesc.host_top (the host address of the guest StackDesc.top),
// saves and restores the host callee-saved state via the platform assembly
// stub (host_stack_switch_arm64.S: AAPCS64; host_stack_switch_win64.S: Win64
// ABI), and calls a host C++ callback with the platform ABI. On win64 the
// stub also saves, writes and restores the three host TEB stack fields
// (GS:[0x08]/[0x10]/[0x1478], see host_teb_win64.h) around the switch; it
// never writes the guest x86 TEB. Both wrappers validate the StackDesc and
// entry before touching the stub, so a rejected call writes no TEB.
//
// It does NOT implement a guest entry ABI, OS threads or thread entry,
// ThreadControl, TLS/FLS services/PTD, exception handling, guard-fault
// handling, or a second stack/page table.
//
// Every target without a stub returns HostStackSwitchStatus::Unsupported
// (compile-time constant kHostStackSwitchSupported is false); there is no C++
// fallback that pretends to switch stacks.
//
// Boundary: the entry callback is a terminate boundary. A host/guest C++
// exception (or longjmp) must NOT cross the manual stack switch, and the
// switch must not be placed inside a catch/cleanup/unwind path. The stubs have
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

#if defined(_WIN32) && defined(_M_X64)
#define AGE_ENGINE_HOST_STACK_SWITCH_WIN64 1
#else
#define AGE_ENGINE_HOST_STACK_SWITCH_WIN64 0
#endif

#define AGE_ENGINE_HOST_STACK_SWITCH_SUPPORTED \
    (AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64 != 0 || \
     AGE_ENGINE_HOST_STACK_SWITCH_WIN64 != 0)

namespace age::engine::threads {

// Compile-time platform gate; false means HostStackSwitch::enter always
// returns Unsupported and never calls the entry pointer.
inline constexpr bool kHostStackSwitchSupported =
    AGE_ENGINE_HOST_STACK_SWITCH_SUPPORTED;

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
// macOS arm64, RAX on win64) is propagated back by enter(). It must not
// throw/longjmp across the switch.
using HostStackEntry = std::uintptr_t (*)(void*);

class HostStackSwitch {
public:
    // Validates the StackDesc (structure, 16-byte top alignment, host bounds),
    // saves the host callee-saved state, switches SP to stack.host_top, calls
    // entry(arg) with the platform ABI, then restores SP and the callee-saved
    // state. Caller-saved registers are not preserved. Returns the entry's
    // return value. The entry runs on the arena stack.
    //   macOS arm64: saves x19-x28, x29/x30, d8-d15; no host TEB exists.
    //   win64: saves RBX/RBP/RDI/RSI/R12-R15 and XMM6-XMM15, reserves the
    //   32-byte shadow space, and saves/writes/restores the three host TEB
    //   stack fields (never the guest x86 TEB).
    // A rejected call (InvalidStack/InvalidEntry/Unsupported) does not invoke
    // the entry and does not write any TEB.
    static HostStackSwitchResult enter(const StackDesc& stack,
                                       HostStackEntry entry,
                                       void* arg) noexcept;
};

}  // namespace age::engine::threads
