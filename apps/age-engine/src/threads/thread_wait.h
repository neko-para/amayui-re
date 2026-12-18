#pragma once

// Module 05 ThreadWait: the minimal host-side blocking/wake/timeout hook for
// ThreadControl (design 05 §3.7.4/§4.1.3, A16).
//
// Scope: wait on a ThreadControl's per-control wait_state (a host mutex/CV
// separate from the join CV) until a caller-supplied predicate is true, a
// timeout expires, or an explicit/state-change wake is observed. It does NOT
// implement MessagePort/message queues, object/synchronization semantics,
// WaitForSingleObject/WaitForMultipleObjects, Win32 handles, handle tables,
// guest ABI/entry, FLS callbacks/PTD, host TEB, exception/guard handling or
// Windows. Message/wait semantics belong to module 10; this slice only
// supplies blocking and wake-up.
//
// A blocked wait releases the wait_state mutex in the CV wait and holds no
// ThreadControl join mutex, arena lock or 10 service lock. A wake with no
// current waiter is a notification that is dropped: it is never queued as a
// future success. Waking does not itself satisfy a predicate; the predicate
// is always evaluated before a success status is returned.
//
// Caller contract:
//  * The ThreadControl must stay alive for the whole call. releaseThreadControl
//    refuses to delete a control with an active registered waiter and marks
//    its wait_state closed; callers must not start a new wait/wake concurrently
//    with release (no C++ object can make a freed pointer safe).
//  * The predicate runs with the wait_state mutex held. It must be quick and
//    must not block or take the ThreadControl join mutex; it may read atomics
//    and 10-owned state. Do not call wait/wake on the same control from it.
//  * A state change that should be observed by a waiter must be followed by
//    ThreadWait::wake (ThreadManager does this for Running/Completed/Aborted/
//    Joined transitions). Thread exit is a generic notification, not a
//    message: only the predicate decides whether it is a success.
//  * A waker should publish its own state before calling wake and must not
//    hold a lock that the predicate takes (wait_state -> predicate lock vs
//    that lock -> wake would deadlock). Prefer atomics or unlock, then wake.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>

namespace age::engine::threads {

struct ThreadControl;

// Timeout is in host milliseconds. Zero or negative means a non-blocking
// predicate check (timeout=0 never waits and never reports Woken).
using ThreadWaitTimeout = std::chrono::milliseconds;

// Caller-supplied satisfaction test (constructed by module 10). An empty
// predicate is InvalidState.
using WaitPredicate = std::function<bool()>;

enum class ThreadWaitStatus : std::uint8_t {
    Satisfied = 0,  // predicate returned true; the only success status
    TimedOut = 1,   // timeout expired (or timeout=0) while predicate stayed false
    Woken = 2,      // explicit/state-change wake observed while predicate was false
    InvalidState = 3,  // empty/aborted/closing control, empty predicate, or no wait state
};

// Per-control wait state embedded in ThreadControl (design 05 §4.1.3/§4.1.4).
// Separate from the join mutex/CV so join and wait/wake cannot consume each
// other's notifications. Threads waiting on the same control are woken
// together (notify_all); wake_generation is the notification epoch and is not
// a queued semaphore.
struct ThreadWaitState {
    ThreadWaitState() = default;
    ~ThreadWaitState() = default;
    ThreadWaitState(const ThreadWaitState&) = delete;
    ThreadWaitState& operator=(const ThreadWaitState&) = delete;

    std::mutex mutex;
    std::condition_variable cv;
    std::uint64_t wake_generation = 0;  // incremented by every wake
    std::uint32_t waiter_count = 0;     // currently registered wait calls
    bool closed = false;                // release started; no new waits
};

class ThreadWait {
public:
    // Blocks the calling host thread on control.wait_state until:
    //  * predicate() is true -> Satisfied;
    //  * timeout elapses (timeout>0) -> TimedOut;
    //  * wake(control) / a ThreadManager state-change wake is observed before
    //    the timeout and predicate is false -> Woken;
    //  * the control is Empty/Aborted or closing -> InvalidState.
    // timeout=0 evaluates predicate once and returns Satisfied or TimedOut.
    // Spurious CV wakeups are ignored (the epoch did not change); they never
    // produce Woken or Satisfied. Satisfied is returned only when predicate
    // itself returned true.
    static ThreadWaitStatus wait(ThreadControl& control,
                                 const WaitPredicate& predicate,
                                 ThreadWaitTimeout timeout);

    // Explicit wake for the control: increments the notification epoch and
    // wakes all current waiters. No waiter => the notification is dropped.
    // Does not set any predicate or message state.
    static void wake(ThreadControl& control);

    // Lifecycle integration used by ThreadManager::releaseThreadControl.
    // closeForRelease fails if a waiter is registered; otherwise it closes the
    // wait state so no new wait can start. reopenAfterFailedRelease undoes a
    // close when release cleanup fails. These are not message semantics.
    static bool closeForRelease(ThreadControl& control);
    static void reopenAfterFailedRelease(ThreadControl& control);
};

}  // namespace age::engine::threads
