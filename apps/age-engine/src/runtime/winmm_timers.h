#pragma once

// age-engine multimedia timer service (WINMM timeSetEvent / timeKillEvent).
//
// Mirrors emulator-lift's WinmmTimerService (src/win32-obj/winmm_timers.*)
// re-expressed against the age-engine runtime:
//   * one mutex + condition variable guard the timer table, the id allocator
//     and the counters; the service thread never holds that mutex while it
//     runs a guest callback, so a callback may re-enter timeSetEvent /
//     timeKillEvent without deadlocking;
//   * one callback runs at a time; a one-shot timer keeps its record while
//     the callback is in flight (so a synchronous kill still finds it) and is
//     removed after the callback returns;
//   * TIME_KILL_SYNCHRONOUS waits for the in-flight callback (bounded by
//     Options::kill_wait_ms; 12 = MMSYSERR_ERROR is returned on timeout /
//     stopped / failed service, 11 = MMSYSERR_INVALIDPARAM for an unknown id);
//   * the guest TimeProc runs on a dedicated host thread with its own guest
//     ThreadCtx, a private guest TEB page and an arena-backed HostStack
//     (generated code takes the address of frame locals; those low-32-bit
//     values are only valid guest EAs when the host stack lives in the
//     MemoryArena).  ThreadActivation is bound for the duration of the call.
//
// Callback ABI: the flat boundary wrapper expects
//   uint32_t(uint32_t uID, uint32_t uMsg, uint32_t dwUser, uint32_t dw1,
//            uint32_t dw2)
// (the generated guest TimeProc 0x004D5E40 declares all five stack arguments
// and a u32 return; uMsg / dw1 / dw2 are 0 for TIME_CALLBACK_FUNCTION, exactly
// like lift's WinmmContext::beginFrame).

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "runtime/arena_stack.h"

namespace age::runtime {

class ProcessState;
struct ThreadCtx;

class WinmmTimerService {
public:
    struct Options {
        std::uint32_t kill_wait_ms = 5000;
        std::uint32_t shutdown_wait_ms = 10000;
    };

    explicit WinmmTimerService(ProcessState& process);
    ~WinmmTimerService();

    WinmmTimerService(const WinmmTimerService&) = delete;
    WinmmTimerService& operator=(const WinmmTimerService&) = delete;

    // Registers a timer on the calling guest thread's behalf.  Returns the
    // timer id (starting at 1) or 0 on failure (invalid callback ABI / start
    // failure / stopped or failed service / table full).  Never returns an id
    // for a timer that cannot fire.
    std::uint32_t set_event(ThreadCtx& caller, std::uint32_t delay_ms,
                            std::uint32_t resolution, std::uint32_t proc,
                            std::uint32_t user, std::uint32_t event);

    // 0 = success, 11 = unknown id, 12 = service stopped/failed or the
    // synchronous wait for the in-flight callback timed out.
    std::uint32_t kill_event(std::uint32_t id);

    // Stops the service thread and releases the private guest context.  Safe
    // to call more than once; called by ~ProcessState before the guest heap /
    // arena are torn down.
    void shutdown();

    bool started() const;
    bool failed(std::string* why = nullptr) const;
    std::uint64_t fires() const;

private:
    enum class State : std::uint8_t { Pending, Running };

    struct Entry {
        std::uint32_t id = 0;
        std::uint64_t due_ns = 0;
        std::uint64_t period_ns = 0;
        std::uint32_t proc = 0;
        std::uint32_t user = 0;
        std::uint32_t resolution = 0;
        bool oneshot = true;
        bool kill_synchronous = false;
        State state = State::Pending;
        bool cancel_requested = false;
    };

    struct Fire {
        std::uint32_t id = 0;
        std::uint32_t proc = 0;
        std::uint32_t user = 0;
    };

    struct CallbackContext {
        WinmmTimerService* service = nullptr;
        Fire fire;
    };

    bool prepare_guest_context(ThreadCtx& caller, std::string* err);
    bool start_if_needed(ThreadCtx& caller, std::string* err);
    bool resolve_callback(const ThreadCtx& caller, std::uint32_t proc,
                          std::string* err) const;
    bool run_callback(const Fire& fire, std::string* err);
    void service_main();
    void release_guest_context();
    static void callback_entry(void* raw);

    Entry* find_locked(std::uint32_t id);
    void erase_locked(std::uint32_t id);

    ProcessState& process_;
    Options options_{};

    // Protects timers_ / counters / lifecycle flags.
    mutable std::mutex mu_;
    std::condition_variable cv_;
    // Serializes first-arm guest context setup (never taken while mu_ is held
    // across guest execution).
    std::mutex prepare_mu_;

    std::thread thread_;
    std::thread::id service_thread_id_{};
    std::vector<Entry> timers_;
    std::uint32_t next_id_ = 1;
    std::uint64_t fires_ = 0;
    bool started_ = false;
    bool stopping_ = false;
    bool failed_ = false;
    bool thread_done_ = false;
    std::string failed_why_;

    // Private guest context for the callback thread.
    std::unique_ptr<ThreadCtx> guest_ctx_;
    std::uint32_t guest_teb_ = 0;
    std::uint32_t guest_gs_base_ = 0;
    HostStack stack_{};
    bool stack_valid_ = false;
};

}  // namespace age::runtime
