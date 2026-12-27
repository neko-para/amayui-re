// age-engine Win32 semantic layer: WINMM.dll (all 20 static import slots).
//
// Semantics follow emulator-lift's winmm shims
// (apps/emulator-lift/src/win32-shim/{winmm_audio,winmm_joystick,kernel32_time}.cpp)
// re-expressed against the age-engine runtime:
//
//   * timeGetTime reads std::chrono::steady_clock directly, O(1), no lock,
//     no allocation and no logging (it is the hottest shim in the game).
//   * timeBeginPeriod / timeEndPeriod accept every period and return
//     TIMERR_NOERROR (0); the host clock is already monotonic.
//   * timeGetDevCaps writes TIMECAPS{1, 1000000} and returns TIMERR_NOERROR
//     (0); a NULL / too-small buffer is MMSYSERR_INVALPARAM (11).
//   * joy*: no joystick device exists: joyGetNumDevs -> 0, joyGetPosEx ->
//     JOYERR_UNPLUGGED (167), joyGetDevCapsA -> MMSYSERR_NODRIVER (6).
//   * mixer*: no mixer device exists: mixerOpen clears *phmx and returns
//     MMSYSERR_NODRIVER (6); mixerClose -> MMSYSERR_INVALHANDLE (5) (no
//     handle was ever issued); mixerSetControlDetails -> MMSYSERR_NODRIVER.
//     No fake HMIXER is fabricated.
//   * mci*: no MCI device exists: mciSendCommandA / mciSendStringA return
//     MCIERR_UNSUPPORTED_FUNCTION (274); mciSendStringA clears the caller's
//     return buffer; mciGetErrorStringA returns FALSE (0) and clears the
//     caller's text buffer.
//   * mmio*: real RIFF chunk reading over three stream kinds: (a) a file name
//     opened through the process Vfs (read-only, the file is copied into a
//     host buffer), (b) a borrowed CreateFileA HANDLE supplied in
//     MMIOINFO.adwInfo[0] with pszFileName == NULL and fccIOProc == pIOProc
//     == 0 (read-only, mmioClose never closes the Win32 HANDLE), and (c) a
//     WinMM FOURCC_MEM memory stream over a guest buffer (pchBuffer / pchNext
//     / pchEndRead / cchBuffer in MMIOINFO).
//     A NULL file name matching neither (b) nor (c), or an invalid/unreadable
//     HANDLE, fails with NULL / MMIOERR_INVALIDFILE (272).
//     Writes are not implemented (no mmioWrite slot is imported): open flags
//     that request create/write are refused with MMIOERR_ACCESSDENIED (268).
//     mmioClose releases the shim's buffer; it never closes a host file.
//   * timeSetEvent / timeKillEvent: there is no guest-callback timer service
//     in this runtime yet, so no callback is ever fired and no thread is
//     created.  Valid TIME_CALLBACK_FUNCTION requests are recorded in a small
//     mutex-guarded table and receive a non-zero timer ID; timeKillEvent(id)
//     removes it and returns TIMERR_NOERROR (0); an unknown ID returns
//     MMSYSERR_INVALPARAM (11).  Invalid parameters (delay == 0, NULL proc,
//     unknown flag bits, TIME_CALLBACK_EVENT_SET/PULSE) return 0 (failure),
//     exactly like emulator-lift.  Callers that wait for callbacks will not
//     receive them until a real timer service is wired.
//
// Everything here is portable C++20 without windows.h.  Guest memory is only
// touched through MemoryArena's checked rd*/wr* helpers; host files are only
// reached through the process Vfs.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "kernel32_cp932.h"
#include "kernel32_fs_internal.h"
#include "win32_shims.hpp"

namespace age::runtime::win32 {
namespace {

constexpr std::uint32_t kMmsyserrNoError = 0u;
constexpr std::uint32_t kMmsyserrInvalHandle = 5u;
constexpr std::uint32_t kMmsyserrNoDriver = 6u;
constexpr std::uint32_t kMmsyserrInvalidParam = 11u;
constexpr std::uint32_t kJoyerrUnplugged = 167u;

constexpr std::uint32_t kMcierrBase = 256u;
constexpr std::uint32_t kMcierrUnsupportedFunction = kMcierrBase + 18u;

constexpr std::uint32_t kMmioerrBase = 256u;
constexpr std::uint32_t kMmioerrFileNotFound = kMmioerrBase + 1u;
constexpr std::uint32_t kMmioerrChunkNotFound = kMmioerrBase + 9u;
constexpr std::uint32_t kMmioerrPathNotFound = kMmioerrBase + 11u;
constexpr std::uint32_t kMmioerrAccessDenied = kMmioerrBase + 12u;
constexpr std::uint32_t kMmioerrInvalidFile = kMmioerrBase + 16u;

// MMIOINFO field offsets (x86, 72 bytes).
constexpr std::uint32_t kMmioInfoFccIOProc = 4u;
constexpr std::uint32_t kMmioInfoPIOProc = 8u;
constexpr std::uint32_t kMmioInfoWErrorRet = 12u;
constexpr std::uint32_t kMmioInfoCchBuffer = 20u;
constexpr std::uint32_t kMmioInfoPchBuffer = 24u;
constexpr std::uint32_t kMmioInfoPchNext = 28u;
constexpr std::uint32_t kMmioInfoPchEndRead = 32u;
constexpr std::uint32_t kMmioInfoLDiskOffset = 44u;
constexpr std::uint32_t kMmioInfoAdwInfo0 = 48u;
constexpr std::uint32_t kMmioInfoHmmio = 68u;
constexpr std::uint32_t kMmioInfoSize = 72u;

constexpr std::uint32_t kMmioWrite = 0x0001u;
constexpr std::uint32_t kMmioReadWrite = 0x0002u;
constexpr std::uint32_t kMmioDelete = 0x0200u;
constexpr std::uint32_t kMmioCreate = 0x1000u;
constexpr std::uint32_t kMmioFhOpen = 0x0010u;

constexpr std::uint32_t kMmioFindChunk = 0x0010u;
constexpr std::uint32_t kMmioFindRiff = 0x0020u;
constexpr std::uint32_t kMmioFindList = 0x0040u;
constexpr std::uint32_t kFourccRiff = 0x46464952u;  // 'RIFF'
constexpr std::uint32_t kFourccList = 0x5453494Cu;  // 'LIST'
constexpr std::uint32_t kFourccMem = 0x204D454Du;   // 'MEM '

constexpr std::uint32_t kTimePeriodic = 0x0001u;
constexpr std::uint32_t kTimeCallbackEventSet = 0x0010u;
constexpr std::uint32_t kTimeCallbackEventPulse = 0x0020u;
constexpr std::uint32_t kTimeKillSynchronous = 0x0100u;
constexpr std::uint32_t kTimeKnownFlags =
    kTimePeriodic | kTimeCallbackEventSet | kTimeCallbackEventPulse |
    kTimeKillSynchronous;

constexpr std::size_t kMaxGuestStringBytes = 4096u;
constexpr std::size_t kMaxOutstandingTimers = 4096u;

std::uint32_t steady_milliseconds() noexcept {
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    const auto millis =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    // DWORD wraps modulo 2^32, exactly like the WinMM tick counter.
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(millis));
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
    const std::size_t limit =
        room < kMaxGuestStringBytes ? static_cast<std::size_t>(room)
                                    : kMaxGuestStringBytes;
    for (std::size_t offset = 0; offset < limit; ++offset) {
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

bool read_guest_u32(ThreadCtx& thread, std::uint32_t address,
                    std::uint32_t* out) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 3u) {
        return false;
    }
    const auto value = thread.process->memory().rd32(address);
    if (!value.has_value()) {
        return false;
    }
    *out = *value;
    return true;
}

bool write_guest_u32(ThreadCtx& thread, std::uint32_t address,
                     std::uint32_t value) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 3u) {
        return false;
    }
    return thread.process->memory().wr32(address, value);
}

bool guest_range_readable(ThreadCtx& thread, std::uint32_t address,
                          std::size_t size) {
    if (thread.process == nullptr) {
        return false;
    }
    if (size == 0u) {
        return true;
    }
    if (address == 0u ||
        static_cast<std::uint64_t>(address) + size >
            (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t index = 0; index < size; ++index) {
        if (!memory.rd8(address + static_cast<std::uint32_t>(index))
                 .has_value()) {
            return false;
        }
    }
    return true;
}

std::string to_forward_slashes(std::string_view text) {
    std::string result(text);
    for (char& ch : result) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    return result;
}

bool has_drive_prefix(std::string_view path) {
    return path.size() >= 2u && path[1] == ':' &&
           ((path[0] >= 'A' && path[0] <= 'Z') ||
            (path[0] >= 'a' && path[0] <= 'z'));
}

bool guest_path_to_vfs_relative(std::string_view raw_path,
                                std::string* relative) {
    std::string result = to_forward_slashes(raw_path);
    if (has_drive_prefix(result)) {
        result.erase(0, 2);
    }
    std::size_t begin = 0;
    while (begin < result.size() && result[begin] == '/') {
        ++begin;
    }
    std::size_t end = result.size();
    while (end > begin && result[end - 1] == '/') {
        --end;
    }
    result = result.substr(begin, end - begin);
    if (result.empty()) {
        return false;
    }
    *relative = std::move(result);
    return true;
}

std::uint32_t load_le32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

// ---------------------------------------------------------------------------
// mmio streams
// ---------------------------------------------------------------------------

struct MmioStream {
    const ProcessState* owner = nullptr;
    std::vector<std::uint8_t> data;  // file stream bytes
    bool memory_stream = false;
    std::uint32_t guest_buffer = 0u;
    std::uint32_t borrowed_file_handle = 0u;  // CreateFileA HANDLE (not owned)
    std::uint64_t borrowed_base_offset = 0u;
    std::size_t pos = 0u;
    std::size_t end_read = 0u;
    std::uint32_t mmioinfo_ea = 0u;
};

struct MmioRegistry {
    std::mutex mutex;
    std::unordered_map<std::uint32_t, MmioStream> streams;
    std::uint32_t next_handle = 0x00040001u;
};

MmioRegistry& mmio_registry() {
    static MmioRegistry registry;
    return registry;
}

std::uint32_t allocate_mmio_handle_locked(MmioRegistry& registry) {
    for (;;) {
        const std::uint32_t candidate = registry.next_handle;
        registry.next_handle += 4u;
        if (candidate == 0u || candidate == 0xFFFFFFFFu) {
            continue;
        }
        if (registry.streams.find(candidate) == registry.streams.end()) {
            return candidate;
        }
    }
}

bool mmio_stream_read(ThreadCtx& thread, const MmioStream& stream,
                      std::size_t offset, std::uint8_t* out,
                      std::size_t size) {
    if (size == 0u) {
        return true;
    }
    if (stream.memory_stream) {
        if (thread.process == nullptr) {
            return false;
        }
        auto& memory = thread.process->memory();
        for (std::size_t index = 0; index < size; ++index) {
            const std::uint64_t ea =
                static_cast<std::uint64_t>(stream.guest_buffer) + offset +
                index;
            if (ea > 0xFFFFFFFFull) {
                return false;
            }
            const auto value = memory.rd8(static_cast<std::uint32_t>(ea));
            if (!value.has_value()) {
                return false;
            }
            out[index] = *value;
        }
        return true;
    }
    if (stream.borrowed_file_handle != 0u) {
        std::size_t got = 0u;
        return kernel32::read_file_handle_at(
                   thread, stream.borrowed_file_handle,
                   stream.borrowed_base_offset + offset, out, size, &got) &&
               got == size;
    }
    if (offset > stream.data.size() ||
        stream.data.size() - offset < size) {
        return false;
    }
    std::memcpy(out, stream.data.data() + offset, size);
    return true;
}

std::size_t mmio_stream_readable_end(ThreadCtx& thread,
                                     const MmioStream& stream) {
    if (stream.memory_stream || stream.borrowed_file_handle != 0u) {
        (void)thread;
        return stream.end_read;
    }
    return stream.data.size();
}

void update_memory_stream_position(ThreadCtx& thread,
                                   const MmioStream& stream) {
    if (!stream.memory_stream || stream.mmioinfo_ea == 0u ||
        thread.process == nullptr) {
        return;
    }
    if (stream.mmioinfo_ea > 0xFFFFFFFFu - (kMmioInfoSize - 1u)) {
        return;
    }
    const std::uint64_t next =
        static_cast<std::uint64_t>(stream.guest_buffer) + stream.pos;
    if (next > 0xFFFFFFFFull) {
        return;
    }
    (void)thread.process->memory().wr32(
        stream.mmioinfo_ea + kMmioInfoPchNext,
        static_cast<std::uint32_t>(next));
    (void)thread.process->memory().wr32(
        stream.mmioinfo_ea + kMmioInfoLDiskOffset,
        static_cast<std::uint32_t>(stream.pos));
}

// ---------------------------------------------------------------------------
// multimedia timers (minimal, callback-free management)
// ---------------------------------------------------------------------------

struct TimerRegistry {
    std::mutex mutex;
    std::unordered_map<std::uint32_t, const ProcessState*> timers;
    std::uint32_t next_id = 1u;
};

TimerRegistry& timer_registry() {
    static TimerRegistry registry;
    return registry;
}

}  // namespace
}  // namespace age::runtime::win32

namespace age::runtime::win32::winmm {

// ---- time -----------------------------------------------------------------

std::uint32_t timeGetTime(ThreadCtx& thread) {
    (void)thread;
    // Hot path: steady_clock only.  No lock, no allocation, no logging.
    return steady_milliseconds();
}

std::uint32_t timeBeginPeriod(ThreadCtx& thread, std::uint32_t uPeriod) {
    (void)thread;
    (void)uPeriod;
    return kMmsyserrNoError;
}

std::uint32_t timeEndPeriod(ThreadCtx& thread, std::uint32_t uPeriod) {
    (void)thread;
    (void)uPeriod;
    return kMmsyserrNoError;
}

std::uint32_t timeGetDevCaps(ThreadCtx& thread, std::uint32_t ptc,
                             std::uint32_t cbtc) {
    if (thread.process == nullptr || ptc == 0u || cbtc < 8u ||
        ptc > 0xFFFFFFFFu - 7u) {
        return kMmsyserrInvalidParam;
    }
    auto& memory = thread.process->memory();
    if (!memory.wr32(ptc, 1u) || !memory.wr32(ptc + 4u, 1000000u)) {
        return kMmsyserrInvalidParam;
    }
    return kMmsyserrNoError;
}

std::uint32_t timeSetEvent(ThreadCtx& thread, std::uint32_t uDelay,
                           std::uint32_t uResolution,
                           std::uint32_t fptc, std::uint32_t dwUser,
                           std::uint32_t fuEvent) {
    (void)uResolution;
    (void)dwUser;
    if (thread.process == nullptr || uDelay == 0u || fptc == 0u) {
        return 0u;
    }
    if ((fuEvent & ~kTimeKnownFlags) != 0u) {
        return 0u;
    }
    // Event callbacks need cross-family SetEvent/PulseEvent support; refuse
    // them instead of pretending to have registered a timer.
    if ((fuEvent & (kTimeCallbackEventSet | kTimeCallbackEventPulse)) != 0u) {
        return 0u;
    }
    TimerRegistry& registry = timer_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    if (registry.timers.size() >= kMaxOutstandingTimers) {
        return 0u;
    }
    std::uint32_t id = registry.next_id;
    for (;;) {
        ++registry.next_id;
        if (registry.next_id == 0u) {
            registry.next_id = 1u;
        }
        if (id == 0u) {
            id = registry.next_id;
            continue;
        }
        if (registry.timers.find(id) == registry.timers.end()) {
            break;
        }
        id = registry.next_id;
    }
    registry.timers.emplace(id, thread.process);
    // Recorded only: this runtime has no callback timer service yet.
    return id;
}

std::uint32_t timeKillEvent(ThreadCtx& thread, std::uint32_t uTimerID) {
    if (thread.process == nullptr) {
        return kMmsyserrInvalidParam;
    }
    TimerRegistry& registry = timer_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.timers.find(uTimerID);
    if (it == registry.timers.end() || it->second != thread.process) {
        return kMmsyserrInvalidParam;
    }
    registry.timers.erase(it);
    return kMmsyserrNoError;
}

// ---- joystick -------------------------------------------------------------

std::uint32_t joyGetNumDevs(ThreadCtx& thread) {
    (void)thread;
    return 0u;
}

std::uint32_t joyGetDevCapsA(ThreadCtx& thread, std::uint32_t uJoyID,
                             std::uint32_t pjc, std::uint32_t cbjc) {
    (void)thread;
    (void)uJoyID;
    (void)pjc;
    (void)cbjc;
    return kMmsyserrNoDriver;
}

std::uint32_t joyGetPosEx(ThreadCtx& thread, std::uint32_t uJoyID,
                          std::uint32_t pji) {
    (void)thread;
    (void)uJoyID;
    (void)pji;
    return kJoyerrUnplugged;
}

// ---- mixer ----------------------------------------------------------------

std::uint32_t mixerOpen(ThreadCtx& thread, std::uint32_t phmx,
                        std::uint32_t uMxId, std::uint32_t dwCallback,
                        std::uint32_t dwInstance, std::uint32_t fdwOpen) {
    (void)uMxId;
    (void)dwCallback;
    (void)dwInstance;
    (void)fdwOpen;
    if (phmx != 0u && thread.process != nullptr) {
        (void)write_guest_u32(thread, phmx, 0u);
    }
    return kMmsyserrNoDriver;
}

std::uint32_t mixerClose(ThreadCtx& thread, std::uint32_t hmx) {
    (void)thread;
    (void)hmx;
    return kMmsyserrInvalHandle;
}

std::uint32_t mixerSetControlDetails(ThreadCtx& thread,
                                     std::uint32_t hmxobj,
                                     std::uint32_t pmxcd,
                                     std::uint32_t fdwDetails) {
    (void)thread;
    (void)hmxobj;
    (void)pmxcd;
    (void)fdwDetails;
    return kMmsyserrNoDriver;
}

// ---- MCI ------------------------------------------------------------------

std::uint32_t mciSendCommandA(ThreadCtx& thread, std::uint32_t mciId,
                              std::uint32_t uMsg, std::uint32_t dwParam1,
                              std::uint32_t dwParam2) {
    (void)thread;
    (void)mciId;
    (void)uMsg;
    (void)dwParam1;
    (void)dwParam2;
    return kMcierrUnsupportedFunction;
}

std::uint32_t mciSendStringA(ThreadCtx& thread, std::uint32_t lpstrCommand,
                             std::uint32_t lpstrReturnString,
                             std::uint32_t uReturnLength,
                             std::uint32_t hwndCallback) {
    (void)lpstrCommand;
    (void)hwndCallback;
    if (lpstrReturnString != 0u && uReturnLength != 0u &&
        thread.process != nullptr) {
        (void)thread.process->memory().wr8(lpstrReturnString, 0u);
    }
    return kMcierrUnsupportedFunction;
}

std::uint32_t mciGetErrorStringA(ThreadCtx& thread, std::uint32_t mcierr,
                                 std::uint32_t pszText,
                                 std::uint32_t cchText) {
    (void)mcierr;
    if (pszText != 0u && cchText != 0u && thread.process != nullptr) {
        (void)thread.process->memory().wr8(pszText, 0u);
    }
    return 0u;  // FALSE: no message table is available
}

// ---- mmio -----------------------------------------------------------------

std::uint32_t mmioOpenA(ThreadCtx& thread, std::uint32_t pszFileName,
                        std::uint32_t pmmioinfo, std::uint32_t fdwOpen) {
    if (thread.process == nullptr) {
        return 0u;
    }
    const bool info_valid =
        pmmioinfo != 0u &&
        pmmioinfo <= 0xFFFFFFFFu - (kMmioInfoSize - 1u);
    const auto set_error = [&](std::uint32_t code) {
        if (info_valid) {
            (void)thread.process->memory().wr32(
                pmmioinfo + kMmioInfoWErrorRet, code);
        }
    };
    if ((fdwOpen & (kMmioWrite | kMmioReadWrite | kMmioCreate |
                    kMmioDelete)) != 0u) {
        set_error(kMmioerrAccessDenied);
        return 0u;
    }
    if ((fdwOpen & kMmioFhOpen) != 0u) {
        set_error(kMmioerrInvalidFile);
        return 0u;
    }

    MmioStream stream;
    stream.owner = thread.process;
    if (pszFileName != 0u) {
        std::string path;
        if (!read_guest_ansi(thread, pszFileName, &path) || path.empty()) {
            set_error(kMmioerrFileNotFound);
            return 0u;
        }
        std::string relative;
        if (!guest_path_to_vfs_relative(kernel32::cp932_text_to_utf8(path),
                                        &relative)) {
            set_error(kMmioerrPathNotFound);
            return 0u;
        }
        const auto bytes = thread.process->vfs().read_file(
            kernel32::fs_path_from_utf8(relative));
        if (!bytes.has_value()) {
            set_error(kMmioerrFileNotFound);
            return 0u;
        }
        stream.data.assign(bytes->begin(), bytes->end());
        stream.memory_stream = false;
        stream.pos = 0u;
        stream.end_read = stream.data.size();
    } else {
        if (!info_valid) {
            return 0u;
        }
        std::uint32_t fcc = 0u;
        std::uint32_t p_io_proc = 0u;
        std::uint32_t cch_buffer = 0u;
        std::uint32_t pch_buffer = 0u;
        std::uint32_t pch_next = 0u;
        std::uint32_t pch_end_read = 0u;
        std::uint32_t adw_info_0 = 0u;
        if (!read_guest_u32(thread, pmmioinfo + kMmioInfoFccIOProc, &fcc) ||
            !read_guest_u32(thread, pmmioinfo + kMmioInfoPIOProc, &p_io_proc) ||
            !read_guest_u32(thread, pmmioinfo + kMmioInfoCchBuffer,
                            &cch_buffer) ||
            !read_guest_u32(thread, pmmioinfo + kMmioInfoPchBuffer,
                            &pch_buffer) ||
            !read_guest_u32(thread, pmmioinfo + kMmioInfoPchNext,
                            &pch_next) ||
            !read_guest_u32(thread, pmmioinfo + kMmioInfoPchEndRead,
                            &pch_end_read) ||
            !read_guest_u32(thread, pmmioinfo + kMmioInfoAdwInfo0,
                            &adw_info_0)) {
            set_error(kMmioerrInvalidFile);
            return 0u;
        }
        if (fcc == 0u && p_io_proc == 0u && adw_info_0 != 0u) {
            // Borrowed Win32 CreateFileA HANDLE in MMIOINFO.adwInfo[0]
            // (matches emulator-lift winmm_audio.cpp): mmioClose never
            // closes the underlying Win32 HANDLE.
            kernel32::BorrowedFileInfo info{};
            if (!kernel32::query_file_handle(thread, adw_info_0, &info) ||
                !info.readable || info.current_offset > info.file_size) {
                set_error(kMmioerrInvalidFile);
                return 0u;
            }
            const std::uint64_t remaining =
                info.file_size - info.current_offset;
            stream.borrowed_file_handle = adw_info_0;
            stream.borrowed_base_offset = info.current_offset;
            stream.pos = 0u;
            stream.end_read = static_cast<std::size_t>(
                std::min<std::uint64_t>(
                    remaining, static_cast<std::uint64_t>(SIZE_MAX)));
            stream.mmioinfo_ea = pmmioinfo;
        } else if (fcc == kFourccMem && pch_buffer != 0u) {
            const std::uint64_t buffer_end =
                static_cast<std::uint64_t>(pch_buffer) + cch_buffer;
            // pchNext == 0 means "start at pchBuffer" (the caller need not have
            // primed the read cursor); pchEndRead == 0 means the whole buffer.
            const std::uint64_t start =
                pch_next == 0u
                    ? 0u
                    : pch_next - static_cast<std::uint64_t>(pch_buffer);
            const std::uint64_t end =
                pch_end_read == 0u
                    ? cch_buffer
                    : pch_end_read - static_cast<std::uint64_t>(pch_buffer);
            if (cch_buffer == 0u ||
                (pch_next != 0u && pch_next < pch_buffer) ||
                (pch_end_read != 0u && pch_end_read < pch_buffer) ||
                pch_end_read > buffer_end || start > end) {
                set_error(kMmioerrInvalidFile);
                return 0u;
            }
            stream.memory_stream = true;
            stream.guest_buffer = pch_buffer;
            stream.pos = static_cast<std::size_t>(start);
            stream.end_read = static_cast<std::size_t>(end);
            stream.mmioinfo_ea = pmmioinfo;
        } else {
            set_error(kMmioerrInvalidFile);
            return 0u;
        }
    }

    MmioRegistry& registry = mmio_registry();
    std::uint32_t handle = 0u;
    {
        std::lock_guard<std::mutex> lock(registry.mutex);
        handle = allocate_mmio_handle_locked(registry);
        const auto inserted =
            registry.streams.emplace(handle, std::move(stream));
        update_memory_stream_position(thread, inserted.first->second);
    }
    if (info_valid) {
        (void)thread.process->memory().wr32(
            pmmioinfo + kMmioInfoWErrorRet, 0u);
        (void)thread.process->memory().wr32(
            pmmioinfo + kMmioInfoHmmio, handle);
    }
    return handle;
}

std::uint32_t mmioClose(ThreadCtx& thread, std::uint32_t hmmio,
                        std::uint32_t fuClose) {
    (void)fuClose;
    if (thread.process == nullptr) {
        return kMmioerrInvalidFile;
    }
    MmioRegistry& registry = mmio_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.streams.find(hmmio);
    if (it == registry.streams.end() ||
        it->second.owner != thread.process) {
        return kMmioerrInvalidFile;
    }
    const std::uint32_t info = it->second.mmioinfo_ea;
    registry.streams.erase(it);
    if (info != 0u && info <= 0xFFFFFFFFu - (kMmioInfoSize - 1u)) {
        (void)thread.process->memory().wr32(info + kMmioInfoHmmio, 0u);
    }
    return kMmsyserrNoError;
}

std::uint32_t mmioRead(ThreadCtx& thread, std::uint32_t hmmio,
                       std::uint32_t pch, std::uint32_t cch) {
    if (thread.process == nullptr) {
        return 0u;
    }
    MmioRegistry& registry = mmio_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.streams.find(hmmio);
    if (it == registry.streams.end() ||
        it->second.owner != thread.process) {
        return 0u;
    }
    MmioStream& stream = it->second;
    if (pch == 0u || cch == 0u) {
        return 0u;
    }
    auto& memory = thread.process->memory();
    if (stream.borrowed_file_handle != 0u) {
        const std::size_t wanted = static_cast<std::size_t>(cch);
        if (!guest_range_readable(thread, pch, wanted)) {
            return 0u;
        }
        std::vector<std::uint8_t> buf(wanted);
        std::size_t got = 0u;
        if (!kernel32::read_file_handle(thread, stream.borrowed_file_handle,
                                        buf.data(), wanted, &got)) {
            return 0u;
        }
        std::size_t written = 0u;
        while (written < got) {
            if (!memory.wr8(pch + static_cast<std::uint32_t>(written),
                            buf[written])) {
                break;
            }
            ++written;
        }
        stream.pos += written;
        return static_cast<std::uint32_t>(written);
    }
    const std::size_t end = mmio_stream_readable_end(thread, stream);
    if (stream.pos >= end) {
        return 0u;
    }
    const std::size_t available = end - stream.pos;
    const std::size_t wanted =
        std::min<std::size_t>(static_cast<std::size_t>(cch), available);
    if (!guest_range_readable(thread, pch, wanted)) {
        return 0u;
    }
    std::vector<std::uint8_t> buf(wanted);
    if (!mmio_stream_read(thread, stream, stream.pos, buf.data(), wanted)) {
        return 0u;
    }
    std::size_t written = 0u;
    while (written < wanted) {
        if (!memory.wr8(pch + static_cast<std::uint32_t>(written),
                        buf[written])) {
            break;
        }
        ++written;
    }
    stream.pos += written;
    update_memory_stream_position(thread, stream);
    return static_cast<std::uint32_t>(written);
}

std::uint32_t mmioDescend(ThreadCtx& thread, std::uint32_t hmmio,
                          std::uint32_t pmmcki, std::uint32_t pmmckiParent,
                          std::uint32_t fuDescend) {
    if (thread.process == nullptr || pmmcki == 0u ||
        pmmcki > 0xFFFFFFFFu - 19u) {
        return kMmioerrChunkNotFound;
    }
    MmioRegistry& registry = mmio_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.streams.find(hmmio);
    if (it == registry.streams.end() ||
        it->second.owner != thread.process) {
        return kMmioerrInvalidFile;
    }
    MmioStream& stream = it->second;

    const bool find_riff = (fuDescend & kMmioFindRiff) != 0u;
    const bool find_list = (fuDescend & kMmioFindList) != 0u;
    const bool find_chunk = (fuDescend & kMmioFindChunk) != 0u;
    if ((fuDescend & ~(kMmioFindRiff | kMmioFindList | kMmioFindChunk)) !=
        0u) {
        return kMmioerrChunkNotFound;
    }

    std::uint32_t want_id = 0u;
    std::uint32_t want_type = 0u;
    if (!read_guest_u32(thread, pmmcki, &want_id)) {
        return kMmioerrChunkNotFound;
    }
    if ((find_riff || find_list) &&
        !read_guest_u32(thread, pmmcki + 8u, &want_type)) {
        return kMmioerrChunkNotFound;
    }

    std::size_t limit = mmio_stream_readable_end(thread, stream);
    std::size_t pos = stream.pos;
    if (pmmckiParent != 0u) {
        if (pmmckiParent > 0xFFFFFFFFu - 19u) {
            return kMmioerrChunkNotFound;
        }
        std::uint32_t parent_size = 0u;
        std::uint32_t parent_data = 0u;
        if (!read_guest_u32(thread, pmmckiParent + 4u, &parent_size) ||
            !read_guest_u32(thread, pmmckiParent + 12u, &parent_data)) {
            return kMmioerrChunkNotFound;
        }
        const std::uint64_t parent_end =
            static_cast<std::uint64_t>(parent_data) + parent_size;
        if (parent_end < limit) {
            limit = static_cast<std::size_t>(parent_end);
        }
        if (pos < parent_data) {
            pos = parent_data;
        }
    }

    bool found = false;
    std::uint32_t chosen_id = 0u;
    std::uint32_t chosen_form = 0u;
    bool chosen_has_form = false;
    std::size_t chosen_pos = 0u;
    std::uint32_t chosen_data_size = 0u;

    if (find_riff || find_list || find_chunk) {
        while (pos + 8u <= limit) {
            std::uint8_t header[12] = {};
            if (!mmio_stream_read(thread, stream, pos, header, 8u)) {
                break;
            }
            const std::uint32_t id = load_le32(header);
            const std::uint32_t size = load_le32(header + 4u);
            if (find_chunk && !find_riff && !find_list) {
                if (want_id == 0u || id == want_id) {
                    chosen_id = id;
                    chosen_form = 0u;
                    chosen_has_form = false;
                    chosen_pos = pos;
                    chosen_data_size = size;
                    found = true;
                    break;
                }
            } else {
                const std::uint32_t wanted_chunk_id =
                    find_riff ? kFourccRiff : kFourccList;
                if (id == wanted_chunk_id) {
                    if (pos + 12u <= limit &&
                        mmio_stream_read(thread, stream, pos + 8u,
                                         header + 8u, 4u)) {
                        const std::uint32_t form = load_le32(header + 8u);
                        if (want_type == 0u || form == want_type) {
                            chosen_id = id;
                            chosen_form = form;
                            chosen_has_form = true;
                            chosen_pos = pos;
                            chosen_data_size =
                                size >= 4u ? size - 4u : 0u;
                            found = true;
                            break;
                        }
                    }
                }
            }
            const std::uint64_t next =
                static_cast<std::uint64_t>(pos) + 8u + size +
                static_cast<std::uint64_t>(size & 1u);
            if (next <= pos) {
                break;
            }
            pos = static_cast<std::size_t>(next);
        }
    } else {
        // fuDescend == 0: descend into the chunk header at the current
        // position without searching.
        std::uint8_t header[12] = {};
        if (pos + 8u <= limit &&
            mmio_stream_read(thread, stream, pos, header, 8u)) {
            const std::uint32_t id = load_le32(header);
            const std::uint32_t size = load_le32(header + 4u);
            const bool has_form = id == kFourccRiff || id == kFourccList;
            if (!has_form ||
                (pos + 12u <= limit &&
                 mmio_stream_read(thread, stream, pos + 8u, header + 8u,
                                  4u))) {
                chosen_id = id;
                chosen_form = has_form ? load_le32(header + 8u) : 0u;
                chosen_has_form = has_form;
                chosen_pos = pos;
                chosen_data_size =
                    has_form ? (size >= 4u ? size - 4u : 0u) : size;
                found = true;
            }
        }
    }

    if (!found) {
        return kMmioerrChunkNotFound;
    }
    const std::size_t data_offset =
        chosen_pos + (chosen_has_form ? 12u : 8u);
    if (data_offset > 0xFFFFFFFFu) {
        return kMmioerrChunkNotFound;
    }
    if (!write_guest_u32(thread, pmmcki + 0u, chosen_id) ||
        !write_guest_u32(thread, pmmcki + 4u, chosen_data_size) ||
        !write_guest_u32(thread, pmmcki + 8u, chosen_form) ||
        !write_guest_u32(thread, pmmcki + 12u,
                         static_cast<std::uint32_t>(data_offset)) ||
        !write_guest_u32(thread, pmmcki + 16u, 0u)) {
        return kMmioerrChunkNotFound;
    }
    stream.pos = data_offset;
    update_memory_stream_position(thread, stream);
    return kMmsyserrNoError;
}

std::uint32_t mmioAscend(ThreadCtx& thread, std::uint32_t hmmio,
                         std::uint32_t pmmcki, std::uint32_t fuAscend) {
    (void)fuAscend;
    if (thread.process == nullptr) {
        return kMmioerrInvalidFile;
    }
    MmioRegistry& registry = mmio_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.streams.find(hmmio);
    if (it == registry.streams.end() ||
        it->second.owner != thread.process) {
        return kMmioerrInvalidFile;
    }
    if (pmmcki == 0u || pmmcki > 0xFFFFFFFFu - 19u) {
        return kMmioerrChunkNotFound;
    }
    std::uint32_t data_offset = 0u;
    std::uint32_t size = 0u;
    if (!read_guest_u32(thread, pmmcki + 12u, &data_offset) ||
        !read_guest_u32(thread, pmmcki + 4u, &size)) {
        return kMmioerrChunkNotFound;
    }
    const std::uint64_t next =
        static_cast<std::uint64_t>(data_offset) + size +
        static_cast<std::uint64_t>(size & 1u);
    if (next > static_cast<std::uint64_t>(SIZE_MAX)) {
        return kMmioerrChunkNotFound;
    }
    it->second.pos = static_cast<std::size_t>(next);
    update_memory_stream_position(thread, it->second);
    return kMmsyserrNoError;
}

}  // namespace age::runtime::win32::winmm
