#include "guest_heap.h"

#include <cstdint>
#include <iterator>

namespace age::runtime {
namespace {

constexpr std::uint64_t kAddressSpaceEnd = std::uint64_t{1} << 32;

}  // namespace

GuestHeap::GuestHeap(std::uint32_t base, std::uint32_t size) {
    const std::uint64_t end = static_cast<std::uint64_t>(base) + size;
    if (size == 0 || base == 0 || end > kAddressSpaceEnd) {
        return;
    }
    base_ = base;
    size_ = size;
    free_ranges_.emplace(0, size);
}

std::uint32_t GuestHeap::allocate(std::uint32_t size, std::uint32_t alignment) {
    if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (size_ == 0) {
        return 0;
    }

    const std::uint64_t mask = static_cast<std::uint64_t>(alignment) - 1;
    // First fit over the sorted free extents.  Alignment is relative to the
    // heap base, exactly as in the previous live-block scan.
    for (auto it = free_ranges_.begin(); it != free_ranges_.end(); ++it) {
        const std::uint64_t range_start = it->first;
        const std::uint64_t range_end = range_start + it->second;
        const std::uint64_t aligned = (range_start + mask) & ~mask;
        if (aligned > range_end || range_end - aligned < size) {
            continue;
        }
        const std::uint64_t block_end = aligned + size;
        const std::uint32_t offset = static_cast<std::uint32_t>(aligned);
        const std::uint32_t block_size = size;

        live_blocks_.emplace(offset, block_size);
        free_ranges_.erase(it);
        if (aligned > range_start) {
            free_ranges_.emplace(static_cast<std::uint32_t>(range_start),
                                 static_cast<std::uint32_t>(aligned - range_start));
        }
        if (block_end < range_end) {
            free_ranges_.emplace(static_cast<std::uint32_t>(block_end),
                                 static_cast<std::uint32_t>(range_end - block_end));
        }
        live_bytes_ += block_size;
        if (block_end > high_water_) {
            high_water_ = block_end;
        }
        return base_ + offset;
    }
    return 0;
}

bool GuestHeap::release(std::uint32_t address) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (size_ == 0 || address < base_) {
        return false;
    }
    const std::uint64_t offset64 = static_cast<std::uint64_t>(address) - base_;
    if (offset64 >= size_) {
        return false;
    }
    const std::uint32_t offset = static_cast<std::uint32_t>(offset64);
    const auto live = live_blocks_.find(offset);
    if (live == live_blocks_.end()) {
        return false;
    }
    const std::uint32_t block_size = live->second;
    live_blocks_.erase(live);
    live_bytes_ -= block_size;

    // Coalesce the returned extent with its immediate free neighbours.
    std::uint64_t range_start = offset;
    std::uint64_t range_end = static_cast<std::uint64_t>(offset) + block_size;
    const auto next = free_ranges_.lower_bound(offset);
    if (next != free_ranges_.begin()) {
        const auto previous = std::prev(next);
        const std::uint64_t previous_end =
            static_cast<std::uint64_t>(previous->first) + previous->second;
        if (previous_end == range_start) {
            range_start = previous->first;
            free_ranges_.erase(previous);
        }
    }
    if (next != free_ranges_.end() && next->first == range_end) {
        range_end = static_cast<std::uint64_t>(next->first) + next->second;
        free_ranges_.erase(next);
    }
    free_ranges_.emplace(static_cast<std::uint32_t>(range_start),
                         static_cast<std::uint32_t>(range_end - range_start));
    return true;
}

bool GuestHeap::owns(std::uint32_t address) const noexcept {
    if (size_ == 0) {
        return false;
    }
    const std::uint64_t value = address;
    return value >= base_ && value < static_cast<std::uint64_t>(base_) + size_;
}

std::uint32_t GuestHeap::block_size(std::uint32_t address) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (size_ == 0 || address < base_) {
        return 0;
    }
    const std::uint64_t offset64 = static_cast<std::uint64_t>(address) - base_;
    if (offset64 >= size_) {
        return 0;
    }
    const auto live = live_blocks_.find(static_cast<std::uint32_t>(offset64));
    return live == live_blocks_.end() ? 0 : live->second;
}

GuestHeap::Stats GuestHeap::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Stats result;
    result.region_bytes = size_;
    result.allocated_bytes = live_bytes_;
    result.allocated_blocks = live_blocks_.size();
    result.free_bytes = result.region_bytes - result.allocated_bytes;
    result.high_water_bytes = high_water_;
    result.free_ranges = free_ranges_.size();
    return result;
}

}  // namespace age::runtime
