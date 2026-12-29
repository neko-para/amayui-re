// age-engine Win32 semantic layer: kernel32 file I/O, time/locale and
// string/system-information slots.
//
// Portable C++20; no windows.h.  Guest memory is touched only through
// MemoryArena's checked rd*/wr* helpers and host files only through the
// process Vfs / the process handle table:
//
//   * CreateFileA opens the Vfs-resolved host path in the writable overlay for
//     write/create/truncate requests (copy-up preserves read-modify-write
//     contents) and read-only from either layer for pure reads.  Access bits
//     (GENERIC_READ/WRITE/ALL, FILE_*_DATA, APPEND) are honoured by ReadFile /
//     WriteFile; CREATE_ALWAYS / OPEN_ALWAYS on an existing file set
//     ERROR_ALREADY_EXISTS(183).  Sharing conflicts are checked bidirectionally
//     across live file handles of the same process and path.
//   * File handles live in ProcessState::handles() under HandleTag::File and
//     find handles under HandleTag::Find.  A FileState owns its std::FILE* and
//     is reference-counted by the handle table; no lock is held across host
//     I/O.
//   * SetFilePointer / SetFilePointerEx / GetFileSize share one 64-bit seek
//     model: negative resulting positions fail with ERROR_NEGATIVE_SEEK(131)
//     and leave the pointer untouched; an invalid move method is 87.  The
//     SetFilePointerEx x86 slot is the five-word fixed_stdcall ABI
//     (hFile, dist_lo, dist_hi, lpNewFilePointer, dwMoveMethod).
//   * FindFirstFileA / FindNextFileA enumerate the overlay-then-install merge
//     deterministically (ASCII-lowercase name order, overlay precedence, no
//     whiteouts), match DOS '*'/'?' wildcards (with '*.*' matching all names),
//     and fill the 320-byte x86 WIN32_FIND_DATAA.  Host last-write time is
//     reported for all three FILETIME fields and cAlternateFileName stays 0.
//     Timestamps are host facts; no directory-entry ordering depends on the
//     host iterator.
//   * GetFileType reports FILE_TYPE_DISK (1) for live file handles and
//     FILE_TYPE_CHAR (2) for the three fixed standard console pseudo handles
//     returned by GetStdHandle; both successful paths clear the thread's last
//     error.
//   * GetLocalTime uses the host local timezone/DST via the C runtime; the
//     rest of the system/locale answers are fixed deterministic values (ACP
//     932 / OEMCP 932 / CPINFO CP932 lead bytes, Windows XP 5.1.2600 version,
//     single x86 processor, en-US default LCID 0x0409, no debugger, no
//     processor-feature flags).
//   * GetComputerNameA returns the fixed ASCII guest name "AGE-LIFT";
//     Sleep/SleepEx really sleep (with Sleep(INFINITE) capped to one second
//     so a single-threaded guest can continue); MulDiv rounds half away from
//     zero with exact integer arithmetic.
//
// Requested WinAPI names that are not present in the frozen age-engine import
// manifest (GetSystemTime, FileTimeToLocalFileTime, FileTimeToSystemTime,
// SystemTimeToFileTime, GetTimeZoneInformation, GetVersion, lstrcpyA,
// lstrcatA, lstrcmpA, lstrcmpiA) have no slots here.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/types.h>
#endif

#include "kernel32_cp932.h"
#include "kernel32_fs_internal.h"
#include "win32_shims.hpp"

namespace age::runtime::win32::kernel32 {
namespace {

namespace fs = std::filesystem;

// ---- Win32 constants ------------------------------------------------------

constexpr std::uint32_t kErrorFileNotFound = 2u;
constexpr std::uint32_t kErrorPathNotFound = 3u;
constexpr std::uint32_t kErrorAccessDenied = 5u;
constexpr std::uint32_t kErrorInvalidHandle = 6u;
constexpr std::uint32_t kErrorNotEnoughMemory = 8u;
constexpr std::uint32_t kErrorNoMoreFiles = 18u;
constexpr std::uint32_t kErrorWriteFault = 29u;
constexpr std::uint32_t kErrorReadFault = 30u;
constexpr std::uint32_t kErrorSharingViolation = 32u;
constexpr std::uint32_t kErrorFileExists = 80u;
constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kErrorBufferOverflow = 111u;
constexpr std::uint32_t kErrorInsufficientBuffer = 122u;
constexpr std::uint32_t kErrorInvalidName = 123u;
constexpr std::uint32_t kErrorNegativeSeek = 131u;
constexpr std::uint32_t kErrorAlreadyExists = 183u;

constexpr std::uint32_t kInvalidHandleValue = 0xFFFFFFFFu;
constexpr std::uint32_t kInvalidFileAttributes = 0xFFFFFFFFu;
constexpr std::uint32_t kInvalidFileSize = 0xFFFFFFFFu;
constexpr std::uint32_t kInvalidSetFilePointer = 0xFFFFFFFFu;

constexpr std::uint32_t kGenericRead = 0x80000000u;
constexpr std::uint32_t kGenericWrite = 0x40000000u;
constexpr std::uint32_t kGenericAll = 0x10000000u;
constexpr std::uint32_t kFileReadData = 0x00000001u;
constexpr std::uint32_t kFileWriteData = 0x00000002u;
constexpr std::uint32_t kFileAppendData = 0x00000004u;

// Internal read/write access mask values deliberately line up with
// FILE_SHARE_READ / FILE_SHARE_WRITE so share checks are bit tests.
constexpr std::uint32_t kAccessRead = 0x00000001u;
constexpr std::uint32_t kAccessWrite = 0x00000002u;
constexpr std::uint32_t kAccessMask = kAccessRead | kAccessWrite;

constexpr std::uint32_t kCreateNew = 1u;
constexpr std::uint32_t kCreateAlways = 2u;
constexpr std::uint32_t kOpenExisting = 3u;
constexpr std::uint32_t kOpenAlways = 4u;
constexpr std::uint32_t kTruncateExisting = 5u;

constexpr std::uint32_t kFileBegin = 0u;
constexpr std::uint32_t kFileCurrent = 1u;
constexpr std::uint32_t kFileEnd = 2u;

constexpr std::uint32_t kFileTypeUnknown = 0u;
constexpr std::uint32_t kFileTypeDisk = 1u;
constexpr std::uint32_t kFileTypeChar = 2u;

// Fixed pseudo handles returned by GetStdHandle for the std input/output/error
// selectors (STD_INPUT/OUTPUT/ERROR = -10/-11/-12).  Keep these in sync with
// kernel32_sync_mem.cpp.
constexpr std::uint32_t kStdInputHandle = 0xFFFFF00Cu;
constexpr std::uint32_t kStdOutputHandle = 0xFFFFF010u;
constexpr std::uint32_t kStdErrorHandle = 0xFFFFF014u;

constexpr std::uint32_t kAttrReadOnly = 0x00000001u;
constexpr std::uint32_t kAttrDirectory = 0x00000010u;
constexpr std::uint32_t kAttrArchive = 0x00000020u;

// WIN32_FIND_DATAA on x86 is 0x140 (320) bytes.
constexpr std::uint32_t kFindDataSize = 0x140u;
constexpr std::uint32_t kFdAttributes = 0x00u;
constexpr std::uint32_t kFdCreationTime = 0x04u;
constexpr std::uint32_t kFdLastAccessTime = 0x0Cu;
constexpr std::uint32_t kFdLastWriteTime = 0x14u;
constexpr std::uint32_t kFdSizeHigh = 0x1Cu;
constexpr std::uint32_t kFdSizeLow = 0x20u;
constexpr std::uint32_t kFdReserved0 = 0x24u;
constexpr std::uint32_t kFdReserved1 = 0x28u;
constexpr std::uint32_t kFdFileName = 0x2Cu;
constexpr std::uint32_t kFdFileNameChars = 260u;

// SYSTEMTIME is 16 bytes; SYSTEM_INFO is 36 bytes (0x24) on x86.
constexpr std::uint32_t kSystemTimeSize = 16u;
constexpr std::uint32_t kSystemInfoSize = 0x24u;

// OSVERSIONINFOA / W share the first five DWORDs; both have a 128-element
// TCHAR array followed by optional OSVERSIONINFOEX fields.
constexpr std::uint32_t kOsVersionInfoMinSize = 0x14u;
constexpr std::uint32_t kOsVersionInfoExMaxSize = 0x11Cu;

// CPINFO: UINT MaxCharSize (4) + BYTE DefaultChar[2] + BYTE LeadByte[12].
constexpr std::uint32_t kCpInfoSize = 18u;
constexpr std::uint32_t kCodePage932 = 932u;

// 1601-01-01 -> 1970-01-01 in 100 ns units.
constexpr std::int64_t kFileTimeEpochDelta = 116444736000000000ll;
constexpr std::uint32_t kInfinite = 0xFFFFFFFFu;

constexpr std::size_t kMaxGuestStringBytes = 4096u;
constexpr std::size_t kReadWriteChunkBytes = 8192u;
constexpr std::uint32_t kGuestPageSize = 4096u;

// ---- small helpers --------------------------------------------------------

char ascii_lower_char(char ch) {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch - 'A' + 'a');
    }
    return ch;
}

std::string ascii_lower(std::string_view text) {
    std::string result(text);
    for (char& ch : result) {
        ch = ascii_lower_char(ch);
    }
    return result;
}

bool is_ascii_alpha(char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

std::string path_to_utf8(const fs::path& path) {
    const std::u8string text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

fs::path path_from_text(std::string_view text) {
    return kernel32::fs_path_from_utf8(text);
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

bool write_guest_bytes(ThreadCtx& thread, std::uint32_t address,
                       const std::uint8_t* data, std::size_t size) {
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
    for (std::size_t index = 0u; index < size; ++index) {
        if (!memory.wr8(address + static_cast<std::uint32_t>(index),
                        data[index])) {
            return false;
        }
    }
    return true;
}

bool write_guest_string(ThreadCtx& thread, std::uint32_t address,
                        std::string_view text) {
    if (text.size() >= (std::uint64_t{1} << 32)) {
        return false;
    }
    if (!write_guest_bytes(
            thread, address,
            reinterpret_cast<const std::uint8_t*>(text.data()), text.size())) {
        return false;
    }
    if (thread.process == nullptr ||
        static_cast<std::uint64_t>(address) + text.size() > 0xFFFFFFFFull) {
        return false;
    }
    return thread.process->memory().wr8(
        address + static_cast<std::uint32_t>(text.size()), 0u);
}

bool zero_guest_range(ThreadCtx& thread, std::uint32_t address,
                      std::uint32_t size) {
    if (thread.process == nullptr) {
        return false;
    }
    if (address == 0u && size != 0u) {
        return false;
    }
    if (static_cast<std::uint64_t>(address) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::uint32_t offset = 0u; offset < size; ++offset) {
        if (!memory.wr8(address + offset, 0u)) {
            return false;
        }
    }
    return true;
}

// ---- guest path -> Vfs relative path --------------------------------------

struct SpecialRootPrefix {
    std::string_view guest;
    std::string_view mapped;
};

constexpr SpecialRootPrefix kSpecialRootPrefixes[] = {
    {"Users/Amayui/AppData/Local", "Local"},
    {"Users/Amayui/AppData/Roaming", "Roaming"},
    {"Users/Amayui/Documents", "Documents"},
};

bool ascii_iprefix_dir(std::string_view path, std::string_view prefix) {
    if (path.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0u; i < prefix.size(); ++i) {
        if (ascii_lower_char(path[i]) != ascii_lower_char(prefix[i])) {
            return false;
        }
    }
    return path.size() == prefix.size() || path[prefix.size()] == '/';
}

std::string rewrite_special_root_prefix(std::string path) {
    for (const SpecialRootPrefix& entry : kSpecialRootPrefixes) {
        if (ascii_iprefix_dir(path, entry.guest)) {
            std::string mapped(entry.mapped);
            mapped.append(path, entry.guest.size(), std::string::npos);
            return mapped;
        }
    }
    return path;
}

bool normalize_guest_path_impl(std::string_view raw, std::string* relative,
                               bool allow_root) {
    relative->clear();
    if (raw.empty()) {
        return false;
    }
    std::string text(raw);
    for (char& ch : text) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    if (text.size() >= 2u && text[1u] == ':' && is_ascii_alpha(text[0])) {
        text.erase(0, 2u);
    }
    std::vector<std::string> segments;
    std::size_t index = 0u;
    while (index < text.size()) {
        while (index < text.size() && text[index] == '/') {
            ++index;
        }
        if (index >= text.size()) {
            break;
        }
        std::size_t end = text.find('/', index);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string part = text.substr(index, end - index);
        index = end;
        if (part == ".") {
            continue;
        }
        if (part == "..") {
            if (segments.empty()) {
                return false;
            }
            segments.pop_back();
            continue;
        }
        segments.push_back(std::move(part));
    }
    if (segments.empty()) {
        return allow_root;
    }
    std::string result = segments[0u];
    for (std::size_t i = 1u; i < segments.size(); ++i) {
        result.push_back('/');
        result.append(segments[i]);
    }
    *relative = rewrite_special_root_prefix(std::move(result));
    return true;
}

bool read_guest_path_relative(ThreadCtx& thread, std::uint32_t address,
                              std::string* relative) {
    std::string raw;
    if (!read_guest_ansi(thread, address, &raw)) {
        return false;
    }
    // Decode CP932 -> UTF-8 before normalize_guest_path turns '\\' into '/'.
    return normalize_guest_path(kernel32::cp932_text_to_utf8(raw), relative);
}

bool parent_directory_exists(Vfs& vfs, const std::string& relative) {
    const std::size_t slash = relative.find_last_of('/');
    if (slash == std::string::npos) {
        return true; // directly under the Vfs root
    }
    const std::string parent = relative.substr(0u, slash);
    if (parent.empty()) {
        return true;
    }
    const auto resolved = vfs.resolve(path_from_text(parent), true);
    return resolved.has_value() && resolved->exists && resolved->is_dir;
}

// ---- host file primitives -------------------------------------------------

std::FILE* open_host_file(const fs::path& path, const char* mode) {
#if defined(_WIN32)
    const std::wstring wide_mode(mode, mode + std::strlen(mode));
    std::FILE* fp = nullptr;
    if (::_wfopen_s(&fp, path.c_str(), wide_mode.c_str()) != 0) {
        return nullptr;
    }
    return fp;
#else
    return std::fopen(path.c_str(), mode);
#endif
}

int seek_file(std::FILE* fp, std::int64_t offset, int whence) {
#if defined(_WIN32)
    return ::_fseeki64(fp, offset, whence);
#else
    return ::fseeko(fp, static_cast<off_t>(offset), whence);
#endif
}

std::int64_t tell_file(std::FILE* fp) {
#if defined(_WIN32)
    return ::_ftelli64(fp);
#else
    return static_cast<std::int64_t>(::ftello(fp));
#endif
}

std::uint32_t open_errno_win32(bool existed) {
    const int err = errno;
    if (err == ENOENT) {
        return kErrorFileNotFound;
    }
    if (err == EACCES || err == EPERM) {
        return kErrorAccessDenied;
    }
    if (err == EEXIST) {
        return kErrorFileExists;
    }
    return existed ? kErrorAccessDenied : kErrorPathNotFound;
}

// ---- file state and share registry ---------------------------------------

struct FileState {
    std::mutex io_mutex;
    std::FILE* fp = nullptr;
    std::string host_path;
    std::string relative_key;
    ProcessState* owner = nullptr;
    std::uint32_t access_mask = 0u;
    std::uint32_t share_mode = 0u;
    bool readable = false;
    bool writable = false;
    bool append = false;

    FileState() = default;
    ~FileState() {
        if (fp != nullptr) {
            std::fclose(fp);
            fp = nullptr;
        }
    }
    FileState(const FileState&) = delete;
    FileState& operator=(const FileState&) = delete;
    FileState(FileState&&) = delete;
    FileState& operator=(FileState&&) = delete;
};

struct FileRegistry {
    std::mutex mutex;
    std::vector<std::weak_ptr<FileState>> live;
};

FileRegistry& file_registry() {
    static FileRegistry registry;
    return registry;
}

void prune_registry_locked(FileRegistry& registry) {
    registry.live.erase(
        std::remove_if(registry.live.begin(), registry.live.end(),
                       [](const std::weak_ptr<FileState>& entry) {
                           return entry.expired();
                       }),
        registry.live.end());
}

bool has_share_conflict(ProcessState* process, const std::string& relative_key,
                        std::uint32_t access_mask,
                        std::uint32_t share_mode) {
    FileRegistry& registry = file_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    prune_registry_locked(registry);
    for (const std::weak_ptr<FileState>& weak : registry.live) {
        const std::shared_ptr<FileState> other = weak.lock();
        if (!other || other->owner != process ||
            other->relative_key != relative_key) {
            continue;
        }
        if (((access_mask & ~other->share_mode) & kAccessMask) != 0u) {
            return true;
        }
        if (((other->access_mask & ~share_mode) & kAccessMask) != 0u) {
            return true;
        }
    }
    return false;
}

void register_file_state(const std::shared_ptr<FileState>& state) {
    FileRegistry& registry = file_registry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    prune_registry_locked(registry);
    registry.live.push_back(state);
}

bool stream_size(FileState& state, std::uint64_t* size) {
    if (state.fp == nullptr) {
        return false;
    }
    const std::int64_t current = tell_file(state.fp);
    if (current < 0) {
        return false;
    }
    if (seek_file(state.fp, 0, SEEK_END) != 0) {
        return false;
    }
    const std::int64_t end = tell_file(state.fp);
    if (seek_file(state.fp, current, SEEK_SET) != 0) {
        return false;
    }
    if (end < 0) {
        return false;
    }
    *size = static_cast<std::uint64_t>(end);
    return true;
}

bool compute_seek_target(FileState& state, std::int64_t distance,
                         std::uint32_t method, std::int64_t* target,
                         std::uint32_t* error) {
    std::int64_t base = 0;
    if (method == kFileBegin) {
        base = 0;
    } else if (method == kFileCurrent) {
        base = tell_file(state.fp);
        if (base < 0) {
            *error = kErrorInvalidParameter;
            return false;
        }
    } else if (method == kFileEnd) {
        std::uint64_t size = 0u;
        if (!stream_size(state, &size)) {
            *error = kErrorInvalidParameter;
            return false;
        }
        base = static_cast<std::int64_t>(size);
    } else {
        *error = kErrorInvalidParameter;
        return false;
    }
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
    if (distance > 0 && base > kMax - distance) {
        *error = kErrorInvalidParameter;
        return false;
    }
    if (distance < 0 && base < kMin - distance) {
        *error = kErrorInvalidParameter;
        return false;
    }
    const std::int64_t wanted = base + distance;
    if (wanted < 0) {
        *error = kErrorNegativeSeek;
        return false;
    }
    *target = wanted;
    return true;
}

// ---- find entries ---------------------------------------------------------

struct FindEntry {
    std::string name;
    bool is_dir = false;
    std::uint32_t attributes = kAttrArchive;
    std::uint64_t size = 0u;
    std::int64_t write_time_100ns = 0;
};

struct FindState {
    std::vector<FindEntry> entries;
    std::size_t cursor = 0u;
};

std::int64_t filetime_from_fs(fs::file_time_type value) {
    using HundredNs = std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>;
    const auto delta =
        value - fs::file_time_type::clock::now();
    const auto system_time =
        std::chrono::system_clock::now() +
        std::chrono::duration_cast<std::chrono::system_clock::duration>(delta);
    const std::int64_t ticks =
        std::chrono::duration_cast<HundredNs>(system_time.time_since_epoch())
            .count();
    return ticks + kFileTimeEpochDelta;
}

struct LayerItem {
    std::string name;
    fs::path host_path;
    bool is_dir = false;
};

bool collect_layer_entries(const fs::path& directory,
                           std::map<std::string, FindEntry>* entries) {
    if (directory.empty()) {
        return false;
    }
    std::error_code ec;
    if (!fs::is_directory(directory, ec) || ec) {
        return false;
    }
    std::vector<LayerItem> items;
    fs::directory_iterator iterator(
        directory, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        return false;
    }
    const fs::directory_iterator end;
    while (iterator != end) {
        const fs::directory_entry entry = *iterator;
        const fs::path filename = entry.path().filename();
        if (!filename.empty()) {
            std::error_code status_ec;
            const bool is_dir = entry.is_directory(status_ec);
            if (!status_ec) {
                items.push_back(
                    LayerItem{path_to_utf8(filename), entry.path(), is_dir});
            }
        }
        iterator.increment(ec);
        if (ec) {
            break;
        }
    }
    std::sort(items.begin(), items.end(),
              [](const LayerItem& lhs, const LayerItem& rhs) {
                  const std::string lhs_key = ascii_lower(lhs.name);
                  const std::string rhs_key = ascii_lower(rhs.name);
                  if (lhs_key != rhs_key) {
                      return lhs_key < rhs_key;
                  }
                  return lhs.name < rhs.name;
              });
    for (const LayerItem& item : items) {
        const std::string key = ascii_lower(item.name);
        if (entries->find(key) != entries->end()) {
            continue; // overlay entries were collected first
        }
        FindEntry result;
        result.name = item.name;
        result.is_dir = item.is_dir;
        std::error_code item_ec;
        const fs::file_status status = fs::status(item.host_path, item_ec);
        if (item.is_dir) {
            result.attributes = kAttrDirectory;
        } else {
            result.attributes = kAttrArchive;
            if (!item_ec &&
                (status.permissions() & fs::perms::owner_write) ==
                    fs::perms::none) {
                result.attributes |= kAttrReadOnly;
            }
        }
        if (!item.is_dir) {
            const std::uintmax_t size = fs::file_size(item.host_path, item_ec);
            if (!item_ec) {
                result.size = static_cast<std::uint64_t>(size);
            }
        }
        item_ec.clear();
        const fs::file_time_type written =
            fs::last_write_time(item.host_path, item_ec);
        result.write_time_100ns =
            item_ec ? 0 : filetime_from_fs(written);
        entries->emplace(key, std::move(result));
    }
    return true;
}

bool collect_find_entries(Vfs& vfs, const std::string& dir_relative,
                          std::map<std::string, FindEntry>* entries,
                          bool* directory_exists) {
    *directory_exists = false;
    if (dir_relative.empty()) {
        const fs::path overlay = vfs.appdata_root();
        const fs::path install = vfs.install_root();
        if (overlay.empty() && install.empty()) {
            return false;
        }
        *directory_exists = true;
        if (!overlay.empty()) {
            (void)collect_layer_entries(overlay, entries);
        }
        if (!install.empty()) {
            (void)collect_layer_entries(install, entries);
        }
        return true;
    }
    const auto resolved = vfs.resolve(path_from_text(dir_relative), true);
    if (!resolved.has_value() || !resolved->exists || !resolved->is_dir) {
        return false;
    }
    *directory_exists = true;
    fs::path actual_relative;
    fs::path overlay_dir;
    fs::path install_dir;
    if (resolved->in_overlay) {
        actual_relative =
            resolved->host_path.lexically_relative(vfs.appdata_root());
        overlay_dir = resolved->host_path;
        if (!vfs.install_root().empty()) {
            install_dir = vfs.install_root() / actual_relative;
        }
    } else {
        actual_relative =
            resolved->host_path.lexically_relative(vfs.install_root());
        install_dir = resolved->host_path;
        if (!vfs.appdata_root().empty()) {
            overlay_dir = vfs.appdata_root() / actual_relative;
        }
    }
    if (!overlay_dir.empty()) {
        (void)collect_layer_entries(overlay_dir, entries);
    }
    if (!install_dir.empty()) {
        (void)collect_layer_entries(install_dir, entries);
    }
    return true;
}

bool wildcard_match_impl(std::string_view pattern, std::string_view text) {
    std::size_t pattern_index = 0u;
    std::size_t text_index = 0u;
    std::size_t star_index = std::string_view::npos;
    std::size_t match_index = 0u;
    while (text_index < text.size()) {
        if (pattern_index < pattern.size() &&
            (pattern[pattern_index] == '?' ||
             ascii_lower_char(pattern[pattern_index]) ==
                 ascii_lower_char(text[text_index]))) {
            ++pattern_index;
            ++text_index;
        } else if (pattern_index < pattern.size() &&
                   pattern[pattern_index] == '*') {
            star_index = pattern_index;
            ++pattern_index;
            match_index = text_index;
        } else if (star_index != std::string_view::npos) {
            pattern_index = star_index + 1u;
            ++match_index;
            text_index = match_index;
        } else {
            return false;
        }
    }
    while (pattern_index < pattern.size() &&
           pattern[pattern_index] == '*') {
        ++pattern_index;
    }
    return pattern_index == pattern.size();
}

bool wildcard_match(std::string_view pattern, std::string_view text) {
    if (pattern.empty()) {
        return false;
    }
    if (pattern == "*" || pattern == "*.*") {
        return true;
    }
    return wildcard_match_impl(pattern, text);
}

bool parse_find_pattern(const std::string& raw, std::string* dir_relative,
                        std::string* pattern) {
    dir_relative->clear();
    pattern->clear();
    if (raw.empty()) {
        return false;
    }
    std::string text(raw);
    for (char& ch : text) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    if (text.size() >= 2u && text[1u] == ':' && is_ascii_alpha(text[0])) {
        text.erase(0, 2u);
    }
    const std::size_t slash = text.find_last_of('/');
    if (slash == std::string::npos) {
        *pattern = text;
    } else {
        *pattern = text.substr(slash + 1u);
        const std::string dir = text.substr(0u, slash);
        if (!dir.empty() && dir != ".") {
            if (!normalize_guest_path(dir, dir_relative)) {
                return false;
            }
        }
    }
    return !pattern->empty();
}

bool write_find_data(ThreadCtx& thread, std::uint32_t address,
                     const FindEntry& entry) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - (kFindDataSize - 1u)) {
        return false;
    }
    if (!zero_guest_range(thread, address, kFindDataSize)) {
        return false;
    }
    auto& memory = thread.process->memory();
    const std::int64_t raw_time = entry.write_time_100ns;
    const std::uint64_t filetime =
        raw_time < 0 ? 0ull : static_cast<std::uint64_t>(raw_time);
    const std::uint32_t time_low =
        static_cast<std::uint32_t>(filetime & 0xFFFFFFFFull);
    const std::uint32_t time_high = static_cast<std::uint32_t>(filetime >> 32);
    const std::uint32_t size_low =
        static_cast<std::uint32_t>(entry.size & 0xFFFFFFFFull);
    const std::uint32_t size_high = static_cast<std::uint32_t>(entry.size >> 32);
    if (!memory.wr32(address + kFdAttributes, entry.attributes) ||
        !memory.wr32(address + kFdCreationTime, time_low) ||
        !memory.wr32(address + kFdCreationTime + 4u, time_high) ||
        !memory.wr32(address + kFdLastAccessTime, time_low) ||
        !memory.wr32(address + kFdLastAccessTime + 4u, time_high) ||
        !memory.wr32(address + kFdLastWriteTime, time_low) ||
        !memory.wr32(address + kFdLastWriteTime + 4u, time_high) ||
        !memory.wr32(address + kFdSizeHigh, size_high) ||
        !memory.wr32(address + kFdSizeLow, size_low) ||
        !memory.wr32(address + kFdReserved0, 0u) ||
        !memory.wr32(address + kFdReserved1, 0u)) {
        return false;
    }
    const std::string cp932_name = kernel32::utf8_text_to_cp932(entry.name);
    const std::size_t max_name =
        static_cast<std::size_t>(kFdFileNameChars - 1u);
    const std::size_t copy_size = std::min(cp932_name.size(), max_name);
    for (std::size_t index = 0u; index < copy_size; ++index) {
        if (!memory.wr8(address + kFdFileName +
                            static_cast<std::uint32_t>(index),
                        static_cast<std::uint8_t>(cp932_name[index]))) {
            return false;
        }
    }
    // cFileName stays NUL-terminated (range zeroed above); cAlternateFileName
    // remains all zero.
    return true;
}

// ---- locale / version / system helpers ------------------------------------

bool fill_localtime_tm(std::time_t value, std::tm* out) {
#if defined(_WIN32)
    if (::localtime_s(out, &value) == 0) {
        return true;
    }
    return ::gmtime_s(out, &value) == 0;
#else
    if (::localtime_r(&value, out) != nullptr) {
        return true;
    }
    return ::gmtime_r(&value, out) != nullptr;
#endif
}

bool write_system_time(ThreadCtx& thread, std::uint32_t address,
                       const std::tm& local_tm, std::uint16_t milliseconds) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - (kSystemTimeSize - 1u)) {
        return false;
    }
    auto& memory = thread.process->memory();
    const std::uint16_t year =
        static_cast<std::uint16_t>(static_cast<unsigned>(local_tm.tm_year) +
                                   1900u);
    const std::uint16_t month =
        static_cast<std::uint16_t>(static_cast<unsigned>(local_tm.tm_mon) + 1u);
    const std::uint16_t weekday =
        static_cast<std::uint16_t>(local_tm.tm_wday);
    const std::uint16_t day =
        static_cast<std::uint16_t>(local_tm.tm_mday);
    const std::uint16_t hour =
        static_cast<std::uint16_t>(local_tm.tm_hour);
    const std::uint16_t minute =
        static_cast<std::uint16_t>(local_tm.tm_min);
    const std::uint16_t second =
        static_cast<std::uint16_t>(local_tm.tm_sec);
    return memory.wr16(address + 0u, year) &&
           memory.wr16(address + 2u, month) &&
           memory.wr16(address + 4u, weekday) &&
           memory.wr16(address + 6u, day) &&
           memory.wr16(address + 8u, hour) &&
           memory.wr16(address + 10u, minute) &&
           memory.wr16(address + 12u, second) &&
           memory.wr16(address + 14u, milliseconds);
}

std::uint32_t get_version_ex(ThreadCtx& thread, std::uint32_t address) {
    if (thread.process == nullptr || address == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::uint32_t size = 0u;
    if (!read_guest_u32(thread, address, &size)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (size < kOsVersionInfoMinSize) {
        thread.last_error = kErrorInsufficientBuffer;
        return 0u;
    }
    auto& memory = thread.process->memory();
    // Leave dwOSVersionInfoSize as supplied by the caller.
    if (!memory.wr32(address + 0x04u, 5u) ||
        !memory.wr32(address + 0x08u, 1u) ||
        !memory.wr32(address + 0x0Cu, 2600u) ||
        !memory.wr32(address + 0x10u, 2u)) { // VER_PLATFORM_WIN32_NT
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::uint32_t clear_end =
        std::min<std::uint32_t>(size, kOsVersionInfoExMaxSize);
    if (clear_end > kOsVersionInfoMinSize) {
        if (static_cast<std::uint64_t>(address) + clear_end >
            (std::uint64_t{1} << 32)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        if (!zero_guest_range(thread, address + kOsVersionInfoMinSize,
                              clear_end - kOsVersionInfoMinSize)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    return 1u;
}

bool is_cp932_family(std::uint32_t code_page) {
    return code_page == 0u || code_page == 1u || code_page == 3u ||
           code_page == kCodePage932;
}

bool is_valid_code_page(std::uint32_t code_page) {
    return is_cp932_family(code_page) || code_page == 437u ||
           code_page == 1252u || code_page == 65001u;
}

void sleep_host_ms(std::uint32_t milliseconds) {
    if (milliseconds == 0u) {
        std::this_thread::yield();
        return;
    }
    if (milliseconds == kInfinite) {
        milliseconds = 1000u;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

// ---- file API implementations ---------------------------------------------

std::uint32_t create_file_a(ThreadCtx& thread, std::uint32_t lpFileName,
                            std::uint32_t dwDesiredAccess,
                            std::uint32_t dwShareMode,
                            std::uint32_t lpSecurityAttributes,
                            std::uint32_t dwCreationDisposition,
                            std::uint32_t dwFlagsAndAttributes,
                            std::uint32_t hTemplateFile) {
    (void)lpSecurityAttributes;
    (void)dwFlagsAndAttributes;
    (void)hTemplateFile;
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidHandleValue;
    }
    std::string relative;
    if (!read_guest_path_relative(thread, lpFileName, &relative)) {
        thread.last_error = kErrorPathNotFound;
        return kInvalidHandleValue;
    }
    if (dwCreationDisposition < kCreateNew ||
        dwCreationDisposition > kTruncateExisting) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidHandleValue;
    }

    const bool want_append = (dwDesiredAccess & kFileAppendData) != 0u;
    const bool want_read =
        (dwDesiredAccess & (kGenericRead | kGenericAll | kFileReadData)) != 0u;
    const bool want_write =
        (dwDesiredAccess &
         (kGenericWrite | kGenericAll | kFileWriteData | kFileAppendData)) !=
        0u;
    const std::uint32_t access_mask =
        (want_read ? kAccessRead : 0u) | (want_write ? kAccessWrite : 0u);

    Vfs& vfs = thread.process->vfs();
    const auto existing_resolved =
        vfs.resolve(path_from_text(relative), true);
    const bool existing =
        existing_resolved.has_value() && existing_resolved->exists;
    if (existing && existing_resolved->is_dir) {
        thread.last_error = kErrorAccessDenied;
        return kInvalidHandleValue;
    }

    bool create_new_file = false;
    bool truncate = false;
    bool already_existed = false;
    switch (dwCreationDisposition) {
        case kCreateNew:
            if (existing) {
                thread.last_error = kErrorFileExists;
                return kInvalidHandleValue;
            }
            create_new_file = true;
            truncate = true;
            break;
        case kCreateAlways:
            create_new_file = !existing;
            truncate = true;
            already_existed = existing;
            break;
        case kOpenExisting:
            if (!existing) {
                thread.last_error = parent_directory_exists(vfs, relative)
                                        ? kErrorFileNotFound
                                        : kErrorPathNotFound;
                return kInvalidHandleValue;
            }
            break;
        case kOpenAlways:
            create_new_file = !existing;
            truncate = !existing;
            already_existed = existing;
            break;
        case kTruncateExisting:
        default:
            if (!existing) {
                thread.last_error = parent_directory_exists(vfs, relative)
                                        ? kErrorFileNotFound
                                        : kErrorPathNotFound;
                return kInvalidHandleValue;
            }
            truncate = true;
            break;
    }
    const bool truncates_existing = truncate && existing;
    if (truncates_existing && !want_write) {
        thread.last_error = kErrorAccessDenied;
        return kInvalidHandleValue;
    }
    if (create_new_file && !parent_directory_exists(vfs, relative)) {
        thread.last_error = kErrorPathNotFound;
        return kInvalidHandleValue;
    }

    const std::string relative_key = ascii_lower(relative);
    if (has_share_conflict(thread.process, relative_key, access_mask,
                           dwShareMode)) {
        thread.last_error = kErrorSharingViolation;
        return kInvalidHandleValue;
    }

    const bool need_write_target =
        want_write || want_append || truncate;
    fs::path host_path;
    if (need_write_target) {
        if (!vfs.overlay_enabled()) {
            thread.last_error = kErrorAccessDenied;
            return kInvalidHandleValue;
        }
        const bool copy_up =
            existing && !truncate && (want_write || want_append);
        const auto target =
            vfs.resolve_for_write(path_from_text(relative), copy_up);
        if (!target.has_value()) {
            thread.last_error = existing ? kErrorAccessDenied
                                         : kErrorPathNotFound;
            return kInvalidHandleValue;
        }
        host_path = *target;
    } else {
        host_path = existing_resolved->host_path;
    }

    const char* mode = "rb";
    if (truncate) {
        mode = "w+b";
    } else if (want_write || want_append) {
        mode = "r+b";
    }
    std::FILE* fp = open_host_file(host_path, mode);
    if (fp == nullptr) {
        thread.last_error = open_errno_win32(existing);
        return kInvalidHandleValue;
    }

    auto state = std::make_shared<FileState>();
    state->fp = fp;
    state->host_path = path_to_utf8(host_path);
    state->relative_key = relative_key;
    state->owner = thread.process;
    state->access_mask = access_mask;
    state->share_mode = dwShareMode;
    state->readable = want_read;
    state->writable = want_write;
    state->append = want_append;

    const std::uint32_t handle =
        thread.process->handles().add(HandleTag::File, state);
    if (handle == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return kInvalidHandleValue;
    }
    register_file_state(state);
    if (truncate || create_new_file) {
        vfs.note_write_succeeded();
    }
    if (already_existed) {
        thread.last_error = kErrorAlreadyExists;
    }
    return handle;
}

std::uint32_t read_file(ThreadCtx& thread, std::uint32_t hFile,
                        std::uint32_t lpBuffer,
                        std::uint32_t nNumberOfBytesToRead,
                        std::uint32_t lpNumberOfBytesRead,
                        std::uint32_t lpOverlapped) {
    (void)lpOverlapped;
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(hFile, HandleTag::File);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (lpNumberOfBytesRead != 0u) {
        if (!write_guest_u32(thread, lpNumberOfBytesRead, 0u)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    if (nNumberOfBytesToRead == 0u) {
        return 1u;
    }
    if (!state->readable) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (lpBuffer == 0u ||
        static_cast<std::uint64_t>(lpBuffer) + nNumberOfBytesToRead >
            (std::uint64_t{1} << 32)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::lock_guard<std::mutex> io_lock(state->io_mutex);
    if (seek_file(state->fp, 0, SEEK_CUR) != 0) {
        thread.last_error = kErrorReadFault;
        return 0u;
    }
    std::uint8_t buffer[kReadWriteChunkBytes];
    std::uint32_t total = 0u;
    auto& memory = thread.process->memory();
    while (total < nNumberOfBytesToRead) {
        const std::uint32_t remaining = nNumberOfBytesToRead - total;
        const std::size_t chunk =
            std::min<std::size_t>(remaining, sizeof(buffer));
        const std::size_t got = std::fread(buffer, 1u, chunk, state->fp);
        if (got > 0u) {
            for (std::size_t index = 0u; index < got; ++index) {
                if (!memory.wr8(lpBuffer + total +
                                    static_cast<std::uint32_t>(index),
                                buffer[index])) {
                    thread.last_error = kErrorInvalidParameter;
                    return 0u;
                }
            }
            total += static_cast<std::uint32_t>(got);
        }
        if (got < chunk) {
            if (std::ferror(state->fp) != 0) {
                thread.last_error = kErrorReadFault;
                return 0u;
            }
            break;
        }
    }
    if (lpNumberOfBytesRead != 0u &&
        !write_guest_u32(thread, lpNumberOfBytesRead, total)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t write_file(ThreadCtx& thread, std::uint32_t hFile,
                         std::uint32_t lpBuffer,
                         std::uint32_t nNumberOfBytesToWrite,
                         std::uint32_t lpNumberOfBytesWritten,
                         std::uint32_t lpOverlapped) {
    (void)lpOverlapped;
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(hFile, HandleTag::File);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (lpNumberOfBytesWritten != 0u) {
        if (!write_guest_u32(thread, lpNumberOfBytesWritten, 0u)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    if (nNumberOfBytesToWrite == 0u) {
        return 1u;
    }
    if (!state->writable) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (lpBuffer == 0u ||
        static_cast<std::uint64_t>(lpBuffer) + nNumberOfBytesToWrite >
            (std::uint64_t{1} << 32)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::lock_guard<std::mutex> io_lock(state->io_mutex);
    if (state->append) {
        if (seek_file(state->fp, 0, SEEK_END) != 0) {
            thread.last_error = kErrorWriteFault;
            return 0u;
        }
    } else if (seek_file(state->fp, 0, SEEK_CUR) != 0) {
        thread.last_error = kErrorWriteFault;
        return 0u;
    }
    std::uint8_t buffer[kReadWriteChunkBytes];
    std::uint32_t total = 0u;
    auto& memory = thread.process->memory();
    while (total < nNumberOfBytesToWrite) {
        const std::uint32_t remaining = nNumberOfBytesToWrite - total;
        const std::size_t chunk =
            std::min<std::size_t>(remaining, sizeof(buffer));
        for (std::size_t index = 0u; index < chunk; ++index) {
            const auto value =
                memory.rd8(lpBuffer + total + static_cast<std::uint32_t>(index));
            if (!value.has_value()) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
            buffer[index] = *value;
        }
        const std::size_t put = std::fwrite(buffer, 1u, chunk, state->fp);
        total += static_cast<std::uint32_t>(put);
        if (put != chunk || std::fflush(state->fp) != 0) {
            if (lpNumberOfBytesWritten != 0u) {
                (void)write_guest_u32(thread, lpNumberOfBytesWritten, total);
            }
            thread.last_error = kErrorWriteFault;
            return 0u;
        }
    }
    if (lpNumberOfBytesWritten != 0u &&
        !write_guest_u32(thread, lpNumberOfBytesWritten, total)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t flush_file_buffers(ThreadCtx& thread, std::uint32_t hFile) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(hFile, HandleTag::File);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    std::lock_guard<std::mutex> io_lock(state->io_mutex);
    if (state->fp != nullptr && std::fflush(state->fp) != 0) {
        thread.last_error = kErrorWriteFault;
        return 0u;
    }
    return 1u;
}

std::uint32_t close_handle(ThreadCtx& thread, std::uint32_t hObject) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (!thread.process->handles().close(hObject)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    return 1u;
}

std::uint32_t set_file_pointer(ThreadCtx& thread, std::uint32_t hFile,
                               std::uint32_t lDistanceToMove,
                               std::uint32_t lpDistanceToMoveHigh,
                               std::uint32_t dwMoveMethod) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidSetFilePointer;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(hFile, HandleTag::File);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return kInvalidSetFilePointer;
    }
    if (state->access_mask == 0u) {
        thread.last_error = kErrorAccessDenied;
        return kInvalidSetFilePointer;
    }
    if (dwMoveMethod > kFileEnd) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidSetFilePointer;
    }
    std::int64_t distance = 0;
    if (lpDistanceToMoveHigh == 0u) {
        distance =
            static_cast<std::int64_t>(static_cast<std::int32_t>(lDistanceToMove));
    } else {
        std::uint32_t high = 0u;
        if (!read_guest_u32(thread, lpDistanceToMoveHigh, &high)) {
            thread.last_error = kErrorInvalidParameter;
            return kInvalidSetFilePointer;
        }
        const std::uint64_t combined =
            (static_cast<std::uint64_t>(high) << 32) |
            static_cast<std::uint64_t>(lDistanceToMove);
        distance = static_cast<std::int64_t>(combined);
    }
    std::int64_t target = 0;
    std::uint32_t error = kErrorInvalidParameter;
    {
        std::lock_guard<std::mutex> io_lock(state->io_mutex);
        if (!compute_seek_target(*state, distance, dwMoveMethod, &target,
                                 &error)) {
            thread.last_error = error;
            return kInvalidSetFilePointer;
        }
        if (seek_file(state->fp, target, SEEK_SET) != 0) {
            thread.last_error = kErrorInvalidParameter;
            return kInvalidSetFilePointer;
        }
    }
    if (lpDistanceToMoveHigh != 0u) {
        const std::uint32_t high =
            static_cast<std::uint32_t>(static_cast<std::uint64_t>(target) >> 32);
        if (!write_guest_u32(thread, lpDistanceToMoveHigh, high)) {
            thread.last_error = kErrorInvalidParameter;
            return kInvalidSetFilePointer;
        }
    }
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(target) &
                                      0xFFFFFFFFull);
}

std::uint32_t set_file_pointer_ex(ThreadCtx& thread, std::uint32_t hFile,
                                  std::uint32_t dist_lo,
                                  std::uint32_t dist_hi,
                                  std::uint32_t lpNewFilePointer,
                                  std::uint32_t dwMoveMethod) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(hFile, HandleTag::File);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (state->access_mask == 0u) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (dwMoveMethod > kFileEnd) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (lpNewFilePointer > 0xFFFFFFFFu - 7u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::uint64_t combined =
        (static_cast<std::uint64_t>(dist_hi) << 32) |
        static_cast<std::uint64_t>(dist_lo);
    const std::int64_t distance = static_cast<std::int64_t>(combined);
    std::int64_t target = 0;
    std::uint32_t error = kErrorInvalidParameter;
    {
        std::lock_guard<std::mutex> io_lock(state->io_mutex);
        if (!compute_seek_target(*state, distance, dwMoveMethod, &target,
                                 &error)) {
            thread.last_error = error;
            return 0u;
        }
        if (seek_file(state->fp, target, SEEK_SET) != 0) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    if (lpNewFilePointer != 0u) {
        const std::uint64_t value = static_cast<std::uint64_t>(target);
        if (!write_guest_u32(thread, lpNewFilePointer,
                             static_cast<std::uint32_t>(value & 0xFFFFFFFFull)) ||
            !write_guest_u32(thread, lpNewFilePointer + 4u,
                             static_cast<std::uint32_t>(value >> 32))) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    return 1u;
}

std::uint32_t get_file_size(ThreadCtx& thread, std::uint32_t hFile,
                            std::uint32_t lpFileSizeHigh) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidFileSize;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(hFile, HandleTag::File);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return kInvalidFileSize;
    }
    if (lpFileSizeHigh > 0xFFFFFFFFu - 3u) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidFileSize;
    }
    std::uint64_t size = 0u;
    {
        std::lock_guard<std::mutex> io_lock(state->io_mutex);
        if (!stream_size(*state, &size)) {
            thread.last_error = kErrorAccessDenied;
            return kInvalidFileSize;
        }
    }
    if (size > 0xFFFFFFFFull && lpFileSizeHigh == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidFileSize;
    }
    if (lpFileSizeHigh != 0u &&
        !write_guest_u32(thread, lpFileSizeHigh,
                         static_cast<std::uint32_t>(size >> 32))) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidFileSize;
    }
    return static_cast<std::uint32_t>(size & 0xFFFFFFFFull);
}

std::uint32_t get_file_type(ThreadCtx& thread, std::uint32_t hFile) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return kFileTypeUnknown;
    }
    if (hFile == kStdInputHandle || hFile == kStdOutputHandle ||
        hFile == kStdErrorHandle) {
        thread.last_error = 0u;
        return kFileTypeChar;
    }
    if (thread.process->handles()
            .lookup<FileState>(hFile, HandleTag::File)) {
        thread.last_error = 0u;
        return kFileTypeDisk;
    }
    if (thread.process->handles().lookup<void>(hFile, HandleTag::Find)) {
        return kFileTypeUnknown;
    }
    thread.last_error = kErrorInvalidHandle;
    return kFileTypeUnknown;
}

std::uint32_t get_file_attributes_a(ThreadCtx& thread,
                                    std::uint32_t lpFileName) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidFileAttributes;
    }
    std::string relative;
    if (!read_guest_path_relative(thread, lpFileName, &relative)) {
        thread.last_error = kErrorPathNotFound;
        return kInvalidFileAttributes;
    }
    Vfs& vfs = thread.process->vfs();
    const auto resolved = vfs.resolve(path_from_text(relative), true);
    if (!resolved.has_value() || !resolved->exists) {
        thread.last_error = parent_directory_exists(vfs, relative)
                                ? kErrorFileNotFound
                                : kErrorPathNotFound;
        return kInvalidFileAttributes;
    }
    if (resolved->is_dir) {
        return kAttrDirectory;
    }
    std::error_code ec;
    const fs::file_status status = fs::status(resolved->host_path, ec);
    if (ec || !fs::exists(status)) {
        thread.last_error = kErrorFileNotFound;
        return kInvalidFileAttributes;
    }
    std::uint32_t attributes = kAttrArchive;
    if ((status.permissions() & fs::perms::owner_write) == fs::perms::none) {
        attributes |= kAttrReadOnly;
    }
    return attributes;
}

std::uint32_t delete_file_a(ThreadCtx& thread, std::uint32_t lpFileName) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string relative;
    if (!read_guest_path_relative(thread, lpFileName, &relative)) {
        thread.last_error = kErrorPathNotFound;
        return 0u;
    }
    Vfs& vfs = thread.process->vfs();
    const auto resolved = vfs.resolve(path_from_text(relative), true);
    if (!resolved.has_value() || !resolved->exists) {
        thread.last_error = parent_directory_exists(vfs, relative)
                                ? kErrorFileNotFound
                                : kErrorPathNotFound;
        return 0u;
    }
    if (resolved->is_dir) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (!resolved->in_overlay) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (!vfs.remove_file(path_from_text(relative))) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    return 1u;
}

std::uint32_t move_file_a(ThreadCtx& thread, std::uint32_t lpExistingFileName,
                          std::uint32_t lpNewFileName) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string source_relative;
    std::string target_relative;
    if (!read_guest_path_relative(thread, lpExistingFileName,
                                  &source_relative) ||
        !read_guest_path_relative(thread, lpNewFileName, &target_relative)) {
        thread.last_error = kErrorPathNotFound;
        return 0u;
    }
    Vfs& vfs = thread.process->vfs();
    const auto source = vfs.resolve(path_from_text(source_relative), true);
    if (!source.has_value() || !source->exists) {
        thread.last_error = parent_directory_exists(vfs, source_relative)
                                ? kErrorFileNotFound
                                : kErrorPathNotFound;
        return 0u;
    }
    if (!source->in_overlay) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    const auto target_existing =
        vfs.resolve(path_from_text(target_relative), true);
    if (target_existing.has_value() && target_existing->exists) {
        thread.last_error = kErrorAlreadyExists;
        return 0u;
    }
    if (!parent_directory_exists(vfs, target_relative)) {
        thread.last_error = kErrorPathNotFound;
        return 0u;
    }
    if (!vfs.overlay_enabled()) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    const auto target_host =
        vfs.resolve_for_write(path_from_text(target_relative), false);
    if (!target_host.has_value()) {
        thread.last_error = kErrorPathNotFound;
        return 0u;
    }
    std::error_code ec;
    fs::rename(source->host_path, *target_host, ec);
    if (ec) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    vfs.note_write_succeeded();
    return 1u;
}

std::uint32_t copy_file_a(ThreadCtx& thread, std::uint32_t lpExistingFileName,
                          std::uint32_t lpNewFileName,
                          std::uint32_t bFailIfExists) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string source_relative;
    std::string target_relative;
    if (!read_guest_path_relative(thread, lpExistingFileName,
                                  &source_relative) ||
        !read_guest_path_relative(thread, lpNewFileName, &target_relative)) {
        thread.last_error = kErrorPathNotFound;
        return 0u;
    }
    Vfs& vfs = thread.process->vfs();
    const auto source = vfs.resolve(path_from_text(source_relative), true);
    if (!source.has_value() || !source->exists || source->is_dir) {
        thread.last_error = kErrorFileNotFound;
        return 0u;
    }
    const bool fail_if_exists = bFailIfExists != 0u;
    const auto target_existing =
        vfs.resolve(path_from_text(target_relative), true);
    if (target_existing.has_value() && target_existing->exists) {
        if (target_existing->is_dir) {
            thread.last_error = kErrorAccessDenied;
            return 0u;
        }
        if (fail_if_exists) {
            thread.last_error = kErrorFileExists;
            return 0u;
        }
        std::error_code same_ec;
        if (fs::equivalent(source->host_path, target_existing->host_path,
                           same_ec) &&
            !same_ec) {
            thread.last_error = kErrorAccessDenied;
            return 0u;
        }
    }
    if (!parent_directory_exists(vfs, target_relative)) {
        thread.last_error = kErrorPathNotFound;
        return 0u;
    }
    if (!vfs.overlay_enabled()) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    const auto target_host =
        vfs.resolve_for_write(path_from_text(target_relative), false);
    if (!target_host.has_value()) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    std::error_code ec;
    const fs::copy_options options =
        fail_if_exists ? fs::copy_options::none
                       : fs::copy_options::overwrite_existing;
    fs::copy_file(source->host_path, *target_host, options, ec);
    if (ec) {
        thread.last_error = fail_if_exists ? kErrorFileExists
                                           : kErrorAccessDenied;
        return 0u;
    }
    vfs.note_write_succeeded();
    return 1u;
}

std::uint32_t create_directory_a(ThreadCtx& thread,
                                 std::uint32_t lpPathName,
                                 std::uint32_t lpSecurityAttributes) {
    (void)lpSecurityAttributes;
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::string relative;
    if (!read_guest_path_relative(thread, lpPathName, &relative)) {
        thread.last_error = kErrorPathNotFound;
        return 0u;
    }
    Vfs& vfs = thread.process->vfs();
    const auto existing = vfs.resolve(path_from_text(relative), true);
    if (existing.has_value() && existing->exists) {
        thread.last_error = kErrorAlreadyExists;
        return 0u;
    }
    if (!parent_directory_exists(vfs, relative)) {
        thread.last_error = kErrorPathNotFound;
        return 0u;
    }
    if (!vfs.overlay_enabled()) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    if (!vfs.create_directories(path_from_text(relative))) {
        thread.last_error = kErrorAccessDenied;
        return 0u;
    }
    return 1u;
}

std::uint32_t find_first_file_a(ThreadCtx& thread,
                                std::uint32_t lpFileName,
                                std::uint32_t lpFindFileData) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidHandleValue;
    }
    std::string raw;
    if (!read_guest_ansi(thread, lpFileName, &raw) || raw.empty()) {
        thread.last_error = kErrorPathNotFound;
        return kInvalidHandleValue;
    }
    std::string dir_relative;
    std::string pattern;
    if (!parse_find_pattern(kernel32::cp932_text_to_utf8(raw), &dir_relative,
                            &pattern)) {
        thread.last_error = kErrorInvalidName;
        return kInvalidHandleValue;
    }
    std::map<std::string, FindEntry> all_entries;
    bool directory_exists = false;
    if (!collect_find_entries(thread.process->vfs(), dir_relative,
                              &all_entries, &directory_exists)) {
        thread.last_error =
            directory_exists ? kErrorFileNotFound : kErrorPathNotFound;
        return kInvalidHandleValue;
    }
    std::vector<FindEntry> matched;
    for (const auto& item : all_entries) {
        if (wildcard_match(pattern, item.second.name)) {
            matched.push_back(item.second);
        }
    }
    if (matched.empty()) {
        thread.last_error = kErrorFileNotFound;
        return kInvalidHandleValue;
    }
    auto state = std::make_shared<FindState>();
    state->entries = std::move(matched);
    state->cursor = 1u;
    if (!write_find_data(thread, lpFindFileData, state->entries[0u])) {
        thread.last_error = kErrorInvalidParameter;
        return kInvalidHandleValue;
    }
    const std::uint32_t handle =
        thread.process->handles().add(HandleTag::Find, state);
    if (handle == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return kInvalidHandleValue;
    }
    return handle;
}

std::uint32_t find_next_file_a(ThreadCtx& thread, std::uint32_t hFindFile,
                               std::uint32_t lpFindFileData) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::shared_ptr<FindState> state =
        thread.process->handles().lookup<FindState>(hFindFile, HandleTag::Find);
    if (!state) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (state->cursor >= state->entries.size()) {
        thread.last_error = kErrorNoMoreFiles;
        return 0u;
    }
    if (!write_find_data(thread, lpFindFileData, state->entries[state->cursor])) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    ++state->cursor;
    return 1u;
}

std::uint32_t find_close(ThreadCtx& thread, std::uint32_t hFindFile) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (!thread.process->handles().close(hFindFile, HandleTag::Find)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    return 1u;
}

std::uint32_t get_local_time(ThreadCtx& thread, std::uint32_t lpSystemTime) {
    if (thread.process == nullptr || lpSystemTime == 0u) {
        return 0u;
    }
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm local_tm{};
    if (!fill_localtime_tm(seconds, &local_tm)) {
        return 0u;
    }
    std::int64_t millis =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch())
            .count() %
        1000;
    if (millis < 0) {
        millis += 1000;
    }
    (void)write_system_time(thread, lpSystemTime, local_tm,
                            static_cast<std::uint16_t>(millis));
    return 0u;
}

std::uint32_t get_cp_info(ThreadCtx& thread, std::uint32_t code_page,
                          std::uint32_t lp_cp_info) {
    if (thread.process == nullptr || lp_cp_info == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!is_valid_code_page(code_page)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::uint8_t info[kCpInfoSize] = {};
    if (is_cp932_family(code_page)) {
        info[0] = 2u; // MaxCharSize
        info[6] = 0x81u;
        info[7] = 0x9Fu;
        info[8] = 0xE0u;
        info[9] = 0xFCu;
    } else {
        info[0] = 1u;
    }
    if (!write_guest_bytes(thread, lp_cp_info, info, sizeof(info))) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

std::uint32_t get_system_info(ThreadCtx& thread, std::uint32_t lpSystemInfo) {
    if (thread.process == nullptr || lpSystemInfo == 0u ||
        lpSystemInfo > 0xFFFFFFFFu - (kSystemInfoSize - 1u)) {
        return 0u;
    }
    auto& memory = thread.process->memory();
    if (!zero_guest_range(thread, lpSystemInfo, kSystemInfoSize)) {
        return 0u;
    }
    const bool ok =
        memory.wr16(lpSystemInfo + 0x00u, 0u) &&  // x86 (INTEL)
        memory.wr16(lpSystemInfo + 0x02u, 0u) &&  // wReserved
        memory.wr32(lpSystemInfo + 0x04u, kGuestPageSize) &&
        memory.wr32(lpSystemInfo + 0x08u, 0x00010000u) &&
        memory.wr32(lpSystemInfo + 0x0Cu, 0x7FFEFFFFu) &&
        memory.wr32(lpSystemInfo + 0x10u, 1u) &&   // active processor mask
        memory.wr32(lpSystemInfo + 0x14u, 1u) &&   // processor count
        memory.wr32(lpSystemInfo + 0x18u, 586u) && // PROCESSOR_INTEL_PENTIUM
        memory.wr32(lpSystemInfo + 0x1Cu, 0x00010000u) &&
        memory.wr16(lpSystemInfo + 0x20u, 0u) &&
        memory.wr16(lpSystemInfo + 0x22u, 0u);
    (void)ok;
    return 0u;
}

std::uint32_t get_computer_name_a(ThreadCtx& thread, std::uint32_t lpBuffer,
                                   std::uint32_t lpnSize) {
    if (thread.process == nullptr || lpBuffer == 0u || lpnSize == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    std::uint32_t capacity = 0u;
    if (!read_guest_u32(thread, lpnSize, &capacity)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    constexpr std::string_view kComputerName = "AGE-LIFT";
    const std::uint32_t required =
        static_cast<std::uint32_t>(kComputerName.size()) + 1u;
    if (capacity < required) {
        (void)write_guest_u32(thread, lpnSize, required);
        thread.last_error = kErrorBufferOverflow;
        return 0u;
    }
    if (!write_guest_string(thread, lpBuffer, kComputerName) ||
        !write_guest_u32(thread, lpnSize,
                         static_cast<std::uint32_t>(kComputerName.size()))) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 1u;
}

} // namespace

// ---- public semantic layer ------------------------------------------------

std::uint32_t CreateFileA(ThreadCtx& thread, std::uint32_t arg0,
                          std::uint32_t arg1, std::uint32_t arg2,
                          std::uint32_t arg3, std::uint32_t arg4,
                          std::uint32_t arg5, std::uint32_t arg6) {
    return create_file_a(thread, arg0, arg1, arg2, arg3, arg4, arg5, arg6);
}

std::uint32_t ReadFile(ThreadCtx& thread, std::uint32_t arg0,
                       std::uint32_t arg1, std::uint32_t arg2,
                       std::uint32_t arg3, std::uint32_t arg4) {
    return read_file(thread, arg0, arg1, arg2, arg3, arg4);
}

std::uint32_t WriteFile(ThreadCtx& thread, std::uint32_t arg0,
                        std::uint32_t arg1, std::uint32_t arg2,
                        std::uint32_t arg3, std::uint32_t arg4) {
    return write_file(thread, arg0, arg1, arg2, arg3, arg4);
}

std::uint32_t CloseHandle(ThreadCtx& thread, std::uint32_t arg0) {
    return close_handle(thread, arg0);
}

std::uint32_t SetFilePointer(ThreadCtx& thread, std::uint32_t arg0,
                             std::uint32_t arg1, std::uint32_t arg2,
                             std::uint32_t arg3) {
    return set_file_pointer(thread, arg0, arg1, arg2, arg3);
}

std::uint32_t SetFilePointerEx(ThreadCtx& thread, std::uint32_t hFile,
                               std::uint32_t dist_lo, std::uint32_t dist_hi,
                               std::uint32_t lpNewFilePointer,
                               std::uint32_t dwMoveMethod) {
    return set_file_pointer_ex(thread, hFile, dist_lo, dist_hi,
                               lpNewFilePointer, dwMoveMethod);
}

std::uint32_t GetFileSize(ThreadCtx& thread, std::uint32_t arg0,
                          std::uint32_t arg1) {
    return get_file_size(thread, arg0, arg1);
}

std::uint32_t GetFileType(ThreadCtx& thread, std::uint32_t arg0) {
    return get_file_type(thread, arg0);
}

std::uint32_t GetFileAttributesA(ThreadCtx& thread, std::uint32_t arg0) {
    return get_file_attributes_a(thread, arg0);
}

std::uint32_t DeleteFileA(ThreadCtx& thread, std::uint32_t arg0) {
    return delete_file_a(thread, arg0);
}

std::uint32_t FindFirstFileA(ThreadCtx& thread, std::uint32_t arg0,
                             std::uint32_t arg1) {
    return find_first_file_a(thread, arg0, arg1);
}

std::uint32_t FindNextFileA(ThreadCtx& thread, std::uint32_t arg0,
                            std::uint32_t arg1) {
    return find_next_file_a(thread, arg0, arg1);
}

std::uint32_t FindClose(ThreadCtx& thread, std::uint32_t arg0) {
    return find_close(thread, arg0);
}

std::uint32_t FlushFileBuffers(ThreadCtx& thread, std::uint32_t arg0) {
    return flush_file_buffers(thread, arg0);
}

std::uint32_t MoveFileA(ThreadCtx& thread, std::uint32_t arg0,
                        std::uint32_t arg1) {
    return move_file_a(thread, arg0, arg1);
}

std::uint32_t CopyFileA(ThreadCtx& thread, std::uint32_t arg0,
                        std::uint32_t arg1, std::uint32_t arg2) {
    return copy_file_a(thread, arg0, arg1, arg2);
}

std::uint32_t CreateDirectoryA(ThreadCtx& thread, std::uint32_t arg0,
                               std::uint32_t arg1) {
    return create_directory_a(thread, arg0, arg1);
}

std::uint32_t GetLocalTime(ThreadCtx& thread, std::uint32_t arg0) {
    return get_local_time(thread, arg0);
}

std::uint32_t GetACP(ThreadCtx& thread) {
    (void)thread;
    return kCodePage932;
}

std::uint32_t GetOEMCP(ThreadCtx& thread) {
    (void)thread;
    return kCodePage932;
}

std::uint32_t GetCPInfo(ThreadCtx& thread, std::uint32_t arg0,
                        std::uint32_t arg1) {
    return get_cp_info(thread, arg0, arg1);
}

std::uint32_t IsValidCodePage(ThreadCtx& thread, std::uint32_t arg0) {
    (void)thread;
    return is_valid_code_page(arg0) ? 1u : 0u;
}

std::uint32_t GetVersionExA(ThreadCtx& thread, std::uint32_t arg0) {
    return get_version_ex(thread, arg0);
}

std::uint32_t GetVersionExW(ThreadCtx& thread, std::uint32_t arg0) {
    return get_version_ex(thread, arg0);
}

std::uint32_t GetUserDefaultLCID(ThreadCtx& thread) {
    (void)thread;
    return 0x0409u;
}

std::uint32_t GetSystemDefaultLCID(ThreadCtx& thread) {
    (void)thread;
    return 0x0409u;
}

std::uint32_t lstrlenA(ThreadCtx& thread, std::uint32_t arg0) {
    if (thread.process == nullptr || arg0 == 0u) {
        return 0u;
    }
    auto& memory = thread.process->memory();
    std::uint32_t length = 0u;
    for (std::uint64_t offset = 0u;; ++offset) {
        const std::uint64_t address =
            static_cast<std::uint64_t>(arg0) + offset;
        if (address > 0xFFFFFFFFull) {
            return length;
        }
        const auto value = memory.rd8(static_cast<std::uint32_t>(address));
        if (!value.has_value() || *value == 0u) {
            return length;
        }
        ++length;
    }
}

std::uint32_t GetSystemInfo(ThreadCtx& thread, std::uint32_t arg0) {
    return get_system_info(thread, arg0);
}

std::uint32_t Sleep(ThreadCtx& thread, std::uint32_t arg0) {
    (void)thread;
    sleep_host_ms(arg0);
    return 0u;
}

std::uint32_t SleepEx(ThreadCtx& thread, std::uint32_t arg0,
                      std::uint32_t arg1) {
    (void)thread;
    (void)arg1;
    sleep_host_ms(arg0);
    return 0u;
}

std::uint32_t GetComputerNameA(ThreadCtx& thread, std::uint32_t arg0,
                               std::uint32_t arg1) {
    return get_computer_name_a(thread, arg0, arg1);
}

std::uint32_t IsProcessorFeaturePresent(ThreadCtx& thread,
                                        std::uint32_t arg0) {
    (void)thread;
    (void)arg0;
    return 0u;
}

std::uint32_t IsDebuggerPresent(ThreadCtx& thread) {
    (void)thread;
    return 0u;
}

std::uint32_t MulDiv(ThreadCtx& thread, std::uint32_t arg0,
                     std::uint32_t arg1, std::uint32_t arg2) {
    (void)thread;
    const std::int32_t number = static_cast<std::int32_t>(arg0);
    const std::int32_t numerator = static_cast<std::int32_t>(arg1);
    const std::int32_t denominator = static_cast<std::int32_t>(arg2);
    if (denominator == 0) {
        return 0xFFFFFFFFu; // -1
    }
    const std::int64_t product =
        static_cast<std::int64_t>(number) *
        static_cast<std::int64_t>(numerator);
    const std::int64_t denominator64 = static_cast<std::int64_t>(denominator);
    std::int64_t result = product / denominator64;
    const std::int64_t remainder = product % denominator64;
    if (remainder != 0) {
        const std::int64_t abs_remainder =
            remainder < 0 ? -remainder : remainder;
        const std::int64_t abs_denominator =
            denominator64 < 0 ? -denominator64 : denominator64;
        if (2 * abs_remainder >= abs_denominator) {
            result += ((product < 0) == (denominator64 < 0)) ? 1 : -1;
        }
    }
    constexpr std::int64_t kInt32Min = -2147483647LL - 1LL;
    constexpr std::int64_t kInt32Max = 2147483647LL;
    if (result < kInt32Min || result > kInt32Max) {
        return 0xFFFFFFFFu; // -1
    }
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(result));
}

bool normalize_guest_path(std::string_view raw, std::string* relative,
                          bool allow_root) {
    return normalize_guest_path_impl(raw, relative, allow_root);
}

bool query_file_handle(ThreadCtx& thread, std::uint32_t handle,
                       BorrowedFileInfo* out) {
    if (out == nullptr || thread.process == nullptr) {
        return false;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(handle, HandleTag::File);
    if (!state || state->fp == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> lock(state->io_mutex);
    const std::int64_t current = tell_file(state->fp);
    if (current < 0) {
        return false;
    }
    std::uint64_t size = 0u;
    if (!stream_size(*state, &size)) {
        return false;
    }
    out->current_offset = static_cast<std::uint64_t>(current);
    out->file_size = size;
    out->readable = state->readable;
    return true;
}

bool read_file_handle_at(ThreadCtx& thread, std::uint32_t handle,
                         std::uint64_t offset, std::uint8_t* out,
                         std::size_t size, std::size_t* bytes_read) {
    if (bytes_read != nullptr) {
        *bytes_read = 0u;
    }
    if (thread.process == nullptr || (size > 0u && out == nullptr)) {
        return false;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(handle, HandleTag::File);
    if (!state || state->fp == nullptr || !state->readable) {
        return false;
    }
    if (offset > static_cast<std::uint64_t>(
                     std::numeric_limits<std::int64_t>::max())) {
        return false;
    }
    std::lock_guard<std::mutex> lock(state->io_mutex);
    if (seek_file(state->fp, static_cast<std::int64_t>(offset), SEEK_SET) !=
        0) {
        return false;
    }
    if (size == 0u) {
        return true;
    }
    const std::size_t got = std::fread(out, 1u, size, state->fp);
    if (got < size && std::ferror(state->fp) != 0) {
        return false;
    }
    if (bytes_read != nullptr) {
        *bytes_read = got;
    }
    return true;
}

bool read_file_handle(ThreadCtx& thread, std::uint32_t handle,
                      std::uint8_t* out, std::size_t size,
                      std::size_t* bytes_read) {
    if (bytes_read != nullptr) {
        *bytes_read = 0u;
    }
    if (thread.process == nullptr || (size > 0u && out == nullptr)) {
        return false;
    }
    const std::shared_ptr<FileState> state =
        thread.process->handles().lookup<FileState>(handle, HandleTag::File);
    if (!state || state->fp == nullptr || !state->readable) {
        return false;
    }
    if (size == 0u) {
        return true;
    }
    std::lock_guard<std::mutex> lock(state->io_mutex);
    const std::size_t got = std::fread(out, 1u, size, state->fp);
    if (got < size && std::ferror(state->fp) != 0) {
        return false;
    }
    if (bytes_read != nullptr) {
        *bytes_read = got;
    }
    return true;
}

} // namespace age::runtime::win32::kernel32
