#pragma once

// Module 04 (memory/arena), slice S2: VA manager for the VirtualAlloc-family
// core semantics (design 04 §3.7, §4.3, §8.3 S2).
//
// VaManager owns the VirtualAlloc reservation records (allocation base/size,
// 64 KiB granularity) and delegates page state, commit, decommit, protection,
// region storage and release to the referenced Arena (S1). It does not own the
// Arena and does not keep a second page table.
//
// Scope: core reserve/commit/decommit/protect/query/release semantics with a
// typed core error. Not here: Win32 API names/flags/LastError, the 10 shim,
// value-range behavior (S1 declarations only), heap, handle table, mem::
// helpers, fault classification, stacks/TEB, product entry, pin/manifest.
//
// Thread safety: every public method serializes through an internal mutex and
// calls into Arena while holding it. Arena never calls back into VaManager, so
// the lock order is VaManager::mutex_ -> Arena's internal lock (Arena's lock is
// a leaf); there is no callback while a lock is held. Host exceptions do not
// cross the public API: allocation failures become VaError. VaManager uses
// Arena::snapshotRegion (a locked copy) for region checks/query and never
// keeps a raw region pointer. query uses the design 4 GiB user window and
// Arena page state; a narrower ArenaConfig subrange is still enforced by Arena
// for actual region/commit operations but is not exposed for query
// classification (S1 has no effective-window accessor).

#include "memory/arena.h"

#include <cstdint>
#include <map>
#include <mutex>

namespace age::engine::mem {

// VirtualAlloc reservation granularity (design 04 §3.7). Guest page state
// remains 4 KiB (kGuestPageSize).
inline constexpr std::uint32_t kVirtualAllocGranularity = 0x10000u;

enum class VaError : std::uint8_t {
    Ok = 0,
    NotInitialized,
    InvalidArgument,
    InvalidAlignment,
    OutOfRange,
    NullAddress,
    SystemWindow,
    Conflict,
    NoSpace,
    NotReserved,
    InvalidBase,
    CrossReservation,
    NotCommitted,
    RegionMismatch,
    PlatformFailure,
    OutOfMemory,
    Internal,
};

struct VaResult {
    bool ok = false;
    VaError error = VaError::Internal;
    // Raw Arena error value when an Arena call failed (platform error or the
    // high-bit internal ArenaError). Diagnostic only; this is not a Win32
    // LastError and no Win32 mapping table is defined here (module 10).
    std::uint32_t source_code = 0;
};

struct VaReserveRequest {
    std::uint64_t size = 0;   // bytes; rounded up to 64 KiB; 0 is invalid
    std::uint32_t hint = 0;   // exact address when has_hint is true
    bool has_hint = false;    // false => manager/Arena chooses the address
    bool top_down = false;    // placement preference only when has_hint is false
};

// Core mapping of the Win32 Type field: an Image region is Image, every other
// page region (including a VirtualAlloc reservation) is Private, and a free/gap
// page has None. Mapped sections are not a region kind in S1/S2.
enum class VaType : std::uint8_t { None = 0, Private = 1, Image = 2 };

struct VaQueryInfo {
    std::uint32_t base_address = 0;     // 4 KiB page-aligned reported page
    std::uint32_t allocation_base = 0;  // 0 for a free/gap page
    std::uint64_t region_size = 0;      // contiguous run from base_address
    PageState state = PageState::Free;
    Prot protect = Prot::NoAccess;
    VaType type = VaType::None;
};

struct VaQueryResult {
    bool ok = false;
    VaError error = VaError::Internal;
    VaQueryInfo info;
};

class VaManager {
public:
    explicit VaManager(Arena& arena) noexcept : arena_(arena) {}
    ~VaManager() = default;
    VaManager(const VaManager&) = delete;
    VaManager& operator=(const VaManager&) = delete;
    VaManager(VaManager&&) = delete;
    VaManager& operator=(VaManager&&) = delete;

    // Reserve a VA allocation: size rounded up to 64 KiB. has_hint=true is
    // exact: unaligned, out-of-window, or overlapping an existing Arena
    // region/value range/VA allocation fails (no silent move). has_hint=false
    // lets Arena choose; top_down is only a placement preference.
    VaResult reserve(const VaReserveRequest& request, std::uint32_t* base_out);

    // Commit pages inside one existing VA reservation. The range is rounded
    // down/up to 4 KiB pages. At least one page must be inside a reservation
    // made by this manager; a range that is not reserved or that crosses a
    // reservation boundary fails without changing anything. New pages are
    // zeroed by Arena; already committed pages keep their contents and their
    // protection is updated. Commit never reserves a new range.
    VaResult commit(std::uint32_t ea, std::uint64_t len, Prot prot);

    // Return committed/reserved pages to Reserved + NoAccess. The 64 KiB
    // reservation record stays. The rounded range must be in one VA
    // reservation.
    VaResult decommit(std::uint32_t ea, std::uint64_t len);

    // Update protection on committed guest pages (4 KiB page granularity).
    // All pages in the rounded range must be Committed. Prot is normalized by
    // Arena; execute bits only describe guest state (the host never maps this
    // memory executable). On failure nothing is changed. old_out (optional)
    // receives the old protection of the first page and is untouched on error.
    VaResult protect(std::uint32_t ea, std::uint64_t len, Prot prot,
                     Prot* old_out = nullptr);

    // Release a whole VA allocation. base must be the allocation base and
    // size must be 0 (Win32 MEM_RELEASE shape); non-base/cross/free/invalid
    // bases fail. Manager record and Arena region/page state are updated
    // together; on an Arena platform failure the Arena contract retains the
    // region and this manager retains its record (S1 release is not atomic).
    VaResult release(std::uint32_t base, std::uint64_t size = 0);

    // Query one guest EA (typed core form of VirtualQuery). Returns a 4 KiB
    // page-aligned BaseAddress, the AllocationBase, a RegionSize over
    // contiguous pages with the same state/protect/type within one allocation,
    // PageState, Protect and VaType. Free/gap is a successful result with
    // state=Free, allocation_base=0, type=None; this includes the null/low
    // page range [0,kUserBase), whose pages are never mapped and are reported
    // Free with a 4 KiB-aligned BaseAddress. A system-window address
    // (>= kSystemBase) returns ok=false (SystemWindow); NotInitialized and
    // RegionMismatch are separate failures. query uses the design 4 GiB user
    // window and Arena page state; a narrower ArenaConfig subrange is not
    // reflected in query's window classification. No host pointer is returned.
    VaQueryResult query(std::uint32_t ea) const;

private:
    struct VaAllocation {
        std::uint32_t base = 0;
        std::uint64_t size = 0;  // 64 KiB-rounded bytes
    };

    static VaResult fail(VaError error, std::uint32_t source_code = 0) noexcept;
    static bool prot_valid(Prot prot) noexcept;

    VaError classify_single(std::uint32_t ea) const noexcept;
    VaError classify_range(std::uint32_t begin, std::uint64_t end) const noexcept;

    const VaAllocation* find_containing_locked(std::uint32_t ea) const noexcept;
    bool records_overlap_locked(std::uint32_t begin,
                                std::uint64_t end) const noexcept;
    bool arena_region_matches_locked(const VaAllocation& allocation,
                                     std::uint32_t probe_ea) const;

    VaResult map_arena_error(std::uint32_t code) const noexcept;
    VaResult reserve_impl(const VaReserveRequest& request,
                          std::uint32_t* base_out);
    VaResult commit_impl(std::uint32_t ea, std::uint64_t len, Prot prot);
    VaResult decommit_impl(std::uint32_t ea, std::uint64_t len);
    VaResult protect_impl(std::uint32_t ea, std::uint64_t len, Prot prot,
                          Prot* old_out);
    VaResult release_impl(std::uint32_t base, std::uint64_t size);
    VaQueryResult query_impl(std::uint32_t ea) const;

    Arena& arena_;
    mutable std::mutex mutex_;
    std::map<std::uint32_t, VaAllocation> allocations_;
};

}  // namespace age::engine::mem
