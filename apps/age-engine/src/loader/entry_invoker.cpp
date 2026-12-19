#include "loader/entry_invoker.h"

#include <cstdint>

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/run_guest_stack.h"

namespace age::engine::startup {
namespace {

// Host-side state passed to the 05 HostStackEntry thunk. It lives on the
// caller's (OS) stack; the thunk reads it while running on the guest stack.
// The opaque adapter args are only forwarded, never read here.
struct InvokeThunkState {
    std::uint32_t (*invoke)(std::uint8_t* base, const void* args) = nullptr;
    std::uint8_t* base = nullptr;
    const void* args = nullptr;
    bool host_exception = false;
};

// The boundary frame the design requires inside the switched stack: any host
// C++ exception thrown by the adapter is caught here, on the guest stack, so it
// cannot unwind across the manual HostStackSwitch. The thunk itself remains
// noexcept toward 05; longjmp/terminate are not C++ exceptions and remain the
// caller's/process's terminate boundary.
std::uintptr_t invoke_entry_thunk(void* arg) noexcept {
    auto* state = static_cast<InvokeThunkState*>(arg);
    try {
        return static_cast<std::uintptr_t>(
            state->invoke(state->base, state->args));
    } catch (...) {
        state->host_exception = true;
        return 0;
    }
}

EntryInvokeStatus mapRunOnGuestStackStatus(
    threads::RunOnGuestStackStatus status) noexcept {
    using threads::RunOnGuestStackStatus;
    switch (status) {
        case RunOnGuestStackStatus::Ok:
            return EntryInvokeStatus::Ok;
        case RunOnGuestStackStatus::Unsupported:
            return EntryInvokeStatus::StackSwitchUnsupported;
        case RunOnGuestStackStatus::InvalidContext:
            return EntryInvokeStatus::InvalidContext;
        case RunOnGuestStackStatus::InvalidEntry:
            return EntryInvokeStatus::InvalidEntry;
        case RunOnGuestStackStatus::InvalidStack:
            return EntryInvokeStatus::InvalidStack;
        case RunOnGuestStackStatus::WrongThread:
            return EntryInvokeStatus::WrongThread;
        case RunOnGuestStackStatus::NestedSwitch:
            return EntryInvokeStatus::NestedSwitch;
    }
    return EntryInvokeStatus::HostInvariantFailure;
}

}  // namespace

EntryInvokeResult invoke_generated_entry(threads::GuestThreadCtx* ctx,
                                         mem::Arena& arena,
                                         EntryCall entry) noexcept {
    EntryInvokeResult result;

    // Fail closed before touching 05: there is no adapter to invoke, and the
    // adapter must never be called through a null pointer.
    if (entry.invoke == nullptr) {
        result.status = EntryInvokeStatus::InvalidEntry;
        return result;
    }

    // The arena base is the host pointer handed to the typed adapter. An
    // uninitialized arena has no usable base. A context owned by another arena
    // would be executed with the wrong base, so reject that host invariant
    // before any stack switch. A null/incomplete context (owner == nullptr or
    // other damaged fields) is still left to 05's InvalidContext check below.
    if (arena.base() == 0) {
        result.status = EntryInvokeStatus::HostInvariantFailure;
        return result;
    }
    if (ctx != nullptr && ctx->owner != nullptr && ctx->owner != &arena) {
        result.status = EntryInvokeStatus::HostInvariantFailure;
        return result;
    }

    InvokeThunkState state;
    state.invoke = entry.invoke;
    state.base = reinterpret_cast<std::uint8_t*>(arena.base());
    state.args = entry.args;

    // The only execution path: 05 validates platform/context/stack/binding,
    // switches to (or reuses) the guest arena stack, and invokes the thunk
    // once. No acquireMain/bind/create happens here.
    const threads::RunOnGuestStackResult run =
        threads::run_on_guest_stack(ctx, &invoke_entry_thunk, &state);

    if (run.status != threads::RunOnGuestStackStatus::Ok) {
        result.status = mapRunOnGuestStackStatus(run.status);
        result.guest_return = 0;
        return result;
    }

    // 05 returned Ok: the adapter was invoked. A host exception caught inside
    // the switched boundary frame or an out-of-range host value is a host
    // invariant failure, never a guest result.
    if (state.host_exception) {
        result.status = EntryInvokeStatus::HostInvariantFailure;
        result.guest_return = 0;
        return result;
    }
    if (run.value > static_cast<std::uintptr_t>(0xFFFFFFFFu)) {
        result.status = EntryInvokeStatus::HostInvariantFailure;
        result.guest_return = 0;
        return result;
    }

    result.status = EntryInvokeStatus::Ok;
    result.guest_return = static_cast<std::uint32_t>(run.value);
    return result;
}

}  // namespace age::engine::startup
