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

// PageSlot::prot_flags layout: low two bits are the effective
// MemoryProtection; the remaining bits mark whether this page is the first or
// last page of its region.  The boundary bits let the hot path verify "one
// whole access stays inside one region" from the touched leaf slots alone,
// without a region-map lookup.
constexpr std::uint8_t kProtMask = 0x03u;
constexpr std::uint8_t kFlagRegionFirst = 0x04u;
constexpr std::uint8_t kFlagRegionLast = 0x08u;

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

constexpr std::uint8_t region_flags(std::uint32_t index, std::uint32_t page_count,
                                    MemoryProtection protection) noexcept {
    std::uint8_t flags = static_cast<std::uint8_t>(protection);
    if (index == 0) {
        flags |= kFlagRegionFirst;
    }
    if (index + 1 == page_count) {
        flags |= kFlagRegionLast;
    }
    return flags;
}

}  // namespace

MemoryArena::~MemoryArena() {
    for (auto& table : page_tables_) {
        if (!table) {
            continue;
        }
        for (PageSlot& slot : table->slots) {
            delete[] slot.data;
            slot.data = nullptr;
        }
    }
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

// ---------------------------------------------------------------------------
// Two-level sparse page directory
// ---------------------------------------------------------------------------

MemoryArena::PageSlot* MemoryArena::slot_locked(std::uint32_t page_base) noexcept {
    const std::uint32_t page = page_base >> kPageShift;
    auto& table = page_tables_[page >> kL2IndexBits];
    if (!table) {
        return nullptr;
    }
    return &table->slots[page & kL2IndexMask];
}

const MemoryArena::PageSlot* MemoryArena::slot_locked(std::uint32_t page_base) const noexcept {
    const std::uint32_t page = page_base >> kPageShift;
    const auto& table = page_tables_[page >> kL2IndexBits];
    if (!table) {
        return nullptr;
    }
    return &table->slots[page & kL2IndexMask];
}

MemoryArena::PageSlot* MemoryArena::ensure_slot_locked(std::uint32_t page_base) {
    const std::uint32_t page = page_base >> kPageShift;
    auto& table = page_tables_[page >> kL2IndexBits];
    if (!table) {
        table = std::make_unique<PageTable>();
    }
    return &table->slots[page & kL2IndexMask];
}

void MemoryArena::publish_page_locked(std::uint32_t page_base, std::uint8_t* data, std::uint8_t prot_flags) {
    PageSlot* slot = ensure_slot_locked(page_base);
    slot->data = data;
    slot->prot_flags = prot_flags;
    ++committed_pages_;
}

bool MemoryArena::table_empty(const PageTable& table) noexcept {
    for (const PageSlot& slot : table.slots) {
        if (slot.data != nullptr) {
            return false;
        }
    }
    return true;
}

void MemoryArena::detach_pages_locked(std::uint32_t first_page, std::uint32_t end_page,
                                      std::vector<std::unique_ptr<std::uint8_t[]>>& released_pages,
                                      std::vector<std::unique_ptr<PageTable>>& released_tables,
                                      std::uint32_t& detached_count) {
    detached_count = 0;
    if (first_page >= end_page) {
        return;
    }
    const std::uint32_t first_l1 = first_page >> kL2IndexBits;
    const std::uint32_t last_l1 = (end_page - 1) >> kL2IndexBits;
    for (std::uint32_t l1 = first_l1; l1 <= last_l1; ++l1) {
        auto& table = page_tables_[l1];
        if (!table) {
            continue;
        }
        const std::uint32_t slot_begin = (l1 == first_l1) ? (first_page & kL2IndexMask) : 0;
        const std::uint32_t slot_end =
            (l1 == last_l1) ? ((end_page - 1) & kL2IndexMask) : (kL2SlotCount - 1);
        for (std::uint32_t index = slot_begin; index <= slot_end; ++index) {
            PageSlot& slot = table->slots[index];
            if (slot.data == nullptr) {
                continue;
            }
            released_pages.emplace_back(slot.data);
            slot.data = nullptr;
            slot.prot_flags = 0;
            ++detached_count;
        }
        if (table_empty(*table)) {
            released_tables.push_back(std::move(table));
        }
    }
    committed_pages_ -= detached_count;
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

    // Build the whole backing store before touching shared metadata.  If the
    // range turns out to overlap, these pages are destroyed after the lock has
    // been released.
    const std::uint32_t page_count = static_cast<std::uint32_t>(rounded / kPageSize);
    std::vector<std::unique_ptr<std::uint8_t[]>> pages;
    pages.reserve(page_count);
    const auto* source = static_cast<const std::uint8_t*>(bytes);
    for (std::uint64_t offset = 0; offset < rounded; offset += kPageSize) {
        auto page = std::make_unique<std::uint8_t[]>(kPageSize);
        if (offset < requested) {
            const std::uint64_t remaining = requested - offset;
            const std::size_t chunk =
                static_cast<std::size_t>(std::min<std::uint64_t>(kPageSize, remaining));
            std::memcpy(page.get(), source + static_cast<std::size_t>(offset), chunk);
        }
        pages.push_back(std::move(page));
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (overlaps_locked(base, end)) {
            return kNoAddress;
        }
        Region region;
        region.base = base;
        region.size = static_cast<std::uint32_t>(rounded);
        region.protection = protection;
        region.image = true;
        region.committed = page_count;
        regions_.emplace(region.base, region);
        for (std::uint32_t index = 0; index < page_count; ++index) {
            publish_page_locked(
                static_cast<std::uint32_t>(base + static_cast<std::uint64_t>(index) * kPageSize),
                pages[index].release(), region_flags(index, page_count, protection));
        }
        ++image_regions_;
        image_bytes_ += rounded;
    }
    return base;
}

bool MemoryArena::unmap_image_section(std::uint32_t base) {
    std::vector<std::unique_ptr<std::uint8_t[]>> released_pages;
    std::vector<std::unique_ptr<PageTable>> released_tables;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = regions_.find(base);
        if (it == regions_.end() || !it->second.image) {
            return false;
        }
        Region& region = it->second;
        const std::uint32_t first_page = region.base >> kPageShift;
        const std::uint32_t end_page = first_page + region.size / kPageSize;
        std::uint32_t detached = 0;
        detach_pages_locked(first_page, end_page, released_pages, released_tables, detached);
        --image_regions_;
        image_bytes_ -= region.size;
        regions_.erase(it);
    }
    // `released_pages` / `released_tables` are destroyed here, after unlocking.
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

        // Snapshot the pages that need backing, allocate/zero them outside the
        // lock, then publish them.  Already committed pages keep their existing
        // contents (a concurrent committer's page wins).  The final scan under
        // the lock catches a page decommitted concurrently between passes.
        for (;;) {
            std::vector<std::uint32_t> missing;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                const auto it = find_region_locked(base, end);
                if (it == regions_.end() || it->second.image) {
                    return kNoAddress;
                }
                for (std::uint32_t page = first_page; page < end_page; ++page) {
                    const PageSlot* slot = slot_locked(page << kPageShift);
                    if (slot == nullptr || slot->data == nullptr) {
                        missing.push_back(page);
                    }
                }
                if (missing.empty()) {
                    return static_cast<std::uint32_t>(base);
                }
            }

            std::vector<std::unique_ptr<std::uint8_t[]>> prepared;
            prepared.reserve(missing.size());
            for (std::size_t index = 0; index < missing.size(); ++index) {
                prepared.emplace_back(std::make_unique<std::uint8_t[]>(kPageSize));
            }

            bool complete = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                const auto it = find_region_locked(base, end);
                if (it == regions_.end() || it->second.image) {
                    return kNoAddress;
                }
                Region& region = it->second;
                const std::uint32_t region_first_page = region.base >> kPageShift;
                const std::uint32_t region_last_page =
                    region_first_page + region.size / kPageSize - 1;
                std::uint32_t published = 0;
                for (std::size_t index = 0; index < missing.size(); ++index) {
                    const std::uint32_t page = missing[index];
                    PageSlot* slot = slot_locked(page << kPageShift);
                    if (slot != nullptr && slot->data != nullptr) {
                        continue;  // Committed concurrently: keep its contents.
                    }
                    std::uint8_t flags = static_cast<std::uint8_t>(region.protection);
                    if (page == region_first_page) {
                        flags |= kFlagRegionFirst;
                    }
                    if (page == region_last_page) {
                        flags |= kFlagRegionLast;
                    }
                    publish_page_locked(page << kPageShift, prepared[index].release(), flags);
                    ++published;
                }
                region.committed += published;

                complete = true;
                for (std::uint32_t page = first_page; page < end_page; ++page) {
                    const PageSlot* slot = slot_locked(page << kPageShift);
                    if (slot == nullptr || slot->data == nullptr) {
                        complete = false;
                        break;
                    }
                }
                if (complete) {
                    return static_cast<std::uint32_t>(base);
                }
            }
            // Rare concurrent decommit left some pages uncommitted; retry the
            // preparation pass for them.
            (void)complete;
        }
    }

    if (mode != AllocMode::Reserve && mode != AllocMode::ReserveCommit) {
        return kNoAddress;
    }
    if (!valid_protection(protection)) {
        return kNoAddress;
    }

    const std::uint32_t page_count = static_cast<std::uint32_t>(rounded / kPageSize);
    std::vector<std::unique_ptr<std::uint8_t[]>> prepared;
    if (mode == AllocMode::ReserveCommit) {
        // Prepare the whole zeroed backing outside the lock; only directory
        // publication happens under it.
        prepared.reserve(page_count);
        for (std::uint32_t index = 0; index < page_count; ++index) {
            prepared.emplace_back(std::make_unique<std::uint8_t[]>(kPageSize));
        }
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
    region.committed = (mode == AllocMode::ReserveCommit) ? page_count : 0;
    regions_.emplace(region.base, region);
    if (mode == AllocMode::ReserveCommit) {
        for (std::uint32_t index = 0; index < page_count; ++index) {
            publish_page_locked(
                static_cast<std::uint32_t>(base + static_cast<std::uint64_t>(index) * kPageSize),
                prepared[index].release(), region_flags(index, page_count, protection));
        }
    }
    reserved_bytes_ += rounded;
    return static_cast<std::uint32_t>(base);
}

bool MemoryArena::virtual_free(std::uint32_t address, std::uint32_t size, FreeMode mode) {
    if (mode == FreeMode::Release) {
        std::vector<std::unique_ptr<std::uint8_t[]>> released_pages;
        std::vector<std::unique_ptr<PageTable>> released_tables;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = regions_.find(address);
            if (it == regions_.end() || it->second.image) {
                return false;
            }
            if (size != 0 && size != it->second.size) {
                return false;
            }
            Region& region = it->second;
            if (region.committed != 0) {
                const std::uint32_t first_page = region.base >> kPageShift;
                const std::uint32_t end_page = first_page + region.size / kPageSize;
                std::uint32_t detached = 0;
                detach_pages_locked(first_page, end_page, released_pages, released_tables, detached);
            }
            reserved_bytes_ -= region.size;
            regions_.erase(it);
        }
        // Backing pages and empty tables are destroyed here, after unlocking.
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
        std::vector<std::unique_ptr<std::uint8_t[]>> released_pages;
        std::vector<std::unique_ptr<PageTable>> released_tables;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = find_region_locked(begin, end);
            if (it == regions_.end() || it->second.image) {
                return false;
            }
            Region& region = it->second;
            const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
            const std::uint32_t end_page = static_cast<std::uint32_t>(end >> kPageShift);
            std::uint32_t detached = 0;
            detach_pages_locked(first_page, end_page, released_pages, released_tables, detached);
            region.committed -= detached;
        }
        // `released_pages` / `released_tables` are destroyed here, after unlock.
        return true;
    }

    return false;
}

// ---------------------------------------------------------------------------
// Byte access
// ---------------------------------------------------------------------------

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
    const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
    const std::uint32_t last_page = static_cast<std::uint32_t>((end - 1) >> kPageShift);
    // Validate every page (mapped, committed, readable, and within one region)
    // before copying any byte.
    for (std::uint32_t page = first_page; page <= last_page; ++page) {
        const PageSlot* slot = slot_locked(page << kPageShift);
        if (slot == nullptr || slot->data == nullptr) {
            return false;
        }
        if ((slot->prot_flags & kProtMask) == static_cast<std::uint8_t>(MemoryProtection::NoAccess)) {
            return false;
        }
        if (page != last_page && (slot->prot_flags & kFlagRegionLast) != 0) {
            return false;
        }
        if (page != first_page && (slot->prot_flags & kFlagRegionFirst) != 0) {
            return false;
        }
    }
    std::size_t done = 0;
    for (std::uint64_t cursor = begin; cursor < end;) {
        const std::uint32_t page = static_cast<std::uint32_t>(cursor >> kPageShift);
        const PageSlot* slot = slot_locked(page << kPageShift);
        const std::size_t page_offset = static_cast<std::size_t>(cursor & kPageMask);
        const std::size_t chunk = static_cast<std::size_t>(
            std::min<std::uint64_t>(static_cast<std::uint64_t>(kPageSize) - page_offset, end - cursor));
        std::memcpy(out + done, slot->data + page_offset, chunk);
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
    const std::uint32_t first_page = static_cast<std::uint32_t>(begin >> kPageShift);
    const std::uint32_t last_page = static_cast<std::uint32_t>((end - 1) >> kPageShift);
    // Validate every page before storing the first byte: a failed write is a
    // no-op even when it crosses pages.
    for (std::uint32_t page = first_page; page <= last_page; ++page) {
        const PageSlot* slot = slot_locked(page << kPageShift);
        if (slot == nullptr || slot->data == nullptr) {
            return false;
        }
        if ((slot->prot_flags & kProtMask) != static_cast<std::uint8_t>(MemoryProtection::ReadWrite)) {
            return false;
        }
        if (page != last_page && (slot->prot_flags & kFlagRegionLast) != 0) {
            return false;
        }
        if (page != first_page && (slot->prot_flags & kFlagRegionFirst) != 0) {
            return false;
        }
    }
    std::size_t done = 0;
    for (std::uint64_t cursor = begin; cursor < end;) {
        const std::uint32_t page = static_cast<std::uint32_t>(cursor >> kPageShift);
        const PageSlot* slot = slot_locked(page << kPageShift);
        const std::size_t page_offset = static_cast<std::size_t>(cursor & kPageMask);
        const std::size_t chunk = static_cast<std::size_t>(
            std::min<std::uint64_t>(static_cast<std::uint64_t>(kPageSize) - page_offset, end - cursor));
        std::memcpy(slot->data + page_offset, in + done, chunk);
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
    result.image_regions = image_regions_;
    result.image_bytes = image_bytes_;
    result.reserved_bytes = reserved_bytes_;
    result.committed_pages = committed_pages_;
    result.committed_bytes = committed_pages_ * kPageSize;
    return result;
}

}  // namespace age::runtime
