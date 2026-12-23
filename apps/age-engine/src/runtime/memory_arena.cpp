#include "memory_arena.h"

#include "address_layout.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace age::runtime {
namespace {

constexpr std::uint64_t kAddressSpaceEnd = std::uint64_t{1} << 32;
constexpr std::uint64_t kReservationBytes = std::uint64_t{1} << 32;
constexpr std::uint64_t kReservationAlignment = std::uint64_t{1} << 32;
constexpr std::uint64_t kPageMask = MemoryArena::kPageSize - 1;
// Host-side marker for an OS page backed by committed guest pages whose
// effective protection is PAGE_NOACCESS.  Distinct from 0 (no OS backing).
constexpr std::uint8_t kOsPageCommittedNoAccess = 3;
// Automatic placement (hint == 0) is confined to the shared dynamic window
// [layout::kDynamicBase, layout::kDynamicEnd): the PE image is below it, and
// the arena host stack / TEB / PEB / system pages are above it.
constexpr std::uint64_t kAutoAllocStart = layout::kDynamicBase;
constexpr std::uint64_t kAutoAllocEnd = layout::kDynamicEnd;

constexpr std::uint64_t round_up_pages(std::uint32_t size) noexcept {
    return (static_cast<std::uint64_t>(size) + kPageMask) & ~kPageMask;
}

constexpr bool valid_protection(MemoryProtection protection) noexcept {
    switch (protection) {
    case MemoryProtection::NoAccess:
    case MemoryProtection::ReadOnly:
    case MemoryProtection::ReadWrite:
        return true;
    }
    return false;
}

void arena_host_failure(const char* what) {
    std::fprintf(stderr, "age-engine memory arena: %s failed\n", what);
    std::fflush(stderr);
    std::abort();
}

#if defined(_WIN32)
// Reserve a 4 GiB-aligned, 4 GiB-long address range at a 4 GiB boundary.
// VirtualAlloc honours an explicit reserved base address when the candidate
// range is free, so probing 4 GiB-aligned candidates yields an exactly aligned
// reservation without relying on VirtualAlloc2 availability.
void* reserve_aligned_windows() {
    constexpr std::uintptr_t kFirstCandidate = std::uintptr_t{1} << 32;
    constexpr std::uintptr_t kLastCandidate = (std::uintptr_t{1} << 47) - 1;
    for (std::uintptr_t candidate = kFirstCandidate; candidate <= kLastCandidate;
         candidate += static_cast<std::uintptr_t>(kReservationAlignment)) {
        void* reserved = VirtualAlloc(reinterpret_cast<void*>(candidate),
                                      static_cast<SIZE_T>(kReservationBytes),
                                      MEM_RESERVE, PAGE_NOACCESS);
        if (reserved != nullptr) {
            if (reinterpret_cast<std::uintptr_t>(reserved) % kReservationAlignment != 0) {
                // Explicit candidates are honoured as given; treat anything
                // else as a failure rather than silently losing alignment.
                VirtualFree(reserved, 0, MEM_RELEASE);
                return nullptr;
            }
            return reserved;
        }
    }
    return nullptr;
}
#endif

std::uint32_t page_shift_for(std::uint32_t page_size) {
    std::uint32_t shift = 0;
    while ((std::uint64_t{1} << shift) < page_size) {
        ++shift;
    }
    return shift;
}

}  // namespace

MemoryArena::MemoryArena() {
    committed_bitmap_.assign(kGuestPageCount / 64u, 0);

#if defined(_WIN32)
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    os_page_size_ = static_cast<std::uint32_t>(system_info.dwPageSize);
    base_ = static_cast<std::uint8_t*>(reserve_aligned_windows());
#else
    const long host_page_size = sysconf(_SC_PAGESIZE);
    if (host_page_size <= 0) {
        arena_host_failure("sysconf(_SC_PAGESIZE)");
    }
    os_page_size_ = static_cast<std::uint32_t>(host_page_size);

    int flags = MAP_PRIVATE;
#if defined(__APPLE__)
    flags |= MAP_ANON;
#else
    flags |= MAP_ANONYMOUS;
#endif
#if defined(MAP_NORESERVE)
    flags |= MAP_NORESERVE;
#endif

    // Reserve twice the address-space size, align the interior 4 GiB up to a
    // 4 GiB boundary, then give back the unused prefix and suffix.
    void* raw = mmap(nullptr, static_cast<std::size_t>(kReservationBytes * 2), PROT_NONE,
                     flags, -1, 0);
    if (raw == MAP_FAILED) {
        arena_host_failure("mmap reserve");
    }
    const std::uintptr_t raw_address = reinterpret_cast<std::uintptr_t>(raw);
    const std::uintptr_t aligned_address =
        (raw_address + (kReservationAlignment - 1)) & ~(kReservationAlignment - 1);
    const std::size_t prefix = static_cast<std::size_t>(aligned_address - raw_address);
    const std::size_t suffix = static_cast<std::size_t>(
        (raw_address + kReservationBytes * 2) - (aligned_address + kReservationBytes));
    if (prefix != 0) {
        munmap(raw, prefix);
    }
    if (suffix != 0) {
        munmap(reinterpret_cast<void*>(aligned_address + kReservationBytes), suffix);
    }
    base_ = reinterpret_cast<std::uint8_t*>(aligned_address);
#endif

    if (os_page_size_ < kPageSize || (os_page_size_ % kPageSize) != 0 ||
        (os_page_size_ & (os_page_size_ - 1)) != 0) {
        arena_host_failure("unsupported OS page size");
    }
    os_page_shift_ = page_shift_for(os_page_size_);
    if (base_ == nullptr ||
        (reinterpret_cast<std::uintptr_t>(base_) & (kReservationAlignment - 1)) != 0) {
        arena_host_failure("4 GiB-aligned reservation");
    }
}

MemoryArena::~MemoryArena() {
    if (base_ == nullptr) {
        return;
    }
#if defined(_WIN32)
    VirtualFree(base_, 0, MEM_RELEASE);
#else
    munmap(base_, static_cast<std::size_t>(kReservationBytes));
#endif
    base_ = nullptr;
}

MemoryArena::RegionMap::iterator MemoryArena::find_region_locked(std::uint64_t begin, std::uint64_t end) {
    if (begin == 0 || begin >= end || end > kAddressSpaceEnd) {
        return regions_.end();
    }
    auto it = regions_.upper_bound(static_cast<std::uint32_t>(begin));
    if (it == regions_.begin()) {
        return regions_.end();
    }
    --it;
    const std::uint64_t base = it->first;
    if (begin < base || end > base + it->second.size) {
        return regions_.end();
    }
    return it;
}

MemoryArena::RegionMap::const_iterator MemoryArena::find_region_locked(std::uint64_t begin, std::uint64_t end) const {
    if (begin == 0 || begin >= end || end > kAddressSpaceEnd) {
        return regions_.end();
    }
    auto it = regions_.upper_bound(static_cast<std::uint32_t>(begin));
    if (it == regions_.begin()) {
        return regions_.end();
    }
    --it;
    const std::uint64_t base = it->first;
    if (begin < base || end > base + it->second.size) {
        return regions_.end();
    }
    return it;
}

bool MemoryArena::overlaps_locked(std::uint64_t base, std::uint64_t end) const {
    if (base >= end) {
        return false;
    }
    const auto next = regions_.lower_bound(static_cast<std::uint32_t>(base));
    if (next != regions_.end() && static_cast<std::uint64_t>(next->first) < end) {
        return true;
    }
    if (next != regions_.begin()) {
        const auto previous = std::prev(next);
        if (static_cast<std::uint64_t>(previous->first) + previous->second.size > base) {
            return true;
        }
    }
    return false;
}

std::uint64_t MemoryArena::find_free_gap_locked(std::uint64_t size) const {
    if (size == 0 || size > kAutoAllocEnd - kAutoAllocStart) {
        return 0;
    }
    std::uint64_t candidate = kAutoAllocStart;
    for (const auto& [base, region] : regions_) {
        const std::uint64_t region_base = base;
        const std::uint64_t region_end = region_base + region.size;
        if (region_end <= candidate) {
            continue;
        }
        if (region_base >= candidate + size) {
            break;  // Fits in the gap before this region.
        }
        // The gap before this region is too small (or the region covers
        // candidate); continue after the region.  All region edges are page
        // aligned, so candidate stays page aligned.
        candidate = region_end;
        if (candidate + size > kAutoAllocEnd) {
            return 0;
        }
    }
    if (candidate + size > kAutoAllocEnd) {
        return 0;
    }
    return candidate;
}

// ---------------------------------------------------------------------------
// Committed-page bitmap and OS-page protection
// ---------------------------------------------------------------------------

bool MemoryArena::page_committed_locked(std::uint32_t guest_page) const noexcept {
    return ((committed_bitmap_[guest_page >> 6] >> (guest_page & 63u)) & 1ull) != 0;
}

void MemoryArena::set_page_committed_locked(std::uint32_t guest_page) noexcept {
    committed_bitmap_[guest_page >> 6] |= std::uint64_t{1} << (guest_page & 63u);
}

void MemoryArena::clear_page_committed_locked(std::uint32_t guest_page) noexcept {
    committed_bitmap_[guest_page >> 6] &= ~(std::uint64_t{1} << (guest_page & 63u));
}

std::uint8_t MemoryArena::page_protection_locked(std::uint32_t guest_page) const noexcept {
    const std::uint32_t address = guest_page << kPageShift;
    auto it = regions_.upper_bound(address);
    if (it == regions_.begin()) {
        return 0;
    }
    --it;
    const std::uint64_t region_end = static_cast<std::uint64_t>(it->second.base) + it->second.size;
    if (address < it->second.base || static_cast<std::uint64_t>(address) >= region_end) {
        return 0;
    }
    const auto override_it = it->second.page_protections.find(address);
    if (override_it != it->second.page_protections.end()) {
        return override_it->second;
    }
    return static_cast<std::uint8_t>(it->second.protection);
}

void MemoryArena::apply_os_page_protection_locked(std::uint32_t os_page,
                                                  std::uint8_t protection) noexcept {
    auto it = os_pages_.find(os_page);
    const bool was_committed = it != os_pages_.end();
    const std::uint8_t previous = was_committed ? it->second : 0;
    if (was_committed && previous == protection) {
        return;
    }
    if (!was_committed && protection == 0) {
        return;
    }

    void* address = base_ + static_cast<std::uint64_t>(os_page) * os_page_size_;
#if defined(_WIN32)
    if (protection == 0) {
        if (was_committed &&
            !VirtualFree(address, os_page_size_, MEM_DECOMMIT)) {
            arena_host_failure("VirtualFree(MEM_DECOMMIT)");
        }
    } else {
        if (!was_committed) {
            if (VirtualAlloc(address, os_page_size_, MEM_COMMIT, PAGE_READWRITE) == nullptr) {
                arena_host_failure("VirtualAlloc(MEM_COMMIT)");
            }
        }
        DWORD old_protection = 0;
        const DWORD new_protection =
            protection == static_cast<std::uint8_t>(MemoryProtection::ReadOnly)
                ? PAGE_READONLY
                : (protection ==
                           static_cast<std::uint8_t>(
                               MemoryProtection::ReadWrite)
                       ? PAGE_READWRITE
                       : PAGE_NOACCESS);
        if (!VirtualProtect(address, os_page_size_, new_protection, &old_protection)) {
            arena_host_failure("VirtualProtect");
        }
    }
#else
    int native_protection = PROT_NONE;
    if (protection == static_cast<std::uint8_t>(MemoryProtection::ReadOnly)) {
        native_protection = PROT_READ;
    } else if (protection == static_cast<std::uint8_t>(MemoryProtection::ReadWrite)) {
        native_protection = PROT_READ | PROT_WRITE;
    }
    if (mprotect(address, os_page_size_, native_protection) != 0) {
        arena_host_failure("mprotect");
    }
#if defined(MADV_DONTNEED)
    if (protection == 0) {
        // mprotect(PROT_NONE) keeps the physical pages; drop them so a later
        // commit starts from fresh zero-filled memory.
        (void)madvise(address, os_page_size_, MADV_DONTNEED);
    }
#endif
#endif

    if (protection == 0) {
        os_pages_.erase(os_page);
    } else {
        os_pages_[os_page] = protection;
    }
}

void MemoryArena::make_os_page_writable_locked(std::uint32_t os_page) noexcept {
    apply_os_page_protection_locked(
        os_page, static_cast<std::uint8_t>(MemoryProtection::ReadWrite));
}

void MemoryArena::refresh_os_page_locked(std::uint32_t os_page) noexcept {
    const std::uint64_t os_base = static_cast<std::uint64_t>(os_page) * os_page_size_;
    const std::uint32_t guest_pages_per_os_page = os_page_size_ >> kPageShift;
    const std::uint32_t first_guest_page = static_cast<std::uint32_t>(os_base >> kPageShift);
    std::uint8_t desired = static_cast<std::uint8_t>(MemoryProtection::NoAccess);
    bool any_committed = false;
    for (std::uint32_t index = 0; index < guest_pages_per_os_page; ++index) {
        const std::uint32_t guest_page = first_guest_page + index;
        if (guest_page >= kGuestPageCount) {
            break;
        }
        if (!page_committed_locked(guest_page)) {
            continue;
        }
        any_committed = true;
        desired = std::max(desired, page_protection_locked(guest_page));
    }
    if (any_committed &&
        desired == static_cast<std::uint8_t>(MemoryProtection::NoAccess)) {
        desired = kOsPageCommittedNoAccess;
    }
    apply_os_page_protection_locked(os_page, desired);
}

void MemoryArena::refresh_os_pages_locked(std::uint64_t begin, std::uint64_t end) noexcept {
    if (begin >= end) {
        return;
    }
    const std::uint32_t first_os_page = static_cast<std::uint32_t>(begin >> os_page_shift_);
    const std::uint32_t last_os_page = static_cast<std::uint32_t>((end - 1) >> os_page_shift_);
    for (std::uint32_t os_page = first_os_page; os_page <= last_os_page; ++os_page) {
        refresh_os_page_locked(os_page);
    }
}

// ---------------------------------------------------------------------------
// Mapping / reservations
// ---------------------------------------------------------------------------

std::uint32_t MemoryArena::map_image_section(std::uint32_t base, const void* bytes, std::size_t size,
                                             MemoryProtection protection) {
    if (base == 0 || !valid_protection(protection) || bytes == nullptr || size == 0) {
        return kNoAddress;
    }
    if ((static_cast<std::uint64_t>(base) & kPageMask) != 0) {
        return kNoAddress;
    }
    const std::uint64_t requested = static_cast<std::uint64_t>(size);
    if (requested == 0 || requested > 0xFFFFFFFFull) {
        return kNoAddress;
    }
    const std::uint64_t rounded = (requested + kPageMask) & ~kPageMask;
    if (rounded == 0 || rounded > 0xFFFFFFFFull) {
        return kNoAddress;
    }
    const std::uint64_t end = static_cast<std::uint64_t>(base) + rounded;
    if (end > kAddressSpaceEnd) {
        return kNoAddress;
    }

    const std::uint32_t page_count = static_cast<std::uint32_t>(rounded / kPageSize);
    std::lock_guard<std::mutex> lock(mutex_);
    if (overlaps_locked(base, end)) {
        return kNoAddress;
    }

    const std::uint32_t first_os_page = static_cast<std::uint32_t>(base >> os_page_shift_);
    const std::uint32_t last_os_page = static_cast<std::uint32_t>((end - 1) >> os_page_shift_);
    for (std::uint32_t os_page = first_os_page; os_page <= last_os_page; ++os_page) {
        make_os_page_writable_locked(os_page);
    }

    std::memcpy(base_ + base, bytes, static_cast<std::size_t>(requested));
    if (rounded > requested) {
        std::memset(base_ + base + requested, 0, static_cast<std::size_t>(rounded - requested));
    }

    Region region;
    region.base = base;
    region.size = static_cast<std::uint32_t>(rounded);
    region.protection = protection;
    region.image = true;
    region.committed = page_count;
    regions_.emplace(region.base, region);

    const std::uint32_t first_page = static_cast<std::uint32_t>(base >> kPageShift);
    for (std::uint32_t index = 0; index < page_count; ++index) {
        set_page_committed_locked(first_page + index);
    }
    committed_pages_ += page_count;
    ++image_regions_;
    image_bytes_ += rounded;

    for (std::uint32_t os_page = first_os_page; os_page <= last_os_page; ++os_page) {
        refresh_os_page_locked(os_page);
    }
    return base;
}

bool MemoryArena::unmap_image_section(std::uint32_t base) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = regions_.find(base);
    if (it == regions_.end() || !it->second.image) {
        return false;
    }
    const std::uint64_t begin = it->second.base;
    const std::uint64_t end = begin + it->second.size;
    const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
    const std::uint32_t page_count = it->second.size / kPageSize;
    for (std::uint32_t index = 0; index < page_count; ++index) {
        const std::uint32_t page = first_page + index;
        if (page_committed_locked(page)) {
            clear_page_committed_locked(page);
            --committed_pages_;
        }
    }
    --image_regions_;
    image_bytes_ -= it->second.size;
    regions_.erase(it);
    refresh_os_pages_locked(begin, end);
    return true;
}

std::uint32_t MemoryArena::virtual_alloc(std::uint32_t hint, std::uint32_t size, AllocMode mode,
                                         MemoryProtection protection) {
    if (size == 0) {
        return kNoAddress;
    }
    const std::uint64_t rounded = round_up_pages(size);
    if (rounded == 0 || rounded > 0xFFFFFFFFull) {
        return kNoAddress;
    }

    if (mode == AllocMode::Commit) {
        if (hint == 0) {
            return kNoAddress;
        }
        const std::uint64_t base = static_cast<std::uint64_t>(hint) & ~kPageMask;
        if (base == 0) {
            return kNoAddress;
        }
        const std::uint64_t end = base + rounded;
        if (end > kAddressSpaceEnd) {
            return kNoAddress;
        }
        const std::uint32_t first_page = static_cast<std::uint32_t>(base >> kPageShift);
        const std::uint32_t end_page = static_cast<std::uint32_t>(end >> kPageShift);

        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = find_region_locked(base, end);
        if (it == regions_.end() || it->second.image) {
            return kNoAddress;
        }
        Region& region = it->second;

        bool any_missing = false;
        for (std::uint32_t page = first_page; page < end_page; ++page) {
            if (page_committed_locked(page)) {
                continue;
            }
            any_missing = true;
            const std::uint32_t os_page = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(page) << kPageShift) >> os_page_shift_);
            make_os_page_writable_locked(os_page);
        }
        if (!any_missing) {
            return static_cast<std::uint32_t>(base);
        }

        for (std::uint32_t page = first_page; page < end_page; ++page) {
            if (page_committed_locked(page)) {
                continue;
            }
            const std::uint64_t address = static_cast<std::uint64_t>(page) << kPageShift;
            std::memset(base_ + address, 0, kPageSize);
            set_page_committed_locked(page);
            ++committed_pages_;
            ++region.committed;
        }
        refresh_os_pages_locked(base, end);
        return static_cast<std::uint32_t>(base);
    }

    if (mode != AllocMode::Reserve && mode != AllocMode::ReserveCommit) {
        return kNoAddress;
    }
    if (!valid_protection(protection)) {
        return kNoAddress;
    }

    const std::uint32_t page_count = static_cast<std::uint32_t>(rounded / kPageSize);
    std::lock_guard<std::mutex> lock(mutex_);
    std::uint64_t base = 0;
    if (hint != 0) {
        base = static_cast<std::uint64_t>(hint) & ~kPageMask;
        if (base == 0 || base + rounded > kAddressSpaceEnd) {
            return kNoAddress;
        }
        if (overlaps_locked(base, base + rounded)) {
            return kNoAddress;
        }
    } else {
        base = find_free_gap_locked(rounded);
        if (base == 0) {
            return kNoAddress;
        }
    }

    Region region;
    region.base = static_cast<std::uint32_t>(base);
    region.size = static_cast<std::uint32_t>(rounded);
    region.protection = protection;
    region.image = false;
    region.committed = (mode == AllocMode::ReserveCommit) ? page_count : 0;
    regions_.emplace(region.base, region);

    if (mode == AllocMode::ReserveCommit) {
        const std::uint64_t end = base + rounded;
        const std::uint32_t first_os_page = static_cast<std::uint32_t>(base >> os_page_shift_);
        const std::uint32_t last_os_page = static_cast<std::uint32_t>((end - 1) >> os_page_shift_);
        for (std::uint32_t os_page = first_os_page; os_page <= last_os_page; ++os_page) {
            make_os_page_writable_locked(os_page);
        }
        std::memset(base_ + base, 0, static_cast<std::size_t>(rounded));
        const std::uint32_t first_page = static_cast<std::uint32_t>(base >> kPageShift);
        for (std::uint32_t index = 0; index < page_count; ++index) {
            set_page_committed_locked(first_page + index);
        }
        committed_pages_ += page_count;
        for (std::uint32_t os_page = first_os_page; os_page <= last_os_page; ++os_page) {
            refresh_os_page_locked(os_page);
        }
    }

    reserved_bytes_ += rounded;
    return static_cast<std::uint32_t>(base);
}

bool MemoryArena::virtual_free(std::uint32_t address, std::uint32_t size, FreeMode mode) {
    if (mode == FreeMode::Release) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = regions_.find(address);
        if (it == regions_.end() || it->second.image) {
            return false;
        }
        if (size != 0 && size != it->second.size) {
            return false;
        }
        const std::uint64_t begin = it->second.base;
        const std::uint64_t end = begin + it->second.size;
        const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
        const std::uint32_t page_count = it->second.size / kPageSize;
        for (std::uint32_t index = 0; index < page_count; ++index) {
            const std::uint32_t page = first_page + index;
            if (page_committed_locked(page)) {
                clear_page_committed_locked(page);
                --committed_pages_;
            }
        }
        reserved_bytes_ -= it->second.size;
        regions_.erase(it);
        refresh_os_pages_locked(begin, end);
        return true;
    }

    if (mode == FreeMode::Decommit) {
        if (address == 0 || (static_cast<std::uint64_t>(address) & kPageMask) != 0) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        std::uint64_t begin = address;
        std::uint64_t end = 0;
        RegionMap::iterator it;
        if (size == 0) {
            it = regions_.upper_bound(address);
            if (it == regions_.begin()) {
                return false;
            }
            --it;
            if (it->second.image) {
                return false;
            }
            const std::uint64_t region_end =
                static_cast<std::uint64_t>(it->first) + it->second.size;
            if (begin < it->first || begin >= region_end) {
                return false;
            }
            end = region_end;
        } else {
            const std::uint64_t rounded = round_up_pages(size);
            if (rounded == 0 || rounded > 0xFFFFFFFFull) {
                return false;
            }
            end = begin + rounded;
            if (end > kAddressSpaceEnd) {
                return false;
            }
            it = find_region_locked(begin, end);
            if (it == regions_.end() || it->second.image) {
                return false;
            }
        }
        Region& region = it->second;
        const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
        const std::uint32_t end_page = static_cast<std::uint32_t>(end >> kPageShift);
        std::uint32_t detached = 0;
        for (std::uint32_t page = first_page; page < end_page; ++page) {
            if (page_committed_locked(page)) {
                clear_page_committed_locked(page);
                region.page_protections.erase(static_cast<std::uint32_t>(
                    static_cast<std::uint64_t>(page) << kPageShift));
                ++detached;
            }
        }
        region.committed -= detached;
        committed_pages_ -= detached;
        refresh_os_pages_locked(begin, end);
        return true;
    }

    return false;
}

bool MemoryArena::virtual_protect(std::uint32_t address, std::uint32_t size,
                                  MemoryProtection protection,
                                  MemoryProtection* old_protection) {
    if (address == 0 || size == 0 || !valid_protection(protection)) {
        return false;
    }
    const std::uint64_t begin = static_cast<std::uint64_t>(address) & ~kPageMask;
    const std::uint64_t raw_end = static_cast<std::uint64_t>(address) + size;
    if (raw_end > kAddressSpaceEnd) {
        return false;
    }
    const std::uint64_t end = (raw_end + kPageMask) & ~kPageMask;
    if (end > kAddressSpaceEnd) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = find_region_locked(begin, end);
    if (it == regions_.end()) {
        return false;
    }
    const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
    const std::uint32_t end_page = static_cast<std::uint32_t>(end >> kPageShift);
    for (std::uint32_t page = first_page; page < end_page; ++page) {
        if (!page_committed_locked(page)) {
            return false;
        }
    }
    const MemoryProtection previous =
        static_cast<MemoryProtection>(page_protection_locked(first_page));
    Region& region = it->second;
    for (std::uint32_t page = first_page; page < end_page; ++page) {
        const std::uint32_t page_address = page << kPageShift;
        if (protection == region.protection) {
            region.page_protections.erase(page_address);
        } else {
            region.page_protections[page_address] =
                static_cast<std::uint8_t>(protection);
        }
    }
    refresh_os_pages_locked(begin, end);
    if (old_protection != nullptr) {
        *old_protection = previous;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Byte access
// ---------------------------------------------------------------------------

bool MemoryArena::range_readable(std::uint32_t address, std::size_t size) const {
    if (size == 0) {
        return true;
    }
    const std::uint64_t begin = address;
    const std::uint64_t end = begin + static_cast<std::uint64_t>(size);
    if (end < begin || end > kAddressSpaceEnd) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = find_region_locked(begin, end);
    if (it == regions_.end()) {
        return false;
    }
    const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
    const std::uint32_t last_page = static_cast<std::uint32_t>((end - 1) >> kPageShift);
    for (std::uint32_t page = first_page; page <= last_page; ++page) {
        if (!page_committed_locked(page) ||
            page_protection_locked(page) ==
                static_cast<std::uint8_t>(MemoryProtection::NoAccess)) {
            return false;
        }
    }
    return true;
}

bool MemoryArena::range_writable(std::uint32_t address, std::size_t size) const {
    if (size == 0) {
        return true;
    }
    const std::uint64_t begin = address;
    const std::uint64_t end = begin + static_cast<std::uint64_t>(size);
    if (end < begin || end > kAddressSpaceEnd) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = find_region_locked(begin, end);
    if (it == regions_.end()) {
        return false;
    }
    const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
    const std::uint32_t last_page = static_cast<std::uint32_t>((end - 1) >> kPageShift);
    for (std::uint32_t page = first_page; page <= last_page; ++page) {
        if (!page_committed_locked(page) ||
            page_protection_locked(page) !=
                static_cast<std::uint8_t>(MemoryProtection::ReadWrite)) {
            return false;
        }
    }
    return true;
}

bool MemoryArena::read_bytes(std::uint32_t address, std::uint8_t* out, std::size_t size) const {
    if (size == 0) {
        return true;
    }
    const std::uint64_t begin = address;
    const std::uint64_t end = begin + static_cast<std::uint64_t>(size);
    if (end < begin || end > kAddressSpaceEnd) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = find_region_locked(begin, end);
    if (it == regions_.end()) {
        return false;
    }
    const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
    const std::uint32_t last_page = static_cast<std::uint32_t>((end - 1) >> kPageShift);
    for (std::uint32_t page = first_page; page <= last_page; ++page) {
        if (!page_committed_locked(page) ||
            page_protection_locked(page) ==
                static_cast<std::uint8_t>(MemoryProtection::NoAccess)) {
            return false;
        }
    }
    std::memcpy(out, base_ + begin, size);
    return true;
}

bool MemoryArena::write_bytes(std::uint32_t address, const std::uint8_t* in, std::size_t size) {
    if (size == 0) {
        return true;
    }
    const std::uint64_t begin = address;
    const std::uint64_t end = begin + static_cast<std::uint64_t>(size);
    if (end < begin || end > kAddressSpaceEnd) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = find_region_locked(begin, end);
    if (it == regions_.end()) {
        return false;
    }
    const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
    const std::uint32_t last_page = static_cast<std::uint32_t>((end - 1) >> kPageShift);
    for (std::uint32_t page = first_page; page <= last_page; ++page) {
        if (!page_committed_locked(page) ||
            page_protection_locked(page) !=
                static_cast<std::uint8_t>(MemoryProtection::ReadWrite)) {
            return false;
        }
    }
    std::memcpy(base_ + begin, in, size);
    return true;
}

std::optional<std::uint8_t> MemoryArena::rd8(std::uint32_t address) const {
    std::uint8_t bytes[1] = {};
    if (!read_bytes(address, bytes, 1)) {
        return std::nullopt;
    }
    return bytes[0];
}

std::optional<std::uint16_t> MemoryArena::rd16(std::uint32_t address) const {
    std::uint8_t bytes[2] = {};
    if (!read_bytes(address, bytes, 2)) {
        return std::nullopt;
    }
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[0]) |
                                      static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[1]) << 8));
}

std::optional<std::uint32_t> MemoryArena::rd32(std::uint32_t address) const {
    std::uint8_t bytes[4] = {};
    if (!read_bytes(address, bytes, 4)) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}

bool MemoryArena::wr8(std::uint32_t address, std::uint8_t value) {
    const std::uint8_t bytes[1] = {value};
    return write_bytes(address, bytes, 1);
}

bool MemoryArena::wr16(std::uint32_t address, std::uint16_t value) {
    const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(value & 0xFFu),
                                   static_cast<std::uint8_t>((value >> 8) & 0xFFu)};
    return write_bytes(address, bytes, 2);
}

bool MemoryArena::wr32(std::uint32_t address, std::uint32_t value) {
    const std::uint8_t bytes[4] = {static_cast<std::uint8_t>(value & 0xFFu),
                                   static_cast<std::uint8_t>((value >> 8) & 0xFFu),
                                   static_cast<std::uint8_t>((value >> 16) & 0xFFu),
                                   static_cast<std::uint8_t>((value >> 24) & 0xFFu)};
    return write_bytes(address, bytes, 4);
}

MemoryArena::Stats MemoryArena::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Stats result;
    result.regions = static_cast<std::uint64_t>(regions_.size());
    result.image_regions = image_regions_;
    result.image_bytes = image_bytes_;
    result.reserved_bytes = reserved_bytes_;
    result.committed_pages = committed_pages_;
    result.committed_bytes = committed_pages_ * kPageSize;
    return result;
}

}  // namespace age::runtime
