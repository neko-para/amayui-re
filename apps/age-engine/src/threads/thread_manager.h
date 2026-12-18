#pragma once

// Module 05 (stack/threads/TLS): minimal OS-thread lifecycle around a
// GuestThreadCtx and its arena stack (design 05 §3.7/§4.2.1, A16).
//
// Scope (macOS arm64 only, same platform gate as HostStackSwitch): create a
// real OS thread that binds its own GuestThreadCtx, enters the guest arena
// stack through HostStackSwitch::enter, runs a host C++ callback, switches
// back to the OS stack, records the result, and releases the ctx/TEB/TLS and
// stack reservation. prepareGuestThread runs on the caller's thread and
// allocates the tid/ThreadControl/GuestThreadCtx/StackRegion/TEB/TLS.
//
// This is a minimal thread lifecycle, NOT 05 S1 completion. It does NOT
// implement guest function calls or the guest ABI (02), the Win32
// CreateThread API/parameter validation/handle creation/wait semantics (10),
// ThreadWait/MessagePort, TLS/FLS shim APIs, FLS callbacks, PTD, host TEB
// fields, exception/guard handling, Windows, or any second stack/page table.
// The callback is a host function pointer, never a guest start routine.
//
// A ThreadControl is host data (not a guest handle). The caller releases it
// with releaseThreadControl() after rollbackPreparedThread() (or a failed
// start, which rolls back) or after joinGuestThread().

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/host_stack_switch.h"

namespace age::engine::threads {

// Same gate as the host stack switch: true only for macOS arm64. False means
// every ThreadManager operation returns Unsupported and no thread/stack is
// created (there is no fake C++ thread path).
inline constexpr bool kThreadManagerSupported = kHostStackSwitchSupported;

// Host C++ callback executed on the arena stack. This is not a guest ABI
// entry/start routine; module 02's guest-call lowering is out of scope. The
// return value becomes the thread exit code. The callback must not
// throw/longjmp across the stack switch (the entry is a terminate boundary).
using GuestThreadCallback = std::uint32_t (*)(GuestThreadCtx* context,
                                              void* parameter);

// Minimal ThreadControl lifecycle. `Prepared` owns ctx/TEB/TLS/stack and has
// no OS thread; `Running` has one; `Completed` means the callback returned and
// the ctx/TEB/TLS/stack were released on the OS stack after switching back,
// and the exit signal was raised; `Joining`/`Joined` track join; `Aborted`
// means a prepared thread was rolled back (or start failed and rolled back)
// and its resources were released.
enum class ThreadLifecycle : std::uint8_t {
    Empty = 0,
    Prepared,
    Running,
    Completed,
    Joining,
    Joined,
    Aborted,
};

enum class ThreadManagerStatus : std::uint8_t {
    Ok = 0,
    Unsupported = 1,
    InvalidArgument = 2,
    InvalidState = 3,
    OutOfMemory = 4,
    StackReserveFailed = 5,
    ContextInitFailed = 6,
    ThreadCreateFailed = 7,
    JoinFailed = 8,
    CleanupFailed = 9,
};

struct ThreadPrepareRequest {
    GuestThreadCallback callback = nullptr;  // host callback, not guest start
    void* parameter = nullptr;               // host parameter, not guest lpParameter
    std::uint32_t process_id = 0;            // 01's PID; must be non-zero
    std::uint64_t stack_usable_bytes = 512 * 1024;
    std::uint64_t stack_guard_bytes = 64 * 1024;
    std::uint32_t stack_align = 0x10000;
};

struct ThreadJoinResult {
    std::uint32_t exit_code = 0;
    bool cleanup_ok = false;       // ctx/TEB/TLS/stack fully released
    bool stack_switch_ok = false;  // HostStackSwitch::enter returned Ok
};

// Minimal ThreadControl data (design 05 §4.1.3 without handle/priority/wait
// state/message port). Its `tid` is process-wide monotonic (guest identity);
// `id` is a process-wide monotonic host control id. The context is associated
// while Prepared/Running and is null once its pages/stack have been released.
struct ThreadControl {
    ThreadControl() = default;
    ThreadControl(const ThreadControl&) = delete;
    ThreadControl& operator=(const ThreadControl&) = delete;

    std::uint32_t id = 0;       // host control id (monotonic, not a guest handle)
    std::uint32_t tid = 0;      // guest thread id (monotonic across the process)
    GuestThreadCtx* context = nullptr;  // valid while Prepared/Running; null after release

    std::atomic<ThreadLifecycle> state{ThreadLifecycle::Empty};
    std::atomic<std::uint32_t> exit_code{0};
    // Raised after the callback returned to the OS stack and cleanup was
    // attempted; cleanup_ok says whether ctx/TEB/TLS/stack release succeeded.
    std::atomic<bool> exit_signaled{false};

    bool joinable = false;      // OS thread exists and has not been joined
    bool cleanup_ok = false;    // ctx/TEB/TLS/stack fully released
    bool stack_switch_ok = false;

    // Internals (host-only; not guest data). The callback is a host function,
    // and the parameter is a host pointer, never a guest ABI call.
    GuestThreadCallback callback = nullptr;
    void* parameter = nullptr;
    mem::Arena* arena = nullptr;
    GuestThreadCtx context_storage{};
    std::thread thread;
    std::mutex mutex;
    std::condition_variable cv;
};

// Per-OS-thread bound GuestThreadCtx, bound only while its own callback runs
// on the arena stack (not a TLS/FLS shim, never shared between contexts). The
// main thread is not bound by this slice; returns nullptr on unbound threads.
GuestThreadCtx* currentThreadCtx() noexcept;

class ThreadManager {
public:
    ThreadManager() noexcept = default;
    ~ThreadManager() = default;
    ThreadManager(const ThreadManager&) = delete;
    ThreadManager& operator=(const ThreadManager&) = delete;

    // Caller-thread preparation: allocates a process-wide tid and a
    // ThreadControl, reserves a 04 StackRegion, builds its 05 StackDesc, and
    // initializes a GuestCreate GuestThreadCtx (TEB/TLS pages, zero
    // TLS/FLS truth). On failure *out is null and nothing is left allocated.
    ThreadManagerStatus prepareGuestThread(mem::Arena& arena,
                                           const ThreadPrepareRequest& request,
                                           ThreadControl** out);

    // Creates the real OS thread. The wrapper binds its own ctx, enters the
    // arena stack via HostStackSwitch::enter, runs request.callback, switches
    // back to the OS stack, records the result, and releases the
    // ctx/TEB/TLS/stack. There is no CREATE_SUSPENDED gate in this slice.
    // Calling start twice is InvalidState. An OS thread creation failure rolls
    // the prepared resources back and leaves the control Aborted.
    ThreadManagerStatus startGuestThread(ThreadControl* control);

    // Releases a Prepared control's ctx/TEB/TLS/stack without starting it and
    // marks it Aborted. Idempotent on Aborted while cleanup remains possible.
    // InvalidState once the OS thread was started.
    ThreadManagerStatus rollbackPreparedThread(ThreadControl* control);

    // Waits for the OS thread to finish and joins it, returning the exit code
    // and cleanup/switch status. Only one join succeeds; repeated/before-start
    // joins are InvalidState. Does not delete the control.
    ThreadManagerStatus joinGuestThread(ThreadControl* control,
                                        ThreadJoinResult* out);

    // Deletes a Joined or Aborted control. InvalidState while Prepared,
    // Running, Completed (not joined) or Joining. If a previous cleanup
    // attempt left resources (cleanup_ok == false), this retries the release
    // and returns CleanupFailed rather than deleting a leaking control. The
    // caller must not use the pointer after Ok.
    ThreadManagerStatus releaseThreadControl(ThreadControl* control);
};

}  // namespace age::engine::threads
