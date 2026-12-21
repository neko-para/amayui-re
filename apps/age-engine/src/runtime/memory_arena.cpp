#include "memory_arena.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <utility>
#include <vector>

namespace age::runtime {
namespace {

constexpr std::uint64_t kAddressSpaceEnd = std::uint64_t{1} << 32;
constexpr std::uint64_t kPageMask = MemoryArena::kPageSize - 1;
// The automatic allocator leaves the first 64 KiB of the address space
// unmapped, mirroring the conventional null-page guard area.
constexpr std::uint64_t kAutoAllocStart = 64 * 1024;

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

}  // namespace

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
    if (size == 0 || size > kAddressSpaceEnd) {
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
        if (candidate + size > kAddressSpaceEnd) {
            return 0;
        }
    }
    if (candidate + size > kAddressSpaceEnd) {
        return 0;
    }
    return candidate;
}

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

    // Build the whole backing store before touching shared metadata.  If the
    // range turns out to overlap, this local region is destroyed after the
    // lock has been released.
    Region region;
    region.base = base;
    region.size = static_cast<std::uint32_t>(rounded);
    region.protection = protection;
    region.image = true;
    const auto* source = static_cast<const std::uint8_t*>(bytes);
    for (std::uint64_t offset = 0; offset < rounded; offset += kPageSize) {
        auto page = std::make_unique<std::uint8_t[]>(kPageSize);
        if (offset < requested) {
            const std::uint64_t remaining = requested - offset;
            const std::size_t chunk =
                static_cast<std::size_t>(std::min<std::uint64_t>(kPageSize, remaining));
            std::memcpy(page.get(), source + static_cast<std::size_t>(offset), chunk);
        }
        region.pages.emplace(static_cast<std::uint32_t>(base + offset), std::move(page));
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (overlaps_locked(base, end)) {
            return kNoAddress;
        }
        regions_.emplace(base, std::move(region));
    }
    return base;
}

bool MemoryArena::unmap_image_section(std::uint32_t base) {
    Region removed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = regions_.find(base);
        if (it == regions_.end() || !it->second.image) {
            return false;
        }
        removed = std::move(it->second);
        regions_.erase(it);
    }
    // `removed` (and its backing pages) is destroyed here, after unlocking.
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
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = find_region_locked(base, end);
        if (it == regions_.end() || it->second.image) {
            return kNoAddress;
        }
        Region& region = it->second;
        // Allocate all missing pages first, then publish them; already
        // committed pages keep their existing contents.
        std::vector<std::pair<std::uint32_t, std::unique_ptr<std::uint8_t[]>>> pending;
        for (std::uint64_t page = base; page < end; page += kPageSize) {
            const std::uint32_t page_base = static_cast<std::uint32_t>(page);
            if (region.pages.find(page_base) == region.pages.end()) {
                pending.emplace_back(page_base, std::make_unique<std::uint8_t[]>(kPageSize));
            }
        }
        for (auto& [page_base, page] : pending) {
            region.pages.emplace(page_base, std::move(page));
        }
        // The region's existing protection stays in effect for the committed
        // pages; `protection` is only used when a new reservation is created.
        return static_cast<std::uint32_t>(base);
    }

    if (mode != AllocMode::Reserve && mode != AllocMode::ReserveCommit) {
        return kNoAddress;
    }
    if (!valid_protection(protection)) {
        return kNoAddress;
    }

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
    if (mode == AllocMode::ReserveCommit) {
        for (std::uint64_t offset = 0; offset < rounded; offset += kPageSize) {
            region.pages.emplace(static_cast<std::uint32_t>(base + offset),
                                 std::make_unique<std::uint8_t[]>(kPageSize));
        }
    }
    regions_.emplace(region.base, std::move(region));
    return static_cast<std::uint32_t>(base);
}

bool MemoryArena::virtual_free(std::uint32_t address, std::uint32_t size, FreeMode mode) {
    if (mode == FreeMode::Release) {
        Region removed;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = regions_.find(address);
            if (it == regions_.end() || it->second.image) {
                return false;
            }
            if (size != 0 && size != it->second.size) {
                return false;
            }
            removed = std::move(it->second);
            regions_.erase(it);
        }
        // `removed` is destroyed here, after unlocking.
        return true;
    }

    if (mode == FreeMode::Decommit) {
        if (address == 0 || size == 0 || (static_cast<std::uint64_t>(address) & kPageMask) != 0) {
            return false;
        }
        const std::uint64_t rounded = round_up_pages(size);
        if (rounded == 0 || rounded > 0xFFFFFFFFull) {
            return false;
        }
        const std::uint64_t begin = address;
        const std::uint64_t end = begin + rounded;
        if (end > kAddressSpaceEnd) {
            return false;
        }
        // Drop backing pages into `dropped` and let them be freed after the
        // mutex is released.
        std::vector<std::unique_ptr<std::uint8_t[]>> dropped;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = find_region_locked(begin, end);
            if (it == regions_.end() || it->second.image) {
                return false;
            }
            Region& region = it->second;
            for (std::uint64_t page = begin; page < end; page += kPageSize) {
                const auto pit = region.pages.find(static_cast<std::uint32_t>(page));
                if (pit != region.pages.end()) {
                    dropped.push_back(std::move(pit->second));
                    region.pages.erase(pit);
                }
            }
        }
        return true;
    }

    return false;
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
    const Region& region = it->second;
    if (region.protection == MemoryProtection::NoAccess) {
        return false;
    }
    // Validate every page before touching `out`.
    for (std::uint64_t page = begin & ~kPageMask; page < end; page += kPageSize) {
        if (region.pages.find(static_cast<std::uint32_t>(page)) == region.pages.end()) {
            return false;
        }
    }
    std::size_t done = 0;
    for (std::uint64_t cursor = begin; cursor < end;) {
        const std::uint32_t page_base = static_cast<std::uint32_t>(cursor & ~kPageMask);
        const auto pit = region.pages.find(page_base);
        const std::size_t page_offset = static_cast<std::size_t>(cursor - page_base);
        const std::size_t chunk = static_cast<std::size_t>(
            std::min<std::uint64_t>(static_cast<std::uint64_t>(kPageSize) - page_offset, end - cursor));
        std::memcpy(out + done, pit->second.get() + page_offset, chunk);
        cursor += chunk;
        done += chunk;
    }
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
    Region& region = it->second;
    if (region.protection != MemoryProtection::ReadWrite) {
        return false;
    }
    // Validate every page before storing the first byte: a failed write is a
    // no-op even when it crosses pages.
    for (std::uint64_t page = begin & ~kPageMask; page < end; page += kPageSize) {
        if (region.pages.find(static_cast<std::uint32_t>(page)) == region.pages.end()) {
            return false;
        }
    }
    std::size_t done = 0;
    for (std::uint64_t cursor = begin; cursor < end;) {
        const std::uint32_t page_base = static_cast<std::uint32_t>(cursor & ~kPageMask);
        const auto pit = region.pages.find(page_base);
        const std::size_t page_offset = static_cast<std::size_t>(cursor - page_base);
        const std::size_t chunk = static_cast<std::size_t>(
            std::min<std::uint64_t>(static_cast<std::uint64_t>(kPageSize) - page_offset, end - cursor));
        std::memcpy(pit->second.get() + page_offset, in + done, chunk);
        cursor += chunk;
        done += chunk;
    }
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
    for (const auto& [base, region] : regions_) {
        (void)base;
        if (region.image) {
            ++result.image_regions;
            result.image_bytes += region.size;
        } else {
            result.reserved_bytes += region.size;
        }
        result.committed_pages += static_cast<std::uint64_t>(region.pages.size());
    }
    result.committed_bytes = result.committed_pages * kPageSize;
    return result;
}

}  // namespace age::runtime
