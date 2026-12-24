#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

namespace age::runtime {

// Page protection attached to a mapped image or virtual reservation.
enum class MemoryProtection : std::uint8_t {
    NoAccess = 0,
    ReadOnly = 1,
    ReadWrite = 2,
};

// 32-bit guest linear address space.
//
// MemoryArena reserves one 4 GiB-aligned, 4 GiB-long virtual address range up
// front (POSIX: mmap PROT_NONE + trim to alignment; Windows: aligned
// MEM_RESERVE) and backs the guest address space directly with that range.
// Guest pages are 4 KiB, while host protection is applied at the OS page size
// (16 KiB on macOS arm64), so a reference count / aggregated protection is
// kept per OS page: an OS page is only made PROT_NONE (or MEM_DECOMMIT) when
// every committed guest page inside it is gone.
//
// The module owns its own mutex; there is no process-wide lock.  All metadata
// operations (map / commit / decommit / release / stats and the checked
// rd*/wr* helpers) take that lock.  The hot generated-code path uses base()
// and fast_rd*/fast_wr*, which touch the reserved memory directly with no
// lock, no soft page table and no branch.
//
// Committed-page metadata is a flat bitmap over the 4 KiB guest page frame
// number; region boundaries and protections come from the region map, which
// is only consulted by the checked host/test helpers.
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

    // Reserves the 4 GiB-aligned guest address range.  Aborts if the host
    // cannot provide the reservation (there is no smaller fallback: generated
    // code relies on a stable 4 GiB-aligned base).
    MemoryArena();
    ~MemoryArena();

    MemoryArena(const MemoryArena&) = delete;
    MemoryArena& operator=(const MemoryArena&) = delete;
    MemoryArena(MemoryArena&&) = delete;
    MemoryArena& operator=(MemoryArena&&) = delete;

    // Host base of the reserved 4 GiB guest address space.  Non-null and 4 GiB
    // aligned for the lifetime of the arena.  Generated code reads/writes it
    // directly through fast_* (no lock, no bounds/protection check).
    [[nodiscard]] std::uint8_t* base() const noexcept { return base_; }

    // Lock-free, branch-free hot memory helpers over the reserved range.
    // Little-endian and safe for unaligned guest addresses: values are
    // assembled from bytes obtained with std::memcpy, so there is no
    // unaligned-load UB on any host byte order.
    [[nodiscard]] std::uint8_t fast_rd8(std::uint32_t address) const noexcept {
        return base_[address];
    }
    [[nodiscard]] std::uint16_t fast_rd16(std::uint32_t address) const noexcept {
        std::uint8_t bytes[2];
        std::memcpy(bytes, base_ + address, sizeof bytes);
        return static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes[0]) |
            static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[1]) << 8));
    }
    [[nodiscard]] std::uint32_t fast_rd32(std::uint32_t address) const noexcept {
        std::uint8_t bytes[4];
        std::memcpy(bytes, base_ + address, sizeof bytes);
        return static_cast<std::uint32_t>(bytes[0]) |
               (static_cast<std::uint32_t>(bytes[1]) << 8) |
               (static_cast<std::uint32_t>(bytes[2]) << 16) |
               (static_cast<std::uint32_t>(bytes[3]) << 24);
    }
    void fast_wr8(std::uint32_t address, std::uint8_t value) noexcept {
        base_[address] = value;
    }
    void fast_wr16(std::uint32_t address, std::uint16_t value) noexcept {
        const std::uint8_t bytes[2] = {static_cast<std::uint8_t>(value & 0xFFu),
                                       static_cast<std::uint8_t>((value >> 8) & 0xFFu)};
        std::memcpy(base_ + address, bytes, sizeof bytes);
    }
    void fast_wr32(std::uint32_t address, std::uint32_t value) noexcept {
        const std::uint8_t bytes[4] = {static_cast<std::uint8_t>(value & 0xFFu),
                                       static_cast<std::uint8_t>((value >> 8) & 0xFFu),
                                       static_cast<std::uint8_t>((value >> 16) & 0xFFu),
                                       static_cast<std::uint8_t>((value >> 24) & 0xFFu)};
        std::memcpy(base_ + address, bytes, sizeof bytes);
    }

    // Maps a fixed image section at [base, base + size).  base must be a
    // non-zero page-aligned address; bytes must be non-null and size non-zero.
    // The bytes are copied into the arena's reserved pages (zero-padded), so
    // the caller may release its buffer immediately.  The page-rounded range
    // must not overlap any existing region.  Returns base on success,
    // kNoAddress on failure.
    [[nodiscard]] std::uint32_t map_image_section(std::uint32_t base, const void* bytes, std::size_t size,
                                                  MemoryProtection protection = MemoryProtection::ReadWrite);

    // Removes an image section previously mapped at base.  Returns false when
    // base is not the base of an image region.
    bool unmap_image_section(std::uint32_t base);

    // Allocates virtual pages.  size is rounded up to a page multiple.
    //
    // Reserve / ReserveCommit: hint == 0 picks the first sufficiently large
    // free gap in the shared dynamic window
    // [layout::kDynamicBase, layout::kDynamicEnd) (see
    // runtime/address_layout.h; the GuestHeap is an explicit reservation inside
    // this window and is skipped); a non-zero hint is rounded down to a page
    // boundary and must be free.  The region gets the given protection.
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
    // Decommit: address must be page-aligned; [address, address + size rounded
    // up to a page) must lie inside one virtual region.  size may be 0 to
    // decommit from address to the end of that region.  Committed pages in
    // that range lose their contents and backing; the range stays reserved and
    // can be committed again.
    //
    // Returns false (without changing anything) on any validation failure.
    bool virtual_free(std::uint32_t address, std::uint32_t size = 0, FreeMode mode = FreeMode::Release);

    // Changes the protection of every page touched by [address, address + size)
    // inside one region.  Both the starting address and the size are rounded
    // to guest page boundaries; every touched page must be committed.  The
    // previous protection is returned through old_protection when non-null.
    // Returns false (without changing anything) on any validation failure.
    bool virtual_protect(std::uint32_t address, std::uint32_t size,
                         MemoryProtection protection,
                         MemoryProtection* old_protection = nullptr);

    // Little-endian guest reads.  Return std::nullopt when any byte of the
    // access is unmapped, uncommitted, crosses a region boundary, or the
    // region is not readable.  These checked helpers are for the host/test
    // side; generated code uses fast_rd*.
    [[nodiscard]] std::optional<std::uint8_t> rd8(std::uint32_t address) const;
    [[nodiscard]] std::optional<std::uint16_t> rd16(std::uint32_t address) const;
    [[nodiscard]] std::optional<std::uint32_t> rd32(std::uint32_t address) const;

    // Whole-range validation for host helpers that copy/fill through base().
    // [address, address + size) must not wrap the 32-bit address space and
    // must lie wholly inside one region, with every touched page committed and
    // readable (range_readable) or writable (range_writable). A zero size is
    // valid and checks nothing.
    [[nodiscard]] bool range_readable(std::uint32_t address,
                                      std::size_t size) const;
    [[nodiscard]] bool range_writable(std::uint32_t address,
                                      std::size_t size) const;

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
        // Number of committed pages belonging to this region.
        std::uint32_t committed = 0;
        // Per-page protection overrides set by virtual_protect; a missing
        // entry inherits the region protection above.  Keyed by the 32-bit
        // guest address of the page.
        std::map<std::uint32_t, std::uint8_t> page_protections;
    };

    using RegionMap = std::map<std::uint32_t, Region>;

    static constexpr std::uint32_t kPageShift = 12;
    static constexpr std::uint32_t kGuestPageCount = 1u << (32u - kPageShift);

    // Both return end() unless [begin, end) lies entirely inside one region.
    RegionMap::iterator find_region_locked(std::uint64_t begin, std::uint64_t end);
    RegionMap::const_iterator find_region_locked(std::uint64_t begin, std::uint64_t end) const;

    bool overlaps_locked(std::uint64_t base, std::uint64_t end) const;
    // First page-aligned free gap of at least size bytes, or 0 when none fits.
    std::uint64_t find_free_gap_locked(std::uint64_t size) const;

    // Committed-page bitmap helpers (4 KiB guest page index).
    bool page_committed_locked(std::uint32_t guest_page) const noexcept;
    void set_page_committed_locked(std::uint32_t guest_page) noexcept;
    void clear_page_committed_locked(std::uint32_t guest_page) noexcept;
    std::uint8_t page_protection_locked(std::uint32_t guest_page) const noexcept;

    // Host OS-page helpers.  os_page is base_ >> os_page_shift_.
    void apply_os_page_protection_locked(std::uint32_t os_page, std::uint8_t protection) noexcept;
    // Temporarily raises an OS page to host read/write (committing it first on
    // Windows) so callers can fill guest pages.  A refresh restores the
    // aggregated protection afterwards.
    void make_os_page_writable_locked(std::uint32_t os_page) noexcept;
    // Recomputes the aggregated protection of one OS page from the committed
    // guest pages inside it and applies it to the host.
    void refresh_os_page_locked(std::uint32_t os_page) noexcept;
    void refresh_os_pages_locked(std::uint64_t begin, std::uint64_t end) noexcept;

    bool read_bytes(std::uint32_t address, std::uint8_t* out, std::size_t size) const;
    bool write_bytes(std::uint32_t address, const std::uint8_t* in, std::size_t size);

    mutable std::mutex mutex_;
    RegionMap regions_;
    // One bit per 4 KiB guest page, set while that guest page is committed.
    std::vector<std::uint64_t> committed_bitmap_;
    // Host-committed OS pages and their current host protection.  A missing
    // entry means PROT_NONE / MEM_DECOMMIT.  The key is the OS page index in
    // the reserved range.
    std::map<std::uint32_t, std::uint8_t> os_pages_;
    std::uint8_t* base_ = nullptr;
    std::uint32_t os_page_size_ = kPageSize;
    std::uint32_t os_page_shift_ = kPageShift;
    // Incremental accounting for stats().
    std::uint64_t image_regions_ = 0;
    std::uint64_t image_bytes_ = 0;
    std::uint64_t reserved_bytes_ = 0;
    std::uint64_t committed_pages_ = 0;
};

}  // namespace age::runtime
