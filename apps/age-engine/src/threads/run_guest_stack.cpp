#include "threads/run_guest_stack.h"

#include <cstdint>

#include "threads/guest_thread_ctx.h"
#include "threads/stack_desc.h"
#include "threads/thread_manager.h"

#if defined(_WIN32) && defined(_M_X64)
#include <intrin.h>
#endif

namespace age::engine::threads {
namespace {

// Context identity required to run on its stack (design 05 §5.3). This does
// not add fields beyond the 05 data slice; stack validity is checked
// separately (isValidStackDesc) so the documented status order is preserved.
bool ctxIdentityValid(const GuestThreadCtx& ctx) noexcept {
    if (ctx.owner == nullptr) return false;
    if (ctx.stack.owner != &ctx) return false;
    if (ctx.teb == 0 || ctx.tls_array == 0) return false;
    if (ctx.tid == 0 || ctx.process_id == 0) return false;
    return true;
}

// Current host stack address, used only for region membership checks. On
// win64 _AddressOfReturnAddress() is stable under optimization (it is the
// return-address slot, not an arbitrary RSP sample). On macOS arm64 we read
// SP directly. Only HOST addresses are compared against host_base/host_top;
// the guest 32-bit top/usable_low are never used for this decision.
std::uintptr_t currentHostStackAddress() noexcept {
#if defined(_WIN32) && defined(_M_X64)
    return reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
#elif defined(__x86_64__)
    std::uintptr_t sp = 0;
    __asm__ __volatile__("movq %%rsp, %0" : "=r"(sp));
    return sp;
#elif defined(__APPLE__) && \
    (defined(__arm64__) || defined(__aarch64__))
    std::uintptr_t sp = 0;
    __asm__ __volatile__("mov %0, sp" : "=r"(sp));
    return sp;
#else
    return 0;
#endif
}

// True when addr is inside the host usable stack [host_base+guard, host_top).
// host_top is the exclusive stack top; the guard is never usable.
bool hostAddrIn(const StackDesc& stack, std::uintptr_t addr) noexcept {
    const std::uintptr_t usable_low =
        stack.host_base + static_cast<std::uintptr_t>(stack.guard_bytes);
    return addr >= usable_low && addr < stack.host_top;
}

// Mapping HostStackSwitch statuses back to the 05 primitive statuses.
RunOnGuestStackStatus mapSwitchStatus(HostStackSwitchStatus status) noexcept {
    switch (status) {
        case HostStackSwitchStatus::Ok:
            return RunOnGuestStackStatus::Ok;
        case HostStackSwitchStatus::Unsupported:
            return RunOnGuestStackStatus::Unsupported;
        case HostStackSwitchStatus::InvalidStack:
            return RunOnGuestStackStatus::InvalidStack;
        case HostStackSwitchStatus::InvalidEntry:
            return RunOnGuestStackStatus::InvalidEntry;
    }
    return RunOnGuestStackStatus::Unsupported;
}

}  // namespace

RunOnGuestStackResult run_on_guest_stack(GuestThreadCtx* context,
                                         HostStackEntry entry,
                                         void* arg) noexcept {
    RunOnGuestStackResult result;
    if (!kHostStackSwitchSupported) {
        result.status = RunOnGuestStackStatus::Unsupported;
        return result;
    }
    if (context == nullptr || !ctxIdentityValid(*context)) {
        result.status = RunOnGuestStackStatus::InvalidContext;
        return result;
    }
    if (entry == nullptr) {
        result.status = RunOnGuestStackStatus::InvalidEntry;
        return result;
    }
    if (!isValidStackDesc(context->stack)) {
        result.status = RunOnGuestStackStatus::InvalidStack;
        return result;
    }

    // Never auto-bind: the caller must have bound this context on this host
    // thread (acquireMain or the worker callback). A different bound context
    // while on its arena stack is a forbidden arena->arena switch.
    GuestThreadCtx* bound = currentGuestThreadCtx();
    if (bound != context) {
        if (bound != nullptr && isValidStackDesc(bound->stack) &&
            hostAddrIn(bound->stack, currentHostStackAddress())) {
            result.status = RunOnGuestStackStatus::NestedSwitch;
            return result;
        }
        result.status = RunOnGuestStackStatus::WrongThread;
        return result;
    }

    // Already on this context's arena stack: a plain direct call, no second
    // stack switch and no host TEB rewrite.
    if (hostAddrIn(context->stack, currentHostStackAddress())) {
        result.value = entry(arg);
        result.status = RunOnGuestStackStatus::Ok;
        return result;
    }

    const HostStackSwitchResult switched =
        HostStackSwitch::enter(context->stack, entry, arg);
    result.status = mapSwitchStatus(switched.status);
    if (result.status == RunOnGuestStackStatus::Ok) {
        result.value = switched.value;
    }
    return result;
}

}  // namespace age::engine::threads
