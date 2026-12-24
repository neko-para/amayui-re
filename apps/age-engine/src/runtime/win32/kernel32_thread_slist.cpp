// age-engine Win32 semantic layer: SLIST, semaphores, EventW, handle
// duplication, thread metadata and the remaining thread/process/timer-queue
// entry points.
//
// Portable C++20; no windows.h.  Guest memory is accessed through the checked
// MemoryArena helpers, and guest-heap scratch buffers use ProcessState::heap()
// plus committed MemoryArena pages.
//
//   * A 32-bit SLIST_HEADER is the standard 8-byte layout: Next at +0, Depth at
//     +4 and Sequence at +6.  Each SLIST_ENTRY begins with its 32-bit Next
//     guest pointer.  A dedicated process-wide std::mutex protects every
//     header/entry read-modify-write and the header snapshot, so push, pop,
//     flush, initialize and depth queries are atomic with respect to one
//     another.  Invalid guest memory is a loud shim fault rather than a silent
//     partial list update, matching the runtime's other interlocked primitives.
//   * Semaphores are HandleTable HandleTag::Mutex objects.  The fixed handle
//     table has no Semaphore tag and this runtime issues no other Mutex-tag
//     objects, so the tag identifies the synchronization object without
//     changing the shared handle-table layout.  Named semaphores have a
//     process-local registry, honour Local\/Global\ prefixes, and return a new
//     handle to the existing object with ERROR_ALREADY_EXISTS (183); a newly
//     created object clears the caller's last error.
//     ReleaseSemaphore validates count/limit and writes the previous count.
//   * CreateEventW converts its UTF-16 name through the existing CP932
//     WideCharToMultiByte shim and delegates to CreateEventA with a temporary
//     guest-heap string.  Event state, named-event identity, SetEvent/ResetEvent
//     and the wait APIs therefore remain the single implementation in
//     kernel32_sync_mem.cpp.
//   * DuplicateHandle duplicates live HandleTable entries and supports
//     DUPLICATE_CLOSE_SOURCE.  Current-process pseudo handles are accepted as
//     the source/target process selectors.  They are not table entries, so
//     duplicating a pseudo handle itself is rejected instead of fabricating a
//     synthetic thread/process handle.
//   * Thread priority is real per-ThreadCtx state for the single guest thread.
//     Affinity is the deterministic one-processor mask (1).  GetThreadTimes
//     reports a stable first-query creation time in UTC FILETIME units and zero
//     exit/kernel/user times because this runtime has no per-thread CPU-time
//     accounting.  SwitchToThread calls std::this_thread::yield().
//   * CreateThread, CreateProcessA and CreateTimerQueue* do not create objects:
//     with no multi-guest-thread, child-process or timer-queue dispatcher, they
//     validate their documented basic arguments, clear any output handle/ID
//     slots, and return 0 with ERROR_CALL_NOT_IMPLEMENTED (120).  No synthetic
//     thread, process or timer handle is ever issued.  ExitThread has no return
//     value in Win32 and no guest-thread teardown exists; it records error 120
//     and returns without terminating the host process.
//   * ResumeThread accepts the current-thread pseudo handle (or a duplicated
//     reports a previous suspend count of zero; invalid handles fail with
//     0xFFFFFFFF and ERROR_INVALID_HANDLE (6).
//   * SignalObjectAndWait supports the event and semaphore objects above:
//     it validates both handles, signals the first, then waits on the second.
//     bAlertable is ignored because the runtime has no APC delivery.

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include "runtime/os_state.h"
#include "runtime/audio.h"
#include "win32_shims.hpp"

namespace age::runtime::win32::kernel32 {
namespace {

constexpr std::uint32_t kErrorInvalidHandle = 6u;
constexpr std::uint32_t kErrorNotEnoughMemory = 8u;
constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kErrorCallNotImplemented = 120u;
constexpr std::uint32_t kErrorAlreadyExists = 183u;
constexpr std::uint32_t kErrorTooManyPosts = 298u;

constexpr std::uint32_t kInvalidHandleValue = 0xFFFFFFFFu;
constexpr std::uint32_t kCurrentProcessPseudoHandle = 0xFFFFFFFFu;
constexpr std::uint32_t kCurrentThreadPseudoHandle = 0xFFFFFFFEu;

constexpr std::uint32_t kWaitObject0 = 0u;
constexpr std::uint32_t kWaitTimeout = 258u;
constexpr std::uint32_t kWaitFailed = 0xFFFFFFFFu;
constexpr std::uint32_t kInfinite = 0xFFFFFFFFu;

constexpr std::uint32_t kSlistHeaderSize = 8u;
constexpr std::uint32_t kSlistEntryNextOffset = 0u;

constexpr std::uint32_t kCodePage932 = 932u;
constexpr std::uint32_t kWcErrInvalidChars = 0x00000080u;
constexpr std::uint32_t kNullTerminated = 0xFFFFFFFFu;
constexpr std::uint32_t kGuestPageSize = 4096u;
constexpr std::size_t kMaxGuestAnsiBytes = 32768u;

constexpr std::int32_t kThreadPriorityNormal = 0;
constexpr std::int32_t kThreadPriorityErrorReturn = 0x7FFFFFFF;

constexpr std::uint32_t kCreateSuspended = 0x00000004u;
constexpr std::uint32_t kStackSizeParamIsAReservation = 0x00010000u;
constexpr std::uint32_t kCreateThreadAllowedFlags =
    kCreateSuspended | kStackSizeParamIsAReservation;

constexpr std::uint32_t kStartupInfoSize = 0x44u;
constexpr std::uint32_t kProcessInformationSize = 16u;

constexpr std::uint32_t kTimerQueueAllowedFlags = 0x000001FFu;

constexpr std::uint32_t kDuplicateCloseSource = 0x00000001u;
constexpr std::uint32_t kDuplicateSameAccess = 0x00000002u;
constexpr std::uint32_t kDuplicateAllowedOptions =
    kDuplicateCloseSource | kDuplicateSameAccess;

constexpr std::uint64_t kFiletimeUnixEpochDelta = 116444736000000000ull;

[[noreturn]] void slist_fault(const char* api, const char* what,
                              std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: kernel32!%s: %s (0x%08X)\n",
                 api, what, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

bool guest_range_valid(std::uint32_t address, std::size_t size) {
    if (address == 0u || size == 0u) {
        return false;
    }
    return static_cast<std::uint64_t>(address) +
               static_cast<std::uint64_t>(size) <=
           (std::uint64_t{1} << 32);
}

bool read_guest_ansi(ThreadCtx& thread, std::uint32_t address,
                     std::string* out) {
    out->clear();
    if (thread.process == nullptr || address == 0u) {
        return false;
    }
    auto& memory = thread.process->memory();
    const std::uint64_t room =
        (std::uint64_t{1} << 32) - static_cast<std::uint64_t>(address);
    const std::size_t limit =
        room < kMaxGuestAnsiBytes ? static_cast<std::size_t>(room)
                                  : kMaxGuestAnsiBytes;
    for (std::size_t offset = 0u; offset < limit; ++offset) {
        const auto value =
            memory.rd8(address + static_cast<std::uint32_t>(offset));
        if (!value.has_value()) {
            return false;
        }
        if (*value == 0u) {
            return true;
        }
        out->push_back(static_cast<char>(*value));
    }
    return false;
}

bool write_guest_ansi(ThreadCtx& thread, std::uint32_t address,
                      const std::string& text) {
    if (thread.process == nullptr ||
        !guest_range_valid(address, text.size() + 1u)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t index = 0u; index < text.size(); ++index) {
        if (!memory.wr8(address + static_cast<std::uint32_t>(index),
                        static_cast<std::uint8_t>(text[index]))) {
            return false;
        }
    }
    return memory.wr8(address + static_cast<std::uint32_t>(text.size()), 0u);
}

bool write_guest_u64(ThreadCtx& thread, std::uint32_t address,
                     std::uint64_t value) {
    if (!guest_range_valid(address, 8u)) {
        return false;
    }
    auto& memory = thread.process->memory();
    return memory.wr32(address,
                       static_cast<std::uint32_t>(value & 0xFFFFFFFFull)) &&
           memory.wr32(address + 4u,
                       static_cast<std::uint32_t>(value >> 32u));
}

bool allocate_guest_scratch(ThreadCtx& thread, std::size_t bytes,
                            std::uint32_t* out) {
    if (thread.process == nullptr || bytes == 0u ||
        bytes > 0xFFFFFFFFull) {
        thread.last_error = kErrorNotEnoughMemory;
        return false;
    }
    const std::uint32_t size = static_cast<std::uint32_t>(bytes);
    auto& heap = thread.process->heap();
    const std::uint32_t block = heap.allocate(size, 16u);
    if (block == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return false;
    }
    auto& memory = thread.process->memory();
    const std::uint32_t page_base = block & ~(kGuestPageSize - 1u);
    const std::uint64_t block_end =
        static_cast<std::uint64_t>(block) + size;
    const std::uint64_t page_end =
        (block_end + (kGuestPageSize - 1u)) &
        ~static_cast<std::uint64_t>(kGuestPageSize - 1u);
    if (page_end > (std::uint64_t{1} << 32) ||
        memory.virtual_alloc(
            page_base,
            static_cast<std::uint32_t>(page_end - page_base),
            MemoryArena::AllocMode::Commit,
            MemoryProtection::ReadWrite) != page_base) {
        (void)heap.release(block);
        thread.last_error = kErrorNotEnoughMemory;
        return false;
    }
    *out = block;
    return true;
}

bool wide_guest_to_ansi(ThreadCtx& thread, std::uint32_t source,
                        std::string* out) {
    out->clear();
    if (thread.process == nullptr || source == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return false;
    }
    const std::uint32_t bytes_needed = WideCharToMultiByte(
        thread, kCodePage932, kWcErrInvalidChars, source, kNullTerminated,
        0u, 0u, 0u, 0u);
    if (bytes_needed == 0u) {
        // WideCharToMultiByte already left ERROR_INVALID_PARAMETER or
        // ERROR_NO_UNICODE_TRANSLATION in thread.last_error.
        return false;
    }
    std::uint32_t scratch = 0u;
    if (!allocate_guest_scratch(thread, bytes_needed, &scratch)) {
        return false;
    }
    const std::uint32_t written = WideCharToMultiByte(
        thread, kCodePage932, kWcErrInvalidChars, source, kNullTerminated,
        scratch, bytes_needed, 0u, 0u);
    const bool converted =
        written != 0u && written <= bytes_needed &&
        read_guest_ansi(thread, scratch, out);
    (void)thread.process->heap().release(scratch);
    if (!converted) {
        if (thread.last_error == 0u) {
            thread.last_error = kErrorInvalidParameter;
        }
        return false;
    }
    return true;
}

std::string normalize_object_name(std::string name) {
    if (name.size() > 6u && name.compare(0u, 6u, "Local\\") == 0) {
        return name.substr(6u);
    }
    if (name.size() > 7u && name.compare(0u, 7u, "Global\\") == 0) {
        return name.substr(7u);
    }
    return name;
}

// ---- SLIST side state ------------------------------------------------------

struct SListHeader {
    std::uint32_t next = 0u;
    std::uint16_t depth = 0u;
    std::uint16_t sequence = 0u;
};

std::mutex g_slist_mutex;

void validate_slist_header(ThreadCtx& thread, std::uint32_t header,
                           const char* api) {
    if (thread.process == nullptr ||
        !guest_range_valid(header, kSlistHeaderSize)) {
        slist_fault(api, "invalid SLIST_HEADER pointer", header);
    }
}

SListHeader load_slist_header_locked(ThreadCtx& thread,
                                     std::uint32_t header,
                                     const char* api) {
    auto& memory = thread.process->memory();
    const auto next = memory.rd32(header);
    const auto packed = memory.rd32(header + 4u);
    if (!next.has_value() || !packed.has_value()) {
        slist_fault(api, "cannot read SLIST_HEADER", header);
    }
    SListHeader result;
    result.next = *next;
    result.depth = static_cast<std::uint16_t>(*packed & 0xFFFFu);
    result.sequence = static_cast<std::uint16_t>((*packed >> 16u) & 0xFFFFu);
    return result;
}

void store_slist_header_locked(ThreadCtx& thread, std::uint32_t header,
                               const SListHeader& value,
                               const char* api) {
    auto& memory = thread.process->memory();
    const std::uint32_t packed =
        static_cast<std::uint32_t>(value.depth) |
        (static_cast<std::uint32_t>(value.sequence) << 16u);
    if (!memory.wr32(header, value.next) ||
        !memory.wr32(header + 4u, packed)) {
        slist_fault(api, "cannot write SLIST_HEADER", header);
    }
}

// ---- semaphore objects ----------------------------------------------------

struct SemaphoreState {
    std::mutex mutex;
    std::condition_variable cv;
    std::int32_t count = 0;
    std::int32_t max_count = 0;
    ProcessState* owner = nullptr;
    std::string name;
};

struct NamedSemaphoreRegistry {
    std::mutex mutex;
    std::map<std::pair<ProcessState*, std::string>,
             std::weak_ptr<SemaphoreState>>
        entries;
};

NamedSemaphoreRegistry& named_semaphore_registry() {
    static NamedSemaphoreRegistry registry;
    return registry;
}

void cleanup_expired_named_semaphores_locked(
    std::map<std::pair<ProcessState*, std::string>,
             std::weak_ptr<SemaphoreState>>& entries,
    ProcessState* owner) {
    for (auto it = entries.begin(); it != entries.end();) {
        if (it->first.first == owner && it->second.expired()) {
            it = entries.erase(it);
        } else {
            ++it;
        }
    }
}

std::uint32_t create_semaphore_impl(ThreadCtx& thread,
                                    std::uint32_t initial_arg,
                                    std::uint32_t max_arg,
                                    std::string raw_name) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::int32_t initial = static_cast<std::int32_t>(initial_arg);
    const std::int32_t maximum = static_cast<std::int32_t>(max_arg);
    if (maximum <= 0 || initial < 0 || initial > maximum) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }

    const std::string name = normalize_object_name(std::move(raw_name));
    std::shared_ptr<SemaphoreState> state;
    bool already_exists = false;
    if (!name.empty()) {
        NamedSemaphoreRegistry& registry = named_semaphore_registry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        cleanup_expired_named_semaphores_locked(registry.entries,
                                                thread.process);
        const auto key = std::make_pair(thread.process, name);
        const auto found = registry.entries.find(key);
        if (found != registry.entries.end()) {
            state = found->second.lock();
            already_exists = state != nullptr;
        }
        if (!state) {
            state = std::make_shared<SemaphoreState>();
            state->count = initial;
            state->max_count = maximum;
            state->owner = thread.process;
            state->name = name;
            registry.entries[key] = state;
        }
    } else {
        state = std::make_shared<SemaphoreState>();
        state->count = initial;
        state->max_count = maximum;
        state->owner = thread.process;
    }

    const std::uint32_t handle =
        thread.process->handles().add(HandleTag::Mutex, state);
    if (handle == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    // Win32: a named semaphore that already existed reports
    // ERROR_ALREADY_EXISTS; a newly created (or unnamed) one clears the
    // caller's error value.
    thread.last_error = already_exists ? kErrorAlreadyExists : 0u;
    return handle;
}

std::shared_ptr<SemaphoreState> lookup_semaphore(ThreadCtx& thread,
                                                 std::uint32_t handle) {
    if (thread.process == nullptr) {
        return nullptr;
    }
    return thread.process->handles().lookup<SemaphoreState>(
        handle, HandleTag::Mutex);
}

std::uint32_t release_semaphore_count(ThreadCtx& thread,
                                      std::uint32_t handle,
                                      std::int32_t release_count,
                                      std::uint32_t previous_count_ptr) {
    const std::shared_ptr<SemaphoreState> state =
        lookup_semaphore(thread, handle);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (release_count <= 0) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    const std::int64_t next_count =
        static_cast<std::int64_t>(state->count) +
        static_cast<std::int64_t>(release_count);
    if (next_count > static_cast<std::int64_t>(state->max_count)) {
        thread.last_error = kErrorTooManyPosts;
        return 0u;
    }
    if (previous_count_ptr != 0u) {
        if (!guest_range_valid(previous_count_ptr, 4u) ||
            !thread.process->memory().wr32(
                previous_count_ptr, static_cast<std::uint32_t>(state->count))) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    state->count = static_cast<std::int32_t>(next_count);
    state->cv.notify_all();
    return 1u;
}

std::uint32_t wait_semaphore_state(SemaphoreState& state,
                                   std::uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(state.mutex);
    const auto consume = [&state]() {
        --state.count;
        if (state.count > 0) {
            state.cv.notify_one();
        }
    };
    if (state.count > 0) {
        consume();
        return kWaitObject0;
    }
    if (timeout_ms == 0u) {
        return kWaitTimeout;
    }
    if (timeout_ms == kInfinite) {
        state.cv.wait(lock, [&state] { return state.count > 0; });
        consume();
        return kWaitObject0;
    }
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(static_cast<std::int64_t>(timeout_ms));
    const bool woken =
        state.cv.wait_until(lock, deadline,
                            [&state] { return state.count > 0; });
    (void)woken;
    if (state.count > 0) {
        consume();
        return kWaitObject0;
    }
    return kWaitTimeout;
}

// ---- thread scheduling side state -----------------------------------------

struct GuestThreadState {
    std::uint32_t id = 0u;
    std::uint32_t start = 0u;
    std::uint32_t param = 0u;
    std::uint32_t suspend_count = 0u;
    std::int32_t priority = kThreadPriorityNormal;
    std::uint64_t creation_filetime = 0u;
};

std::mutex g_thread_id_mutex;
std::unordered_map<ProcessState*, std::uint32_t> g_next_thread_id;

std::uint32_t alloc_guest_thread_id(ProcessState* process) {
    std::lock_guard<std::mutex> lock(g_thread_id_mutex);
    std::uint32_t& next = g_next_thread_id[process];
    if (next == 0u) next = 0x1008u;
    const std::uint32_t id = next;
    next += 4u;
    if (next == 0u) next = 4u;
    return id;
}

std::shared_ptr<GuestThreadState> lookup_thread(
    ThreadCtx& thread, std::uint32_t handle) {
    if (thread.process == nullptr || handle == 0u) return nullptr;
    return thread.process->handles().lookup<GuestThreadState>(
        handle, HandleTag::Thread);
}

struct ThreadSchedulingState {
    std::int32_t priority = kThreadPriorityNormal;
    std::uint64_t creation_filetime = 0u;
};

std::mutex g_thread_scheduling_mutex;
std::unordered_map<ThreadCtx*, ThreadSchedulingState> g_thread_scheduling;

bool is_valid_thread_handle(ThreadCtx& thread, std::uint32_t handle) {
    return thread.process != nullptr &&
           (handle == kCurrentThreadPseudoHandle ||
            lookup_thread(thread, handle) != nullptr);
}

std::int32_t get_thread_priority(ThreadCtx& thread, std::uint32_t handle,
                                 bool* valid) {
    if (thread.process == nullptr) {
        *valid = false;
        return kThreadPriorityErrorReturn;
    }
    if (handle == kCurrentThreadPseudoHandle) {
        *valid = true;
        std::lock_guard<std::mutex> lock(g_thread_scheduling_mutex);
        const auto found = g_thread_scheduling.find(&thread);
        return found == g_thread_scheduling.end()
                   ? kThreadPriorityNormal
                   : found->second.priority;
    }
    const std::shared_ptr<GuestThreadState> state =
        lookup_thread(thread, handle);
    if (!state) {
        *valid = false;
        return kThreadPriorityErrorReturn;
    }
    *valid = true;
    return state->priority;
}

bool priority_is_valid(std::int32_t priority) {
    switch (priority) {
        case -15:
        case -2:
        case -1:
        case 0:
        case 1:
        case 2:
        case 15:
            return true;
        default:
            return false;
    }
}

std::uint64_t current_filetime() {
    const auto since_epoch =
        std::chrono::system_clock::now().time_since_epoch();
    const auto nanos =
        std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch)
            .count();
    const std::uint64_t unix_100ns =
        nanos > 0 ? static_cast<std::uint64_t>(nanos) / 100u : 0u;
    return unix_100ns + kFiletimeUnixEpochDelta;
}

std::uint64_t get_thread_creation_filetime(ThreadCtx& thread) {
    std::lock_guard<std::mutex> lock(g_thread_scheduling_mutex);
    ThreadSchedulingState& state = g_thread_scheduling[&thread];
    if (state.creation_filetime == 0u) {
        state.creation_filetime = current_filetime();
    }
    return state.creation_filetime;
}

}  // namespace

// ==========================================================================
// SLIST
// ==========================================================================

std::uint32_t InitializeSListHead(ThreadCtx& thread,
                                  std::uint32_t ListHead) {
    const char* const api = "InitializeSListHead";
    validate_slist_header(thread, ListHead, api);
    std::lock_guard<std::mutex> lock(g_slist_mutex);
    auto& memory = thread.process->memory();
    if (!memory.wr32(ListHead, 0u) || !memory.wr32(ListHead + 4u, 0u)) {
        slist_fault(api, "cannot initialize SLIST_HEADER", ListHead);
    }
    return 0u;
}

std::uint32_t InterlockedPushEntrySList(ThreadCtx& thread,
                                        std::uint32_t ListHead,
                                        std::uint32_t ListEntry) {
    const char* const api = "InterlockedPushEntrySList";
    validate_slist_header(thread, ListHead, api);
    if (!guest_range_valid(ListEntry, 4u)) {
        slist_fault(api, "invalid SLIST_ENTRY pointer", ListEntry);
    }
    std::lock_guard<std::mutex> lock(g_slist_mutex);
    auto& memory = thread.process->memory();
    SListHeader header = load_slist_header_locked(thread, ListHead, api);
    const std::uint32_t old_head = header.next;
    if (!memory.wr32(ListEntry + kSlistEntryNextOffset, old_head)) {
        slist_fault(api, "cannot write SLIST_ENTRY::Next", ListEntry);
    }
    header.next = ListEntry;
    header.depth = static_cast<std::uint16_t>(header.depth + 1u);
    header.sequence = static_cast<std::uint16_t>(header.sequence + 1u);
    store_slist_header_locked(thread, ListHead, header, api);
    return old_head;
}

std::uint32_t InterlockedPopEntrySList(ThreadCtx& thread,
                                       std::uint32_t ListHead) {
    const char* const api = "InterlockedPopEntrySList";
    validate_slist_header(thread, ListHead, api);
    std::lock_guard<std::mutex> lock(g_slist_mutex);
    SListHeader header = load_slist_header_locked(thread, ListHead, api);
    if (header.next == 0u) {
        if (header.depth != 0u) {
            slist_fault(api, "SLIST depth is nonzero with a null head",
                        ListHead);
        }
        return 0u;
    }
    if (header.depth == 0u) {
        slist_fault(api, "SLIST head is nonzero with zero depth", ListHead);
    }
    auto& memory = thread.process->memory();
    const auto entry_next = memory.rd32(header.next + kSlistEntryNextOffset);
    if (!entry_next.has_value()) {
        slist_fault(api, "cannot read SLIST_ENTRY::Next", header.next);
    }
    const std::uint32_t popped = header.next;
    header.next = *entry_next;
    header.depth = static_cast<std::uint16_t>(header.depth - 1u);
    header.sequence = static_cast<std::uint16_t>(header.sequence + 1u);
    store_slist_header_locked(thread, ListHead, header, api);
    return popped;
}

std::uint32_t InterlockedFlushSList(ThreadCtx& thread,
                                    std::uint32_t ListHead) {
    const char* const api = "InterlockedFlushSList";
    validate_slist_header(thread, ListHead, api);
    std::lock_guard<std::mutex> lock(g_slist_mutex);
    SListHeader header = load_slist_header_locked(thread, ListHead, api);
    if (header.next == 0u) {
        if (header.depth != 0u) {
            slist_fault(api, "SLIST depth is nonzero with a null head",
                        ListHead);
        }
        return 0u;
    }
    if (header.depth == 0u) {
        slist_fault(api, "SLIST head is nonzero with zero depth", ListHead);
    }
    const std::uint32_t first = header.next;
    header.next = 0u;
    header.depth = 0u;
    header.sequence = static_cast<std::uint16_t>(header.sequence + 1u);
    store_slist_header_locked(thread, ListHead, header, api);
    return first;
}

std::uint32_t QueryDepthSList(ThreadCtx& thread, std::uint32_t ListHead) {
    const char* const api = "QueryDepthSList";
    validate_slist_header(thread, ListHead, api);
    std::lock_guard<std::mutex> lock(g_slist_mutex);
    const SListHeader header =
        load_slist_header_locked(thread, ListHead, api);
    return static_cast<std::uint32_t>(header.depth);
}

// ==========================================================================
// Semaphores, EventW and handle duplication
// ==========================================================================

std::uint32_t CreateSemaphoreA(ThreadCtx& thread,
                               std::uint32_t lpSemaphoreAttributes,
                               std::uint32_t lInitialCount,
                               std::uint32_t lMaximumCount,
                               std::uint32_t lpName) {
    (void)lpSemaphoreAttributes;
    std::string name;
    if (lpName != 0u && !read_guest_ansi(thread, lpName, &name)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return create_semaphore_impl(thread, lInitialCount, lMaximumCount,
                                 std::move(name));
}

std::uint32_t CreateSemaphoreW(ThreadCtx& thread,
                               std::uint32_t lpSemaphoreAttributes,
                               std::uint32_t lInitialCount,
                               std::uint32_t lMaximumCount,
                               std::uint32_t lpName) {
    (void)lpSemaphoreAttributes;
    std::string name;
    if (lpName != 0u && !wide_guest_to_ansi(thread, lpName, &name)) {
        return 0u;
    }
    return create_semaphore_impl(thread, lInitialCount, lMaximumCount,
                                 std::move(name));
}

std::uint32_t ReleaseSemaphore(ThreadCtx& thread,
                               std::uint32_t hSemaphore,
                               std::uint32_t lReleaseCount,
                               std::uint32_t lpPreviousCount) {
    return release_semaphore_count(
        thread, hSemaphore,
        static_cast<std::int32_t>(lReleaseCount), lpPreviousCount);
}

std::uint32_t CreateEventW(ThreadCtx& thread,
                           std::uint32_t lpEventAttributes,
                           std::uint32_t bManualReset,
                           std::uint32_t bInitialState,
                           std::uint32_t lpName) {
    if (lpName == 0u) {
        return CreateEventA(thread, lpEventAttributes, bManualReset,
                            bInitialState, 0u);
    }
    std::string name;
    if (!wide_guest_to_ansi(thread, lpName, &name)) {
        return 0u;
    }
    if (name.empty()) {
        return CreateEventA(thread, lpEventAttributes, bManualReset,
                            bInitialState, 0u);
    }
    std::uint32_t scratch = 0u;
    if (!allocate_guest_scratch(thread, name.size() + 1u, &scratch)) {
        return 0u;
    }
    if (!write_guest_ansi(thread, scratch, name)) {
        (void)thread.process->heap().release(scratch);
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::uint32_t handle = CreateEventA(
        thread, lpEventAttributes, bManualReset, bInitialState, scratch);
    (void)thread.process->heap().release(scratch);
    return handle;
}

std::uint32_t DuplicateHandle(ThreadCtx& thread,
                              std::uint32_t hSourceProcessHandle,
                              std::uint32_t hSourceHandle,
                              std::uint32_t hTargetProcessHandle,
                              std::uint32_t lpTargetHandle,
                              std::uint32_t dwDesiredAccess,
                              std::uint32_t bInheritHandle,
                              std::uint32_t dwOptions) {
    (void)dwDesiredAccess;
    (void)bInheritHandle;
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (hSourceProcessHandle != kCurrentProcessPseudoHandle ||
        hTargetProcessHandle != kCurrentProcessPseudoHandle) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if ((dwOptions & ~kDuplicateAllowedOptions) != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!guest_range_valid(lpTargetHandle, 4u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }

    HandleTable& handles = thread.process->handles();
    const std::uint32_t target = handles.duplicate(hSourceHandle);
    if (target == 0u) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (!thread.process->memory().wr32(lpTargetHandle, target)) {
        (void)handles.close(target);
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if ((dwOptions & kDuplicateCloseSource) != 0u) {
        if (!handles.close(hSourceHandle)) {
            (void)handles.close(target);
            thread.last_error = kErrorInvalidHandle;
            return 0u;
        }
    }
    return 1u;
}

std::uint32_t SignalObjectAndWait(ThreadCtx& thread,
                                  std::uint32_t hObjectToSignal,
                                  std::uint32_t hObjectToWaitOn,
                                  std::uint32_t dwMilliseconds,
                                  std::uint32_t bAlertable) {
    (void)bAlertable;
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return kWaitFailed;
    }

    HandleTable& handles = thread.process->handles();
    const bool signal_is_event =
        handles.lookup<void>(hObjectToSignal, HandleTag::Event) != nullptr;
    const std::shared_ptr<SemaphoreState> signal_semaphore =
        lookup_semaphore(thread, hObjectToSignal);
    if (!signal_is_event && !signal_semaphore) {
        thread.last_error = kErrorInvalidHandle;
        return kWaitFailed;
    }

    const bool wait_is_event =
        handles.lookup<void>(hObjectToWaitOn, HandleTag::Event) != nullptr;
    const std::shared_ptr<SemaphoreState> wait_semaphore =
        lookup_semaphore(thread, hObjectToWaitOn);
    if (!wait_is_event && !wait_semaphore) {
        thread.last_error = kErrorInvalidHandle;
        return kWaitFailed;
    }

    if (signal_is_event) {
        if (SetEvent(thread, hObjectToSignal) == 0u) {
            return kWaitFailed;
        }
    } else if (release_semaphore_count(thread, hObjectToSignal, 1, 0u) ==
               0u) {
        return kWaitFailed;
    }

    if (wait_is_event) {
        return WaitForSingleObject(thread, hObjectToWaitOn, dwMilliseconds);
    }
    return wait_semaphore_state(*wait_semaphore, dwMilliseconds);
}

// ==========================================================================
// Thread metadata and scheduling
// ==========================================================================

std::uint32_t GetThreadPriority(ThreadCtx& thread,
                                std::uint32_t hThread) {
    bool valid = false;
    const std::int32_t priority =
        get_thread_priority(thread, hThread, &valid);
    if (!valid) {
        thread.last_error = kErrorInvalidHandle;
    }
    return static_cast<std::uint32_t>(priority);
}

std::uint32_t SetThreadPriority(ThreadCtx& thread, std::uint32_t hThread,
                                std::uint32_t nPriority) {
    if (!is_valid_thread_handle(thread, hThread)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    const std::int32_t priority = static_cast<std::int32_t>(nPriority);
    if (!priority_is_valid(priority)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (hThread != kCurrentThreadPseudoHandle) {
        const std::shared_ptr<GuestThreadState> state =
            lookup_thread(thread, hThread);
        if (!state) {
            thread.last_error = kErrorInvalidHandle;
            return 0u;
        }
        state->priority = priority;
        return 1u;
    }
    std::lock_guard<std::mutex> lock(g_thread_scheduling_mutex);
    g_thread_scheduling[&thread].priority = priority;
    return 1u;
}

std::uint32_t SetThreadAffinityMask(ThreadCtx& thread,
                                    std::uint32_t hThread,
                                    std::uint32_t dwThreadAffinityMask) {
    if (!is_valid_thread_handle(thread, hThread)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (dwThreadAffinityMask != 1u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t GetProcessAffinityMask(ThreadCtx& thread,
                                     std::uint32_t hProcess,
                                     std::uint32_t lpProcessAffinityMask,
                                     std::uint32_t lpSystemAffinityMask) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (hProcess != kCurrentProcessPseudoHandle) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (!guest_range_valid(lpProcessAffinityMask, 4u) ||
        !guest_range_valid(lpSystemAffinityMask, 4u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    auto& memory = thread.process->memory();
    if (!memory.wr32(lpProcessAffinityMask, 1u) ||
        !memory.wr32(lpSystemAffinityMask, 1u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t GetThreadTimes(ThreadCtx& thread, std::uint32_t hThread,
                             std::uint32_t lpCreationTime,
                             std::uint32_t lpExitTime,
                             std::uint32_t lpKernelTime,
                             std::uint32_t lpUserTime) {
    if (!is_valid_thread_handle(thread, hThread)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (thread.process == nullptr ||
        !guest_range_valid(lpCreationTime, 8u) ||
        !guest_range_valid(lpExitTime, 8u) ||
        !guest_range_valid(lpKernelTime, 8u) ||
        !guest_range_valid(lpUserTime, 8u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::uint64_t creation = 0u;
    if (hThread == kCurrentThreadPseudoHandle) {
        creation = get_thread_creation_filetime(thread);
    } else {
        const std::shared_ptr<GuestThreadState> state =
            lookup_thread(thread, hThread);
        if (!state) {
            thread.last_error = kErrorInvalidHandle;
            return 0u;
        }
        if (state->creation_filetime == 0u) {
            state->creation_filetime = current_filetime();
        }
        creation = state->creation_filetime;
    }
    // Exit time is zero for a live thread.  There is no per-guest-thread CPU
    // clock here, so kernel and user time are reported as zero rather than as
    // invented durations.
    if (!write_guest_u64(thread, lpCreationTime, creation) ||
        !write_guest_u64(thread, lpExitTime, 0u) ||
        !write_guest_u64(thread, lpKernelTime, 0u) ||
        !write_guest_u64(thread, lpUserTime, 0u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t SwitchToThread(ThreadCtx& thread) {
    (void)thread;
    std::this_thread::yield();
    return 1u;
}

std::uint32_t CreateThread(ThreadCtx& thread,
                           std::uint32_t lpThreadAttributes,
                           std::uint32_t dwStackSize,
                           std::uint32_t lpStartAddress,
                           std::uint32_t lpParameter,
                           std::uint32_t dwCreationFlags,
                           std::uint32_t lpThreadId) {
    (void)lpThreadAttributes;
    (void)dwStackSize;
    if (thread.process == nullptr || lpStartAddress == 0u ||
        (dwCreationFlags & ~kCreateThreadAllowedFlags) != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (lpThreadId != 0u) {
        if (!guest_range_valid(lpThreadId, 4u) ||
            !thread.process->memory().range_writable(lpThreadId, 4u)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        (void)thread.process->memory().wr32(lpThreadId, 0u);
    }
    auto state = std::make_shared<GuestThreadState>();
    state->id = alloc_guest_thread_id(thread.process);
    state->start = lpStartAddress;
    state->param = lpParameter;
    state->suspend_count =
        (dwCreationFlags & kCreateSuspended) != 0u ? 1u : 0u;
    state->creation_filetime = current_filetime();
    const std::uint32_t handle =
        thread.process->handles().add(HandleTag::Thread, state);
    if (handle == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    if (lpThreadId != 0u &&
        !thread.process->memory().wr32(lpThreadId, state->id)) {
        (void)thread.process->handles().close(handle, HandleTag::Thread);
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    auto& audio = thread.process->audio();
    if (audio.shouldOwnThread(lpStartAddress)) {
        // Audio feeder thread (start routine 0x004B5AA0): do not execute the
        // guest thread body.  Record the Sound* + handle; ResumeThread (or the
        // initial non-suspended state) starts the host feeder thread.
        audio.setFeederTemplate(thread);
        if (audio.registerFeeder(lpStartAddress, lpParameter, state->id,
                                 handle) &&
            state->suspend_count == 0u) {
            audio.resumeFeeder();
        }
    }
    return handle;
}

std::uint32_t ExitThread(ThreadCtx& thread, std::uint32_t dwExitCode) {
    (void)dwExitCode;
    // There is no guest-thread teardown path.  Returning with an error avoids
    // terminating the host process or pretending the guest thread exited.
    thread.last_error = kErrorCallNotImplemented;
    return 0u;
}

std::uint32_t ResumeThread(ThreadCtx& thread, std::uint32_t hThread) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return kInvalidHandleValue;
    }
    if (hThread == kCurrentThreadPseudoHandle) {
        // The calling (main) thread is never suspended.
        return 0u;
    }
    const std::shared_ptr<GuestThreadState> state =
        lookup_thread(thread, hThread);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return kInvalidHandleValue;
    }
    const std::uint32_t previous = state->suspend_count;
    if (state->suspend_count > 0u) --state->suspend_count;
    auto& audio = thread.process->audio();
    if (audio.isFeederHandle(hThread) && state->suspend_count == 0u) {
        audio.resumeFeeder();
    }
    return previous;
}

// ==========================================================================
// Process and timer-queue entry points
// ==========================================================================

std::uint32_t CreateProcessA(ThreadCtx& thread,
                             std::uint32_t lpApplicationName,
                             std::uint32_t lpCommandLine,
                             std::uint32_t lpProcessAttributes,
                             std::uint32_t lpThreadAttributes,
                             std::uint32_t bInheritHandles,
                             std::uint32_t dwCreationFlags,
                             std::uint32_t lpEnvironment,
                             std::uint32_t lpCurrentDirectory,
                             std::uint32_t lpStartupInfo,
                             std::uint32_t lpProcessInformation) {
    (void)lpProcessAttributes;
    (void)lpThreadAttributes;
    (void)bInheritHandles;
    (void)dwCreationFlags;
    (void)lpEnvironment;
    if (thread.process == nullptr) {
        thread.last_error = kErrorCallNotImplemented;
        return 0u;
    }
    if (!guest_range_valid(lpProcessInformation,
                           kProcessInformationSize)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    auto& memory = thread.process->memory();
    // On failure never leave stale or synthetic process/thread handles in
    // PROCESS_INFORMATION.
    for (std::uint32_t offset = 0u; offset < kProcessInformationSize;
         offset += 4u) {
        if (!memory.wr32(lpProcessInformation + offset, 0u)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    if (lpApplicationName == 0u && lpCommandLine == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string application_name;
    std::string command_line;
    std::string current_directory;
    if ((lpApplicationName != 0u &&
         !read_guest_ansi(thread, lpApplicationName, &application_name)) ||
        (lpCommandLine != 0u &&
         !read_guest_ansi(thread, lpCommandLine, &command_line)) ||
        (lpCurrentDirectory != 0u &&
         !read_guest_ansi(thread, lpCurrentDirectory, &current_directory))) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (application_name.empty() && command_line.empty()) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!guest_range_valid(lpStartupInfo, kStartupInfoSize)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const auto startup_cb = memory.rd32(lpStartupInfo);
    if (!startup_cb.has_value() || *startup_cb != kStartupInfoSize) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    // Child processes are outside this runtime.  Both output handle/ID slots
    // are already cleared above; never fabricate handles.
    thread.last_error = kErrorCallNotImplemented;
    return 0u;
}

std::uint32_t CreateTimerQueue(ThreadCtx& thread) {
    thread.last_error = kErrorCallNotImplemented;
    return 0u;
}

std::uint32_t CreateTimerQueueTimer(ThreadCtx& thread,
                                    std::uint32_t phNewTimer,
                                    std::uint32_t TimerQueue,
                                    std::uint32_t Callback,
                                    std::uint32_t Parameter,
                                    std::uint32_t DueTime,
                                    std::uint32_t Period,
                                    std::uint32_t Flags) {
    (void)Parameter;
    (void)DueTime;
    (void)Period;
    if (thread.process == nullptr) {
        thread.last_error = kErrorCallNotImplemented;
        return 0u;
    }
    if (!guest_range_valid(phNewTimer, 4u) ||
        !thread.process->memory().wr32(phNewTimer, 0u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (Callback == 0u ||
        (Flags & ~kTimerQueueAllowedFlags) != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (TimerQueue != 0u) {
        // CreateTimerQueue never issues a queue handle, so a non-null value
        // cannot be a live timer queue in this process.
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    // No timer-queue dispatcher exists; leave *phNewTimer == NULL and fail
    // explicitly rather than returning a handle with no backing timer.
    thread.last_error = kErrorCallNotImplemented;
    return 0u;
}

std::uint32_t DeleteTimerQueueTimer(ThreadCtx& thread,
                                    std::uint32_t TimerQueue,
                                    std::uint32_t Timer,
                                    std::uint32_t CompletionEvent) {
    (void)CompletionEvent;
    if (thread.process == nullptr) {
        thread.last_error = kErrorCallNotImplemented;
        return 0u;
    }
    if (TimerQueue != 0u || Timer == 0u) {
        // CreateTimerQueue/CreateTimerQueueTimer never issue handles, so only
        // the default queue (NULL) with a non-null token reaches the
        // not-implemented path below.
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    thread.last_error = kErrorCallNotImplemented;
    return 0u;
}

}  // namespace age::runtime::win32::kernel32
