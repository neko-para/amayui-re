#include "guest_heap.h"

#include <algorithm>
#include <cstdint>

namespace age::runtime {

GuestHeap::GuestHeap(std::uint32_t base, std::uint32_t size) {
    const std::uint64_t end = static_cast<std::uint64_t>(base) + size;
    if (size == 0 || base == 0 || end > (std::uint64_t{1} << 32)) {
        return;
    }
    base_ = base;
    size_ = size;
}

std::uint32_t GuestHeap::allocate(std::uint32_t size, std::uint32_t alignment) {
    if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (size_ == 0) {
        return 0;
    }

    std::uint64_t cursor = 0;
    auto fit_in_gap = [&](std::uint64_t gap_end, std::uint64_t& offset) -> bool {
        const std::uint64_t mask = static_cast<std::uint64_t>(alignment) - 1;
        const std::uint64_t aligned = (cursor + mask) & ~mask;
        if (aligned > gap_end || gap_end - aligned < size) {
            return false;
        }
        offset = aligned;
        return true;
    };
    auto insert_block = [&](std::uint32_t offset) -> std::uint32_t {
        Block block;
        block.offset = offset;
        block.size = size;
        const auto position = std::lower_bound(
            live_.begin(), live_.end(), block.offset,
            [](const Block& item, std::uint32_t value) { return item.offset < value; });
        live_.insert(position, block);
        const std::uint32_t end = offset + size;
        if (end > high_water_) {
            high_water_ = end;
        }
        return base_ + offset;
    };

    for (const Block& block : live_) {
        std::uint64_t offset = 0;
        if (fit_in_gap(block.offset, offset)) {
            return insert_block(static_cast<std::uint32_t>(offset));
        }
        const std::uint64_t block_end = static_cast<std::uint64_t>(block.offset) + block.size;
        if (block_end > cursor) {
            cursor = block_end;
        }
    }
    std::uint64_t offset = 0;
    if (fit_in_gap(size_, offset)) {
        return insert_block(static_cast<std::uint32_t>(offset));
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
    for (auto it = live_.begin(); it != live_.end(); ++it) {
        if (it->offset == offset) {
            live_.erase(it);
            return true;
        }
    }
    return false;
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
    const std::uint32_t offset = static_cast<std::uint32_t>(offset64);
    for (const Block& block : live_) {
        if (block.offset == offset) {
            return block.size;
        }
    }
    return 0;
}

GuestHeap::Stats GuestHeap::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Stats result;
    result.region_bytes = size_;
    result.high_water_bytes = high_water_;
    for (const Block& block : live_) {
        result.allocated_bytes += block.size;
        ++result.allocated_blocks;
    }
    result.free_bytes = result.region_bytes - result.allocated_bytes;
    return result;
}

}  // namespace age::runtime
