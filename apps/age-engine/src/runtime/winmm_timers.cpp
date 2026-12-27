// age-engine multimedia timer service implementation.
//
// Lock discipline (the most important invariant in this file):
//   1. timers_ / counters / lifecycle flags live under mu_;
//   2. the service thread releases mu_ before running a guest callback, so
//      the callback may call timeSetEvent / timeKillEvent re-entrantly;
//   3. shutdown() waits for thread_done_ (the service loop has exited), then
//      joins without holding mu_.

#include "winmm_timers.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <string>
#include <utility>

#include "guest_call.h"
#include "memory_arena.h"
#include "os_state.h"
#include "runtime/address_layout.h"

namespace age::runtime {
namespace {

constexpr std::uint64_t kNsPerMs = 1000000ull;
constexpr std::size_t kMaxOutstandingTimers = 4096u;
constexpr std::uint32_t kMmsyserrInvalidParam = 11u;
constexpr std::uint32_t kMmsyserrError = 12u;

// Guest x86 TEB field offsets (matching runtime/boot_loader.h).
constexpr std::uint32_t kTebExceptionList = 0x00u;
constexpr std::uint32_t kTebStackBase = 0x04u;
constexpr std::uint32_t kTebStackLimit = 0x08u;
constexpr std::uint32_t kTebSelf = 0x18u;
constexpr std::uint32_t kTebClientIdThread = 0x24u;
constexpr std::uint32_t kTebLastError = 0x34u;
constexpr std::uint32_t kTebDeallocationStack = 0xE0Cu;
constexpr std::uint32_t kTebGuaranteedStackBytes = 0xF78u;
constexpr std::uint32_t kGuestPageSize = 4096u;

std::uint64_t steady_ns() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

using TimeProcFn = std::uint32_t(std::uint32_t, std::uint32_t,
                                 std::uint32_t, std::uint32_t,
                                 std::uint32_t);

}  // namespace

WinmmTimerService::WinmmTimerService(ProcessState& process)
    : process_(process) {}

WinmmTimerService::~WinmmTimerService() { shutdown(); }

bool WinmmTimerService::resolve_callback(const ThreadCtx& caller,
                                         std::uint32_t proc,
                                         std::string* err) const {
    const auto lookup = process_.guest_fn_lookup();
    if (lookup == nullptr) {
        if (err != nullptr) {
            *err = "guest callback resolver is not installed "
                   "(ProcessState::set_guest_fn_lookup)";
        }
        return false;
    }
    constexpr auto kSignature =
        dynamic_dispatch::fn_traits<TimeProcFn>::signature;
    std::uintptr_t addr = 0;
    const char* module = nullptr;
    const char* name = nullptr;
    if (!lookup(proc, kSignature, &addr, &module, &name) || addr == 0) {
        if (err != nullptr) {
            char buf[192];
            std::snprintf(buf, sizeof(buf),
                          "lpTimeProc=0x%08X is not a generated guest entry "
                          "with the flat 5-arg TimeProc ABI (module=%s name=%s)",
                          static_cast<unsigned>(proc),
                          module != nullptr ? module : "?",
                          name != nullptr ? name : "?");
            *err = buf;
        }
        return false;
    }
    (void)caller;
    return true;
}

bool WinmmTimerService::prepare_guest_context(ThreadCtx& caller,
                                              std::string* err) {
    if (guest_ctx_ != nullptr) return true;
    MemoryArena& mem = process_.memory();
    auto created = HostStack::create(mem, layout::kWinmmStackHint,
                                     layout::kWinmmStackUsableBytes);
    if (!created.has_value()) {
        if (err != nullptr) {
            *err = "creating the arena host stack for the winmm callback "
                   "thread failed";
        }
        return false;
    }
    stack_ = std::move(*created);
    stack_valid_ = true;

    const std::uint32_t teb = mem.virtual_alloc(
        0u, kGuestPageSize, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    if (teb == MemoryArena::kNoAddress) {
        stack_.release(mem);
        stack_valid_ = false;
        if (err != nullptr) {
            *err = "allocating the winmm callback guest TEB page failed";
        }
        return false;
    }

    std::uint8_t* const base = mem.base();
    bool copied_template = false;
    if (caller.fs_base != 0u &&
        mem.range_readable(caller.fs_base, kGuestPageSize)) {
        std::memcpy(base + teb, base + caller.fs_base, kGuestPageSize);
        copied_template = true;
    } else {
        std::memset(base + teb, 0, kGuestPageSize);
    }
    const HostStackSpec spec = stack_.spec();
    mem.fast_wr32(teb + kTebExceptionList, 0xFFFFFFFFu);
    mem.fast_wr32(teb + kTebStackBase, spec.hi_ea);
    mem.fast_wr32(teb + kTebStackLimit, spec.lo_ea);
    mem.fast_wr32(teb + kTebSelf, teb);
    mem.fast_wr32(teb + kTebDeallocationStack, spec.guard_ea);
    mem.fast_wr32(teb + kTebGuaranteedStackBytes, 0u);
    mem.fast_wr32(teb + kTebLastError, 0u);
    const std::uint32_t thread_id = process_.alloc_guest_thread_id();
    mem.fast_wr32(teb + kTebClientIdThread, thread_id);

    std::unique_ptr<ThreadCtx> ctx = process_.create_thread();
    if (!ctx) {
        (void)mem.virtual_free(teb, 0u, MemoryArena::FreeMode::Release);
        stack_.release(mem);
        stack_valid_ = false;
        if (err != nullptr) *err = "ProcessState::create_thread failed";
        return false;
    }
    ctx->thread_id = thread_id;
    ctx->fs_base = teb;
    ctx->gs_base = caller.gs_base;
    ctx->last_error = 0u;
    ctx->seh_chain_head = 0xFFFFFFFFu;
    ctx->ensure_frame_stack();
    guest_ctx_ = std::move(ctx);
    guest_teb_ = teb;
    guest_gs_base_ = caller.gs_base;
    (void)copied_template;
    return true;
}

bool WinmmTimerService::start_if_needed(ThreadCtx& caller,
                                        std::string* err) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (started_) return true;
        if (stopping_ || failed_) {
            if (err != nullptr) {
                *err = "winmm timer service is stopped/failed";
            }
            return false;
        }
    }
    std::lock_guard<std::mutex> prepare_lock(prepare_mu_);
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (started_) return true;
        if (stopping_ || failed_) {
            if (err != nullptr) {
                *err = "winmm timer service is stopped/failed";
            }
            return false;
        }
        if (process_.guest_fn_lookup() == nullptr) {
            if (err != nullptr) {
                *err = "guest callback resolver is not installed";
            }
            return false;
        }
    }
    if (guest_ctx_ == nullptr) {
        if (!prepare_guest_context(caller, err)) return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (started_) return true;
    if (stopping_ || failed_) {
        if (err != nullptr) {
            *err = "winmm timer service is stopped/failed after prepare";
        }
        return false;
    }
    try {
        thread_done_ = false;
        thread_ = std::thread([this] { service_main(); });
    } catch (const std::exception& e) {
        if (err != nullptr) {
            *err = std::string("starting the winmm timer thread failed: ") +
                   e.what();
        }
        return false;
    }
    started_ = true;
    return true;
}

std::uint32_t WinmmTimerService::set_event(ThreadCtx& caller,
                                           std::uint32_t delay_ms,
                                           std::uint32_t resolution,
                                           std::uint32_t proc,
                                           std::uint32_t user,
                                           std::uint32_t event) {
    if (proc == 0u || delay_ms == 0u) {
        std::fprintf(stderr,
                     "[winmm] timeSetEvent: lpTimeProc=%u / uDelay=%u invalid "
                     "-> 0\n",
                     static_cast<unsigned>(proc),
                     static_cast<unsigned>(delay_ms));
        return 0u;
    }
    // Validate the callback ABI before starting anything so a bad proc is a
    // real failure (0) instead of a timer that silently never fires.
    std::string err;
    if (!resolve_callback(caller, proc, &err)) {
        std::fprintf(stderr, "[winmm] timeSetEvent: %s -> 0\n", err.c_str());
        return 0u;
    }
    if (!start_if_needed(caller, &err)) {
        std::fprintf(stderr, "[winmm] timeSetEvent: %s -> 0\n", err.c_str());
        return 0u;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (stopping_ || failed_) {
        std::fprintf(stderr,
                     "[winmm] timeSetEvent: service stopped/failed -> 0\n");
        return 0u;
    }
    if (timers_.size() >= kMaxOutstandingTimers) {
        std::fprintf(stderr,
                     "[winmm] timeSetEvent: more than %u outstanding timers -> "
                     "0\n",
                     static_cast<unsigned>(kMaxOutstandingTimers));
        return 0u;
    }
    std::uint32_t id = next_id_;
    for (;;) {
        if (id == 0u) {
            id = 1u;
        }
        bool taken = false;
        for (const Entry& entry : timers_) {
            if (entry.id == id) {
                taken = true;
                break;
            }
        }
        if (!taken) break;
        ++id;
    }
    Entry entry;
    entry.id = id;
    entry.due_ns = steady_ns() + static_cast<std::uint64_t>(delay_ms) * kNsPerMs;
    const bool periodic = (event & 0x0001u) != 0u;  // TIME_PERIODIC
    entry.period_ns = periodic
                          ? static_cast<std::uint64_t>(delay_ms) * kNsPerMs
                          : 0ull;
    entry.oneshot = !periodic;
    entry.kill_synchronous = (event & 0x0100u) != 0u;  // TIME_KILL_SYNCHRONOUS
    entry.proc = proc;
    entry.user = user;
    entry.resolution = resolution;
    entry.state = State::Pending;
    entry.cancel_requested = false;
    timers_.push_back(entry);
    next_id_ = id + 1u;
    cv_.notify_all();
    return id;
}

std::uint32_t WinmmTimerService::kill_event(std::uint32_t id) {
    std::unique_lock<std::mutex> lock(mu_);
    if (stopping_ || failed_) {
        std::fprintf(stderr,
                     "[winmm] timeKillEvent id=%u: service stopped/failed -> "
                     "%u\n",
                     static_cast<unsigned>(id),
                     static_cast<unsigned>(kMmsyserrError));
        return kMmsyserrError;
    }
    Entry* entry = find_locked(id);
    if (entry == nullptr) {
        return kMmsyserrInvalidParam;
    }
    if (entry->state == State::Pending) {
        erase_locked(id);
        return 0u;
    }
    // Running: request cancellation; a non-synchronous kill returns
    // immediately, a synchronous one waits for the callback to finish.
    entry->cancel_requested = true;
    if (!entry->kill_synchronous) return 0u;
    if (service_thread_id_ == std::this_thread::get_id()) return 0u;
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(options_.kill_wait_ms);
    while (find_locked(id) != nullptr) {
        if (failed_ || stopping_) {
            std::fprintf(stderr,
                         "[winmm] timeKillEvent id=%u: service stopped/failed "
                         "while waiting -> %u\n",
                         static_cast<unsigned>(id),
                         static_cast<unsigned>(kMmsyserrError));
            return kMmsyserrError;
        }
        if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
            if (find_locked(id) == nullptr) return 0u;
            std::fprintf(stderr,
                         "[winmm] timeKillEvent id=%u: in-flight callback did "
                         "not return within %u ms -> %u\n",
                         static_cast<unsigned>(id),
                         static_cast<unsigned>(options_.kill_wait_ms),
                         static_cast<unsigned>(kMmsyserrError));
            return kMmsyserrError;
        }
    }
    return 0u;
}

void WinmmTimerService::callback_entry(void* raw) {
    auto* context = static_cast<CallbackContext*>(raw);
    ThreadCtx& thread = *context->service->guest_ctx_;
    (void)call_guest_callback<TimeProcFn>(
        thread, context->fire.proc, context->fire.id, 0u,
        context->fire.user, 0u, 0u);
}

bool WinmmTimerService::run_callback(const Fire& fire, std::string* err) {
    if (guest_ctx_ == nullptr || !stack_valid_) {
        if (err != nullptr) *err = "winmm callback guest context is missing";
        return false;
    }
    CallbackContext context;
    context.service = this;
    context.fire = fire;
    stack_.run(*guest_ctx_, &WinmmTimerService::callback_entry, &context);
    return true;
}

void WinmmTimerService::service_main() {
    std::unique_lock<std::mutex> lock(mu_);
    service_thread_id_ = std::this_thread::get_id();
    while (!stopping_) {
        const std::uint64_t now = steady_ns();
        Entry* due = nullptr;
        std::uint64_t next_due = std::numeric_limits<std::uint64_t>::max();
        for (Entry& entry : timers_) {
            if (entry.state != State::Pending) continue;
            if (entry.due_ns <= now) {
                if (due == nullptr || entry.due_ns < due->due_ns) {
                    due = &entry;
                }
            }
            if (entry.due_ns < next_due) next_due = entry.due_ns;
        }
        if (due == nullptr) {
            std::uint64_t wait_ms = 20u;
            if (next_due != std::numeric_limits<std::uint64_t>::max() &&
                next_due > now) {
                const std::uint64_t remaining_ns = next_due - now;
                std::uint64_t remaining_ms =
                    (remaining_ns + kNsPerMs - 1u) / kNsPerMs;
                if (remaining_ms == 0u) remaining_ms = 1u;
                if (remaining_ms < wait_ms) wait_ms = remaining_ms;
            }
            cv_.wait_for(lock, std::chrono::milliseconds(wait_ms));
            continue;
        }
        const std::uint32_t id = due->id;
        due->state = State::Running;
        Fire fire;
        fire.id = due->id;
        fire.proc = due->proc;
        fire.user = due->user;
        lock.unlock();
        std::string run_err;
        const bool ok = run_callback(fire, &run_err);
        lock.lock();
        ++fires_;
        Entry* entry = find_locked(id);
        if (!ok) {
            failed_ = true;
            failed_why_ = run_err.empty() ? "winmm callback failed" : run_err;
            if (entry != nullptr) erase_locked(id);
            stopping_ = true;
        } else if (entry != nullptr) {
            if (entry->cancel_requested || entry->oneshot) {
                erase_locked(id);
            } else {
                entry->due_ns += entry->period_ns;
                entry->state = State::Pending;
            }
        }
        cv_.notify_all();
    }
    thread_done_ = true;
    cv_.notify_all();
}

void WinmmTimerService::release_guest_context() {
    guest_ctx_.reset();
    if (guest_teb_ != 0u) {
        (void)process_.memory().virtual_free(
            guest_teb_, 0u, MemoryArena::FreeMode::Release);
        guest_teb_ = 0u;
    }
    if (stack_valid_) {
        stack_.release(process_.memory());
        stack_valid_ = false;
    }
    guest_gs_base_ = 0u;
}

void WinmmTimerService::shutdown() {
    std::lock_guard<std::mutex> prepare_lock(prepare_mu_);
    {
        std::unique_lock<std::mutex> lock(mu_);
        if (service_thread_id_ == std::this_thread::get_id()) {
            // Defensive: the service thread must not join itself.
            stopping_ = true;
            timers_.clear();
            cv_.notify_all();
            return;
        }
        if (!thread_.joinable()) {
            timers_.clear();
            stopping_ = true;
            lock.unlock();
            release_guest_context();
            return;
        }
        stopping_ = true;
        timers_.erase(
            std::remove_if(timers_.begin(), timers_.end(),
                           [](const Entry& e) { return e.state == State::Pending; }),
            timers_.end());
        cv_.notify_all();
        if (!cv_.wait_for(lock, std::chrono::milliseconds(options_.shutdown_wait_ms),
                          [this] { return thread_done_; })) {
            std::fprintf(stderr,
                         "[winmm] stop() timed out after %u ms; aborting\n",
                         static_cast<unsigned>(options_.shutdown_wait_ms));
            std::fflush(stderr);
            lock.unlock();
            std::abort();
        }
        timers_.clear();
        lock.unlock();
        thread_.join();
        lock.lock();
        started_ = false;
        thread_done_ = false;
        service_thread_id_ = std::thread::id{};
    }
    release_guest_context();
}

WinmmTimerService::Entry* WinmmTimerService::find_locked(std::uint32_t id) {
    for (Entry& entry : timers_) {
        if (entry.id == id) return &entry;
    }
    return nullptr;
}

void WinmmTimerService::erase_locked(std::uint32_t id) {
    for (std::size_t i = 0; i < timers_.size(); ++i) {
        if (timers_[i].id != id) continue;
        timers_.erase(timers_.begin() + static_cast<std::ptrdiff_t>(i));
        return;
    }
}

bool WinmmTimerService::started() const {
    std::lock_guard<std::mutex> lock(mu_);
    return started_;
}

bool WinmmTimerService::failed(std::string* why) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (failed_ && why != nullptr) *why = failed_why_;
    return failed_;
}

std::uint64_t WinmmTimerService::fires() const {
    std::lock_guard<std::mutex> lock(mu_);
    return fires_;
}

}  // namespace age::runtime
