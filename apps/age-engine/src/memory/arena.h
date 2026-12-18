#pragma once

// Module 04 (memory/arena), slice S1: 4 GiB-aligned 4 GiB reservation, guest
// page state, and the region allocator / commit / decommit / protect basics.
// Design 04 §3.1, §3.2, §3.3, §3.10, §4.1-§4.3, §8.3 S1.
//
// S1 deliberately did not implement value range behavior
// (reserveValueRange/validateValueRange), reserveStack, the VA manager, the
// heap, the handle table, mem:: helpers, fault classification, threads/TLS,
// module loading, or Stage0/Full policy selection. The stack section below
// (StackRequest/StackRegion/reserveStack/releaseStack) is the S6/A8 minimum;
// value-range behavior, heap, handle table, mem:: helpers, fault
// classification, threads/TLS and module loading remain out of scope here.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::mem {

// Guest value-domain constants (design 04 §4.1).
inline constexpr std::uint32_t kUserBase = 0x00010000u;
inline constexpr std::uint32_t kUserLimit = 0x80000000u;
inline constexpr std::uint32_t kSystemBase = 0x80000000u;

// Guest page size and arena reservation size (design 04 §3.1, §3.3).
inline constexpr std::uint32_t kGuestPageSize = 0x1000u;
inline constexpr std::uint64_t kGuestArenaSize = 1ull << 32;

// Internal diagnostic codes. Platform failures use the platform error value
// (errno on POSIX, GetLastError on Windows) directly; internal failures carry
// the high bit and the values below. Mapping to Win32 LastError is module 10's
// job in a later slice.
inline constexpr std::uint32_t kInternalErrorFlag = 0x80000000u;

enum class ArenaError : std::uint32_t {
    AlreadyInitialized = kInternalErrorFlag | 1u,
    InvalidArgument = kInternalErrorFlag | 2u,
    NotInitialized = kInternalErrorFlag | 3u,
    OutOfMemory = kInternalErrorFlag | 4u,
    RegionNotFound = kInternalErrorFlag | 5u,
    RegionOverlap = kInternalErrorFlag | 6u,
    OutOfRange = kInternalErrorFlag | 7u,
    NotReserved = kInternalErrorFlag | 8u,
    NoAlignedBase = kInternalErrorFlag | 9u,
    HostPageGranularity = kInternalErrorFlag | 10u,
    NoSpace = kInternalErrorFlag | 11u,
};

enum class RegionKind : u8 {
    Null,
    Image,
    Heap,
    Virtual,
    Stack,
    StackGuard,
    Teb,
    Peb,
    Tls,
    Materialized,
    Other,
};

struct ReserveRequest {
    std::uint64_t size = 0;             // bytes; rounded up to a guest page
    std::uint32_t align = 0x1000;       // power of two; guest page minimum
    RegionKind kind = RegionKind::Other;
    bool fixed = false;                 // fixedBase must be exactly available
    std::uint32_t fixedBase = 0;
    bool preferHigh = true;             // non-fixed placement preference
};

struct Result {
    bool ok = false;
    std::uint32_t error = 0;            // platform error or ArenaError
};

struct Region {
    std::uint32_t begin = 0;
    std::uint32_t end = 0;              // [begin, end)
    RegionKind kind = RegionKind::Other;
    const char* name = nullptr;         // diagnostic only; not read in trap context
};

// Value ranges are not pages and have no page state. The types and the Arena
// declarations below reserve the interface/overlap constraint from design
// 04 §4.2; S1 does not implement their behavior (no definitions are linked).
enum class ValueDomain : u8 { WinHandle, ModuleFake, SyntheticFn, Other };

struct ValueRange {
    ValueDomain domain = ValueDomain::Other;
    std::uint32_t begin = 0;
    std::uint32_t end = 0;              // [begin, end)
};

// Stack region request/result (design 04 §4.2/§4.8, A8; consumed by 05
// StackDesc). The request's sizes must already obey the guest/host page
// contract: usable_bytes is a non-zero multiple of the guest 4 KiB page;
// guard_bytes is a non-zero multiple of the host page and at least one host
// page. The base is aligned to max(align, host page). On success the returned
// sizes are the request's (unrounded) values.
struct StackRequest {
    std::uint64_t usable_bytes = 0;      // usable stack area, excluding guard
    std::uint64_t guard_bytes = 0;       // bottom NOACCESS guard (>= 1 OS page)
    std::uint32_t align = 0x10000;       // region base alignment
};

// Stack region description (design 04 §4.2/§4.8, A8/P4). base/guard_base are
// the guard-start address (region_low); usable_low = base + guard_bytes is the
// usable start (TEB StackLimit), never base; top = usable_low + usable_bytes
// (TEB StackBase). host_base/host_top are host pointers for the host-only
// StackDesc, never guest-visible data.
struct StackRegion {
    std::uint32_t base = 0;              // region_low (guard start)
    std::uint32_t guard_base = 0;        // == base
    std::uint32_t usable_low = 0;        // base + guard_bytes
    std::uint32_t top = 0;               // usable_low + usable_bytes
    std::uint64_t usable_bytes = 0;
    std::uint64_t guard_bytes = 0;
    std::uintptr_t host_base = 0;        // host(base); host-only, not in guest data
    std::uintptr_t host_top = 0;         // host(top)
};

struct ArenaConfig {
    std::uint64_t alignment = kGuestArenaSize;   // must be 4 GiB
    std::uint32_t user_base = kUserBase;
    std::uint32_t user_limit = kUserLimit;
};

enum class PageState : u8 { Free = 0, Reserved = 1, Committed = 2 };

// Normalized protection stored per guest page. Execute bits describe guest
// state only; the host never maps arena memory executable (design 04 §3.3).
enum class Prot : u8 {
    NoAccess = 0,
    Read,
    ReadWrite,
    Execute,
    ReadExecute,
    ReadWriteExecute,
};

struct PageInfo {
    PageState state = PageState::Free;
    Prot prot = Prot::NoAccess;
    RegionKind region = RegionKind::Other;
    bool guard = false;
    bool image_code = false;
};

class Arena {
public:
    Arena() noexcept = default;
    ~Arena();
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
    Arena(Arena&&) = delete;
    Arena& operator=(Arena&&) = delete;

    // Select a 4 GiB-aligned, >= 4 GiB host reservation. The candidate search
    // and final base are platform-provided; there is no single hard-coded
    // base. On failure, err carries the attempted candidates/platform errors.
    Result init(const ArenaConfig& cfg, std::string* err);

    std::uintptr_t base() const noexcept;
    std::uint8_t* host(std::uint32_t ea) const noexcept;
    Result guestOf(const void* host_ptr, std::uint32_t* out) const noexcept;
    bool containsHost(std::uintptr_t host_addr) const noexcept;

    // Region reservation (address range only, not committed). Overlapping an
    // existing region or a value range fails; fixed requests are exact.
    Result reserveRegion(const ReserveRequest& req, std::uint32_t* base_out);
    // Stack region (04 S6/A8): reserve one contiguous block, mark the bottom
    // guard_bytes as RegionKind::StackGuard with a true host NOACCESS guard,
    // and pre-commit the usable area as RegionKind::Stack/ReadWrite. On failure
    // *out is cleared and no region remains (validation/platform failures are
    // rolled back on a best-effort basis; see releaseStack for the non-atomic
    // platform-failure caveat).
    Result reserveStack(const StackRequest& req, StackRegion* out);
    // Release exactly the guard + usable regions described by a StackRegion
    // returned by reserveStack. Structural mismatch fails without releasing.
    // If a platform release fails after the guard region was released, the
    // remaining usable region stays (Arena releases are not atomic).
    Result releaseStack(const StackRegion& region);
    // On a platform release failure this returns the real platform error; the
    // region's pages/host protections may already be partially released, and
    // the region record is intentionally kept (no rollback). Treat a failed
    // release as a diagnostic/error path, not as an atomic operation.
    Result releaseRegion(std::uint32_t base);
    // Diagnostic lookup. The returned pointer is owned by the arena and is
    // invalidated by a later reserve/release mutation; do not use in trap
    // context (design 04 §3.10).
    const Region* regionOf(std::uint32_t ea) const;
    // Read-only copy lookup for callers that must not retain the diagnostic
    // pointer across a later Arena mutation (04 S2 VA manager query/checks).
    // Copies the region while holding the Arena state lock; returns false when
    // ea is in no region. regionOf's existing semantics are unchanged.
    bool snapshotRegion(std::uint32_t ea, Region* out) const;

    // Reserved API surface for a later slice. S1 has no definitions for these
    // two functions; reserveRegion still rejects overlaps with the internal
    // value-range table so the overlap invariant has one place to live.
    Result reserveValueRange(ValueDomain domain, std::uint32_t begin,
                             std::uint32_t size, ValueRange* out = nullptr);
    bool validateValueRange(ValueDomain domain, std::uint32_t value) const;

    // Guest 4 KiB page operations. Host alignment/coarsening is internal.
    //
    // Host-protection coarsening (S1 ruling): a host page gets a real
    // mprotect/VirtualProtect only when all *committed* guest pages in that
    // host page have the same Prot. Uncommitted guest pages do not participate,
    // so a Read-only committed page is not widened to host RW merely because a
    // neighbouring guest page is still uncommitted. Mixed committed protections
    // leave the host page RW. Full checked helpers still reject by guest 4 KiB
    // page state; Stage0 accepts this host-page coarsening (design 04 §3.3 /
    // A19).
    Result commit(std::uint32_t ea, std::uint64_t len, Prot prot,
                  bool zero_new = true);
    // Requested guest pages return to Reserved with prot = NoAccess (even a
    // Reserved page that was previously changed by protect); regionKind/guard/
    // image_code bits are retained. New commit of those pages is zeroed.
    Result decommit(std::uint32_t ea, std::uint64_t len);
    Result protect(std::uint32_t ea, std::uint64_t len, Prot prot,
                   Prot* old_out = nullptr);
    PageInfo page(std::uint32_t ea) const noexcept;  // lock-free read

private:
    Result fail(ArenaError error) const noexcept;
    PageInfo pageInfoAtGuestPage(std::uint64_t page_index) const noexcept;
    // Split the single Stack reservation returned by reserveRegion into the
    // guard (StackGuard) and usable (Stack) region records and mark the guard
    // pages. Called only by reserveStack.
    Result splitStackRegions(std::uint32_t base, std::uint64_t guard_bytes,
                             std::uint64_t usable_bytes);

    std::uintptr_t base_ = 0;
    std::uint32_t user_base_ = kUserBase;
    std::uint32_t user_limit_ = kUserLimit;
    std::uint32_t host_page_size_ = 0;
    std::unique_ptr<std::atomic<std::uint32_t>[]> pages_;
    mutable std::mutex state_mutex_;
    std::map<std::uint32_t, Region> regions_;
    std::vector<ValueRange> value_ranges_;  // populated only by a later slice
};

}  // namespace age::engine::mem
