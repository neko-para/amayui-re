#pragma once

// Internal synchronization helpers shared between kernel32_sync_mem.cpp and
// kernel32_thread_slist.cpp.  Not part of the guest ABI surface.

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace age::runtime {
class ProcessState;
struct ThreadCtx;
}  // namespace age::runtime

namespace age::runtime::win32::kernel32 {

// SemaphoreState is stored in HandleTable under HandleTag::Mutex (the fixed
// handle table has no Semaphore tag and no other object uses HandleTag::Mutex).
struct SemaphoreState {
    std::mutex mutex;
    std::condition_variable cv;
    std::int32_t count = 0;
    std::int32_t max_count = 0;
    ProcessState* owner = nullptr;
    std::string name;
};

// Looks up a live SemaphoreState (HandleTag::Mutex) handle.
std::shared_ptr<SemaphoreState> lookup_semaphore(ThreadCtx& thread,
                                                 std::uint32_t handle);

// Blocks until count > 0, timeout expires, or INFINITE.  Decrements count on
// success and returns WAIT_OBJECT_0 (0) or WAIT_TIMEOUT (258).
std::uint32_t wait_semaphore_state(SemaphoreState& state,
                                   std::uint32_t timeout_ms);

// Wakes all WaitForMultipleObjects waiters.  Callers must NOT hold an
// EventState or SemaphoreState mutex when calling this function.
void notify_multi_waiters();

}  // namespace age::runtime::win32::kernel32
