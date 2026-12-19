#pragma once

// Module 05 (stack/threads/TLS): minimal OS-thread lifecycle around a
// GuestThreadCtx and its arena stack (design 05 §3.7/§4.2.1, A16).
//
// Scope (macOS arm64 or win64, same platform gate as HostStackSwitch): create
// a real OS thread that binds its own GuestThreadCtx, enters the guest arena
// stack through HostStackSwitch::enter, runs a host C++ callback, switches
// back to the OS stack, records the result, and releases the ctx/TEB/TLS and
// stack reservation. prepareGuestThread runs on the caller's thread and
// allocates the tid/ThreadControl/GuestThreadCtx/StackRegion/TEB/TLS.
//
// This is a minimal thread lifecycle, NOT 05 S1 completion. It does NOT
// implement guest function calls or the guest ABI (02), the Win32
// CreateThread API/parameter validation/handle creation/wait semantics (10),
// MessagePort/message queues, TLS/FLS shim APIs, FLS callbacks, PTD, exception/
// guard handling, Windows, or any second stack/page table. The win64 host TEB
// stack fields are saved/written/restored by the HostStackSwitch win64 stub
// around the switch; ThreadManager itself writes no host TEB fields.
// The host-side ThreadWait blocking/wake hook is in thread_wait.h and is
// notified on control state changes; it does not add message semantics.
// The callback is a host function pointer, never a guest start routine.
//
// A ThreadControl is host data (not a guest handle). The caller releases it
// with releaseThreadControl() after rollbackPreparedThread() (or a failed
// start, which rolls back) or after joinGuestThread().
//
// The main-thread slice is data/binding only: acquireMain creates and binds a
// main GuestThreadCtx (is_main=true, kind Main) on the calling host thread and
// releaseMain unbinds and releases it. It creates no OS thread, performs no
// host stack switch and enters no guest code; 01 still drives the stack switch
// and guest entry later.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/host_stack_switch.h"
#include "threads/thread_wait.h"

namespace age::engine::threads {

// Same gate as the host stack switch: true on macOS arm64 and win64. False
// means every ThreadManager operation returns Unsupported and no thread/stack
// is created (there is no fake C++ thread path).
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

// Minimal ThreadControl data (design 05 §4.1.3 without handle/priority/
// message port; wait_state is the host ThreadWait hook). Its `tid` is
// process-wide monotonic (guest identity); `id` is a process-wide monotonic
// host control id. The context is associated while Prepared/Running and is
// null once its pages/stack have been released.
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
    // Host blocking/wake state for module 10's Wait*/MessagePort (design 05
    // §3.7.4/§4.1.3). It has its own mutex/CV, separate from the join cv above.
    ThreadWaitState wait_state;
};

// Main-thread creation request. process_id is 01's PID (must be non-zero);
// peb_handle is 01's PEB handle (05 stores it, never creates a PEB). Stack
// sizes/alignment follow the same 04 reserveStack contract as prepare.
struct MainThreadRequest {
    std::uint32_t process_id = 0;
    std::uint32_t peb_handle = 0;  // stored in ctx/TEB only; 01 owns the PEB
    std::uint64_t stack_usable_bytes = 512 * 1024;
    std::uint64_t stack_guard_bytes = 64 * 1024;
    std::uint32_t stack_align = 0x10000;
};

// Caller-owned main-thread control/context holder (host data, not a guest
// handle and not a ThreadControl: there is no OS thread, exit code, wait or
// join state). `context` points at the embedded ctx while active. The object
// must stay at a stable address while active; acquireMain/releaseMain never
// heap-allocate it. releaseMain clears every field and destroys the ctx.
struct MainThreadControl {
    MainThreadControl() noexcept = default;
    ~MainThreadControl() = default;
    MainThreadControl(const MainThreadControl&) = delete;
    MainThreadControl& operator=(const MainThreadControl&) = delete;
    MainThreadControl(MainThreadControl&&) = delete;
    MainThreadControl& operator=(MainThreadControl&&) = delete;

    std::uint32_t id = 0;      // process-wide monotonic host control id
    std::uint32_t tid = 0;     // process-wide monotonic guest tid
    GuestThreadCtx* context = nullptr;  // &context_storage while active
    bool active = false;

    // Internals (host-only; not guest data). `context_storage` is returned to
    // zero by releaseMain; `owner_thread` is the host thread that acquired it.
    GuestThreadCtx context_storage{};
    mem::Arena* arena = nullptr;
    std::thread::id owner_thread{};
};

// Per-OS-thread bound GuestThreadCtx: the main bind (acquireMain until
// releaseMain) or a worker callback's own ctx while that callback runs. Not a
// TLS/FLS shim, never shared between contexts. currentGuestThreadCtx() is the
// same binding under the name used by design 05 §4.2.3/10 shim callers;
// currentThreadCtx() keeps the §4.3 API name. Both return nullptr on unbound
// threads.
GuestThreadCtx* currentThreadCtx() noexcept;
GuestThreadCtx* currentGuestThreadCtx() noexcept;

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

    // Main-thread data/binding slice (design 05 §3.7/§4.2.1). On the calling
    // host thread: allocates the process-wide main tid/id, reserves a 04
    // StackRegion, builds its 05 StackDesc, initializes a GuestCreate-like
    // ctx with is_main=true/kind Main (TEB/TLS pages, zero TLS/FLS truth),
    // binds it as the thread's current ctx and fills `out`. No OS thread is
    // created and no stack switch/guest entry occurs. `out` must be empty; a
    // second main (or an already-bound host thread) returns InvalidState
    // without touching existing resources/binding. Any failure leaves `out`
    // untouched (null/empty for a fresh out) and releases all allocations.
    ThreadManagerStatus acquireMain(mem::Arena& arena,
                                    const MainThreadRequest& request,
                                    MainThreadControl* out);

    // Releases the main ctx bound to the calling host thread: validates the
    // control is the active process main, belongs to this host thread and is
    // the current thread_local binding, then destroys its TEB/TLS/stack,
    // clears the binding and zeroes the control. Wrong owner/binding/state is
    // rejected without changing anything. Releasing an already-released (or
    // never-acquired) empty control is a no-op Ok while no other main is
    // active; a cleanup failure returns CleanupFailed and keeps the binding
    // for a retry.
    ThreadManagerStatus releaseMain(mem::Arena& arena,
                                    MainThreadControl* control);
};

}  // namespace age::engine::threads
