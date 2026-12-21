#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <unordered_map>

namespace age::runtime {

// Guest-heap module skeleton.
//
// The module owns its own mutex.  There is deliberately no process-wide lock:
// each runtime module (heap, TLS/FLS registries, ...) guards only its own
// state.  No method calls guest code, so the lock is never held across a guest
// callback.
//
// Addresses are guest 32-bit EAs inside the region supplied to the
// constructor.  This is a first-fit free-list bookkeeping skeleton, not the
// final allocator.
//
// Bookkeeping is split into two host-side ordered/unordered tables:
//   * free_ranges_   ordered free extents (offset -> length), kept coalesced,
//                    so first-fit scans only free gaps and release merges with
//                    its left/right neighbours in O(log N);
//   * live_blocks_   live extents (offset -> size), so release and block_size
//                    are O(1) expected lookups instead of O(N) scans.
// Allocation counters are maintained incrementally; stats() is O(1).
class GuestHeap {
public:
    struct Stats {
        std::uint64_t region_bytes = 0;
        std::uint64_t allocated_bytes = 0;
        std::uint64_t allocated_blocks = 0;
        std::uint64_t free_bytes = 0;
        std::uint64_t high_water_bytes = 0;
        std::uint64_t free_ranges = 0;
    };

    GuestHeap() = default;
    // base must be non-zero and base + size must fit in 32 bits; otherwise the
    // heap is left empty (all allocations fail).
    GuestHeap(std::uint32_t base, std::uint32_t size);

    GuestHeap(const GuestHeap&) = delete;
    GuestHeap& operator=(const GuestHeap&) = delete;
    GuestHeap(GuestHeap&&) = delete;
    GuestHeap& operator=(GuestHeap&&) = delete;

    // Returns 0 when the request cannot be satisfied.  alignment must be a
    // power of two.  A non-zero result is a guest EA (base + offset).
    std::uint32_t allocate(std::uint32_t size, std::uint32_t alignment = 16);
    // Releases the live block starting at address.  Returns false for an
    // unknown address (never silently succeeds).
    bool release(std::uint32_t address);
    // True when address lies in the configured region (live or free).
    bool owns(std::uint32_t address) const noexcept;
    // Size of the live block at address, or 0 when address is not a live block.
    std::uint32_t block_size(std::uint32_t address) const;
    Stats stats() const;

private:
    mutable std::mutex mutex_;
    std::uint32_t base_ = 0;
    std::uint32_t size_ = 0;
    // Free extents, sorted by heap-relative offset: offset -> length.  All
    // entries are non-empty, non-overlapping, and adjacent extents are always
    // coalesced.  Together with live_blocks_ they partition [0, size_).
    std::map<std::uint32_t, std::uint32_t> free_ranges_;
    // Live blocks keyed by heap-relative offset: offset -> size.
    std::unordered_map<std::uint32_t, std::uint32_t> live_blocks_;
    std::uint64_t live_bytes_ = 0;
    std::uint64_t high_water_ = 0;
};

}  // namespace age::runtime
