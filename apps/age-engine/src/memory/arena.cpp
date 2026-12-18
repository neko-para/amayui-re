#include "memory/arena.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#if !defined(_WIN32_WINNT) || (_WIN32_WINNT < 0x0A00)
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_param.h>
#include <mach/vm_region.h>
#endif
#endif

namespace age::engine::mem {
namespace {

constexpr std::size_t kGuestPageCount =
    static_cast<std::size_t>(kGuestArenaSize / kGuestPageSize);

// Packed guest page word (design 04 §3.3: state/prot/flags/regionKind in one
// atomic uint32_t; a lock-free reader only needs this word).
constexpr std::uint32_t kStateShift = 0;
constexpr std::uint32_t kProtShift = 2;
constexpr std::uint32_t kGuardBit = 1u << 5;
constexpr std::uint32_t kImageCodeBit = 1u << 6;
constexpr std::uint32_t kRegionShift = 7;
constexpr std::uint32_t kStateMask = 0x3u << kStateShift;
constexpr std::uint32_t kProtMask = 0x7u << kProtShift;
constexpr std::uint32_t kRegionMask = 0xFu << kRegionShift;

std::uint32_t pack_page(PageState state, Prot prot, RegionKind region,
                        bool guard, bool image_code) noexcept {
    return (static_cast<std::uint32_t>(state) << kStateShift) |
           (static_cast<std::uint32_t>(prot) << kProtShift) |
           (guard ? kGuardBit : 0u) | (image_code ? kImageCodeBit : 0u) |
           ((static_cast<std::uint32_t>(region) & 0xFu) << kRegionShift);
}

PageInfo unpack_page(std::uint32_t word) noexcept {
    PageInfo info;
    info.state = static_cast<PageState>((word & kStateMask) >> kStateShift);
    info.prot = static_cast<Prot>((word & kProtMask) >> kProtShift);
    info.region =
        static_cast<RegionKind>((word & kRegionMask) >> kRegionShift);
    info.guard = (word & kGuardBit) != 0;
    info.image_code = (word & kImageCodeBit) != 0;
    return info;
}

constexpr std::uint32_t kFreePageWord =
    (static_cast<std::uint32_t>(PageState::Free) << kStateShift) |
    (static_cast<std::uint32_t>(Prot::NoAccess) << kProtShift) |
    ((static_cast<std::uint32_t>(RegionKind::Other) & 0xFu) << kRegionShift);

bool is_power_of_two(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

bool prot_is_valid(Prot prot) noexcept {
    switch (prot) {
        case Prot::NoAccess:
        case Prot::Read:
        case Prot::ReadWrite:
        case Prot::Execute:
        case Prot::ReadExecute:
        case Prot::ReadWriteExecute:
            return true;
    }
    return false;
}

enum class HostAccess : std::uint8_t { None, Read, ReadWrite };

HostAccess host_access_for(Prot prot) noexcept {
    switch (prot) {
        case Prot::NoAccess:
            return HostAccess::None;
        case Prot::Read:
            return HostAccess::Read;
        case Prot::ReadWrite:
            return HostAccess::ReadWrite;
        // The host never maps arena memory executable (design 04 §3.3);
        // execute-only guest pages expose no data access at host level.
        case Prot::Execute:
            return HostAccess::None;
        case Prot::ReadExecute:
            return HostAccess::Read;
        case Prot::ReadWriteExecute:
            return HostAccess::ReadWrite;
    }
    return HostAccess::None;
}

bool ranges_overlap(std::uint64_t a_begin, std::uint64_t a_end,
                    std::uint64_t b_begin, std::uint64_t b_end) noexcept {
    return a_begin < b_end && b_begin < a_end;
}

std::uint64_t align_up_checked(std::uint64_t value,
                               std::uint64_t alignment) noexcept {
    const std::uint64_t remainder = value % alignment;
    if (remainder == 0) return value;
    if (value > std::numeric_limits<std::uint64_t>::max() -
                    (alignment - remainder)) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return value + (alignment - remainder);
}

std::uint64_t align_down(std::uint64_t value,
                         std::uint64_t alignment) noexcept {
    return value - (value % alignment);
}

// ---------------------------------------------------------------------------
// Platform layer: only this part differs between Windows and macOS/POSIX.
// ---------------------------------------------------------------------------

void append_diag(std::string* diag, const char* text) {
    if (diag == nullptr) return;
    if (!diag->empty()) *diag += "; ";
    *diag += text;
}

void append_diag_hex(std::string* diag, const char* label,
                     std::uint64_t value) {
    if (diag == nullptr) return;
    if (!diag->empty()) *diag += "; ";
    *diag += label;
    *diag += "=0x";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llx",
                  static_cast<unsigned long long>(value));
    *diag += buf;
}

#if defined(_WIN32)

// VirtualAlloc2 is available on Win10 1803+; resolve it dynamically so the
// binary still starts on systems without the export (design 04 §3.1).
#if defined(_WIN32_WINNT) && (_WIN32_WINNT >= 0x0A00)
using VirtualAlloc2Fn = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG,
                                       MEM_EXTENDED_PARAMETER*, ULONG);

VirtualAlloc2Fn load_virtual_alloc2() noexcept {
    const wchar_t* const modules[] = {L"kernelbase.dll", L"kernel32.dll"};
    for (const wchar_t* module_name : modules) {
        HMODULE module = ::GetModuleHandleW(module_name);
        if (module == nullptr) continue;
        FARPROC proc = ::GetProcAddress(module, "VirtualAlloc2");
        if (proc != nullptr) {
            return reinterpret_cast<VirtualAlloc2Fn>(proc);
        }
    }
    return nullptr;
}
#endif

std::uint32_t platform_host_page_size(std::string* diag,
                                      std::uint32_t* out_error) noexcept {
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    if (info.dwPageSize == 0) {
        append_diag(diag, "GetSystemInfo returned dwPageSize=0");
        if (out_error != nullptr) *out_error = static_cast<std::uint32_t>(ERROR_INVALID_PARAMETER);
        return 0;
    }
    return static_cast<std::uint32_t>(info.dwPageSize);
}

void append_gap_candidates(std::uint64_t lo, std::uint64_t hi,
                           std::uint64_t alignment,
                           std::vector<std::uint64_t>* hints,
                           std::size_t max_total) {
    constexpr std::uint64_t kMinBase = kGuestArenaSize;
    constexpr std::size_t kMaxPerGap = 4;
    if (hints == nullptr || hints->size() >= max_total) return;
    lo = std::max(lo, kMinBase);
    if (lo >= hi) return;
    if (lo > std::numeric_limits<std::uint64_t>::max() - (alignment - 1)) {
        return;
    }
    std::uint64_t candidate = align_up_checked(lo, alignment);
    std::size_t added = 0;
    while (candidate <= hi && hi - candidate >= kGuestArenaSize &&
           added < kMaxPerGap && hints->size() < max_total) {
        hints->push_back(candidate);
        ++added;
        if (candidate > std::numeric_limits<std::uint64_t>::max() - alignment) {
            break;
        }
        candidate += alignment;
    }
}

void collect_candidates_windows(std::uint64_t alignment,
                                std::vector<std::uint64_t>* hints,
                                std::string* diag,
                                std::uint32_t* out_error) {
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    const std::uint64_t low =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(
            info.lpMinimumApplicationAddress));
    const std::uint64_t high =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(
            info.lpMaximumApplicationAddress));
    constexpr std::size_t kMaxCandidates = 64;

    std::uint64_t cursor = low;
    while (cursor < high && hints->size() < kMaxCandidates) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (::VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &mbi,
                           sizeof(mbi)) == 0) {
            const DWORD error = ::GetLastError();
            if (out_error != nullptr) {
                *out_error = static_cast<std::uint32_t>(error);
            }
            append_diag(diag, "VirtualQuery failed");
            if (diag != nullptr) {
                *diag += " (GetLastError=" + std::to_string(error) + ")";
            }
            break;
        }
        const std::uint64_t region_begin =
            static_cast<std::uint64_t>(
                reinterpret_cast<std::uintptr_t>(mbi.BaseAddress));
        const std::uint64_t region_end =
            region_begin + static_cast<std::uint64_t>(mbi.RegionSize);
        if (mbi.State == MEM_FREE) {
            append_gap_candidates(region_begin, std::min(region_end, high),
                                  alignment, hints, kMaxCandidates);
        }
        if (region_end <= cursor) break;
        cursor = region_end;
    }
}

bool platform_reserve_arena(std::uint64_t alignment, void** out_base,
                            std::string* diag,
                            std::uint32_t* out_error) noexcept {
    if (out_base == nullptr) return false;
    *out_base = nullptr;
    if (out_error != nullptr) *out_error = 0;

    // Preferred: VirtualAlloc2 with a 4 GiB address-requirement alignment.
#if defined(_WIN32_WINNT) && (_WIN32_WINNT >= 0x0A00)
    if (VirtualAlloc2Fn fn = load_virtual_alloc2(); fn != nullptr) {
        MEM_ADDRESS_REQUIREMENTS requirements{};
        requirements.Alignment = static_cast<SIZE_T>(alignment);
        MEM_EXTENDED_PARAMETER parameter{};
        parameter.Type = MemExtendedParameterAddressRequirements;
        parameter.Pointer = &requirements;
        ::SetLastError(0);
        PVOID base = fn(::GetCurrentProcess(), nullptr,
                        static_cast<SIZE_T>(kGuestArenaSize), MEM_RESERVE,
                        PAGE_NOACCESS, &parameter, 1);
        if (base != nullptr) {
            const std::uint64_t address =
                static_cast<std::uint64_t>(
                    reinterpret_cast<std::uintptr_t>(base));
            if (address >= kGuestArenaSize &&
                (address % alignment) == 0) {
                *out_base = base;
                return true;
            }
            append_diag_hex(diag, "VirtualAlloc2 returned unaligned base",
                            address);
            ::VirtualFree(base, 0, MEM_RELEASE);
        } else {
            const DWORD error = ::GetLastError();
            append_diag(diag, "VirtualAlloc2 failed");
            if (diag != nullptr) {
                *diag += " (GetLastError=" + std::to_string(error) + ")";
            }
            if (out_error != nullptr) {
                *out_error = static_cast<std::uint32_t>(error);
            }
        }
    } else {
        append_diag(diag, "VirtualAlloc2 unavailable");
    }
#endif

    // Fallback: scan free VM regions with VirtualQuery and try each aligned
    // 4 GiB candidate with VirtualAlloc(hint, MEM_RESERVE, PAGE_NOACCESS).
    try {
        std::vector<std::uint64_t> hints;
        collect_candidates_windows(alignment, &hints, diag, out_error);
        for (std::uint64_t hint : hints) {
            ::SetLastError(0);
            PVOID base = ::VirtualAlloc(
                reinterpret_cast<void*>(static_cast<std::uintptr_t>(hint)),
                static_cast<SIZE_T>(kGuestArenaSize), MEM_RESERVE,
                PAGE_NOACCESS);
            if (base == nullptr) {
                const DWORD error = ::GetLastError();
                append_diag_hex(diag, "VirtualAlloc hint failed", hint);
                if (diag != nullptr) {
                    *diag += " (GetLastError=" + std::to_string(error) + ")";
                }
                if (out_error != nullptr) {
                    *out_error = static_cast<std::uint32_t>(error);
                }
                continue;
            }
            const std::uint64_t address =
                static_cast<std::uint64_t>(
                    reinterpret_cast<std::uintptr_t>(base));
            if (address != hint || (address % alignment) != 0 ||
                address < kGuestArenaSize) {
                append_diag_hex(diag, "VirtualAlloc returned another base",
                                address);
                ::VirtualFree(base, 0, MEM_RELEASE);
                continue;
            }
            *out_base = base;
            return true;
        }
    } catch (const std::bad_alloc&) {
        append_diag(diag, "out of memory while collecting candidates");
    }
    return false;
}

void platform_release_arena(void* base, std::uint64_t /*size*/) noexcept {
    if (base != nullptr) ::VirtualFree(base, 0, MEM_RELEASE);
}

bool platform_prepare_writable(std::uintptr_t base, std::uint64_t offset,
                               std::uint64_t size, std::string* diag,
                               std::uint32_t* out_error) noexcept {
    void* address = reinterpret_cast<std::uint8_t*>(base) + offset;
    ::SetLastError(0);
    void* result = ::VirtualAlloc(address, static_cast<SIZE_T>(size),
                                  MEM_COMMIT, PAGE_READWRITE);
    if (result == nullptr) {
        const DWORD error = ::GetLastError();
        append_diag(diag, "VirtualAlloc(MEM_COMMIT) failed");
        if (diag != nullptr) {
            *diag += " (GetLastError=" + std::to_string(error) + ")";
        }
        if (out_error != nullptr) {
            *out_error = static_cast<std::uint32_t>(error);
        }
        return false;
    }
    return true;
}

bool platform_set_access(std::uintptr_t base, std::uint64_t offset,
                         std::uint64_t size, HostAccess access,
                         std::string* diag,
                         std::uint32_t* out_error) noexcept {
    DWORD protection = PAGE_NOACCESS;
    switch (access) {
        case HostAccess::None:
            protection = PAGE_NOACCESS;
            break;
        case HostAccess::Read:
            protection = PAGE_READONLY;
            break;
        case HostAccess::ReadWrite:
            protection = PAGE_READWRITE;
            break;
    }
    void* address = reinterpret_cast<std::uint8_t*>(base) + offset;
    DWORD old_protection = 0;
    ::SetLastError(0);
    if (!::VirtualProtect(address, static_cast<SIZE_T>(size), protection,
                          &old_protection)) {
        const DWORD error = ::GetLastError();
        append_diag(diag, "VirtualProtect failed");
        if (diag != nullptr) {
            *diag += " (GetLastError=" + std::to_string(error) + ")";
        }
        if (out_error != nullptr) {
            *out_error = static_cast<std::uint32_t>(error);
        }
        return false;
    }
    return true;
}

bool platform_discard_host(std::uintptr_t base, std::uint64_t offset,
                           std::uint64_t size, std::string* diag,
                           std::uint32_t* out_error) noexcept {
    void* address = reinterpret_cast<std::uint8_t*>(base) + offset;
    // A host page may already be reserved (for example after an earlier
    // decommit of an edge page); MEM_DECOMMIT on reserved pages is not
    // guaranteed, so only decommit host pages currently committed.
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(address, &mbi, sizeof(mbi)) == 0) {
        const DWORD error = ::GetLastError();
        append_diag(diag, "VirtualQuery failed");
        if (diag != nullptr) {
            *diag += " (GetLastError=" + std::to_string(error) + ")";
        }
        if (out_error != nullptr) {
            *out_error = static_cast<std::uint32_t>(error);
        }
        return false;
    }
    if (mbi.State == MEM_RESERVE) return true;
    ::SetLastError(0);
    if (!::VirtualFree(address, static_cast<SIZE_T>(size), MEM_DECOMMIT)) {
        const DWORD error = ::GetLastError();
        append_diag(diag, "VirtualFree(MEM_DECOMMIT) failed");
        if (diag != nullptr) {
            *diag += " (GetLastError=" + std::to_string(error) + ")";
        }
        if (out_error != nullptr) {
            *out_error = static_cast<std::uint32_t>(error);
        }
        return false;
    }
    return true;
}

#else  // POSIX

std::uint32_t platform_host_page_size(std::string* diag,
                                      std::uint32_t* out_error) noexcept {
    errno = 0;
    const long page_size = ::sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        const int saved_errno = errno;
        append_diag(diag, "sysconf(_SC_PAGESIZE) failed");
        if (out_error != nullptr) {
            *out_error = static_cast<std::uint32_t>(saved_errno);
        }
        return 0;
    }
    return static_cast<std::uint32_t>(page_size);
}

void append_gap_candidates(std::uint64_t lo, std::uint64_t hi,
                           std::uint64_t alignment,
                           std::vector<std::uint64_t>* hints,
                           std::size_t max_total) {
    constexpr std::uint64_t kMinBase = kGuestArenaSize;
    constexpr std::size_t kMaxPerGap = 4;
    if (hints == nullptr || hints->size() >= max_total) return;
    lo = std::max(lo, kMinBase);
    if (lo >= hi) return;
    if (lo > std::numeric_limits<std::uint64_t>::max() - (alignment - 1)) {
        return;
    }
    std::uint64_t candidate = align_up_checked(lo, alignment);
    std::size_t added = 0;
    while (candidate <= hi && hi - candidate >= kGuestArenaSize &&
           added < kMaxPerGap && hints->size() < max_total) {
        hints->push_back(candidate);
        ++added;
        if (candidate > std::numeric_limits<std::uint64_t>::max() - alignment) {
            break;
        }
        candidate += alignment;
    }
}

#if defined(__APPLE__)
void collect_candidates_macos(std::uint64_t alignment,
                              std::vector<std::uint64_t>* hints,
                              std::string* diag) {
    constexpr std::size_t kMaxCandidates = 64;
    const std::uint64_t max_address =
        static_cast<std::uint64_t>(MACH_VM_MAX_ADDRESS);
    mach_vm_address_t cursor = 0;
    std::uint64_t previous_end = 0;

    while (hints->size() < kMaxCandidates) {
        mach_vm_address_t region_address = cursor;
        mach_vm_size_t region_size = 0;
        vm_region_basic_info_data_64_t info{};
        mach_msg_type_number_t info_count = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t object_name = MACH_PORT_NULL;
        const kern_return_t result = ::mach_vm_region(
            ::mach_task_self(), &region_address, &region_size,
            VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&info),
            &info_count, &object_name);
        if (result == KERN_INVALID_ADDRESS) break;
        if (result != KERN_SUCCESS) {
            if (diag != nullptr) {
                *diag += "; mach_vm_region failed with kern_return=" +
                         std::to_string(static_cast<int>(result));
            }
            break;
        }
        if (object_name != MACH_PORT_NULL) {
            ::mach_port_deallocate(::mach_task_self(), object_name);
        }
        const std::uint64_t address =
            static_cast<std::uint64_t>(region_address);
        const std::uint64_t size = static_cast<std::uint64_t>(region_size);
        if (size == 0) break;
        if (address > previous_end) {
            append_gap_candidates(previous_end, address, alignment, hints,
                                  kMaxCandidates);
        }
        const std::uint64_t end = address + size;
        if (end < address) break;
        previous_end = std::max(previous_end, end);
        if (address > std::numeric_limits<std::uint64_t>::max() - size) break;
        cursor = region_address + region_size;
    }

    if (previous_end < max_address && hints->size() < kMaxCandidates) {
        append_gap_candidates(previous_end, max_address, alignment, hints,
                              kMaxCandidates);
    }
    if (hints->empty()) {
        append_diag(diag, "no 4 GiB-aligned free gap found in the host VM map");
    }
}
#endif

void collect_candidates(std::uint64_t alignment,
                        std::vector<std::uint64_t>* hints,
                        std::string* diag) {
#if defined(__APPLE__)
    collect_candidates_macos(alignment, hints, diag);
#else
    (void)alignment;
    (void)hints;
    append_diag(diag,
                "S1 candidate search is implemented for macOS mach_vm_region "
                "and Windows only");
#endif
}

bool platform_reserve_arena(std::uint64_t alignment, void** out_base,
                            std::string* diag,
                            std::uint32_t* out_error) noexcept {
    if (out_base == nullptr) return false;
    *out_base = nullptr;
    if (out_error != nullptr) *out_error = 0;
    try {
        std::vector<std::uint64_t> hints;
        collect_candidates(alignment, &hints, diag);
        int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(MAP_NORESERVE)
        flags |= MAP_NORESERVE;
#endif
        for (std::uint64_t hint : hints) {
            errno = 0;
            void* base = ::mmap(
                reinterpret_cast<void*>(static_cast<std::uintptr_t>(hint)),
                static_cast<std::size_t>(kGuestArenaSize), PROT_NONE, flags,
                -1, 0);
            if (base == MAP_FAILED) {
                const int saved_errno = errno;
                append_diag_hex(diag, "mmap hint failed", hint);
                if (diag != nullptr) {
                    *diag += " (errno=" + std::to_string(saved_errno) + " " +
                             std::strerror(saved_errno) + ")";
                }
                if (out_error != nullptr) {
                    *out_error = static_cast<std::uint32_t>(saved_errno);
                }
                continue;
            }
            const std::uint64_t address =
                static_cast<std::uint64_t>(
                    reinterpret_cast<std::uintptr_t>(base));
            if (address != hint || (address % alignment) != 0 ||
                address < kGuestArenaSize) {
                append_diag_hex(diag, "mmap returned another base", address);
                ::munmap(base, static_cast<std::size_t>(kGuestArenaSize));
                continue;
            }
            *out_base = base;
            return true;
        }
    } catch (const std::bad_alloc&) {
        append_diag(diag, "out of memory while collecting candidates");
    }
    return false;
}

void platform_release_arena(void* base, std::uint64_t size) noexcept {
    if (base != nullptr) {
        ::munmap(base, static_cast<std::size_t>(size));
    }
}

bool platform_prepare_writable(std::uintptr_t base, std::uint64_t offset,
                               std::uint64_t size, std::string* diag,
                               std::uint32_t* out_error) noexcept {
    void* address = reinterpret_cast<std::uint8_t*>(base) + offset;
    errno = 0;
    if (::mprotect(address, static_cast<std::size_t>(size),
                   PROT_READ | PROT_WRITE) != 0) {
        const int saved_errno = errno;
        append_diag(diag, "mprotect(RW) failed");
        if (out_error != nullptr) {
            *out_error = static_cast<std::uint32_t>(saved_errno);
        }
        return false;
    }
    return true;
}

bool platform_set_access(std::uintptr_t base, std::uint64_t offset,
                         std::uint64_t size, HostAccess access,
                         std::string* diag,
                         std::uint32_t* out_error) noexcept {
    int protection = PROT_NONE;
    switch (access) {
        case HostAccess::None:
            protection = PROT_NONE;
            break;
        case HostAccess::Read:
            protection = PROT_READ;
            break;
        case HostAccess::ReadWrite:
            protection = PROT_READ | PROT_WRITE;
            break;
    }
    void* address = reinterpret_cast<std::uint8_t*>(base) + offset;
    errno = 0;
    if (::mprotect(address, static_cast<std::size_t>(size), protection) != 0) {
        const int saved_errno = errno;
        append_diag(diag, "mprotect failed");
        if (out_error != nullptr) {
            *out_error = static_cast<std::uint32_t>(saved_errno);
        }
        return false;
    }
    return true;
}

bool platform_discard_host(std::uintptr_t base, std::uint64_t offset,
                           std::uint64_t size, std::string* diag,
                           std::uint32_t* out_error) noexcept {
    void* address = reinterpret_cast<std::uint8_t*>(base) + offset;
#if defined(MADV_DONTNEED)
    (void)::madvise(address, static_cast<std::size_t>(size), MADV_DONTNEED);
#endif
    errno = 0;
    if (::mprotect(address, static_cast<std::size_t>(size), PROT_NONE) != 0) {
        const int saved_errno = errno;
        append_diag(diag, "mprotect(PROT_NONE) failed");
        if (out_error != nullptr) {
            *out_error = static_cast<std::uint32_t>(saved_errno);
        }
        return false;
    }
    return true;
}

#endif  // _WIN32

// ---------------------------------------------------------------------------
// Page table helpers
// ---------------------------------------------------------------------------

// Recompute the coarse host protection for one host page.
//
// S1 ruling: a host page gets a real mprotect/VirtualProtect only when all
// *committed* guest pages in that host page have the same Prot. Uncommitted
// guest pages do not participate, so a Read-only committed page is not widened
// to host RW merely because a neighbouring guest page is still uncommitted.
// Mixed committed protections leave the host page RW. Full checked helpers
// still reject by guest 4 KiB page state; Stage0 accepts this host-page
// coarsening (design 04 §3.3 / A19).
// Returns true when the host page has at least one committed guest page.
bool host_access_for_host_page(
    const std::atomic<std::uint32_t>* pages, std::uint64_t host_page_index,
    std::uint64_t guest_pages_per_host, HostAccess* out_access) noexcept {
    if (pages == nullptr || out_access == nullptr) return false;
    bool has_committed = false;
    bool mixed = false;
    Prot common = Prot::NoAccess;
    const std::uint64_t first_guest_page = host_page_index * guest_pages_per_host;
    for (std::uint64_t i = 0; i < guest_pages_per_host; ++i) {
        const std::uint64_t page_index = first_guest_page + i;
        if (page_index >= kGuestPageCount) break;
        const std::uint32_t word =
            pages[page_index].load(std::memory_order_relaxed);
        const PageInfo info = unpack_page(word);
        if (info.state != PageState::Committed) continue;
        if (!has_committed) {
            common = info.prot;
            has_committed = true;
        } else if (common != info.prot) {
            mixed = true;
        }
    }
    if (!has_committed) return false;
    // Mixed guest protections: keep the host page RW rather than manufacture a
    // false fault for a neighbouring guest page (design 04 §3.3).
    *out_access = mixed ? HostAccess::ReadWrite : host_access_for(common);
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Arena
// ---------------------------------------------------------------------------

Arena::~Arena() {
    if (base_ != 0) {
        platform_release_arena(reinterpret_cast<void*>(base_),
                               kGuestArenaSize);
        base_ = 0;
    }
}

Result Arena::fail(ArenaError error) const noexcept {
    return Result{false, static_cast<std::uint32_t>(error)};
}

Result Arena::init(const ArenaConfig& cfg, std::string* err) {
    if (err != nullptr) err->clear();
    if (base_ != 0) {
        if (err != nullptr) *err = "Arena::init called while already initialized";
        return fail(ArenaError::AlreadyInitialized);
    }
    if (cfg.alignment != kGuestArenaSize) {
        if (err != nullptr) {
            *err = "ArenaConfig.alignment must be exactly 4 GiB (design 04 §3.1)";
        }
        return fail(ArenaError::InvalidArgument);
    }
    if (cfg.user_base < kUserBase || cfg.user_limit > kUserLimit ||
        cfg.user_base >= cfg.user_limit ||
        (cfg.user_base % kGuestPageSize) != 0 ||
        (cfg.user_limit % kGuestPageSize) != 0) {
        if (err != nullptr) {
            *err = "ArenaConfig user domain must be a page-aligned subrange of "
                   "[0x00010000, 0x80000000)";
        }
        return fail(ArenaError::InvalidArgument);
    }

    std::string diag;
    std::uint32_t platform_error = 0;
    const std::uint32_t host_page_size =
        platform_host_page_size(&diag, &platform_error);
    if (host_page_size == 0) {
        if (err != nullptr) *err = diag;
        return Result{false, platform_error != 0
                                 ? platform_error
                                 : static_cast<std::uint32_t>(
                                       ArenaError::HostPageGranularity)};
    }
    if (host_page_size < kGuestPageSize ||
        !is_power_of_two(host_page_size) ||
        (host_page_size % kGuestPageSize) != 0) {
        if (err != nullptr) {
            *err = "host page size must be a power of two multiple of the "
                   "guest 4 KiB page (got " +
                   std::to_string(host_page_size) + " bytes)";
        }
        return fail(ArenaError::HostPageGranularity);
    }

    std::unique_ptr<std::atomic<std::uint32_t>[]> pages(
        new (std::nothrow) std::atomic<std::uint32_t>[kGuestPageCount]);
    if (!pages) {
        if (err != nullptr) *err = "failed to allocate the guest page table";
        return fail(ArenaError::OutOfMemory);
    }
    for (std::size_t i = 0; i < kGuestPageCount; ++i) {
        pages[i].store(kFreePageWord, std::memory_order_relaxed);
    }

    void* base = nullptr;
    try {
        if (!platform_reserve_arena(cfg.alignment, &base, &diag,
                                    &platform_error)) {
            if (err != nullptr) {
                *err = "failed to reserve a 4 GiB-aligned 4 GiB arena: " + diag;
            }
            return Result{
                false, platform_error != 0
                           ? platform_error
                           : static_cast<std::uint32_t>(
                                 ArenaError::NoAlignedBase)};
        }
    } catch (const std::bad_alloc&) {
        if (err != nullptr) *err = "out of memory during arena reservation";
        return fail(ArenaError::OutOfMemory);
    }

    const std::uintptr_t address =
        reinterpret_cast<std::uintptr_t>(base);
    if (address < kGuestArenaSize ||
        (address % kGuestArenaSize) != 0) {
        platform_release_arena(base, kGuestArenaSize);
        if (err != nullptr) *err = "reserved arena base failed the 4 GiB checks";
        return fail(ArenaError::NoAlignedBase);
    }

    base_ = address;
    user_base_ = cfg.user_base;
    user_limit_ = cfg.user_limit;
    host_page_size_ = host_page_size;
    pages_ = std::move(pages);
    if (err != nullptr) err->clear();
    return Result{true, 0};
}

std::uintptr_t Arena::base() const noexcept { return base_; }

std::uint8_t* Arena::host(std::uint32_t ea) const noexcept {
    if (base_ == 0) return nullptr;
    return reinterpret_cast<std::uint8_t*>(base_) +
           static_cast<std::uintptr_t>(ea);
}

bool Arena::containsHost(std::uintptr_t host_addr) const noexcept {
    if (base_ == 0) return false;
    return host_addr >= base_ &&
           (host_addr - base_) < static_cast<std::uintptr_t>(kGuestArenaSize);
}

Result Arena::guestOf(const void* host_ptr, std::uint32_t* out) const noexcept {
    if (out == nullptr) return fail(ArenaError::InvalidArgument);
    if (base_ == 0) return fail(ArenaError::NotInitialized);
    const std::uintptr_t address =
        reinterpret_cast<std::uintptr_t>(host_ptr);
    if (!containsHost(address)) return fail(ArenaError::OutOfRange);
    *out = static_cast<std::uint32_t>(address - base_);
    return Result{true, 0};
}

PageInfo Arena::pageInfoAtGuestPage(std::uint64_t page_index) const noexcept {
    if (!pages_ || page_index >= kGuestPageCount) return PageInfo{};
    return unpack_page(pages_[page_index].load(std::memory_order_relaxed));
}

PageInfo Arena::page(std::uint32_t ea) const noexcept {
    return pageInfoAtGuestPage(static_cast<std::uint64_t>(ea) / kGuestPageSize);
}

Result Arena::reserveRegion(const ReserveRequest& req,
                            std::uint32_t* base_out) {
    if (base_out != nullptr) *base_out = 0;
    if (base_ == 0) return fail(ArenaError::NotInitialized);
    if (req.size == 0 || !is_power_of_two(req.align)) {
        return fail(ArenaError::InvalidArgument);
    }
    const std::uint64_t alignment =
        std::max<std::uint64_t>(req.align, kGuestPageSize);
    if (!is_power_of_two(alignment)) {
        return fail(ArenaError::InvalidArgument);
    }
    if (req.size >
        std::numeric_limits<std::uint64_t>::max() - (kGuestPageSize - 1)) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t size =
        align_up_checked(req.size, kGuestPageSize);
    if (size == 0 || size > kGuestArenaSize) {
        return fail(ArenaError::OutOfRange);
    }

    try {
        std::lock_guard<std::mutex> lock(state_mutex_);
        std::uint64_t chosen = 0;

        if (req.fixed) {
            const std::uint64_t fixed_base = req.fixedBase;
            if (fixed_base < user_base_ || fixed_base > user_limit_ ||
                (fixed_base % alignment) != 0 ||
                size > static_cast<std::uint64_t>(user_limit_) - fixed_base) {
                return fail(ArenaError::OutOfRange);
            }
            for (const auto& entry : regions_) {
                const Region& region = entry.second;
                if (ranges_overlap(fixed_base, fixed_base + size,
                                   region.begin, region.end)) {
                    return fail(ArenaError::RegionOverlap);
                }
            }
            for (const ValueRange& range : value_ranges_) {
                if (ranges_overlap(fixed_base, fixed_base + size,
                                   range.begin, range.end)) {
                    return fail(ArenaError::RegionOverlap);
                }
            }
            chosen = fixed_base;
        } else {
            std::vector<std::pair<std::uint64_t, std::uint64_t>> used;
            used.reserve(regions_.size() + value_ranges_.size());
            for (const auto& entry : regions_) {
                const Region& region = entry.second;
                used.emplace_back(region.begin, region.end);
            }
            for (const ValueRange& range : value_ranges_) {
                used.emplace_back(range.begin, range.end);
            }
            std::sort(used.begin(), used.end());

            const std::uint64_t user_begin = user_base_;
            const std::uint64_t user_end = user_limit_;
            bool found = false;

            if (req.preferHigh) {
                std::uint64_t cursor = user_end;
                auto try_fit = [&](std::uint64_t gap_begin,
                                   std::uint64_t gap_end) {
                    if (gap_end <= gap_begin ||
                        gap_end - gap_begin < size) {
                        return false;
                    }
                    const std::uint64_t candidate =
                        align_down(gap_end - size, alignment);
                    if (candidate < gap_begin) return false;
                    chosen = candidate;
                    return true;
                };
                for (auto it = used.rbegin(); it != used.rend(); ++it) {
                    if (it->second <= user_begin) continue;
                    const std::uint64_t block_begin =
                        std::max<std::uint64_t>(it->first, user_begin);
                    const std::uint64_t block_end =
                        std::min<std::uint64_t>(it->second, user_end);
                    if (block_end > cursor) continue;
                    if (cursor > block_end &&
                        try_fit(std::max(block_end, user_begin), cursor)) {
                        found = true;
                        break;
                    }
                    if (block_begin < cursor) {
                        cursor = std::max(block_begin, user_begin);
                    }
                    if (cursor <= user_begin) break;
                }
                if (!found && cursor > user_begin &&
                    try_fit(user_begin, cursor)) {
                    found = true;
                }
            } else {
                std::uint64_t cursor = user_begin;
                auto try_fit = [&](std::uint64_t gap_begin,
                                   std::uint64_t gap_end) {
                    if (gap_end <= gap_begin ||
                        gap_end - gap_begin < size) {
                        return false;
                    }
                    const std::uint64_t candidate =
                        align_up_checked(gap_begin, alignment);
                    if (candidate > gap_end || gap_end - candidate < size) {
                        return false;
                    }
                    chosen = candidate;
                    return true;
                };
                for (const auto& block : used) {
                    if (block.second <= user_begin) continue;
                    const std::uint64_t block_begin =
                        std::max<std::uint64_t>(block.first, user_begin);
                    const std::uint64_t block_end =
                        std::min<std::uint64_t>(block.second, user_end);
                    if (block_begin > cursor &&
                        try_fit(cursor, std::min(block_begin, user_end))) {
                        found = true;
                        break;
                    }
                    cursor = std::max(cursor, block_end);
                    if (cursor >= user_end) break;
                }
                if (!found && cursor < user_end &&
                    try_fit(cursor, user_end)) {
                    found = true;
                }
            }
            if (!found) return fail(ArenaError::NoSpace);
        }

        Region region;
        region.begin = static_cast<std::uint32_t>(chosen);
        region.end = static_cast<std::uint32_t>(chosen + size);
        region.kind = req.kind;
        region.name = nullptr;
        regions_.emplace(region.begin, region);

        const bool guard = req.kind == RegionKind::StackGuard;
        const std::uint64_t first_page = chosen / kGuestPageSize;
        const std::uint64_t last_page = (chosen + size) / kGuestPageSize;
        for (std::uint64_t page_index = first_page; page_index < last_page;
             ++page_index) {
            pages_[page_index].store(
                pack_page(PageState::Reserved, Prot::NoAccess, req.kind,
                          guard, false),
                std::memory_order_release);
        }
        if (base_out != nullptr) {
            *base_out = static_cast<std::uint32_t>(chosen);
        }
        return Result{true, 0};
    } catch (const std::bad_alloc&) {
        return fail(ArenaError::OutOfMemory);
    }
}

Result Arena::reserveStack(const StackRequest& req, StackRegion* out) {
    if (out != nullptr) *out = StackRegion{};
    if (base_ == 0) return fail(ArenaError::NotInitialized);
    if (out == nullptr) return fail(ArenaError::InvalidArgument);
    if (req.usable_bytes == 0 || req.guard_bytes == 0 || req.align == 0 ||
        !is_power_of_two(req.align)) {
        return fail(ArenaError::InvalidArgument);
    }
    // The caller (05) selects sizes; 04 only accepts page-valid values. The
    // usable area is guest-page-granular; the guard is host-page-granular and
    // at least one OS page (design 04 §4.2; design 05 §3.2).
    if ((req.usable_bytes % kGuestPageSize) != 0) {
        return fail(ArenaError::InvalidArgument);
    }
    if (req.guard_bytes < host_page_size_ ||
        (req.guard_bytes % host_page_size_) != 0) {
        return fail(ArenaError::InvalidArgument);
    }
    if (req.usable_bytes > kGuestArenaSize ||
        req.guard_bytes > kGuestArenaSize ||
        req.guard_bytes > kGuestArenaSize - req.usable_bytes) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t total = req.guard_bytes + req.usable_bytes;
    if (total == 0 || total > kGuestArenaSize) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t effective_align =
        std::max<std::uint64_t>(req.align, host_page_size_);
    if (!is_power_of_two(effective_align)) {
        return fail(ArenaError::InvalidArgument);
    }

    ReserveRequest stack_request;
    stack_request.size = total;
    stack_request.align = static_cast<std::uint32_t>(effective_align);
    stack_request.kind = RegionKind::Stack;
    stack_request.fixed = false;
    stack_request.preferHigh = true;
    std::uint32_t base = 0;
    Result result = reserveRegion(stack_request, &base);
    if (!result.ok) return result;

    const std::uint64_t usable_low64 =
        static_cast<std::uint64_t>(base) + req.guard_bytes;
    const std::uint64_t top64 =
        static_cast<std::uint64_t>(base) + total;
    if (usable_low64 > std::numeric_limits<std::uint32_t>::max() ||
        top64 > std::numeric_limits<std::uint32_t>::max()) {
        releaseRegion(base);
        return fail(ArenaError::OutOfRange);
    }
    const std::uint32_t usable_low =
        static_cast<std::uint32_t>(usable_low64);
    const std::uint32_t top = static_cast<std::uint32_t>(top64);

    result = splitStackRegions(base, req.guard_bytes, req.usable_bytes);
    if (!result.ok) {
        releaseRegion(base);
        return result;
    }

    auto rollback = [&]() {
        // Both region records now exist. Rollback is best-effort; the error
        // returned to the caller is the original platform/validation error.
        releaseRegion(base);
        releaseRegion(usable_low);
    };

    // The arena reservation starts PROT_NONE, but an unrelated partial
    // release can leave a free host page accessible. Force the guard's host
    // pages to be really NOACCESS: temporarily commit the guard pages as
    // NoAccess (host page becomes PROT_NONE), then decommit them so the
    // final page state is Reserved + NoAccess + guard flag (design 04 §3.3,
    // §3.9; design 05 §3.2).
    result = commit(base, req.guard_bytes, Prot::NoAccess, false);
    if (result.ok) result = decommit(base, req.guard_bytes);
    if (!result.ok) {
        rollback();
        return result;
    }

    result = commit(usable_low, req.usable_bytes, Prot::ReadWrite, true);
    if (!result.ok) {
        rollback();
        return result;
    }

    StackRegion region;
    region.base = base;
    region.guard_base = base;
    region.usable_low = usable_low;
    region.top = top;
    region.usable_bytes = req.usable_bytes;
    region.guard_bytes = req.guard_bytes;
    region.host_base = reinterpret_cast<std::uintptr_t>(host(base));
    region.host_top = reinterpret_cast<std::uintptr_t>(host(top));
    *out = region;
    return Result{true, 0};
}

Result Arena::releaseStack(const StackRegion& region) {
    if (base_ == 0) return fail(ArenaError::NotInitialized);
    if (region.base == 0 || region.guard_base != region.base ||
        region.guard_bytes == 0 || region.usable_bytes == 0 ||
        region.usable_low <= region.base ||
        region.top <= region.usable_low) {
        return fail(ArenaError::InvalidArgument);
    }
    if (region.guard_bytes > kGuestArenaSize ||
        region.usable_bytes > kGuestArenaSize ||
        region.guard_bytes > kGuestArenaSize - region.usable_bytes) {
        return fail(ArenaError::InvalidArgument);
    }
    const std::uint64_t guard_end =
        static_cast<std::uint64_t>(region.base) + region.guard_bytes;
    const std::uint64_t top64 = guard_end + region.usable_bytes;
    if (guard_end > kGuestArenaSize || top64 > kGuestArenaSize ||
        guard_end != region.usable_low || top64 != region.top) {
        return fail(ArenaError::InvalidArgument);
    }
    if (region.host_base !=
            reinterpret_cast<std::uintptr_t>(host(region.base)) ||
        region.host_top !=
            reinterpret_cast<std::uintptr_t>(host(region.top))) {
        return fail(ArenaError::InvalidArgument);
    }
    Region guard;
    if (!snapshotRegion(region.base, &guard) ||
        guard.kind != RegionKind::StackGuard ||
        guard.begin != region.base || guard.end != region.usable_low) {
        return fail(ArenaError::RegionNotFound);
    }
    Region usable;
    if (!snapshotRegion(region.usable_low, &usable) ||
        usable.kind != RegionKind::Stack ||
        usable.begin != region.usable_low || usable.end != region.top) {
        return fail(ArenaError::RegionNotFound);
    }
    Result result = releaseRegion(region.base);
    if (!result.ok) return result;
    return releaseRegion(region.usable_low);
}

Result Arena::splitStackRegions(std::uint32_t base,
                                std::uint64_t guard_bytes,
                                std::uint64_t usable_bytes) {
    if (guard_bytes == 0 || usable_bytes == 0) {
        return fail(ArenaError::InvalidArgument);
    }
    const std::uint64_t usable_low64 =
        static_cast<std::uint64_t>(base) + guard_bytes;
    const std::uint64_t top64 = usable_low64 + usable_bytes;
    if (usable_low64 > std::numeric_limits<std::uint32_t>::max() ||
        top64 > std::numeric_limits<std::uint32_t>::max()) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint32_t usable_low =
        static_cast<std::uint32_t>(usable_low64);
    const std::uint32_t top = static_cast<std::uint32_t>(top64);

    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = regions_.find(base);
    if (it == regions_.end()) return fail(ArenaError::RegionNotFound);
    const Region whole = it->second;
    if (whole.kind != RegionKind::Stack || whole.begin != base ||
        whole.end != top) {
        return fail(ArenaError::InvalidArgument);
    }
    Region guard = whole;
    guard.end = usable_low;
    guard.kind = RegionKind::StackGuard;
    guard.name = nullptr;
    Region usable = whole;
    usable.begin = usable_low;
    usable.kind = RegionKind::Stack;
    usable.name = nullptr;

    bool inserted = false;
    try {
        auto inserted_result = regions_.emplace(usable_low, usable);
        inserted = inserted_result.second;
        if (!inserted) return fail(ArenaError::RegionOverlap);
        it->second = guard;
    } catch (const std::bad_alloc&) {
        if (inserted) regions_.erase(usable_low);
        return fail(ArenaError::OutOfMemory);
    }

    const std::uint64_t first_page =
        static_cast<std::uint64_t>(base) / kGuestPageSize;
    const std::uint64_t last_page =
        static_cast<std::uint64_t>(usable_low) / kGuestPageSize;
    for (std::uint64_t page_index = first_page; page_index < last_page;
         ++page_index) {
        const std::uint32_t old_word =
            pages_[page_index].load(std::memory_order_relaxed);
        const std::uint32_t new_word =
            (old_word & ~(kRegionMask | kGuardBit)) |
            ((static_cast<std::uint32_t>(RegionKind::StackGuard) & 0xFu)
             << kRegionShift) |
            kGuardBit;
        pages_[page_index].store(new_word, std::memory_order_release);
    }
    return Result{true, 0};
}

Result Arena::releaseRegion(std::uint32_t base) {
    if (base_ == 0) return fail(ArenaError::NotInitialized);
    try {
        std::lock_guard<std::mutex> lock(state_mutex_);
        auto it = regions_.find(base);
        if (it == regions_.end()) return fail(ArenaError::RegionNotFound);
        const Region region = it->second;
        const std::uint64_t begin = region.begin;
        const std::uint64_t end = region.end;
        const std::uint64_t host_page_size = host_page_size_;
        const std::uint64_t guest_pages_per_host =
            host_page_size / kGuestPageSize;
        const std::uint64_t first_host_page = begin / host_page_size;
        const std::uint64_t last_host_page =
            (end + host_page_size - 1) / host_page_size;

        // Not atomic: if a later platform call fails, some pages/host
        // protections may already have been released. Return the real
        // platform error and keep the region record (see arena.h).
        for (std::uint64_t host_page = first_host_page;
             host_page < last_host_page; ++host_page) {
            const std::uint64_t host_begin = host_page * host_page_size;
            const std::uint64_t host_end =
                std::min(host_begin + host_page_size, kGuestArenaSize);
            const std::uint64_t clear_begin = std::max(begin, host_begin);
            const std::uint64_t clear_end = std::min(end, host_end);
            for (std::uint64_t page_index = clear_begin / kGuestPageSize;
                 page_index < clear_end / kGuestPageSize; ++page_index) {
                pages_[page_index].store(kFreePageWord,
                                         std::memory_order_release);
            }
            const bool fully_covered =
                begin <= host_begin && end >= host_end;
            if (fully_covered) {
                std::uint32_t error = 0;
                if (!platform_discard_host(base_, host_begin,
                                           host_end - host_begin, nullptr,
                                           &error)) {
                    return Result{false, error};
                }
            } else {
                HostAccess access = HostAccess::None;
                if (host_access_for_host_page(pages_.get(), host_page,
                                              guest_pages_per_host,
                                              &access)) {
                    std::uint32_t error = 0;
                    if (!platform_set_access(base_, host_begin,
                                             host_end - host_begin, access,
                                             nullptr, &error)) {
                        return Result{false, error};
                    }
                }
                // No committed guest page remains in this partially covered
                // host page: leave the host mapping as-is (edge page stays
                // host-readable; design 04 §3.3).
            }
        }
        regions_.erase(it);
        return Result{true, 0};
    } catch (const std::bad_alloc&) {
        return fail(ArenaError::OutOfMemory);
    }
}

const Region* Arena::regionOf(std::uint32_t ea) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = regions_.upper_bound(ea);
    if (it == regions_.begin()) return nullptr;
    --it;
    const Region& region = it->second;
    if (ea >= region.begin && ea < region.end) return &region;
    return nullptr;
}

bool Arena::snapshotRegion(std::uint32_t ea, Region* out) const {
    if (out == nullptr) return false;
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = regions_.upper_bound(ea);
    if (it == regions_.begin()) return false;
    --it;
    const Region& region = it->second;
    if (ea < region.begin || ea >= region.end) return false;
    *out = region;
    return true;
}

Result Arena::commit(std::uint32_t ea, std::uint64_t len, Prot prot,
                     bool zero_new) {
    if (base_ == 0) return fail(ArenaError::NotInitialized);
    if (len == 0 || !prot_is_valid(prot)) {
        return fail(ArenaError::InvalidArgument);
    }
    if (len > kGuestArenaSize - static_cast<std::uint64_t>(ea)) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t end_address = static_cast<std::uint64_t>(ea) + len;
    if (end_address > user_limit_) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t first_page =
        static_cast<std::uint64_t>(ea) / kGuestPageSize;
    const std::uint64_t last_page =
        (end_address + kGuestPageSize - 1) / kGuestPageSize;
    if (first_page < static_cast<std::uint64_t>(user_base_) / kGuestPageSize ||
        last_page > static_cast<std::uint64_t>(user_limit_) / kGuestPageSize) {
        return fail(ArenaError::OutOfRange);
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    for (std::uint64_t page_index = first_page; page_index < last_page;
         ++page_index) {
        const PageInfo info =
            unpack_page(pages_[page_index].load(std::memory_order_relaxed));
        if (info.state == PageState::Free) {
            return fail(ArenaError::NotReserved);
        }
    }

    const std::uint64_t host_page_size = host_page_size_;
    const std::uint64_t guest_pages_per_host =
        host_page_size / kGuestPageSize;
    const std::uint64_t first_host_page = first_page / guest_pages_per_host;
    const std::uint64_t last_host_page =
        (last_page + guest_pages_per_host - 1) / guest_pages_per_host;

    // Make host pages containing newly committed guest pages writable/committed
    // before zeroing those guest pages. Neighbouring committed guest pages are
    // never zeroed (design 04 §3.3).
    for (std::uint64_t host_page = first_host_page;
         host_page < last_host_page; ++host_page) {
        const std::uint64_t host_first_guest =
            host_page * guest_pages_per_host;
        const std::uint64_t host_last_guest = std::min(
            host_first_guest + guest_pages_per_host,
            static_cast<std::uint64_t>(kGuestPageCount));
        const std::uint64_t scan_begin = std::max(first_page, host_first_guest);
        const std::uint64_t scan_end = std::min(last_page, host_last_guest);
        bool has_new_page = false;
        for (std::uint64_t page_index = scan_begin; page_index < scan_end;
             ++page_index) {
            if (unpack_page(pages_[page_index].load(
                                std::memory_order_relaxed))
                    .state == PageState::Reserved) {
                has_new_page = true;
                break;
            }
        }
        if (!has_new_page) continue;
        const std::uint64_t host_begin = host_page * host_page_size;
        const std::uint64_t host_end =
            std::min(host_begin + host_page_size, kGuestArenaSize);
        std::uint32_t error = 0;
        if (!platform_prepare_writable(base_, host_begin,
                                       host_end - host_begin, nullptr,
                                       &error)) {
            return Result{false, error};
        }
    }

    if (zero_new) {
        for (std::uint64_t page_index = first_page; page_index < last_page;
             ++page_index) {
            const PageInfo info =
                unpack_page(pages_[page_index].load(
                    std::memory_order_relaxed));
            if (info.state != PageState::Reserved) continue;
            std::memset(reinterpret_cast<void*>(base_ +
                                                page_index * kGuestPageSize),
                        0, kGuestPageSize);
        }
    }

    for (std::uint64_t page_index = first_page; page_index < last_page;
         ++page_index) {
        const std::uint32_t old_word =
            pages_[page_index].load(std::memory_order_relaxed);
        const std::uint32_t new_word =
            (old_word & ~(kStateMask | kProtMask)) |
            (static_cast<std::uint32_t>(PageState::Committed) << kStateShift) |
            (static_cast<std::uint32_t>(prot) << kProtShift);
        pages_[page_index].store(new_word, std::memory_order_release);
    }

    for (std::uint64_t host_page = first_host_page;
         host_page < last_host_page; ++host_page) {
        HostAccess access = HostAccess::None;
        const bool has_committed = host_access_for_host_page(
            pages_.get(), host_page, guest_pages_per_host, &access);
        if (!has_committed) continue;
        const std::uint64_t host_begin = host_page * host_page_size;
        const std::uint64_t host_end =
            std::min(host_begin + host_page_size, kGuestArenaSize);
        std::uint32_t error = 0;
        if (!platform_set_access(base_, host_begin, host_end - host_begin,
                                 access, nullptr, &error)) {
            return Result{false, error};
        }
    }
    return Result{true, 0};
}

Result Arena::decommit(std::uint32_t ea, std::uint64_t len) {
    if (base_ == 0) return fail(ArenaError::NotInitialized);
    if (len == 0) return fail(ArenaError::InvalidArgument);
    if (len > kGuestArenaSize - static_cast<std::uint64_t>(ea)) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t end_address = static_cast<std::uint64_t>(ea) + len;
    if (end_address > user_limit_) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t first_page =
        static_cast<std::uint64_t>(ea) / kGuestPageSize;
    const std::uint64_t last_page =
        (end_address + kGuestPageSize - 1) / kGuestPageSize;
    if (first_page < static_cast<std::uint64_t>(user_base_) / kGuestPageSize ||
        last_page > static_cast<std::uint64_t>(user_limit_) / kGuestPageSize) {
        return fail(ArenaError::OutOfRange);
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    for (std::uint64_t page_index = first_page; page_index < last_page;
         ++page_index) {
        const PageInfo info =
            unpack_page(pages_[page_index].load(std::memory_order_relaxed));
        if (info.state == PageState::Free) {
            return fail(ArenaError::NotReserved);
        }
    }

    const std::uint64_t host_page_size = host_page_size_;
    const std::uint64_t guest_pages_per_host =
        host_page_size / kGuestPageSize;
    const std::uint64_t first_host_page = first_page / guest_pages_per_host;
    const std::uint64_t last_host_page =
        (last_page + guest_pages_per_host - 1) / guest_pages_per_host;

    for (std::uint64_t host_page = first_host_page;
         host_page < last_host_page; ++host_page) {
        const std::uint64_t host_first_guest =
            host_page * guest_pages_per_host;
        const std::uint64_t host_last_guest = std::min(
            host_first_guest + guest_pages_per_host,
            static_cast<std::uint64_t>(kGuestPageCount));
        const std::uint64_t clear_begin = std::max(first_page, host_first_guest);
        const std::uint64_t clear_end = std::min(last_page, host_last_guest);
        // Every requested page (Committed or already Reserved) returns to
        // Reserved with prot cleared; region/guard/image_code bits are kept.
        // This also clears a prot that a previous protect() wrote on a
        // Reserved page.
        for (std::uint64_t page_index = clear_begin; page_index < clear_end;
             ++page_index) {
            const std::uint32_t old_word =
                pages_[page_index].load(std::memory_order_relaxed);
            const std::uint32_t new_word =
                (old_word & ~(kStateMask | kProtMask)) |
                (static_cast<std::uint32_t>(PageState::Reserved)
                 << kStateShift);
            pages_[page_index].store(new_word, std::memory_order_release);
        }
        const bool fully_covered =
            first_page <= host_first_guest && last_page >= host_last_guest;
        const std::uint64_t host_begin = host_page * host_page_size;
        const std::uint64_t host_end =
            std::min(host_begin + host_page_size, kGuestArenaSize);
        if (fully_covered) {
            std::uint32_t error = 0;
            if (!platform_discard_host(base_, host_begin,
                                       host_end - host_begin, nullptr,
                                       &error)) {
                return Result{false, error};
            }
        } else {
            HostAccess access = HostAccess::None;
            if (host_access_for_host_page(pages_.get(), host_page,
                                          guest_pages_per_host, &access)) {
                std::uint32_t error = 0;
                if (!platform_set_access(base_, host_begin,
                                         host_end - host_begin, access, nullptr,
                                         &error)) {
                    return Result{false, error};
                }
            }
            // No committed guest page remains in this partially covered host
            // page: leave the host mapping as-is (edge page stays readable).
        }
    }
    return Result{true, 0};
}

Result Arena::protect(std::uint32_t ea, std::uint64_t len, Prot prot,
                      Prot* old_out) {
    if (base_ == 0) return fail(ArenaError::NotInitialized);
    if (len == 0 || !prot_is_valid(prot)) {
        return fail(ArenaError::InvalidArgument);
    }
    if (len > kGuestArenaSize - static_cast<std::uint64_t>(ea)) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t end_address = static_cast<std::uint64_t>(ea) + len;
    if (end_address > user_limit_) {
        return fail(ArenaError::OutOfRange);
    }
    const std::uint64_t first_page =
        static_cast<std::uint64_t>(ea) / kGuestPageSize;
    const std::uint64_t last_page =
        (end_address + kGuestPageSize - 1) / kGuestPageSize;
    if (first_page < static_cast<std::uint64_t>(user_base_) / kGuestPageSize ||
        last_page > static_cast<std::uint64_t>(user_limit_) / kGuestPageSize) {
        return fail(ArenaError::OutOfRange);
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    for (std::uint64_t page_index = first_page; page_index < last_page;
         ++page_index) {
        const PageInfo info =
            unpack_page(pages_[page_index].load(std::memory_order_relaxed));
        if (info.state == PageState::Free) {
            return fail(ArenaError::NotReserved);
        }
    }
    const Prot old_prot =
        unpack_page(pages_[first_page].load(std::memory_order_relaxed)).prot;

    for (std::uint64_t page_index = first_page; page_index < last_page;
         ++page_index) {
        const std::uint32_t old_word =
            pages_[page_index].load(std::memory_order_relaxed);
        const std::uint32_t new_word =
            (old_word & ~kProtMask) |
            (static_cast<std::uint32_t>(prot) << kProtShift);
        pages_[page_index].store(new_word, std::memory_order_release);
    }

    const std::uint64_t host_page_size = host_page_size_;
    const std::uint64_t guest_pages_per_host =
        host_page_size / kGuestPageSize;
    const std::uint64_t first_host_page = first_page / guest_pages_per_host;
    const std::uint64_t last_host_page =
        (last_page + guest_pages_per_host - 1) / guest_pages_per_host;
    for (std::uint64_t host_page = first_host_page;
         host_page < last_host_page; ++host_page) {
        HostAccess access = HostAccess::None;
        if (!host_access_for_host_page(pages_.get(), host_page,
                                       guest_pages_per_host, &access)) {
            continue;  // no committed guest pages; leave the host page as-is
        }
        const std::uint64_t host_begin = host_page * host_page_size;
        const std::uint64_t host_end =
            std::min(host_begin + host_page_size, kGuestArenaSize);
        std::uint32_t error = 0;
        if (!platform_set_access(base_, host_begin, host_end - host_begin,
                                 access, nullptr, &error)) {
            return Result{false, error};
        }
    }
    if (old_out != nullptr) *old_out = old_prot;
    return Result{true, 0};
}

}  // namespace age::engine::mem
