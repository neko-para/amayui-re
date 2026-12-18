#include "threads/thread_manager.h"

#include <memory>
#include <new>

namespace age::engine::threads {
namespace {

// Per-OS-thread binding. Each guest thread's own callback sees only its own
// GuestThreadCtx; TLS/FLS values live in that ctx, never here. This is not a
// TLS/FLS shim and the main thread is not bound by this slice.
thread_local GuestThreadCtx* t_current_thread_ctx = nullptr;

constexpr std::uint32_t kFirstThreadTid = 0x1000;
constexpr std::uint32_t kThreadTidStep = 4;
constexpr std::uint32_t kFirstThreadControlId = 1;

std::atomic<std::uint32_t> g_next_thread_tid{kFirstThreadTid};
std::atomic<std::uint32_t> g_next_thread_control_id{kFirstThreadControlId};

// The process main ctx is unique. This lock serializes acquireMain/releaseMain
// and guards the single active-main pointer; no guest code runs under it.
std::mutex g_main_mutex;
MainThreadControl* g_active_main = nullptr;

bool main_control_is_cleared(const MainThreadControl& control) noexcept {
    return !control.active && control.context == nullptr &&
           control.id == 0 && control.tid == 0 &&
           control.arena == nullptr &&
           control.owner_thread == std::thread::id{} &&
           control.context_storage.teb == 0 &&
           control.context_storage.tls_array == 0 &&
           control.context_storage.stack.region_low == 0 &&
           control.context_storage.owner == nullptr;
}

void clear_main_control(MainThreadControl& control) noexcept {
    control.active = false;
    control.context = nullptr;
    control.id = 0;
    control.tid = 0;
    control.arena = nullptr;
    control.owner_thread = std::thread::id{};
    control.context_storage = GuestThreadCtx{};
}

ThreadManagerStatus fail_stack_reserve(mem::Arena& arena,
                                       const mem::StackRegion& region,
                                       ThreadManagerStatus failure) {
    return arena.releaseStack(region).ok ? failure
                                         : ThreadManagerStatus::CleanupFailed;
}

// Process-wide monotonic id allocation. Returns 0 when the u32 space would
// wrap (no reuse, no fake id).
std::uint32_t allocateMonotonic(std::atomic<std::uint32_t>& counter,
                                std::uint32_t step) noexcept {
    std::uint32_t current = counter.load(std::memory_order_relaxed);
    for (;;) {
        if (current == 0) return 0;
        const std::uint64_t next =
            static_cast<std::uint64_t>(current) + static_cast<std::uint64_t>(step);
        if (next > 0xFFFFFFFFull) return 0;
        if (counter.compare_exchange_weak(
                current, static_cast<std::uint32_t>(next),
                std::memory_order_relaxed)) {
            return current;
        }
    }
}

// Host callback entry while the host SP is on the arena stack. Binds the
// thread's own ctx for exactly this callback and unbinds it before returning
// to the stack-switch stub (still on the arena stack).
std::uintptr_t arenaThreadEntry(void* arg) noexcept {
    auto* control = static_cast<ThreadControl*>(arg);
    GuestThreadCtx* ctx = control->context;
    t_current_thread_ctx = ctx;
    const std::uint32_t code = control->callback(ctx, control->parameter);
    t_current_thread_ctx = nullptr;
    return code;
}

// OS-thread wrapper: runs on the OS stack. Entering the arena stack is the
// only place the callback executes; after the switch returns, the OS stack is
// restored before the ctx/TEB/TLS/stack are released.
void guestThreadMain(ThreadControl* control) noexcept {
    GuestThreadCtx* ctx = control->context;
    HostStackSwitchResult switch_result;
    if (ctx != nullptr) {
        switch_result = HostStackSwitch::enter(ctx->stack, &arenaThreadEntry,
                                               control);
    } else {
        switch_result.status = HostStackSwitchStatus::InvalidStack;
    }
    t_current_thread_ctx = nullptr;

    bool cleanup_ok = false;
    if (control->context != nullptr && control->arena != nullptr) {
        cleanup_ok =
            destroyGuestThreadCtx(*control->arena, &control->context_storage);
        if (cleanup_ok) control->context = nullptr;
    }

    std::lock_guard<std::mutex> lock(control->mutex);
    control->stack_switch_ok =
        switch_result.status == HostStackSwitchStatus::Ok;
    control->cleanup_ok = cleanup_ok;
    control->exit_code.store(
        switch_result.status == HostStackSwitchStatus::Ok
            ? static_cast<std::uint32_t>(switch_result.value)
            : 0u);
    control->exit_signaled.store(true);
    control->state.store(ThreadLifecycle::Completed);
    control->cv.notify_all();
    // Generic wait-state notification (not a message). The predicate decides
    // whether exit/state is a success; ThreadWait::wake never sets success.
    ThreadWait::wake(*control);
}

}  // namespace

GuestThreadCtx* currentThreadCtx() noexcept {
    return t_current_thread_ctx;
}

GuestThreadCtx* currentGuestThreadCtx() noexcept {
    return t_current_thread_ctx;
}

ThreadManagerStatus ThreadManager::acquireMain(mem::Arena& arena,
                                               const MainThreadRequest& request,
                                               MainThreadControl* out) {
    if (out == nullptr) return ThreadManagerStatus::InvalidArgument;
    if (!kThreadManagerSupported) return ThreadManagerStatus::Unsupported;

    std::lock_guard<std::mutex> lock(g_main_mutex);
    if (!main_control_is_cleared(*out)) return ThreadManagerStatus::InvalidState;
    if (request.process_id == 0 || request.stack_usable_bytes == 0 ||
        request.stack_guard_bytes == 0 || request.stack_align == 0) {
        return ThreadManagerStatus::InvalidArgument;
    }
    if (arena.base() == 0) return ThreadManagerStatus::InvalidArgument;
    if (g_active_main != nullptr) return ThreadManagerStatus::InvalidState;
    if (t_current_thread_ctx != nullptr) return ThreadManagerStatus::InvalidState;

    mem::StackRequest stack_request;
    stack_request.usable_bytes = request.stack_usable_bytes;
    stack_request.guard_bytes = request.stack_guard_bytes;
    stack_request.align = request.stack_align;
    mem::StackRegion region;
    if (!arena.reserveStack(stack_request, &region).ok) {
        return ThreadManagerStatus::StackReserveFailed;
    }

    StackDesc stack;
    if (!makeStackDesc(region, &stack)) {
        return fail_stack_reserve(arena, region,
                                  ThreadManagerStatus::StackReserveFailed);
    }

    const std::uint32_t tid =
        allocateMonotonic(g_next_thread_tid, kThreadTidStep);
    const std::uint32_t id =
        allocateMonotonic(g_next_thread_control_id, 1);
    if (tid == 0 || id == 0) {
        return fail_stack_reserve(arena, region, ThreadManagerStatus::OutOfMemory);
    }

    GuestThreadCtxInit init;
    init.tid = tid;
    init.process_id = request.process_id;
    init.is_main = true;
    init.kind = ThreadKind::Main;
    init.peb_handle = request.peb_handle;
    if (!initGuestThreadCtx(arena, stack, init, &out->context_storage)) {
        return fail_stack_reserve(arena, region,
                                  ThreadManagerStatus::ContextInitFailed);
    }

    out->id = id;
    out->tid = tid;
    out->context = &out->context_storage;
    out->arena = &arena;
    out->owner_thread = std::this_thread::get_id();
    out->active = true;
    g_active_main = out;
    // Binding is last: until every allocation succeeded the calling thread's
    // previous (null) binding is unchanged.
    t_current_thread_ctx = out->context;
    return ThreadManagerStatus::Ok;
}

ThreadManagerStatus ThreadManager::releaseMain(mem::Arena& arena,
                                               MainThreadControl* control) {
    if (!kThreadManagerSupported) return ThreadManagerStatus::Unsupported;
    if (control == nullptr) return ThreadManagerStatus::InvalidArgument;

    std::lock_guard<std::mutex> lock(g_main_mutex);
    if (main_control_is_cleared(*control)) {
        // Idempotent on an already-released/never-acquired empty control, but
        // never claim success while some other main is active.
        return g_active_main == nullptr ? ThreadManagerStatus::Ok
                                        : ThreadManagerStatus::InvalidState;
    }
    if (!control->active || control->context == nullptr ||
        control->context != &control->context_storage ||
        control->arena != &arena || control->id == 0 ||
        control->tid == 0) {
        return ThreadManagerStatus::InvalidState;
    }
    if (g_active_main != control) return ThreadManagerStatus::InvalidState;
    if (control->owner_thread != std::this_thread::get_id()) {
        return ThreadManagerStatus::InvalidState;
    }
    if (t_current_thread_ctx != control->context) {
        return ThreadManagerStatus::InvalidState;
    }
    if (control->context_storage.owner != &arena) {
        return ThreadManagerStatus::InvalidState;
    }

    // Destroy before unbinding so a failed release leaves the binding and the
    // active control intact for a retry (destroy keeps remaining handles).
    if (!destroyGuestThreadCtx(arena, &control->context_storage)) {
        return ThreadManagerStatus::CleanupFailed;
    }

    t_current_thread_ctx = nullptr;
    g_active_main = nullptr;
    clear_main_control(*control);
    return ThreadManagerStatus::Ok;
}

ThreadManagerStatus ThreadManager::prepareGuestThread(
    mem::Arena& arena, const ThreadPrepareRequest& request,
    ThreadControl** out) {
    if (out != nullptr) *out = nullptr;
    if (!kThreadManagerSupported) return ThreadManagerStatus::Unsupported;
    if (out == nullptr) return ThreadManagerStatus::InvalidArgument;
    if (request.callback == nullptr || request.process_id == 0 ||
        request.stack_usable_bytes == 0 || request.stack_guard_bytes == 0 ||
        request.stack_align == 0) {
        return ThreadManagerStatus::InvalidArgument;
    }
    if (arena.base() == 0) return ThreadManagerStatus::InvalidArgument;

    std::unique_ptr<ThreadControl> control(new (std::nothrow) ThreadControl());
    if (!control) return ThreadManagerStatus::OutOfMemory;

    mem::StackRequest stack_request;
    stack_request.usable_bytes = request.stack_usable_bytes;
    stack_request.guard_bytes = request.stack_guard_bytes;
    stack_request.align = request.stack_align;
    mem::StackRegion region;
    if (!arena.reserveStack(stack_request, &region).ok) {
        return ThreadManagerStatus::StackReserveFailed;
    }

    StackDesc stack;
    if (!makeStackDesc(region, &stack)) {
        const mem::Result release = arena.releaseStack(region);
        return release.ok ? ThreadManagerStatus::StackReserveFailed
                          : ThreadManagerStatus::CleanupFailed;
    }

    const std::uint32_t tid =
        allocateMonotonic(g_next_thread_tid, kThreadTidStep);
    const std::uint32_t id =
        allocateMonotonic(g_next_thread_control_id, 1);
    if (tid == 0 || id == 0) {
        const mem::Result release = arena.releaseStack(region);
        return release.ok ? ThreadManagerStatus::OutOfMemory
                          : ThreadManagerStatus::CleanupFailed;
    }

    GuestThreadCtxInit init;
    init.tid = tid;
    init.process_id = request.process_id;
    init.is_main = false;
    init.kind = ThreadKind::GuestCreate;
    if (!initGuestThreadCtx(arena, stack, init, &control->context_storage)) {
        const mem::Result release = arena.releaseStack(region);
        return release.ok ? ThreadManagerStatus::ContextInitFailed
                          : ThreadManagerStatus::CleanupFailed;
    }

    control->id = id;
    control->tid = tid;
    control->callback = request.callback;
    control->parameter = request.parameter;
    control->arena = &arena;
    control->context = &control->context_storage;
    control->state.store(ThreadLifecycle::Prepared);
    *out = control.release();
    return ThreadManagerStatus::Ok;
}

ThreadManagerStatus ThreadManager::startGuestThread(ThreadControl* control) {
    if (!kThreadManagerSupported) return ThreadManagerStatus::Unsupported;
    if (control == nullptr) return ThreadManagerStatus::InvalidArgument;

    std::unique_lock<std::mutex> lock(control->mutex);
    if (control->state.load() != ThreadLifecycle::Prepared ||
        control->context == nullptr) {
        return ThreadManagerStatus::InvalidState;
    }

    // Mark Running before creating the thread so a fast callback cannot race
    // with the state assignment; the wrapper sets Completed under the mutex.
    control->state.store(ThreadLifecycle::Running);
    ThreadWait::wake(*control);
    try {
        control->thread = std::thread(&guestThreadMain, control);
    } catch (...) {
        // OS thread creation failed: roll the prepared resources back so no
        // half-initialized thread remains. The control stays Aborted and can
        // be released (or retried for cleanup via rollback).
        bool cleanup_ok = false;
        if (control->context != nullptr && control->arena != nullptr) {
            cleanup_ok = destroyGuestThreadCtx(*control->arena,
                                               &control->context_storage);
            if (cleanup_ok) control->context = nullptr;
        }
        control->cleanup_ok = cleanup_ok;
        control->state.store(ThreadLifecycle::Aborted);
        control->cv.notify_all();
        ThreadWait::wake(*control);
        return cleanup_ok ? ThreadManagerStatus::ThreadCreateFailed
                          : ThreadManagerStatus::CleanupFailed;
    }
    control->joinable = true;
    lock.unlock();
    return ThreadManagerStatus::Ok;
}

ThreadManagerStatus ThreadManager::rollbackPreparedThread(
    ThreadControl* control) {
    if (!kThreadManagerSupported) return ThreadManagerStatus::Unsupported;
    if (control == nullptr) return ThreadManagerStatus::InvalidArgument;

    std::lock_guard<std::mutex> lock(control->mutex);
    const ThreadLifecycle state = control->state.load();
    if (state != ThreadLifecycle::Prepared &&
        state != ThreadLifecycle::Aborted) {
        return ThreadManagerStatus::InvalidState;
    }

    bool cleanup_ok = control->context == nullptr;
    if (control->context != nullptr) {
        if (control->arena == nullptr) {
            cleanup_ok = false;
        } else {
            cleanup_ok = destroyGuestThreadCtx(*control->arena,
                                               &control->context_storage);
            if (cleanup_ok) control->context = nullptr;
        }
    }
    control->cleanup_ok = cleanup_ok;
    control->state.store(ThreadLifecycle::Aborted);
    ThreadWait::wake(*control);
    return cleanup_ok ? ThreadManagerStatus::Ok
                      : ThreadManagerStatus::CleanupFailed;
}

ThreadManagerStatus ThreadManager::joinGuestThread(ThreadControl* control,
                                                   ThreadJoinResult* out) {
    if (!kThreadManagerSupported) return ThreadManagerStatus::Unsupported;
    if (control == nullptr) return ThreadManagerStatus::InvalidArgument;

    std::unique_lock<std::mutex> lock(control->mutex);
    const ThreadLifecycle state = control->state.load();
    if (state == ThreadLifecycle::Joined ||
        state == ThreadLifecycle::Joining) {
        return ThreadManagerStatus::InvalidState;
    }
    if (state != ThreadLifecycle::Running &&
        state != ThreadLifecycle::Completed) {
        return ThreadManagerStatus::InvalidState;
    }
    if (control->thread.joinable() &&
        control->thread.get_id() == std::this_thread::get_id()) {
        return ThreadManagerStatus::InvalidArgument;  // self-join
    }
    if (state == ThreadLifecycle::Running) {
        control->cv.wait(lock, [control] {
            const ThreadLifecycle current = control->state.load();
            return current == ThreadLifecycle::Completed ||
                   current == ThreadLifecycle::Joining ||
                   current == ThreadLifecycle::Joined ||
                   current == ThreadLifecycle::Aborted;
        });
        if (control->state.load() != ThreadLifecycle::Completed) {
            return ThreadManagerStatus::InvalidState;
        }
    }
    if (control->thread.joinable() &&
        control->thread.get_id() == std::this_thread::get_id()) {
        return ThreadManagerStatus::InvalidArgument;  // self-join
    }

    control->state.store(ThreadLifecycle::Joining);
    lock.unlock();
    try {
        if (control->thread.joinable()) control->thread.join();
    } catch (...) {
        lock.lock();
        if (control->state.load() == ThreadLifecycle::Joining) {
            control->state.store(ThreadLifecycle::Completed);
        }
        ThreadWait::wake(*control);
        return ThreadManagerStatus::JoinFailed;
    }
    lock.lock();
    control->joinable = false;
    control->state.store(ThreadLifecycle::Joined);
    ThreadWait::wake(*control);
    if (out != nullptr) {
        out->exit_code = control->exit_code.load();
        out->cleanup_ok = control->cleanup_ok;
        out->stack_switch_ok = control->stack_switch_ok;
    }
    return ThreadManagerStatus::Ok;
}

ThreadManagerStatus ThreadManager::releaseThreadControl(
    ThreadControl* control) {
    if (!kThreadManagerSupported) return ThreadManagerStatus::Unsupported;
    if (control == nullptr) return ThreadManagerStatus::InvalidArgument;

    std::unique_lock<std::mutex> lock(control->mutex);
    const ThreadLifecycle state = control->state.load();
    if (state != ThreadLifecycle::Joined &&
        state != ThreadLifecycle::Aborted) {
        return ThreadManagerStatus::InvalidState;
    }
    if (control->thread.joinable()) return ThreadManagerStatus::InvalidState;

    // Active waiters are registered under wait_state.mutex. Closing here (and
    // refusing while any waiter is registered) means release never deletes a
    // control another call is blocked on; new wait calls also fail closed.
    if (!ThreadWait::closeForRelease(*control)) {
        return ThreadManagerStatus::InvalidState;
    }

    bool cleanup_ok = control->context == nullptr;
    if (control->context != nullptr) {
        if (control->arena == nullptr) {
            cleanup_ok = false;
        } else {
            cleanup_ok = destroyGuestThreadCtx(*control->arena,
                                               &control->context_storage);
            if (cleanup_ok) control->context = nullptr;
        }
    }
    control->cleanup_ok = cleanup_ok;
    if (!cleanup_ok) {
        ThreadWait::reopenAfterFailedRelease(*control);
        return ThreadManagerStatus::CleanupFailed;
    }
    lock.unlock();
    delete control;
    return ThreadManagerStatus::Ok;
}

}  // namespace age::engine::threads
