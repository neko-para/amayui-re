#include "threads/host_stack_switch.h"

#include <cstdint>

#include "memory/arena.h"

#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
// Implemented in host_stack_switch_arm64.S (C linkage symbol).
extern "C" std::uintptr_t ageHostStackSwitchArm64(
    std::uintptr_t new_sp, age::engine::threads::HostStackEntry entry,
    void* arg);
#endif

namespace age::engine::threads {
namespace {

// Structural validation of the 05 StackDesc before switching. This mirrors the
// A8/P4 invariants: usable_low == region_low + guard_bytes (not region_low),
// top == usable_low + usable_bytes, host bounds match guard+usable, and both
// top addresses are 16-byte aligned. The switch target itself is host_top (the
// host address of guest top), never the 32-bit guest top as a host address.
bool validStackDesc(const StackDesc& stack) noexcept {
    if (stack.region_kind != mem::RegionKind::Stack) return false;
    if (stack.region_low == 0 || stack.guard_bytes == 0 ||
        stack.usable_bytes == 0) {
        return false;
    }
    const std::uint64_t region_low = stack.region_low;
    const std::uint64_t guard_bytes = stack.guard_bytes;
    const std::uint64_t usable_bytes = stack.usable_bytes;
    if (static_cast<std::uint64_t>(stack.usable_low) !=
        region_low + guard_bytes) {
        return false;
    }
    if (static_cast<std::uint64_t>(stack.top) !=
        static_cast<std::uint64_t>(stack.usable_low) + usable_bytes) {
        return false;
    }
    if (stack.host_base == 0 || stack.host_top <= stack.host_base) return false;
    if (stack.host_top - stack.host_base != guard_bytes + usable_bytes) {
        return false;
    }
    if ((stack.top & 15u) != 0) return false;
    if ((stack.host_top & 15u) != 0) return false;
    return true;
}

}  // namespace

HostStackSwitchResult HostStackSwitch::enter(const StackDesc& stack,
                                             HostStackEntry entry,
                                             void* arg) noexcept {
    HostStackSwitchResult result;
#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
    if (!validStackDesc(stack)) {
        result.status = HostStackSwitchStatus::InvalidStack;
        return result;
    }
    if (entry == nullptr) {
        result.status = HostStackSwitchStatus::InvalidEntry;
        return result;
    }
    result.value = ageHostStackSwitchArm64(stack.host_top, entry, arg);
    result.status = HostStackSwitchStatus::Ok;
    return result;
#else
    (void)stack;
    (void)entry;
    (void)arg;
    result.status = HostStackSwitchStatus::Unsupported;
    return result;
#endif
}

}  // namespace age::engine::threads
