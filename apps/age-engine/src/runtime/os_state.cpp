#include "os_state.h"

#include <cstddef>
#include <cstdint>

#include "audio.h"
#include "winmm_timers.h"

namespace age::runtime {

ThreadCtx::ThreadCtx(ProcessState& owner) : process(&owner) {
    tls_values.assign(owner.tls_slot_count(), 0);
    fls_values.assign(owner.fls_slot_count(), 0);
}

ThreadCtx::~ThreadCtx() {
    // Destroying a context while it is still bound would leave g_active_thread
    // dangling.  Fail hard instead of silently restoring a stale pointer.
    if (g_active_thread == this) {
        std::abort();
    }
    if (frame_stack_base != 0 && process != nullptr) {
        process->memory().virtual_free(frame_stack_base, 0,
                                       MemoryArena::FreeMode::Release);
    }
}

std::uint32_t ProcessState::SlotTable::alloc() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t index = 0; index < used_.size(); ++index) {
        if (used_[index] == 0) {
            used_[index] = 1;
            return static_cast<std::uint32_t>(index);
        }
    }
    used_.push_back(1);
    return static_cast<std::uint32_t>(used_.size() - 1);
}

bool ProcessState::SlotTable::free(std::uint32_t index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (index >= used_.size() || used_[index] == 0) {
        return false;
    }
    used_[index] = 0;
    return true;
}

std::uint32_t ProcessState::SlotTable::count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<std::uint32_t>(used_.size());
}

bool ProcessState::SlotTable::in_use(std::uint32_t index) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return index < used_.size() && used_[index] != 0;
}

ProcessState::ProcessState(std::uint32_t heap_base, std::uint32_t heap_size)
    : heap_(heap_base, heap_size) {
    audio_ = std::make_unique<AudioEngine>(*this);
    winmm_timers_ = std::make_unique<WinmmTimerService>(*this);
}

ProcessState::~ProcessState() {
    // Stop the winmm timer callback thread before the audio feeder (both run
    // guest code that touches guest memory and COM state) and before any other
    // member is torn down.
    if (winmm_timers_) winmm_timers_->shutdown();
    // Stop the audio mixer/feeder before any other member (memory, COM,
    // handles) is torn down: the feeder executes guest code that touches
    // guest memory and COM state.
    if (audio_) audio_->shutdown();
}

std::unique_ptr<ThreadCtx> ProcessState::create_thread() {
    return std::make_unique<ThreadCtx>(*this);
}

std::uint32_t ProcessState::alloc_guest_thread_id() {
    for (;;) {
        const std::uint32_t id =
            next_guest_thread_id_.fetch_add(4u, std::memory_order_relaxed);
        if (id != 0u) return id;
        // fetch_add wrapped to 0; skip the reserved zero value.
        next_guest_thread_id_.store(4u, std::memory_order_relaxed);
    }
}

std::uint32_t ProcessState::tls_alloc() { return tls_slots_.alloc(); }

bool ProcessState::tls_free(std::uint32_t index) { return tls_slots_.free(index); }

std::uint32_t ProcessState::tls_slot_count() const { return tls_slots_.count(); }

bool ProcessState::tls_in_use(std::uint32_t index) const {
    return tls_slots_.in_use(index);
}

std::uint32_t ProcessState::fls_alloc() { return fls_slots_.alloc(); }

bool ProcessState::fls_free(std::uint32_t index) { return fls_slots_.free(index); }

std::uint32_t ProcessState::fls_slot_count() const { return fls_slots_.count(); }

bool ProcessState::fls_in_use(std::uint32_t index) const {
    return fls_slots_.in_use(index);
}

}  // namespace age::runtime
