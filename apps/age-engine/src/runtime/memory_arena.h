#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace age::runtime {

// Page protection attached to a mapped image or virtual reservation.
enum class MemoryProtection : std::uint8_t {
    NoAccess = 0,
    ReadOnly = 1,
    ReadWrite = 2,
};

// 32-bit guest linear address space.
//
// MemoryArena is a self-contained, platform-independent bookkeeping and
// backing store for a flat 32-bit guest address space.  It does not include
// windows.h and never touches the host virtual memory layout: every guest
// page is backed by a host heap block that is allocated only when the page is
// committed (or mapped), so reserving address space is cheap and a read or
// write can never escape the guest's declared regions.
//
// The module owns its own mutex; there is no process-wide lock.  Every public
// method takes only that lock for the duration of metadata/backing access, and
// no method calls guest code or any host callback.  No raw backing pointer is
// ever returned to the caller.
//
// Addresses are 32-bit guest EAs.  0 is used as the "no address" failure
// return; ranges are computed in 64 bits so a range reaching the end of the
// 32-bit space (base + size == 2^32) is handled without wraparound.
//
// Access helpers (rd*/wr*) are little-endian, the guest's byte order.  A
// multi-byte access must lie entirely inside one region and inside committed,
// accessible pages; out-of-bounds, uncommitted or protected accesses fail
// safely.  A failed write never modifies any byte.
class MemoryArena {
public:
    static constexpr std::uint32_t kPageSize = 4096;
    static constexpr std::uint32_t kNoAddress = 0;

    enum class AllocMode : std::uint8_t {
        // Reserve address space only.  No page is committed and no backing is
        // allocated until an AllocMode::Commit call.
        Reserve,
        // Commit currently uncommitted pages of an existing virtual (non-image)
        // reservation.  Already committed pages keep their contents.
        Commit,
        // Reserve a new address range and commit all of its pages, zeroed.
        ReserveCommit,
    };

    enum class FreeMode : std::uint8_t {
        // Drop the backing of committed pages in [address, address + size).
        // The address range stays reserved and can be committed again (fresh
        // pages are zeroed).
        Decommit,
        // Release this whole reservation.  address must be the region base.
        Release,
    };

    struct Stats {
        std::uint64_t regions = 0;                // all mapped/reserved regions
        std::uint64_t image_regions = 0;          // regions created by map_image_section
        std::uint64_t image_bytes = 0;            // page-rounded bytes of image regions
        std::uint64_t reserved_bytes = 0;         // page-rounded bytes of virtual reservations
        std::uint64_t committed_pages = 0;        // committed pages, including image pages
        std::uint64_t committed_bytes = 0;        // committed_pages * kPageSize
    };

    MemoryArena() = default;
    ~MemoryArena() = default;

    MemoryArena(const MemoryArena&) = delete;
    MemoryArena& operator=(const MemoryArena&) = delete;
    MemoryArena(MemoryArena&&) = delete;
    MemoryArena& operator=(MemoryArena&&) = delete;

    // Maps a fixed image section at [base, base + size).  base must be a
    // non-zero page-aligned address; bytes must be non-null and size non-zero.
    // The bytes are copied into arena-owned zero-padded pages, so the caller
    // may release its buffer immediately.  The page-rounded range must not
    // overlap any existing region.  Returns base on success, kNoAddress on
    // failure.
    [[nodiscard]] std::uint32_t map_image_section(std::uint32_t base, const void* bytes, std::size_t size,
                                                  MemoryProtection protection = MemoryProtection::ReadWrite);

    // Removes an image section previously mapped at base.  Returns false when
    // base is not the base of an image region.
    bool unmap_image_section(std::uint32_t base);

    // Allocates virtual pages.  size is rounded up to a page multiple.
    //
    // Reserve / ReserveCommit: hint == 0 picks the first sufficiently large
    // free gap from the arena's automatic allocation start (64 KiB); a non-zero
    // hint is rounded down to a page boundary and must be free.  The region
    // gets the given protection.
    //
    // Commit: hint must be non-zero and address an existing virtual region;
    // rounds down to a page boundary and commits the requested pages inside
    // that one region.  The region's existing protection stays in effect and
    // the protection argument is ignored.
    //
    // Returns the page-aligned base of the allocated/committed range, or
    // kNoAddress on failure (zero size, range overflow, non-zero hint below a
    // page, Commit target outside one virtual region, overlap, invalid
    // mode/protection).
    [[nodiscard]] std::uint32_t virtual_alloc(std::uint32_t hint, std::uint32_t size,
                                              AllocMode mode = AllocMode::ReserveCommit,
                                              MemoryProtection protection = MemoryProtection::ReadWrite);

    // Convenience for virtual_alloc(0, size, AllocMode::ReserveCommit,
    // MemoryProtection::ReadWrite).
    [[nodiscard]] std::uint32_t virtual_alloc(std::uint32_t size) {
        return virtual_alloc(0, size, AllocMode::ReserveCommit, MemoryProtection::ReadWrite);
    }

    // Frees virtual memory.
    //
    // Release: address must be the base of a virtual (non-image) region and
    // size must be 0 or the region's page-rounded size.  Removes the region and
    // all of its committed pages.
    //
    // Decommit: address must be page-aligned and size non-zero; [address,
    // address + size rounded up to a page) must lie inside one virtual region.
    // Committed pages in that range lose their contents and backing; the range
    // stays reserved and can be committed again.
    //
    // Returns false (without changing anything) on any validation failure.
    bool virtual_free(std::uint32_t address, std::uint32_t size = 0, FreeMode mode = FreeMode::Release);

    // Little-endian guest reads.  Return std::nullopt when any byte of the
    // access is unmapped, uncommitted, crosses a region boundary, or the
    // region is not readable.
    [[nodiscard]] std::optional<std::uint8_t> rd8(std::uint32_t address) const;
    [[nodiscard]] std::optional<std::uint16_t> rd16(std::uint32_t address) const;
    [[nodiscard]] std::optional<std::uint32_t> rd32(std::uint32_t address) const;

    // Little-endian guest writes.  Return false when any byte of the access is
    // unmapped, uncommitted, crosses a region boundary, or the region is not
    // writable.  Validation is complete before the first byte is stored, so a
    // failed write is a no-op.
    bool wr8(std::uint32_t address, std::uint8_t value);
    bool wr16(std::uint32_t address, std::uint16_t value);
    bool wr32(std::uint32_t address, std::uint32_t value);

    // Consistent snapshot of region/page accounting.
    Stats stats() const;

private:
    struct Region {
        std::uint32_t base = 0;
        std::uint32_t size = 0;
        MemoryProtection protection = MemoryProtection::ReadWrite;
        bool image = false;
        // Committed backing keyed by absolute page base.  Uncommitted pages
        // (reserve-only or decommitted) have no entry.  Each block is
        // kPageSize bytes, zero-initialized.
        std::unordered_map<std::uint32_t, std::unique_ptr<std::uint8_t[]>> pages;
    };

    using RegionMap = std::map<std::uint32_t, Region>;

    // Both return end() unless [begin, end) lies entirely inside one region.
    RegionMap::iterator find_region_locked(std::uint64_t begin, std::uint64_t end);
    RegionMap::const_iterator find_region_locked(std::uint64_t begin, std::uint64_t end) const;

    bool overlaps_locked(std::uint64_t base, std::uint64_t end) const;
    // First page-aligned free gap of at least size bytes, or 0 when none fits.
    std::uint64_t find_free_gap_locked(std::uint64_t size) const;

    bool read_bytes(std::uint32_t address, std::uint8_t* out, std::size_t size) const;
    bool write_bytes(std::uint32_t address, const std::uint8_t* in, std::size_t size);

    mutable std::mutex mutex_;
    RegionMap regions_;
};

}  // namespace age::runtime
