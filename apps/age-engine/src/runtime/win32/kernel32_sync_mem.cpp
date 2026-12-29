// age-engine Win32 semantic layer: kernel32 synchronization, atomics,
// virtual/local/global memory, command line/environment, console and module
// process-info slots.
//
// Portable C++20; no windows.h.  Guest memory is only touched through
// MemoryArena's checked rd*/wr* helpers and the host heap allocator is only
// reached through ProcessState::heap().  Semantics:
//
//   * CRITICAL_SECTION: a side table keyed by the guest EA maps to an owning
//     std::recursive_mutex; its table mutex is released before locking the
//     recursive_mutex, so Enter/Leave never hold the table lock while blocking.
//     The guest CRITICAL_SECTION (x86 0x18 bytes) mirrors LockCount(+0x04),
//     RecursionCount(+0x08), OwningThread(+0x0C) and SpinCount(+0x14);
//     DeleteCriticalSection zeroes the structure and drops the side entry.
//     Unpaired/foreign Leave and unusable guest pointers abort loudly.
//   * InterlockedIncrement/Decrement are atomic read-modify-write on the guest
//     32-bit word through a private shim mutex (MemoryArena has no atomic
//     primitive); the result is the new value, as Win32 documents.
//   * Events are HandleTable HandleTag::Event objects.  CreateEventA honours
//     manual-reset, initial-state and process-local named-object identity
//     (Local\/Global\ prefixes stripped; existing name returns a new handle to
//     the same object and sets ERROR_ALREADY_EXISTS 183, while a newly created
//     object clears the caller's last error).  SetEvent/ResetEvent
//     are tagged lookups; WaitForSingleObject/WaitForMultipleObjects block on
//     condition variables with real timeouts, never hold the wait lock across
//     a guest-visible lock, and consume auto-reset events like Win32.
//   * VirtualAlloc/Free/Protect delegate to ProcessState::memory()
//     (MemoryArena); MEM_COMMIT requires a prior reservation, MEM_RELEASE
//     requires a zero size and the reservation base, and VirtualProtect changes
//     the region protection in MemoryArena and reports the old PAGE_* value.
//   * GlobalAlloc/GlobalFree/LocalAlloc/LocalFree use the single process
//     GuestHeap and commit backing MemoryArena pages.  GMEM_ZEROINIT /
//     LMEM_ZEROINIT zero the block; GMEM_MOVEABLE / LMEM_MOVEABLE are treated
//     as fixed (the block address is directly usable).  Zero-byte requests
//     allocate one byte.  Freeing NULL succeeds; an invalid or double-freed
//     block aborts loudly (same rule as HeapFree/CoTaskMemFree).
//   * GetCommandLineA returns the deterministic guest command line
//     ("\"C:\\AGE.EXE\""); GetModuleFileNameA/W return the deterministic guest
//     module path "C:\\AGE.EXE" (no host path leakage).  GetEnvironmentStringsW
//     returns a freshly allocated deterministic UTF-16 environment block;
//     FreeEnvironmentStringsW releases exactly blocks returned by the former.
//     Guest paths follow the fixed C:\Users\Amayui guest root used by the
//     other age-engine Win32 shims.
//   * Console: GetStdHandle returns three fixed pseudo handles outside the
//     HandleTable issuance range (STD_INPUT/OUTPUT/ERROR arguments are the
//     Win32 -10/-11/-12 DWORD values).  GetConsoleCP is 932 (matches GetACP);
//     GetConsoleMode reports 0x0003 for the pseudo console handles and
//     ERROR_INVALID_HANDLE (6) otherwise; WriteConsoleW decodes UTF-16 from
//     guest memory to UTF-8 on host stdout and writes the character count.
//     SetHandleCount echoes its argument (the legacy CRT query).
//   * ExitProcess flushes the host standard streams and terminates the host
//     process with the guest exit code; it never returns to generated code.

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "kernel32_sync_internal.h"
#include "runtime/address_layout.h"
#include "runtime/audio.h"
#include "runtime/critical_sections.h"
#include "win32_shims.hpp"

namespace age::runtime::win32::kernel32 {
namespace {

constexpr std::uint32_t kErrorInvalidHandle = 6u;
constexpr std::uint32_t kErrorNotEnoughMemory = 8u;
constexpr std::uint32_t kErrorWriteFault = 29u;
constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kErrorInsufficientBuffer = 122u;
constexpr std::uint32_t kErrorModNotFound = 126u;
constexpr std::uint32_t kErrorAlreadyExists = 183u;
constexpr std::uint32_t kErrorInvalidAddress = 487u;
constexpr std::uint32_t kCodePage932 = 932u;
constexpr std::uint32_t kGuestPageSize = 4096u;

constexpr std::uint32_t kMemCommit = 0x00001000u;
constexpr std::uint32_t kMemReserve = 0x00002000u;
constexpr std::uint32_t kMemDecommit = 0x00004000u;
constexpr std::uint32_t kMemRelease = 0x00008000u;
constexpr std::uint32_t kMemTopDown = 0x00100000u;

constexpr std::uint32_t kPageNoAccess = 0x01u;
constexpr std::uint32_t kPageReadOnly = 0x02u;
constexpr std::uint32_t kPageReadWrite = 0x04u;

constexpr std::uint32_t kGmemZeroInit = 0x0040u;
constexpr std::uint32_t kLmemZeroInit = 0x0040u;

constexpr std::uint32_t kWaitObject0 = 0u;
constexpr std::uint32_t kWaitTimeout = 258u;
constexpr std::uint32_t kWaitFailed = 0xFFFFFFFFu;
constexpr std::uint32_t kInfinite = 0xFFFFFFFFu;
constexpr std::uint32_t kMaxWaitObjects = 64u;

// x86 CRITICAL_SECTION layout (0x18 bytes).
constexpr std::uint32_t kCriticalSectionSize = 0x18u;
constexpr std::uint32_t kCsLockCount = 0x04u;
constexpr std::uint32_t kCsRecursionCount = 0x08u;
constexpr std::uint32_t kCsOwningThread = 0x0Cu;
constexpr std::uint32_t kCsSpinCount = 0x14u;

// Standard handle arguments (STD_INPUT/OUTPUT/ERROR) and fixed pseudo handles.
constexpr std::uint32_t kStdInputArgument = 0xFFFFFFF6u;
constexpr std::uint32_t kStdOutputArgument = 0xFFFFFFF5u;
constexpr std::uint32_t kStdErrorArgument = 0xFFFFFFF4u;
// Kept well outside HandleTable's monotonically issued values (starting at 1)
// and away from INVALID_HANDLE_VALUE (0xFFFFFFFF) / current thread and process
// pseudo handles (0xFFFFFFFE / 0xFFFFFFFF).
constexpr std::uint32_t kStdInputHandle = 0xFFFFF00Cu;
constexpr std::uint32_t kStdOutputHandle = 0xFFFFF010u;
constexpr std::uint32_t kStdErrorHandle = 0xFFFFF014u;

constexpr char kGuestModulePath[] = "C:\\AGE.EXE";
constexpr char kGuestCommandLine[] = "\"C:\\AGE.EXE\"";
constexpr std::size_t kMaxGuestStringBytes = 4096u;

[[noreturn]] void shim_abort(const char* api, const char* what,
                             std::uint32_t value) {
    std::fprintf(stderr,
                 "age-engine win32 shim: kernel32!%s: %s (0x%08X)\n",
                 api, what, static_cast<unsigned>(value));
    std::fflush(stderr);
    std::abort();
}

[[noreturn]] void free_failed(const char* api, std::uint32_t pointer) {
    shim_abort(api, "invalid or already freed block", pointer);
}

std::uint32_t guest_thread_id(ThreadCtx& thread) {
    return thread.thread_id != 0u ? thread.thread_id : 1u;
}

bool read_guest_ansi(ThreadCtx& thread, std::uint32_t address,
                     std::string* out) {
    out->clear();
    if (address == 0u || thread.process == nullptr) {
        return false;
    }
    auto& memory = thread.process->memory();
    const std::uint64_t room =
        (std::uint64_t{1} << 32) - static_cast<std::uint64_t>(address);
    const std::size_t limit = room < kMaxGuestStringBytes
                                  ? static_cast<std::size_t>(room)
                                  : kMaxGuestStringBytes;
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

// ---- guest heap block helpers --------------------------------------------

// Allocates bytes (at least one) from ProcessState::heap() and commits the
// backing pages in ProcessState::memory().  Returns 0 and sets LastError=8 on
// failure.
std::uint32_t heap_alloc(ThreadCtx& thread, std::uint32_t bytes, bool zero) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    const std::uint32_t allocation_bytes = bytes == 0u ? 1u : bytes;
    auto& heap = thread.process->heap();
    const std::uint32_t pointer = heap.allocate(allocation_bytes, 16u);
    if (pointer == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    auto& memory = thread.process->memory();
    const std::uint32_t page_base = pointer & ~(kGuestPageSize - 1u);
    const std::uint64_t block_end =
        static_cast<std::uint64_t>(pointer) + allocation_bytes;
    const std::uint64_t page_end =
        (block_end + (kGuestPageSize - 1u)) & ~static_cast<std::uint64_t>(kGuestPageSize - 1u);
    if (page_end > (std::uint64_t{1} << 32) ||
        memory.virtual_alloc(page_base,
                             static_cast<std::uint32_t>(page_end - page_base),
                             MemoryArena::AllocMode::Commit,
                             MemoryProtection::ReadWrite) != page_base) {
        (void)heap.release(pointer);
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    if (zero) {
        std::memset(memory.base() + pointer, 0, allocation_bytes);
    }
    return pointer;
}

bool heap_free(ThreadCtx& thread, std::uint32_t pointer) {
    if (thread.process == nullptr || pointer == 0u) {
        return false;
    }
    auto& heap = thread.process->heap();
    if (!heap.owns(pointer) || heap.block_size(pointer) == 0u) {
        return false;
    }
    return heap.release(pointer);
}

// ---- CRITICAL_SECTION side table -----------------------------------------
//
// The shared side table lives in runtime/critical_sections.{h,cpp} so the
// audio feeder and this shim serialize on the same mutex for a guest EA.

void initialize_critical_section(ThreadCtx& thread, std::uint32_t address,
                                 std::uint32_t spin_count, const char* api) {
    if (thread.process == nullptr) {
        shim_abort(api, "invalid lpCriticalSection", address);
    }
    std::string err;
    if (!critical_sections::initialize(thread.process->memory(), address,
                                       spin_count, &err)) {
        shim_abort(api, err.c_str(), address);
    }
}

// ---- events / waits -------------------------------------------------------

struct EventState {
    std::mutex mutex;
    std::condition_variable cv;
    bool manual_reset = false;
    bool signaled = false;
    ProcessState* owner = nullptr;
    std::string name;
};

struct NamedEventRegistry {
    std::mutex mutex;
    std::map<std::pair<ProcessState*, std::string>,
             std::weak_ptr<EventState>>
        entries;
};

NamedEventRegistry& named_event_registry() {
    static NamedEventRegistry registry;
    return registry;
}

std::string normalize_event_name(std::string name) {
    if (name.size() > 6u && name.compare(0u, 6u, "Local\\") == 0) {
        return name.substr(6u);
    }
    if (name.size() > 7u && name.compare(0u, 7u, "Global\\") == 0) {
        return name.substr(7u);
    }
    return name;
}

// Process-wide wake-up coordinate for WaitForMultipleObjects.  Event/semaphore
// setters never hold an object mutex while acquiring this mutex.
std::mutex g_multi_wait_mutex;
std::condition_variable g_multi_wait_cv;
std::uint64_t g_multi_wait_epoch = 0u;

void notify_multi_waiters_impl() {
    {
        std::lock_guard<std::mutex> lock(g_multi_wait_mutex);
        ++g_multi_wait_epoch;
    }
    g_multi_wait_cv.notify_all();
}

void signal_event(EventState& state) {
    bool manual = false;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.signaled = true;
        manual = state.manual_reset;
    }
    if (manual) {
        state.cv.notify_all();
    } else {
        state.cv.notify_one();
    }
    notify_multi_waiters_impl();
}

void cleanup_expired_named_events_locked(
    std::map<std::pair<ProcessState*, std::string>,
             std::weak_ptr<EventState>>& entries,
    ProcessState* owner) {
    for (auto it = entries.begin(); it != entries.end();) {
        if (it->first.first == owner && it->second.expired()) {
            it = entries.erase(it);
        } else {
            ++it;
        }
    }
}

// ---- virtual memory -------------------------------------------------------

bool decode_page_protection(std::uint32_t raw, MemoryProtection* out) {
    if (raw == 0u) {
        return false;
    }
    const std::uint32_t base = raw & 0xFFu;
    const std::uint32_t modifiers = raw & ~0xFFu;
    constexpr std::uint32_t kModifiers =
        0x100u | 0x200u | 0x400u;  // PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE
    if ((modifiers & ~kModifiers) != 0u) {
        return false;
    }
    switch (base) {
        case kPageNoAccess:
            *out = MemoryProtection::NoAccess;
            return true;
        case kPageReadOnly:
        case 0x10u:  // PAGE_EXECUTE
        case 0x20u:  // PAGE_EXECUTE_READ
            *out = MemoryProtection::ReadOnly;
            return true;
        case kPageReadWrite:
        case 0x08u:  // PAGE_WRITECOPY
        case 0x40u:  // PAGE_EXECUTE_READWRITE
        case 0x80u:  // PAGE_EXECUTE_WRITECOPY
            *out = MemoryProtection::ReadWrite;
            return true;
        default:
            return false;
    }
}

std::uint32_t encode_page_protection(MemoryProtection protection) {
    switch (protection) {
        case MemoryProtection::NoAccess:
            return kPageNoAccess;
        case MemoryProtection::ReadOnly:
            return kPageReadOnly;
        case MemoryProtection::ReadWrite:
            return kPageReadWrite;
    }
    return kPageReadWrite;
}

// ---- command line / environment / module paths ----------------------------

std::string guest_environment_item(const char* name, const char* value) {
    return std::string(name) + "=" + value;
}

std::vector<std::string> guest_environment(bool have_appdata) {
    std::vector<std::string> items;
    if (have_appdata) {
        items.push_back(guest_environment_item(
            "APPDATA", "C:\\Users\\Amayui\\AppData\\Roaming"));
    }
    items.push_back(
        guest_environment_item("COMSPEC", "C:\\Windows\\System32\\cmd.exe"));
    items.push_back(guest_environment_item("HOMEDRIVE", "C:"));
    items.push_back(guest_environment_item("HOMEPATH", "\\Users\\Amayui"));
    if (have_appdata) {
        items.push_back(guest_environment_item(
            "LOCALAPPDATA", "C:\\Users\\Amayui\\AppData\\Local"));
    }
    items.push_back(guest_environment_item("PATH", "."));
    items.push_back(guest_environment_item("SystemDrive", "C:"));
    items.push_back(guest_environment_item("SystemRoot", "C:\\Windows"));
    if (have_appdata) {
        items.push_back(guest_environment_item(
            "TEMP", "C:\\Users\\Amayui\\AppData\\Local\\Temp"));
        items.push_back(guest_environment_item(
            "TMP", "C:\\Users\\Amayui\\AppData\\Local\\Temp"));
    }
    items.push_back(guest_environment_item("USERPROFILE", "C:\\Users\\Amayui"));
    items.push_back(guest_environment_item("windir", "C:\\Windows"));
    return items;
}

bool guest_bytes_match(ThreadCtx& thread, std::uint32_t address,
                       const std::string& text) {
    if (thread.process == nullptr || address == 0u) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t index = 0u; index < text.size(); ++index) {
        const auto value = memory.rd8(
            address + static_cast<std::uint32_t>(index));
        if (!value.has_value() ||
            *value != static_cast<std::uint8_t>(text[index])) {
            return false;
        }
    }
    const auto nul = memory.rd8(address +
                                static_cast<std::uint32_t>(text.size()));
    return nul.has_value() && *nul == 0u;
}

struct CommandLineCache {
    std::mutex mutex;
    std::unordered_map<ProcessState*, std::uint32_t> entries;
};

CommandLineCache& command_line_cache() {
    static CommandLineCache cache;
    return cache;
}

struct EnvironmentBlockRegistry {
    std::mutex mutex;
    std::unordered_map<ProcessState*, std::vector<std::uint32_t>> entries;
};

EnvironmentBlockRegistry& environment_block_registry() {
    static EnvironmentBlockRegistry registry;
    return registry;
}

// ---- console --------------------------------------------------------------

bool is_console_handle(std::uint32_t handle) {
    return handle == kStdInputHandle || handle == kStdOutputHandle ||
           handle == kStdErrorHandle;
}

void append_utf8(std::string& out, std::uint32_t code_point) {
    if (code_point <= 0x7Fu) {
        out.push_back(static_cast<char>(code_point));
    } else if (code_point <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (code_point >> 6)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    } else if (code_point <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (code_point >> 12)));
        out.push_back(
            static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (code_point >> 18)));
        out.push_back(
            static_cast<char>(0x80u | ((code_point >> 12) & 0x3Fu)));
        out.push_back(
            static_cast<char>(0x80u | ((code_point >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (code_point & 0x3Fu)));
    }
}

std::string utf16_to_utf8(const std::vector<std::uint16_t>& units) {
    std::string out;
    out.reserve(units.size());
    for (std::size_t index = 0u; index < units.size(); ++index) {
        const std::uint32_t unit = units[index];
        if (unit >= 0xD800u && unit <= 0xDBFFu) {
            if (index + 1u < units.size()) {
                const std::uint32_t low = units[index + 1u];
                if (low >= 0xDC00u && low <= 0xDFFFu) {
                    const std::uint32_t combined =
                        0x10000u + ((unit - 0xD800u) << 10) +
                        (low - 0xDC00u);
                    append_utf8(out, combined);
                    ++index;
                    continue;
                }
            }
            append_utf8(out, 0xFFFDu);
        } else if (unit >= 0xDC00u && unit <= 0xDFFFu) {
            append_utf8(out, 0xFFFDu);
        } else {
            append_utf8(out, unit);
        }
    }
    return out;
}

std::uint32_t write_module_file_name(ThreadCtx& thread, std::uint32_t module,
                                     std::uint32_t buffer, std::uint32_t size,
                                     bool wide) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (module != 0u && module != layout::kImageBase) {
        thread.last_error = kErrorModNotFound;
        return 0u;
    }
    if (buffer == 0u || size == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::string path(kGuestModulePath);
    const std::size_t length = path.size();
    const std::size_t written =
        size > length ? length : static_cast<std::size_t>(size) - 1u;
    auto& memory = thread.process->memory();
    for (std::size_t index = 0u; index < written; ++index) {
        const std::uint8_t value =
            static_cast<std::uint8_t>(path[index]);
        const std::uint32_t address =
            buffer + static_cast<std::uint32_t>(index * (wide ? 2u : 1u));
        const bool ok = wide ? memory.wr16(address, value)
                             : memory.wr8(address, value);
        if (!ok) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    const std::uint32_t nul_address =
        buffer + static_cast<std::uint32_t>(written * (wide ? 2u : 1u));
    const bool nul_ok = wide ? memory.wr16(nul_address, 0u)
                             : memory.wr8(nul_address, 0u);
    if (!nul_ok) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (size <= length) {
        thread.last_error = kErrorInsufficientBuffer;
        return size;
    }
    return static_cast<std::uint32_t>(written);
}

}  // namespace

// ==========================================================================
// Critical sections / atomics
// ==========================================================================

std::uint32_t InitializeCriticalSection(ThreadCtx& thread,
                                        std::uint32_t arg0) {
    initialize_critical_section(thread, arg0, 0u, "InitializeCriticalSection");
    return 0u;
}

std::uint32_t InitializeCriticalSectionAndSpinCount(ThreadCtx& thread,
                                                    std::uint32_t arg0,
                                                    std::uint32_t arg1) {
    initialize_critical_section(thread, arg0, arg1,
                                "InitializeCriticalSectionAndSpinCount");
    return 1u;
}

std::uint32_t EnterCriticalSection(ThreadCtx& thread, std::uint32_t arg0) {
    const char* const api = "EnterCriticalSection";
    if (thread.process == nullptr) {
        shim_abort(api, "invalid lpCriticalSection", arg0);
    }
    std::string err;
    if (!critical_sections::enter_as(thread.process->memory(), arg0,
                                     guest_thread_id(thread), &err)) {
        shim_abort(api, err.c_str(), arg0);
    }
    return 0u;
}

std::uint32_t LeaveCriticalSection(ThreadCtx& thread, std::uint32_t arg0) {
    const char* const api = "LeaveCriticalSection";
    if (thread.process == nullptr) {
        shim_abort(api, "invalid lpCriticalSection", arg0);
    }
    std::string err;
    if (!critical_sections::leave_as(thread.process->memory(), arg0,
                                     guest_thread_id(thread), &err)) {
        shim_abort(api, err.c_str(), arg0);
    }
    return 0u;
}

std::uint32_t DeleteCriticalSection(ThreadCtx& thread, std::uint32_t arg0) {
    const char* const api = "DeleteCriticalSection";
    if (thread.process == nullptr) {
        shim_abort(api, "invalid lpCriticalSection", arg0);
    }
    if (arg0 == 0u ||
        arg0 > 0xFFFFFFFFu - (critical_sections::kSize - 1u)) {
        shim_abort(api, "invalid lpCriticalSection", arg0);
    }
    auto& memory = thread.process->memory();
    for (std::uint32_t offset = 0u; offset < kCriticalSectionSize; offset += 4u) {
        if (!memory.wr32(arg0 + offset, 0u)) {
            shim_abort(api, "cannot clear lpCriticalSection", arg0);
        }
    }
    critical_sections::erase(arg0);
    return 0u;
}

namespace {

std::mutex g_interlocked_mutex;

std::uint32_t interlocked_add(ThreadCtx& thread, std::uint32_t address,
                              std::int32_t delta, const char* api) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 3u) {
        shim_abort(api, "invalid LONG pointer", address);
    }
    auto& memory = thread.process->memory();
    std::lock_guard<std::mutex> lock(g_interlocked_mutex);
    const auto old = memory.rd32(address);
    if (!old.has_value()) {
        shim_abort(api, "cannot read LONG", address);
    }
    const std::uint32_t value =
        *old + static_cast<std::uint32_t>(delta);
    if (!memory.wr32(address, value)) {
        shim_abort(api, "cannot write LONG", address);
    }
    return value;
}

}  // namespace

void notify_multi_waiters() { notify_multi_waiters_impl(); }

std::uint32_t InterlockedIncrement(ThreadCtx& thread, std::uint32_t arg0) {
    return interlocked_add(thread, arg0, 1, "InterlockedIncrement");
}

std::uint32_t InterlockedDecrement(ThreadCtx& thread, std::uint32_t arg0) {
    return interlocked_add(thread, arg0, -1, "InterlockedDecrement");
}

// ==========================================================================
// Events and waits
// ==========================================================================

std::uint32_t CreateEventA(ThreadCtx& thread, std::uint32_t arg0,
                           std::uint32_t arg1, std::uint32_t arg2,
                           std::uint32_t arg3) {
    (void)arg0;  // lpEventAttributes: no security descriptors / inheritance
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string name;
    if (arg3 != 0u && !read_guest_ansi(thread, arg3, &name)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    name = normalize_event_name(std::move(name));

    std::shared_ptr<EventState> state;
    bool already_exists = false;
    if (!name.empty()) {
        NamedEventRegistry& registry = named_event_registry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        cleanup_expired_named_events_locked(registry.entries, thread.process);
        const auto key = std::make_pair(thread.process, name);
        const auto found = registry.entries.find(key);
        if (found != registry.entries.end()) {
            state = found->second.lock();
            already_exists = state != nullptr;
        }
        if (!state) {
            state = std::make_shared<EventState>();
            state->manual_reset = arg1 != 0u;
            state->signaled = arg2 != 0u;
            state->owner = thread.process;
            state->name = name;
            registry.entries[key] = state;
        }
    } else {
        state = std::make_shared<EventState>();
        state->manual_reset = arg1 != 0u;
        state->signaled = arg2 != 0u;
        state->owner = thread.process;
    }
    const std::uint32_t handle =
        thread.process->handles().add(HandleTag::Event, state);
    if (handle == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    // Win32: a named object that already existed reports ERROR_ALREADY_EXISTS;
    // a newly created (or unnamed) object clears the caller's error value.
    thread.last_error = already_exists ? kErrorAlreadyExists : 0u;
    return handle;
}

std::uint32_t SetEvent(ThreadCtx& thread, std::uint32_t arg0) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    const auto state =
        thread.process->handles().lookup<EventState>(arg0, HandleTag::Event);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    signal_event(*state);
    // Audio feeder quit event hook (Sound+0x514): the feeder wakes and exits.
    thread.process->audio().noteEventSet(arg0);
    return 1u;
}

std::uint32_t ResetEvent(ThreadCtx& thread, std::uint32_t arg0) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    const auto state =
        thread.process->handles().lookup<EventState>(arg0, HandleTag::Event);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->signaled = false;
    }
    return 1u;
}

std::uint32_t WaitForSingleObject(ThreadCtx& thread, std::uint32_t arg0,
                                  std::uint32_t arg1) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return kWaitFailed;
    }
    if (thread.process->audio().isFeederHandle(arg0)) {
        // Win32 waits on the feeder thread handle: join the host feeder thread
        // and report a signaled object (lift kernel32_sync::waitOne hook).
        thread.process->audio().joinFeeder();
        return kWaitObject0;
    }
    const auto state =
        thread.process->handles().lookup<EventState>(arg0, HandleTag::Event);
    if (!state) {
        const auto semaphore = lookup_semaphore(thread, arg0);
        if (semaphore) {
            return wait_semaphore_state(*semaphore, arg1);
        }
        thread.last_error = kErrorInvalidHandle;
        return kWaitFailed;
    }
    const std::uint32_t timeout = arg1;
    std::unique_lock<std::mutex> lock(state->mutex);
    const auto consume = [&state]() {
        if (!state->manual_reset) {
            state->signaled = false;
        }
    };
    if (state->signaled) {
        consume();
        return kWaitObject0;
    }
    if (timeout == 0u) {
        return kWaitTimeout;
    }
    if (timeout == kInfinite) {
        state->cv.wait(lock, [&state] { return state->signaled; });
        consume();
        return kWaitObject0;
    }
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(static_cast<std::int64_t>(timeout));
    const bool woken = state->cv.wait_until(
        lock, deadline, [&state] { return state->signaled; });
    (void)woken;
    if (state->signaled) {
        consume();
        return kWaitObject0;
    }
    return kWaitTimeout;
}

std::uint32_t WaitForMultipleObjects(ThreadCtx& thread, std::uint32_t arg0,
                                     std::uint32_t arg1, std::uint32_t arg2,
                                     std::uint32_t arg3) {
    const std::uint32_t count = arg0;
    const std::uint32_t handles_address = arg1;
    const bool wait_all = arg2 != 0u;
    const std::uint32_t timeout = arg3;
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return kWaitFailed;
    }
    if (count == 0u || count > kMaxWaitObjects || handles_address == 0u ||
        static_cast<std::uint64_t>(handles_address) +
                static_cast<std::uint64_t>(count) * 4u >
            (std::uint64_t{1} << 32)) {
        thread.last_error = kErrorInvalidParameter;
        return kWaitFailed;
    }
    struct WaitTarget {
        std::shared_ptr<EventState> event;
        std::shared_ptr<SemaphoreState> semaphore;
    };
    auto& memory = thread.process->memory();
    std::vector<WaitTarget> targets;
    targets.reserve(count);
    for (std::uint32_t index = 0u; index < count; ++index) {
        const auto raw = memory.rd32(handles_address + index * 4u);
        if (!raw.has_value()) {
            thread.last_error = kErrorInvalidParameter;
            return kWaitFailed;
        }
        if (thread.process->audio().isFeederHandle(*raw)) {
            // Treat the feeder thread handle as an already-signaled object
            // after joining it (same hook as WaitForSingleObject).
            thread.process->audio().joinFeeder();
            targets.push_back(WaitTarget{});
            continue;
        }
        const auto event =
            thread.process->handles().lookup<EventState>(*raw,
                                                         HandleTag::Event);
        if (event) {
            targets.push_back(WaitTarget{event, nullptr});
            continue;
        }
        const auto semaphore = lookup_semaphore(thread, *raw);
        if (semaphore) {
            targets.push_back(WaitTarget{nullptr, semaphore});
            continue;
        }
        thread.last_error = kErrorInvalidHandle;
        return kWaitFailed;
    }

    const bool infinite = timeout == kInfinite;
    const auto deadline =
        infinite ? std::chrono::steady_clock::time_point{}
                 : std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(
                           static_cast<std::int64_t>(timeout));
    std::unique_lock<std::mutex> wait_lock(g_multi_wait_mutex);
    std::uint64_t seen_epoch = g_multi_wait_epoch;
    for (;;) {
        if (!wait_all) {
            for (std::size_t index = 0u; index < targets.size(); ++index) {
                const auto& target = targets[index];
                if (!target.event && !target.semaphore) {
                    return kWaitObject0 +
                           static_cast<std::uint32_t>(index);
                }
                if (target.event) {
                    std::lock_guard<std::mutex> state_lock(
                        target.event->mutex);
                    if (target.event->signaled) {
                        if (!target.event->manual_reset) {
                            target.event->signaled = false;
                        }
                        return kWaitObject0 +
                               static_cast<std::uint32_t>(index);
                    }
                } else {
                    std::lock_guard<std::mutex> state_lock(
                        target.semaphore->mutex);
                    if (target.semaphore->count > 0) {
                        --target.semaphore->count;
                        return kWaitObject0 +
                               static_cast<std::uint32_t>(index);
                    }
                }
            }
        } else {
            bool all_signaled = false;
            {
                std::vector<std::mutex*> unique_mutexes;
                unique_mutexes.reserve(targets.size());
                std::vector<std::pair<SemaphoreState*, std::int32_t>>
                    sem_required;
                for (const auto& target : targets) {
                    if (target.event) {
                        unique_mutexes.push_back(&target.event->mutex);
                    } else if (target.semaphore) {
                        unique_mutexes.push_back(&target.semaphore->mutex);
                        bool found = false;
                        for (auto& entry : sem_required) {
                            if (entry.first == target.semaphore.get()) {
                                ++entry.second;
                                found = true;
                                break;
                            }
                        }
                        if (!found) {
                            sem_required.emplace_back(target.semaphore.get(),
                                                      1);
                        }
                    }
                }
                std::sort(unique_mutexes.begin(), unique_mutexes.end());
                unique_mutexes.erase(
                    std::unique(unique_mutexes.begin(), unique_mutexes.end()),
                    unique_mutexes.end());
                std::vector<std::unique_lock<std::mutex>> state_locks;
                state_locks.reserve(unique_mutexes.size());
                for (std::mutex* mutex : unique_mutexes) {
                    state_locks.emplace_back(*mutex);
                }
                all_signaled = true;
                for (const auto& target : targets) {
                    if (target.event && !target.event->signaled) {
                        all_signaled = false;
                        break;
                    }
                }
                if (all_signaled) {
                    for (const auto& entry : sem_required) {
                        if (entry.first->count < entry.second) {
                            all_signaled = false;
                            break;
                        }
                    }
                }
                if (all_signaled) {
                    for (const auto& target : targets) {
                        if (target.event && !target.event->manual_reset) {
                            target.event->signaled = false;
                        }
                    }
                    for (const auto& entry : sem_required) {
                        entry.first->count -= entry.second;
                    }
                }
            }
            if (all_signaled) {
                return kWaitObject0;
            }
        }
        if (timeout == 0u) {
            return kWaitTimeout;
        }
        if (!infinite && std::chrono::steady_clock::now() >= deadline) {
            return kWaitTimeout;
        }
        if (g_multi_wait_epoch == seen_epoch) {
            if (infinite) {
                g_multi_wait_cv.wait(
                    wait_lock, [&seen_epoch]() {
                        return g_multi_wait_epoch != seen_epoch;
                    });
            } else {
                const bool woken = g_multi_wait_cv.wait_until(
                    wait_lock, deadline, [&seen_epoch]() {
                        return g_multi_wait_epoch != seen_epoch;
                    });
                (void)woken;
            }
            seen_epoch = g_multi_wait_epoch;
        } else {
            seen_epoch = g_multi_wait_epoch;
        }
    }
}

// ==========================================================================
// Virtual / global / local memory
// ==========================================================================

std::uint32_t VirtualAlloc(ThreadCtx& thread, std::uint32_t arg0,
                           std::uint32_t arg1, std::uint32_t arg2,
                           std::uint32_t arg3) {
    const std::uint32_t address = arg0;
    const std::uint32_t size = arg1;
    const std::uint32_t allocation_type = arg2;
    const std::uint32_t protect = arg3;
    if (thread.process == nullptr || size == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if ((allocation_type & ~(kMemCommit | kMemReserve | kMemTopDown)) != 0u ||
        (allocation_type & (kMemCommit | kMemReserve)) == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    MemoryProtection protection = MemoryProtection::ReadWrite;
    if (!decode_page_protection(protect, &protection)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (address != 0u && (address & 0xFFFu) != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const bool commit = (allocation_type & kMemCommit) != 0u;
    const bool reserve = (allocation_type & kMemReserve) != 0u;
    MemoryArena::AllocMode mode = MemoryArena::AllocMode::ReserveCommit;
    if (commit && reserve) {
        mode = MemoryArena::AllocMode::ReserveCommit;
    } else if (commit) {
        mode = (address == 0u) ? MemoryArena::AllocMode::ReserveCommit
                               : MemoryArena::AllocMode::Commit;
    } else {
        mode = MemoryArena::AllocMode::Reserve;
    }
    const std::uint32_t result =
        thread.process->memory().virtual_alloc(address, size, mode,
                                               protection);
    if (result == 0u) {
        thread.last_error = (mode == MemoryArena::AllocMode::Commit ||
                             address != 0u)
                                ? kErrorInvalidAddress
                                : kErrorNotEnoughMemory;
        return 0u;
    }
    return result;
}

std::uint32_t VirtualFree(ThreadCtx& thread, std::uint32_t arg0,
                          std::uint32_t arg1, std::uint32_t arg2) {
    const std::uint32_t address = arg0;
    const std::uint32_t size = arg1;
    const std::uint32_t free_type = arg2;
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (free_type == kMemRelease) {
        if (size != 0u) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        if (!thread.process->memory().virtual_free(
                address, 0u, MemoryArena::FreeMode::Release)) {
            thread.last_error = kErrorInvalidAddress;
            return 0u;
        }
        return 1u;
    }
    if (free_type == kMemDecommit) {
        if (address == 0u) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        if (!thread.process->memory().virtual_free(
                address, size, MemoryArena::FreeMode::Decommit)) {
            thread.last_error = kErrorInvalidAddress;
            return 0u;
        }
        return 1u;
    }
    thread.last_error = kErrorInvalidParameter;
    return 0u;
}

std::uint32_t VirtualProtect(ThreadCtx& thread, std::uint32_t arg0,
                             std::uint32_t arg1, std::uint32_t arg2,
                             std::uint32_t arg3) {
    const std::uint32_t address = arg0;
    const std::uint32_t size = arg1;
    const std::uint32_t new_protect = arg2;
    const std::uint32_t old_pointer = arg3;
    if (thread.process == nullptr || address == 0u || size == 0u ||
        old_pointer == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    MemoryProtection protection = MemoryProtection::ReadWrite;
    if (!decode_page_protection(new_protect, &protection)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    MemoryProtection old_protection = MemoryProtection::ReadWrite;
    if (!thread.process->memory().virtual_protect(
            address, size, protection, &old_protection)) {
        thread.last_error = kErrorInvalidAddress;
        return 0u;
    }
    if (!thread.process->memory().wr32(
            old_pointer, encode_page_protection(old_protection))) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t GlobalAlloc(ThreadCtx& thread, std::uint32_t arg0,
                          std::uint32_t arg1) {
    const bool zero = (arg0 & kGmemZeroInit) != 0u;
    return heap_alloc(thread, arg1, zero);
}

std::uint32_t GlobalFree(ThreadCtx& thread, std::uint32_t arg0) {
    if (arg0 == 0u) {
        return 0u;
    }
    if (!heap_free(thread, arg0)) {
        free_failed("GlobalFree", arg0);
    }
    return 0u;
}

std::uint32_t LocalAlloc(ThreadCtx& thread, std::uint32_t arg0,
                         std::uint32_t arg1) {
    const bool zero = (arg0 & kLmemZeroInit) != 0u;
    return heap_alloc(thread, arg1, zero);
}

std::uint32_t LocalFree(ThreadCtx& thread, std::uint32_t arg0) {
    if (arg0 == 0u) {
        return 0u;
    }
    if (!heap_free(thread, arg0)) {
        free_failed("LocalFree", arg0);
    }
    return 0u;
}

// ==========================================================================
// Process / environment / command line / module path
// ==========================================================================

std::uint32_t GetCommandLineA(ThreadCtx& thread) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    const std::string command_line(kGuestCommandLine);
    CommandLineCache& cache = command_line_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    const auto found = cache.entries.find(thread.process);
    if (found != cache.entries.end() &&
        guest_bytes_match(thread, found->second, command_line)) {
        return found->second;
    }
    const std::uint32_t block =
        heap_alloc(thread, static_cast<std::uint32_t>(command_line.size() + 1u),
                   false);
    if (block == 0u) {
        return 0u;
    }
    auto& memory = thread.process->memory();
    for (std::size_t index = 0u; index < command_line.size(); ++index) {
        if (!memory.wr8(block + static_cast<std::uint32_t>(index),
                        static_cast<std::uint8_t>(command_line[index]))) {
            (void)heap_free(thread, block);
            thread.last_error = kErrorNotEnoughMemory;
            return 0u;
        }
    }
    if (!memory.wr8(block + static_cast<std::uint32_t>(command_line.size()),
                    0u)) {
        (void)heap_free(thread, block);
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    cache.entries[thread.process] = block;
    return block;
}

std::uint32_t GetEnvironmentStringsW(ThreadCtx& thread) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    const bool have_appdata = thread.process->vfs().overlay_enabled();
    const std::vector<std::string> items = guest_environment(have_appdata);
    std::vector<std::uint16_t> units;
    for (const std::string& item : items) {
        for (const char ch : item) {
            units.push_back(
                static_cast<std::uint16_t>(static_cast<unsigned char>(ch)));
        }
        units.push_back(0u);
    }
    units.push_back(0u);
    const std::uint64_t byte_count =
        static_cast<std::uint64_t>(units.size()) * 2u;
    if (byte_count == 0u || byte_count > 0xFFFFFFFFull) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    const std::uint32_t block =
        heap_alloc(thread, static_cast<std::uint32_t>(byte_count), false);
    if (block == 0u) {
        return 0u;
    }
    auto& memory = thread.process->memory();
    for (std::size_t index = 0u; index < units.size(); ++index) {
        if (!memory.wr16(block + static_cast<std::uint32_t>(index * 2u),
                         units[index])) {
            (void)heap_free(thread, block);
            thread.last_error = kErrorNotEnoughMemory;
            return 0u;
        }
    }
    EnvironmentBlockRegistry& registry = environment_block_registry();
    {
        std::lock_guard<std::mutex> lock(registry.mutex);
        registry.entries[thread.process].push_back(block);
    }
    return block;
}

std::uint32_t FreeEnvironmentStringsW(ThreadCtx& thread, std::uint32_t arg0) {
    if (thread.process == nullptr || arg0 == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    bool known = false;
    EnvironmentBlockRegistry& registry = environment_block_registry();
    {
        std::lock_guard<std::mutex> lock(registry.mutex);
        const auto found = registry.entries.find(thread.process);
        if (found != registry.entries.end()) {
            auto& blocks = found->second;
            const auto block = std::find(blocks.begin(), blocks.end(), arg0);
            if (block != blocks.end()) {
                blocks.erase(block);
                known = true;
                if (blocks.empty()) {
                    registry.entries.erase(found);
                }
            }
        }
    }
    if (!known) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!heap_free(thread, arg0)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t GetModuleFileNameA(ThreadCtx& thread, std::uint32_t arg0,
                                 std::uint32_t arg1, std::uint32_t arg2) {
    return write_module_file_name(thread, arg0, arg1, arg2, false);
}

std::uint32_t GetModuleFileNameW(ThreadCtx& thread, std::uint32_t arg0,
                                 std::uint32_t arg1, std::uint32_t arg2) {
    return write_module_file_name(thread, arg0, arg1, arg2, true);
}

std::uint32_t ExitProcess(ThreadCtx& thread, std::uint32_t arg0) {
    (void)thread;
    std::fflush(stdout);
    std::fflush(stderr);
    std::exit(static_cast<int>(arg0));
}

// ==========================================================================
// Console / standard handles
// ==========================================================================

std::uint32_t GetStdHandle(ThreadCtx& thread, std::uint32_t arg0) {
    std::size_t slot = 3u;
    switch (arg0) {
        case kStdInputArgument:
            slot = 0u;
            break;
        case kStdOutputArgument:
            slot = 1u;
            break;
        case kStdErrorArgument:
            slot = 2u;
            break;
        default:
            thread.last_error = kErrorInvalidHandle;
            return 0u;
    }
    if (thread.process == nullptr) {
        return slot == 0u   ? kStdInputHandle
               : slot == 1u ? kStdOutputHandle
                            : kStdErrorHandle;
    }
    return thread.process->std_handle(slot);
}

std::uint32_t SetHandleCount(ThreadCtx& thread, std::uint32_t arg0) {
    (void)thread;
    return arg0;
}

std::uint32_t GetConsoleCP(ThreadCtx& thread) {
    (void)thread;
    return kCodePage932;
}

std::uint32_t GetConsoleMode(ThreadCtx& thread, std::uint32_t arg0,
                             std::uint32_t arg1) {
    if (arg1 == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!is_console_handle(arg0)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (thread.process == nullptr ||
        !thread.process->memory().wr32(arg1, 0x0003u)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t WriteConsoleW(ThreadCtx& thread, std::uint32_t arg0,
                            std::uint32_t arg1, std::uint32_t arg2,
                            std::uint32_t arg3, std::uint32_t arg4) {
    if (arg4 != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!is_console_handle(arg0)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (arg2 != 0u && arg1 == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    auto& memory = thread.process->memory();
    if (arg2 != 0u &&
        static_cast<std::uint64_t>(arg1) +
                static_cast<std::uint64_t>(arg2) * 2u >
            (std::uint64_t{1} << 32)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::vector<std::uint16_t> units;
    units.reserve(arg2);
    for (std::uint32_t index = 0u; index < arg2; ++index) {
        const auto value =
            memory.rd16(arg1 + static_cast<std::uint32_t>(index * 2u));
        if (!value.has_value()) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        units.push_back(*value);
    }
    const std::string utf8 = utf16_to_utf8(units);
    if (!utf8.empty()) {
        const std::size_t written =
            std::fwrite(utf8.data(), 1u, utf8.size(), stdout);
        if (written != utf8.size() || std::fflush(stdout) != 0) {
            thread.last_error = kErrorWriteFault;
            return 0u;
        }
    }
    if (arg3 != 0u && !memory.wr32(arg3, arg2)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

}  // namespace age::runtime::win32::kernel32
