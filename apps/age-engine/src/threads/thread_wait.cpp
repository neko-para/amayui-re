#include "threads/thread_wait.h"

#include "threads/thread_manager.h"

namespace age::engine::threads {
namespace {

bool waitable_state(ThreadLifecycle state) noexcept {
    switch (state) {
        case ThreadLifecycle::Prepared:
        case ThreadLifecycle::Running:
        case ThreadLifecycle::Completed:
        case ThreadLifecycle::Joining:
        case ThreadLifecycle::Joined:
            return true;
        case ThreadLifecycle::Empty:
        case ThreadLifecycle::Aborted:
            return false;
    }
    return false;
}

// The waiter_count increment/decrement is always done with wait_state.mutex
// held by the wait call's unique_lock (declared before this guard, so this
// guard runs first and the lock is still held).
struct WaiterCountGuard {
    ThreadWaitState& state;
    explicit WaiterCountGuard(ThreadWaitState& wait_state) noexcept
        : state(wait_state) {
        ++state.waiter_count;
    }
    ~WaiterCountGuard() { --state.waiter_count; }
    WaiterCountGuard(const WaiterCountGuard&) = delete;
    WaiterCountGuard& operator=(const WaiterCountGuard&) = delete;
};

}  // namespace

ThreadWaitStatus ThreadWait::wait(ThreadControl& control,
                                  const WaitPredicate& predicate,
                                  ThreadWaitTimeout timeout) {
    if (!predicate) return ThreadWaitStatus::InvalidState;

    ThreadWaitState& ws = control.wait_state;
    std::unique_lock<std::mutex> lock(ws.mutex);
    if (ws.closed) return ThreadWaitStatus::InvalidState;
    if (!waitable_state(control.state.load())) {
        return ThreadWaitStatus::InvalidState;
    }

    WaiterCountGuard waiter(ws);

    if (predicate()) return ThreadWaitStatus::Satisfied;
    if (timeout.count() <= 0) return ThreadWaitStatus::TimedOut;

    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + timeout;
    // Captured after the predicate check under the same lock: wakes that
    // happened before this wait (including wakes with no waiter) are stale and
    // never turn into Woken/Satisfied. Only a later epoch change does.
    const std::uint64_t observed_generation = ws.wake_generation;

    for (;;) {
        if (ws.closed) return ThreadWaitStatus::InvalidState;
        if (!waitable_state(control.state.load())) {
            return ThreadWaitStatus::InvalidState;
        }
        if (predicate()) return ThreadWaitStatus::Satisfied;
        if (ws.wake_generation != observed_generation) {
            return ThreadWaitStatus::Woken;
        }
        if (Clock::now() >= deadline) return ThreadWaitStatus::TimedOut;
        // Spurious and unrelated CV wakeups loop back; only the epoch check
        // above can produce Woken. The mutex is released while blocked.
        ws.cv.wait_until(lock, deadline);
    }
}

void ThreadWait::wake(ThreadControl& control) {
    ThreadWaitState& ws = control.wait_state;
    std::lock_guard<std::mutex> lock(ws.mutex);
    if (ws.closed) return;
    ++ws.wake_generation;
    ws.cv.notify_all();
}

bool ThreadWait::closeForRelease(ThreadControl& control) {
    ThreadWaitState& ws = control.wait_state;
    std::lock_guard<std::mutex> lock(ws.mutex);
    if (ws.waiter_count != 0) return false;
    ws.closed = true;
    return true;
}

void ThreadWait::reopenAfterFailedRelease(ThreadControl& control) {
    ThreadWaitState& ws = control.wait_state;
    std::lock_guard<std::mutex> lock(ws.mutex);
    if (ws.waiter_count == 0) ws.closed = false;
}

}  // namespace age::engine::threads
