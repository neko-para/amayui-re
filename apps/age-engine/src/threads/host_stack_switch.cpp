#include "threads/host_stack_switch.h"

#include <cstdint>

#include "memory/arena.h"

#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
// Implemented in host_stack_switch_arm64.S (C linkage symbol).
extern "C" std::uintptr_t ageHostStackSwitchArm64(
    std::uintptr_t new_sp, age::engine::threads::HostStackEntry entry,
    void* arg);
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
#include "threads/host_teb_win64.h"

// Implemented in host_stack_switch_win64.S (C linkage symbol). It saves,
// writes and restores the host TEB stack fields itself; this wrapper only
// validates and builds the HostStackBounds argument (no TEB write here).
extern "C" std::uintptr_t ageHostStackSwitchWin64(
    std::uintptr_t new_sp, age::engine::threads::HostStackEntry entry,
    void* arg, const age::engine::threads::HostStackBounds* bounds);
#endif

namespace age::engine::threads {

HostStackSwitchResult HostStackSwitch::enter(const StackDesc& stack,
                                             HostStackEntry entry,
                                             void* arg) noexcept {
    HostStackSwitchResult result;
#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
    if (!isValidStackDesc(stack)) {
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
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    if (!isValidStackDesc(stack)) {
        result.status = HostStackSwitchStatus::InvalidStack;
        return result;
    }
    if (entry == nullptr) {
        result.status = HostStackSwitchStatus::InvalidEntry;
        return result;
    }
    // Host TEB values: StackBase = host_top, StackLimit = host_base + guard,
    // DeallocationStack = host_base (W10 pending). makeHostStackBounds is the
    // single place that fills them. Validation failures above never reach the
    // stub, so they write no TEB.
    const HostStackBounds bounds = makeHostStackBounds(stack);
    result.value =
        ageHostStackSwitchWin64(stack.host_top, entry, arg, &bounds);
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
