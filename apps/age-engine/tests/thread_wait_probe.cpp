// Module 05 ThreadWait probe: host-side blocking/wake/timeout on
// ThreadControl.wait_state (design 05 §3.7.4/§4.1.3, A16).
//
// Verifies only this slice: predicate satisfaction, timeout (including 0 /
// non-blocking and stale-wake rejection), explicit wake with no waiter and
// with multiple waiters (notify_all), repeated wait/wake without loss or
// spurious success, wait concurrent with join/rollback/release, a wait call
// made from an arena-stack callback, and the invariant that an active waiter
// prevents ThreadControl deletion. Real OS threads perform the waits/wakes.
//
// NOT tested/implemented here: MessagePort/message queues, object/event/
// semaphore semantics, WaitForSingleObject/WaitForMultipleObjects, Win32
// handles/handle tables, guest entry/ABI, FLS callbacks/PTD, TLS/FLS shim
// APIs, host TEB, exception/guard handling, Windows, or 05 S1 completion. No
// game/save/corpus data is used.

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/thread_manager.h"
#include "threads/thread_wait.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

namespace {

using age::engine::mem::Arena;
using age::engine::mem::ArenaConfig;
using age::engine::threads::GuestThreadCtx;
using age::engine::threads::ThreadControl;
using age::engine::threads::ThreadJoinResult;
using age::engine::threads::ThreadLifecycle;
using age::engine::threads::ThreadManager;
using age::engine::threads::ThreadManagerStatus;
using age::engine::threads::ThreadPrepareRequest;
using age::engine::threads::ThreadWait;
using age::engine::threads::ThreadWaitStatus;
using age::engine::threads::WaitPredicate;
using age::engine::threads::currentThreadCtx;
using age::engine::threads::kThreadManagerSupported;

using namespace std::chrono_literals;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr std::uint32_t kProcessId = 0x2468ACE0u;
constexpr std::uint64_t kStackUsableBytes = 512 * 1024;
constexpr std::uint64_t kStackGuardBytes = 64 * 1024;
constexpr std::uint32_t kStackAlign = 0x10000;
constexpr std::uint32_t kImmediateExit = 0x11u;
constexpr std::uint32_t kGatedExit = 0x5Au;
// A wake after the gate handshake must be observed immediately, not via the
// wait timeout. The bound is deliberately generous; a 1s timeout is the
// would-be fallback if notification were lost.
constexpr std::chrono::milliseconds kPromptWakeBound{800};

// A no-sleep handshake: the predicate evaluates while wait_state.mutex is held
// and notes that evaluation; the waker waits for that note before calling
// wake. No timeout-based sleeps are used for synchronization.
class PredicateGate {
public:
    void note() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++entries_;
        }
        cv_.notify_all();
    }

    bool waitForEntry(std::chrono::milliseconds timeout = 5000ms) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, timeout,
                            [this] { return entries_ > 0; });
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    int entries_ = 0;
};

struct RoundGate {
    std::mutex mutex;
    std::condition_variable cv;
    int checked_round = 0;
};

struct WorkerGate {
    std::mutex mutex;
    std::condition_variable cv;
    bool go = false;
};

std::uint32_t immediate_callback(GuestThreadCtx*, void*) noexcept {
    return kImmediateExit;
}

std::uint32_t gated_worker_callback(GuestThreadCtx*, void* parameter) {
    auto* gate = static_cast<WorkerGate*>(parameter);
    std::unique_lock<std::mutex> lock(gate->mutex);
    gate->cv.wait(lock, [gate] { return gate->go; });
    return kGatedExit;
}

ThreadControl* prepare_control(ThreadManager& manager, Arena& arena,
                               age::engine::threads::GuestThreadCallback callback,
                               void* parameter) {
    ThreadPrepareRequest request;
    request.callback = callback;
    request.parameter = parameter;
    request.process_id = kProcessId;
    request.stack_usable_bytes = kStackUsableBytes;
    request.stack_guard_bytes = kStackGuardBytes;
    request.stack_align = kStackAlign;
    ThreadControl* control = nullptr;
    const auto status = manager.prepareGuestThread(arena, request, &control);
    CHECK(status == ThreadManagerStatus::Ok);
    if (status != ThreadManagerStatus::Ok) return nullptr;
    CHECK(control != nullptr);
    return control;
}

void release_prepared(ThreadManager& manager, ThreadControl* control) {
    CHECK(manager.rollbackPreparedThread(control) == ThreadManagerStatus::Ok);
    CHECK(manager.releaseThreadControl(control) == ThreadManagerStatus::Ok);
}

void test_invalid_state_and_empty_predicate(ThreadManager& manager,
                                            Arena& arena) {
    ThreadControl empty;
    CHECK(ThreadWait::wait(empty, [] { return true; }, 0ms) ==
          ThreadWaitStatus::InvalidState);
    CHECK(ThreadWait::wait(empty, WaitPredicate{}, 0ms) ==
          ThreadWaitStatus::InvalidState);
    ThreadWait::wake(empty);  // no waiter: dropped, no crash

    ThreadControl* control =
        prepare_control(manager, arena, &immediate_callback, nullptr);
    if (control == nullptr) return;

    CHECK(ThreadWait::wait(*control, WaitPredicate{}, 0ms) ==
          ThreadWaitStatus::InvalidState);
    CHECK(ThreadWait::wait(*control, [] { return true; }, 0ms) ==
          ThreadWaitStatus::Satisfied);

    CHECK(manager.rollbackPreparedThread(control) == ThreadManagerStatus::Ok);
    // Aborted has no thread and no future exit: waiting is invalid.
    CHECK(ThreadWait::wait(*control, [] { return true; }, 0ms) ==
          ThreadWaitStatus::InvalidState);
    CHECK(manager.releaseThreadControl(control) == ThreadManagerStatus::Ok);
}

void test_timeout_semantics(ThreadManager& manager, Arena& arena) {
    ThreadControl* control =
        prepare_control(manager, arena, &immediate_callback, nullptr);
    if (control == nullptr) return;

    std::atomic<int> calls{0};
    const WaitPredicate false_predicate = [&calls] {
        calls.fetch_add(1);
        return false;
    };
    const WaitPredicate true_predicate = [&calls] {
        calls.fetch_add(1);
        return true;
    };

    // timeout=0: one predicate check, no block, no success without predicate.
    CHECK(ThreadWait::wait(*control, false_predicate, 0ms) ==
          ThreadWaitStatus::TimedOut);
    CHECK(calls.load() == 1);
    calls.store(0);
    CHECK(ThreadWait::wait(*control, true_predicate, 0ms) ==
          ThreadWaitStatus::Satisfied);
    CHECK(calls.load() == 1);

    // A wake with no waiter is stale: it must not turn a later wait into Woken.
    for (int i = 0; i < 4; ++i) ThreadWait::wake(*control);
    calls.store(0);
    CHECK(ThreadWait::wait(*control, false_predicate, 0ms) ==
          ThreadWaitStatus::TimedOut);
    CHECK(calls.load() == 1);

    // Positive timeout really waits instead of returning TimedOut immediately.
    const auto start = std::chrono::steady_clock::now();
    const auto timeout_status =
        ThreadWait::wait(*control, false_predicate, 30ms);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(timeout_status == ThreadWaitStatus::TimedOut);
    CHECK(elapsed >= 20ms);

    // Stale wake followed by a positive timeout must still time out, not Woken.
    for (int i = 0; i < 4; ++i) ThreadWait::wake(*control);
    CHECK(ThreadWait::wait(*control, false_predicate, 15ms) ==
          ThreadWaitStatus::TimedOut);

    release_prepared(manager, control);
}

void test_wake_and_satisfied(ThreadManager& manager, Arena& arena) {
    // Predicate stays false on an explicit wake => Woken, never Satisfied.
    ThreadControl* control =
        prepare_control(manager, arena, &immediate_callback, nullptr);
    if (control == nullptr) return;
    {
        PredicateGate gate;
        ThreadWaitStatus result = ThreadWaitStatus::InvalidState;
        std::thread waiter([&] {
            result = ThreadWait::wait(
                *control, [&gate] { gate.note(); return false; }, 1000ms);
        });
        CHECK(gate.waitForEntry());
        const auto wake_start = std::chrono::steady_clock::now();
        ThreadWait::wake(*control);
        waiter.join();
        CHECK(std::chrono::steady_clock::now() - wake_start <
              kPromptWakeBound);
        CHECK(result == ThreadWaitStatus::Woken);
    }
    release_prepared(manager, control);

    // Predicate becomes true before the wake => Satisfied.
    control = prepare_control(manager, arena, &immediate_callback, nullptr);
    if (control == nullptr) return;
    {
        PredicateGate gate;
        std::atomic<bool> ready{false};
        ThreadWaitStatus result = ThreadWaitStatus::InvalidState;
        std::thread waiter([&] {
            result = ThreadWait::wait(
                *control,
                [&gate, &ready] { gate.note(); return ready.load(); },
                1000ms);
        });
        CHECK(gate.waitForEntry());
        const auto wake_start = std::chrono::steady_clock::now();
        ready.store(true);
        ThreadWait::wake(*control);
        waiter.join();
        CHECK(std::chrono::steady_clock::now() - wake_start <
              kPromptWakeBound);
        CHECK(result == ThreadWaitStatus::Satisfied);
    }
    release_prepared(manager, control);
}

void test_multiple_waiters(ThreadManager& manager, Arena& arena) {
    ThreadControl* control =
        prepare_control(manager, arena, &immediate_callback, nullptr);
    if (control == nullptr) return;

    PredicateGate gate_one;
    PredicateGate gate_two;
    ThreadWaitStatus result_one = ThreadWaitStatus::InvalidState;
    ThreadWaitStatus result_two = ThreadWaitStatus::InvalidState;
    std::thread waiter_one([&] {
        result_one = ThreadWait::wait(
            *control, [&gate_one] { gate_one.note(); return false; }, 1000ms);
    });
    std::thread waiter_two([&] {
        result_two = ThreadWait::wait(
            *control, [&gate_two] { gate_two.note(); return false; }, 1000ms);
    });
    CHECK(gate_one.waitForEntry());
    CHECK(gate_two.waitForEntry());
    // One wake notifies every waiter; each still returns Woken (not success).
    const auto wake_start = std::chrono::steady_clock::now();
    ThreadWait::wake(*control);
    waiter_one.join();
    waiter_two.join();
    CHECK(std::chrono::steady_clock::now() - wake_start <
          kPromptWakeBound);
    CHECK(result_one == ThreadWaitStatus::Woken);
    CHECK(result_two == ThreadWaitStatus::Woken);

    release_prepared(manager, control);
}

void test_repeated_wait_wake(ThreadManager& manager, Arena& arena) {
    ThreadControl* control =
        prepare_control(manager, arena, &immediate_callback, nullptr);
    if (control == nullptr) return;

    constexpr int kRounds = 200;
    RoundGate gate;
    std::atomic<int> generation{0};
    std::atomic<int> failure_round{0};
    std::atomic<int> failure_status{
        static_cast<int>(ThreadWaitStatus::InvalidState)};

    std::thread waiter([&] {
        for (int round = 1; round <= kRounds; ++round) {
            const auto predicate = [&gate, &generation, round] {
                {
                    std::lock_guard<std::mutex> lock(gate.mutex);
                    if (round > gate.checked_round) {
                        gate.checked_round = round;
                    }
                }
                gate.cv.notify_all();
                return generation.load() >= round;
            };
            const auto status = ThreadWait::wait(*control, predicate, 1000ms);
            if (status != ThreadWaitStatus::Satisfied) {
                failure_round.store(round);
                failure_status.store(static_cast<int>(status));
                return;
            }
        }
    });

    for (int round = 1; round <= kRounds; ++round) {
        std::unique_lock<std::mutex> lock(gate.mutex);
        const bool entered = gate.cv.wait_for(
            lock, 2000ms, [&gate, round] { return gate.checked_round >= round; });
        lock.unlock();
        if (!entered) {
            CHECK(false);
            ThreadWait::wake(*control);
            break;
        }
        generation.store(round);
        ThreadWait::wake(*control);
    }
    waiter.join();
    CHECK(failure_round.load() == 0);
    CHECK(failure_status.load() ==
          static_cast<int>(ThreadWaitStatus::InvalidState));

    release_prepared(manager, control);
}

void test_wait_and_join(ThreadManager& manager, Arena& arena) {
    WorkerGate gate;
    ThreadControl* control =
        prepare_control(manager, arena, &gated_worker_callback, &gate);
    if (control == nullptr) return;
    CHECK(manager.startGuestThread(control) == ThreadManagerStatus::Ok);

    ThreadJoinResult join_result;
    ThreadManagerStatus join_status = ThreadManagerStatus::InvalidState;
    std::thread joiner([&] {
        join_status = manager.joinGuestThread(control, &join_result);
    });

    PredicateGate predicate_gate;
    ThreadWaitStatus wait_result = ThreadWaitStatus::InvalidState;
    std::thread waiter([&] {
        wait_result = ThreadWait::wait(
            *control,
            [&predicate_gate, control] {
                predicate_gate.note();
                return control->exit_signaled.load();
            },
            1000ms);
    });
    CHECK(predicate_gate.waitForEntry());
    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        gate.go = true;
    }
    gate.cv.notify_all();

    waiter.join();
    joiner.join();
    CHECK(wait_result == ThreadWaitStatus::Satisfied);
    CHECK(join_status == ThreadManagerStatus::Ok);
    CHECK(join_result.exit_code == kGatedExit);
    CHECK(join_result.cleanup_ok);
    CHECK(join_result.stack_switch_ok);
    CHECK(control->state.load() == ThreadLifecycle::Joined);
    CHECK(control->exit_signaled.load());
    CHECK(manager.releaseThreadControl(control) == ThreadManagerStatus::Ok);
}

void test_start_and_join_state_wakes(ThreadManager& manager, Arena& arena) {
    // Starting a Prepared control wakes waiters waiting on its state.
    WorkerGate gate;
    ThreadControl* control =
        prepare_control(manager, arena, &gated_worker_callback, &gate);
    if (control == nullptr) return;

    PredicateGate started_gate;
    ThreadWaitStatus result = ThreadWaitStatus::InvalidState;
    std::thread waiter([&] {
        result = ThreadWait::wait(
            *control, [&started_gate] { started_gate.note(); return false; },
            1000ms);
    });
    CHECK(started_gate.waitForEntry());
    const auto start_wake = std::chrono::steady_clock::now();
    CHECK(manager.startGuestThread(control) == ThreadManagerStatus::Ok);
    waiter.join();
    CHECK(std::chrono::steady_clock::now() - start_wake < kPromptWakeBound);
    // The Running transition is a generic wake; the predicate stayed false.
    CHECK(result == ThreadWaitStatus::Woken);

    {
        std::lock_guard<std::mutex> lock(gate.mutex);
        gate.go = true;
    }
    gate.cv.notify_all();
    ThreadJoinResult join_result;
    CHECK(manager.joinGuestThread(control, &join_result) ==
          ThreadManagerStatus::Ok);
    CHECK(manager.releaseThreadControl(control) == ThreadManagerStatus::Ok);

    // Join completion wakes a waiter whose predicate is the Joined state.
    WorkerGate second_gate;
    control = prepare_control(manager, arena, &gated_worker_callback,
                              &second_gate);
    if (control == nullptr) return;
    CHECK(manager.startGuestThread(control) == ThreadManagerStatus::Ok);
    {
        std::lock_guard<std::mutex> lock(second_gate.mutex);
        second_gate.go = true;
    }
    second_gate.cv.notify_all();
    CHECK(ThreadWait::wait(
              *control,
              [control] { return control->exit_signaled.load(); }, 1000ms) ==
          ThreadWaitStatus::Satisfied);

    PredicateGate joined_gate;
    ThreadWaitStatus joined_result = ThreadWaitStatus::InvalidState;
    std::thread joined_waiter([&] {
        joined_result = ThreadWait::wait(
            *control,
            [&joined_gate, control] {
                joined_gate.note();
                return control->state.load() == ThreadLifecycle::Joined;
            },
            1000ms);
    });
    CHECK(joined_gate.waitForEntry());
    const auto join_wake = std::chrono::steady_clock::now();
    ThreadManagerStatus second_join_status = ThreadManagerStatus::InvalidState;
    std::thread joiner([&] {
        second_join_status = manager.joinGuestThread(control, &join_result);
    });
    joined_waiter.join();
    joiner.join();
    CHECK(std::chrono::steady_clock::now() - join_wake < kPromptWakeBound);
    CHECK(joined_result == ThreadWaitStatus::Satisfied);
    CHECK(second_join_status == ThreadManagerStatus::Ok);
    CHECK(manager.releaseThreadControl(control) == ThreadManagerStatus::Ok);
}

void test_release_while_waiting(ThreadManager& manager, Arena& arena) {
    ThreadControl* control =
        prepare_control(manager, arena, &immediate_callback, nullptr);
    if (control == nullptr) return;
    CHECK(manager.startGuestThread(control) == ThreadManagerStatus::Ok);
    ThreadJoinResult join_result;
    CHECK(manager.joinGuestThread(control, &join_result) ==
          ThreadManagerStatus::Ok);

    PredicateGate gate;
    ThreadWaitStatus result = ThreadWaitStatus::InvalidState;
    std::thread waiter([&] {
        result = ThreadWait::wait(
            *control, [&gate] { gate.note(); return false; }, 1000ms);
    });
    const bool entered = gate.waitForEntry();
    CHECK(entered);
    if (!entered) {
        // Do not call release while a future waiter may be entering: let it
        // finish first, then release (failure path only).
        ThreadWait::wake(*control);
        waiter.join();
        CHECK(manager.releaseThreadControl(control) == ThreadManagerStatus::Ok);
        return;
    }

    // An active registered waiter makes release fail without deleting.
    CHECK(manager.releaseThreadControl(control) ==
          ThreadManagerStatus::InvalidState);
    CHECK(control->state.load() == ThreadLifecycle::Joined);
    const auto wake_start = std::chrono::steady_clock::now();
    ThreadWait::wake(*control);
    waiter.join();
    CHECK(std::chrono::steady_clock::now() - wake_start < kPromptWakeBound);
    CHECK(result == ThreadWaitStatus::Woken);
    CHECK(manager.releaseThreadControl(control) == ThreadManagerStatus::Ok);
}

void test_rollback_while_waiting(ThreadManager& manager, Arena& arena) {
    ThreadControl* control =
        prepare_control(manager, arena, &immediate_callback, nullptr);
    if (control == nullptr) return;

    PredicateGate gate;
    ThreadWaitStatus result = ThreadWaitStatus::InvalidState;
    std::thread waiter([&] {
        result = ThreadWait::wait(
            *control, [&gate] { gate.note(); return false; }, 1000ms);
    });
    CHECK(gate.waitForEntry());
    const auto rollback_wake = std::chrono::steady_clock::now();
    CHECK(manager.rollbackPreparedThread(control) == ThreadManagerStatus::Ok);
    waiter.join();
    CHECK(std::chrono::steady_clock::now() - rollback_wake <
          kPromptWakeBound);
    // Aborted is not waitable; the waiter must not report success/timeout.
    CHECK(result == ThreadWaitStatus::InvalidState);
    CHECK(manager.releaseThreadControl(control) == ThreadManagerStatus::Ok);
}

struct ArenaWaitParam {
    ThreadControl* target = nullptr;
    PredicateGate* gate = nullptr;
    std::atomic<bool>* ready = nullptr;
    ThreadWaitStatus result = ThreadWaitStatus::InvalidState;
    bool ctx_checked = false;
    bool ctx_ok = false;
};

std::uint32_t arena_waiter_callback(GuestThreadCtx* context, void* parameter) {
    auto* param = static_cast<ArenaWaitParam*>(parameter);
    param->ctx_checked = true;
    param->ctx_ok = context != nullptr && currentThreadCtx() == context &&
                    context != param->target->context;
    param->result = ThreadWait::wait(
        *param->target,
        [param] { param->gate->note(); return param->ready->load(); },
        1000ms);
    return static_cast<std::uint32_t>(param->result);
}

void test_wait_on_arena_stack(ThreadManager& manager, Arena& arena) {
    ThreadControl* target =
        prepare_control(manager, arena, &immediate_callback, nullptr);
    if (target == nullptr) return;

    PredicateGate gate;
    std::atomic<bool> ready{false};
    ArenaWaitParam param;
    param.target = target;
    param.gate = &gate;
    param.ready = &ready;

    ThreadControl* waiter_control =
        prepare_control(manager, arena, &arena_waiter_callback, &param);
    if (waiter_control == nullptr) {
        release_prepared(manager, target);
        return;
    }
    CHECK(manager.startGuestThread(waiter_control) == ThreadManagerStatus::Ok);
    CHECK(gate.waitForEntry());
    const auto wake_start = std::chrono::steady_clock::now();
    ready.store(true);
    ThreadWait::wake(*target);

    ThreadJoinResult join_result;
    CHECK(manager.joinGuestThread(waiter_control, &join_result) ==
          ThreadManagerStatus::Ok);
    CHECK(std::chrono::steady_clock::now() - wake_start <
          kPromptWakeBound);
    CHECK(param.ctx_checked);
    CHECK(param.ctx_ok);  // own ctx on its arena stack, not the target's
    CHECK(param.result == ThreadWaitStatus::Satisfied);
    CHECK(manager.releaseThreadControl(waiter_control) == ThreadManagerStatus::Ok);
    release_prepared(manager, target);
}

}  // namespace

int main() {
    std::printf("[threadwait] platform=%s supported=%d\n",
#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
                "macOS-arm64",
#else
                "other",
#endif
                static_cast<int>(kThreadManagerSupported));

    if (!kThreadManagerSupported) {
        // ThreadWait itself is host-only. Without the macOS arm64 ThreadManager
        // path, exercise the primitive on a bare control (no os thread/ctx/stack).
        ThreadControl control;
        control.state.store(ThreadLifecycle::Prepared);
        CHECK(ThreadWait::wait(control, [] { return false; }, 0ms) ==
              ThreadWaitStatus::TimedOut);
        CHECK(ThreadWait::wait(control, [] { return true; }, 0ms) ==
              ThreadWaitStatus::Satisfied);
        CHECK(ThreadWait::wait(control, WaitPredicate{}, 0ms) ==
              ThreadWaitStatus::InvalidState);
        ThreadControl empty;
        CHECK(ThreadWait::wait(empty, [] { return true; }, 0ms) ==
              ThreadWaitStatus::InvalidState);
        ThreadWait::wake(control);
        if (g_failures != 0) {
            std::fprintf(stderr, "age-engine-05-thread-wait: FAIL (%d)\n",
                         g_failures);
            return 1;
        }
        std::printf("age-engine-05-thread-wait: PASS (host-only, unsupported)\n");
        return 0;
    }

    Arena arena;
    ArenaConfig config{};
    std::string error;
    const auto init = arena.init(config, &error);
    CHECK(init.ok);
    if (!init.ok) {
        std::fprintf(stderr, "arena init failed: %s\n", error.c_str());
        return 1;
    }

    ThreadManager manager;
    test_invalid_state_and_empty_predicate(manager, arena);
    test_timeout_semantics(manager, arena);
    test_wake_and_satisfied(manager, arena);
    test_multiple_waiters(manager, arena);
    test_repeated_wait_wake(manager, arena);
    test_wait_and_join(manager, arena);
    test_start_and_join_state_wakes(manager, arena);
    test_release_while_waiting(manager, arena);
    test_rollback_while_waiting(manager, arena);
    test_wait_on_arena_stack(manager, arena);

    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-05-thread-wait: FAIL (%d failures)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-05-thread-wait: PASS (all ThreadWait invariants)\n");
    return 0;
}
