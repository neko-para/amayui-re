// Module 04 S6 / Module 05 S1 minimal stack slice probe.
// Verifies the 04 StackRegion/reserveStack/releaseStack contract (guard start,
// usable start, top, host bounds, true NOACCESS guard, pre-committed usable,
// write/read, release and failure paths) and the 05 StackDesc / guest x86 TEB
// field mapping (usable_low from StackRegion.usable_low, not base).
//
// NOT tested here because they are not implemented in this slice: host SP
// switching, thread entry, GuestThreadCtx/thread table, actual TEB writes,
// TLS/FLS/PTD, guard fault/exception handling. No host switch stub exists.
//
// It asserts design invariants only (no game, save, or corpus data; no final
// arena base value is hard-coded) and prints the observed readings.

#include "memory/arena.h"
#include "threads/stack_desc.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_param.h>
#include <mach/vm_region.h>
#endif
#endif

namespace {

using age::engine::mem::Arena;
using age::engine::mem::ArenaConfig;
using age::engine::mem::PageInfo;
using age::engine::mem::PageState;
using age::engine::mem::Prot;
using age::engine::mem::Region;
using age::engine::mem::RegionKind;
using age::engine::mem::ReserveRequest;
using age::engine::mem::Result;
using age::engine::mem::StackRegion;
using age::engine::mem::StackRequest;
using age::engine::mem::kGuestPageSize;
using age::engine::mem::kUserBase;
using age::engine::mem::kUserLimit;
using age::engine::threads::GuestTebStackFields;
using age::engine::threads::StackDesc;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

const char* state_name(PageState state) {
    switch (state) {
        case PageState::Free:
            return "free";
        case PageState::Reserved:
            return "reserved";
        case PageState::Committed:
            return "committed";
    }
    return "?";
}

const char* prot_name(Prot prot) {
    switch (prot) {
        case Prot::NoAccess:
            return "noaccess";
        case Prot::Read:
            return "read";
        case Prot::ReadWrite:
            return "readwrite";
        case Prot::Execute:
            return "execute";
        case Prot::ReadExecute:
            return "readexecute";
        case Prot::ReadWriteExecute:
            return "readwriteexecute";
    }
    return "?";
}

const char* region_name(RegionKind kind) {
    switch (kind) {
        case RegionKind::Null:
            return "null";
        case RegionKind::Image:
            return "image";
        case RegionKind::Heap:
            return "heap";
        case RegionKind::Virtual:
            return "virtual";
        case RegionKind::Stack:
            return "stack";
        case RegionKind::StackGuard:
            return "stackguard";
        case RegionKind::Teb:
            return "teb";
        case RegionKind::Peb:
            return "peb";
        case RegionKind::Tls:
            return "tls";
        case RegionKind::Materialized:
            return "materialized";
        case RegionKind::Other:
            return "other";
    }
    return "?";
}

std::uint32_t host_page_size() {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    ::GetSystemInfo(&info);
    return static_cast<std::uint32_t>(info.dwPageSize);
#else
    const long value = ::sysconf(_SC_PAGESIZE);
    return value > 0 ? static_cast<std::uint32_t>(value) : 0u;
#endif
}

enum class HostAccessObserved { Unknown, None, Read, ReadWrite, Other };

const char* host_access_name(HostAccessObserved access) {
    switch (access) {
        case HostAccessObserved::Unknown:
            return "unknown";
        case HostAccessObserved::None:
            return "none";
        case HostAccessObserved::Read:
            return "read";
        case HostAccessObserved::ReadWrite:
            return "readwrite";
        case HostAccessObserved::Other:
            return "other";
    }
    return "?";
}

HostAccessObserved host_access_at(const Arena& arena, std::uint32_t ea) {
#if defined(__APPLE__)
    mach_vm_address_t address =
        static_cast<mach_vm_address_t>(
            reinterpret_cast<std::uintptr_t>(arena.host(ea)));
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object_name = MACH_PORT_NULL;
    const kern_return_t result = ::mach_vm_region(
        ::mach_task_self(), &address, &size, VM_REGION_BASIC_INFO_64,
        reinterpret_cast<vm_region_info_t>(&info), &count, &object_name);
    if (result != KERN_SUCCESS) return HostAccessObserved::Unknown;
    if (object_name != MACH_PORT_NULL) {
        ::mach_port_deallocate(::mach_task_self(), object_name);
    }
    const vm_prot_t protection = info.protection;
    if ((protection & VM_PROT_EXECUTE) != 0) return HostAccessObserved::Other;
    if (protection == 0) return HostAccessObserved::None;
    if ((protection & VM_PROT_READ) != 0 &&
        (protection & VM_PROT_WRITE) != 0) {
        return HostAccessObserved::ReadWrite;
    }
    if ((protection & VM_PROT_READ) != 0) return HostAccessObserved::Read;
    return HostAccessObserved::Other;
#elif defined(_WIN32)
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(arena.host(ea), &mbi, sizeof(mbi)) == 0) {
        return HostAccessObserved::Unknown;
    }
    if (mbi.State != MEM_COMMIT) return HostAccessObserved::None;
    if (mbi.Protect == PAGE_NOACCESS) return HostAccessObserved::None;
    if (mbi.Protect == PAGE_READONLY) return HostAccessObserved::Read;
    if (mbi.Protect == PAGE_READWRITE) return HostAccessObserved::ReadWrite;
    return HostAccessObserved::Other;
#else
    (void)arena;
    (void)ea;
    return HostAccessObserved::Unknown;
#endif
}

bool guest_page_is_zero(const Arena& arena, std::uint32_t ea) {
    const std::uint8_t* bytes = arena.host(ea);
    for (std::uint32_t i = 0; i < kGuestPageSize; ++i) {
        if (bytes[i] != 0) return false;
    }
    return true;
}

bool guest_page_is_filled(const Arena& arena, std::uint32_t ea,
                          std::uint8_t value) {
    const std::uint8_t* bytes = arena.host(ea);
    for (std::uint32_t i = 0; i < kGuestPageSize; ++i) {
        if (bytes[i] != value) return false;
    }
    return true;
}

void print_page(const char* label, std::uint32_t ea, const PageInfo& info) {
    std::printf(
        "[stack] %s ea=0x%08x state=%s prot=%s region=%s guard=%s "
        "image_code=%s\n",
        label, ea, state_name(info.state), prot_name(info.prot),
        region_name(info.region), info.guard ? "yes" : "no",
        info.image_code ? "yes" : "no");
}

void print_host_access(const char* label, std::uint32_t ea,
                       HostAccessObserved access) {
    std::printf("[stack] %s ea=0x%08x host_access=%s\n", label, ea,
                host_access_name(access));
}

void print_stack_region(const char* label, const StackRegion& region) {
    std::printf(
        "[stack] %s base=0x%08x guard_base=0x%08x usable_low=0x%08x "
        "top=0x%08x guard_bytes=0x%llx usable_bytes=0x%llx "
        "host_base=0x%llx host_top=0x%llx\n",
        label, region.base, region.guard_base, region.usable_low, region.top,
        static_cast<unsigned long long>(region.guard_bytes),
        static_cast<unsigned long long>(region.usable_bytes),
        static_cast<unsigned long long>(region.host_base),
        static_cast<unsigned long long>(region.host_top));
}

}  // namespace

int main() {
    Arena arena;
    ArenaConfig config;
    std::string error;
    Result result = arena.init(config, &error);
    if (!result.ok) {
        std::fprintf(stderr,
                     "age-engine-05-stack-region: Arena::init failed: %s "
                     "(error=0x%08x)\n",
                     error.c_str(), result.error);
        return 1;
    }

    const std::uint32_t host_page = host_page_size();
    CHECK(host_page >= kGuestPageSize);
    std::printf("[stack] host_page=%u guest_page=%u\n", host_page,
                kGuestPageSize);

    const std::uint32_t guard_bytes =
        host_page >= 0x10000u ? host_page : 0x10000u;
    const std::uint32_t usable_bytes = 0x40000u;
    CHECK((guard_bytes % host_page) == 0);
    CHECK((usable_bytes % kGuestPageSize) == 0);

    StackRequest request;
    request.usable_bytes = usable_bytes;
    request.guard_bytes = guard_bytes;
    request.align = 0x10000;

    // ---- reserveStack + StackRegion bounds/guard/usable ----
    StackRegion region;
    result = arena.reserveStack(request, &region);
    if (!result.ok) {
        std::fprintf(stderr,
                     "age-engine-05-stack-region: reserveStack failed: "
                     "error=0x%08x\n",
                     result.error);
        return 1;
    }
    print_stack_region("region", region);
    CHECK(region.base != 0);
    CHECK(region.base >= kUserBase);
    CHECK(region.top <= kUserLimit);
    CHECK(region.base % request.align == 0);
    CHECK((region.base % host_page) == 0);
    CHECK(region.guard_base == region.base);
    CHECK(region.guard_bytes == guard_bytes);
    CHECK(region.usable_bytes == usable_bytes);
    CHECK(region.usable_low == region.base + region.guard_bytes);
    CHECK(region.usable_low != region.base);
    CHECK(region.usable_low == region.base + guard_bytes);
    CHECK(region.top == region.usable_low + region.usable_bytes);
    CHECK((region.top % 16u) == 0);
    CHECK(region.host_base ==
          reinterpret_cast<std::uintptr_t>(arena.host(region.base)));
    CHECK(region.host_top ==
          reinterpret_cast<std::uintptr_t>(arena.host(region.top)));
    CHECK(region.host_top - region.host_base ==
          region.guard_bytes + region.usable_bytes);

    Region guard_region;
    CHECK(arena.snapshotRegion(region.base, &guard_region));
    CHECK(guard_region.kind == RegionKind::StackGuard);
    CHECK(guard_region.begin == region.base);
    CHECK(guard_region.end == region.usable_low);
    Region usable_region;
    CHECK(arena.snapshotRegion(region.usable_low, &usable_region));
    CHECK(usable_region.kind == RegionKind::Stack);
    CHECK(usable_region.begin == region.usable_low);
    CHECK(usable_region.end == region.top);

    // Guard pages: Reserved + NoAccess + guard flag + StackGuard kind, and the
    // host mapping must be truly NOACCESS.
    for (std::uint64_t ea = region.base; ea < region.usable_low;
         ea += kGuestPageSize) {
        const PageInfo info = arena.page(static_cast<std::uint32_t>(ea));
        CHECK(info.state == PageState::Reserved);
        CHECK(info.prot == Prot::NoAccess);
        CHECK(info.region == RegionKind::StackGuard);
        CHECK(info.guard);
        CHECK(!info.image_code);
    }
    print_page("guard-first", region.base, arena.page(region.base));
    print_page("guard-last", region.usable_low - kGuestPageSize,
               arena.page(region.usable_low - kGuestPageSize));
    const HostAccessObserved guard_host =
        host_access_at(arena, region.base);
    const HostAccessObserved guard_host_last =
        host_access_at(arena, region.usable_low - kGuestPageSize);
    print_host_access("guard-first", region.base, guard_host);
    print_host_access("guard-last", region.usable_low - kGuestPageSize,
                      guard_host_last);
    if (guard_host != HostAccessObserved::Unknown) {
        CHECK(guard_host == HostAccessObserved::None);
        CHECK(guard_host_last == HostAccessObserved::None);
    }

    // Usable pages: pre-committed Stack/ReadWrite, zero-initialized.
    for (std::uint64_t ea = region.usable_low; ea < region.top;
         ea += kGuestPageSize) {
        const PageInfo info = arena.page(static_cast<std::uint32_t>(ea));
        CHECK(info.state == PageState::Committed);
        CHECK(info.prot == Prot::ReadWrite);
        CHECK(info.region == RegionKind::Stack);
        CHECK(!info.guard);
        CHECK(!info.image_code);
    }
    print_page("usable-first", region.usable_low,
               arena.page(region.usable_low));
    print_page("usable-last", region.top - kGuestPageSize,
               arena.page(region.top - kGuestPageSize));
    const HostAccessObserved usable_host =
        host_access_at(arena, region.usable_low);
    print_host_access("usable-first", region.usable_low, usable_host);
    if (usable_host != HostAccessObserved::Unknown) {
        CHECK(usable_host == HostAccessObserved::ReadWrite);
    }
    CHECK(guest_page_is_zero(arena, region.usable_low));
    CHECK(guest_page_is_zero(arena, region.top - kGuestPageSize));

    // Explicit guard protect call must keep the guard NoAccess (old value is
    // NoAccess) and not disturb the host guard mapping.
    Prot old_prot = Prot::ReadWrite;
    CHECK(arena.protect(region.base, region.guard_bytes, Prot::NoAccess,
                        &old_prot)
              .ok);
    CHECK(old_prot == Prot::NoAccess);
    CHECK(arena.page(region.base).prot == Prot::NoAccess);
    if (guard_host != HostAccessObserved::Unknown) {
        CHECK(host_access_at(arena, region.base) == HostAccessObserved::None);
    }

    // Usable write/read and idempotent commit (committed content retained).
    std::memset(arena.host(region.usable_low), 0xA5, kGuestPageSize);
    std::memset(arena.host(region.top - kGuestPageSize), 0x5A, kGuestPageSize);
    CHECK(guest_page_is_filled(arena, region.usable_low, 0xA5));
    CHECK(guest_page_is_filled(arena, region.top - kGuestPageSize, 0x5A));
    CHECK(arena.commit(region.usable_low, region.usable_bytes, Prot::ReadWrite)
              .ok);
    CHECK(guest_page_is_filled(arena, region.usable_low, 0xA5));
    CHECK(guest_page_is_filled(arena, region.top - kGuestPageSize, 0x5A));

    // ---- 05 StackDesc + guest TEB field mapping ----
    StackDesc desc;
    CHECK(age::engine::threads::makeStackDesc(region, &desc));
    CHECK(desc.region_low == region.base);
    CHECK(desc.guard_bytes == region.guard_bytes);
    CHECK(desc.usable_low == region.usable_low);
    CHECK(desc.usable_low != region.base);
    CHECK(desc.usable_low == region.base + region.guard_bytes);
    CHECK(desc.top == region.top);
    CHECK(desc.usable_bytes == region.usable_bytes);
    CHECK(desc.guarantee_bytes == 0);
    CHECK(desc.host_base == region.host_base);
    CHECK(desc.host_top == region.host_top);
    CHECK(desc.region_kind == RegionKind::Stack);
    CHECK(desc.owner == nullptr);
    std::printf(
        "[stack] stackdesc region_low=0x%08x guard_bytes=0x%x usable_low=0x%08x "
        "top=0x%08x usable_bytes=0x%x region_kind=%s\n",
        desc.region_low, desc.guard_bytes, desc.usable_low, desc.top,
        desc.usable_bytes, region_name(desc.region_kind));

    GuestTebStackFields teb =
        age::engine::threads::makeGuestTebStackFields(desc);
    CHECK(teb.stack_base == region.top);
    CHECK(teb.stack_limit == region.usable_low);
    CHECK(teb.stack_limit != region.base);
    CHECK(teb.stack_limit == region.base + region.guard_bytes);
    CHECK(age::engine::threads::kGuestTebStackBaseOffset == 0x04);
    CHECK(age::engine::threads::kGuestTebStackLimitOffset == 0x08);
    std::printf(
        "[stack] guest_teb stack_base=0x%08x(+0x%x) "
        "stack_limit=0x%08x(+0x%x)\n",
        teb.stack_base, age::engine::threads::kGuestTebStackBaseOffset,
        teb.stack_limit, age::engine::threads::kGuestTebStackLimitOffset);

    // Invalid StackRegion -> makeStackDesc fails and leaves *out untouched.
    StackDesc sentinel_desc;
    sentinel_desc.usable_low = 0x12345678u;
    StackRegion bad_region = region;
    bad_region.usable_low = bad_region.base;  // the classic P4 mistake
    CHECK(!age::engine::threads::makeStackDesc(bad_region, &sentinel_desc));
    CHECK(sentinel_desc.usable_low == 0x12345678u);
    bad_region = region;
    bad_region.host_top = bad_region.host_base;
    CHECK(!age::engine::threads::makeStackDesc(bad_region, &sentinel_desc));
    CHECK(sentinel_desc.usable_low == 0x12345678u);
    CHECK(!age::engine::threads::makeStackDesc(region, nullptr));

    // ---- releaseStack + failed release path ----
    StackRegion bad_release = region;
    bad_release.usable_low = bad_release.base;
    CHECK(!arena.releaseStack(bad_release).ok);
    CHECK(arena.page(region.usable_low).state == PageState::Committed);
    Region still_there;
    CHECK(arena.snapshotRegion(region.base, &still_there));
    CHECK(still_there.kind == RegionKind::StackGuard);

    bad_release = region;
    bad_release.host_top = bad_release.host_base;
    CHECK(!arena.releaseStack(bad_release).ok);
    CHECK(arena.page(region.usable_low).state == PageState::Committed);

    result = arena.releaseStack(region);
    CHECK(result.ok);
    CHECK(arena.page(region.base).state == PageState::Free);
    CHECK(arena.page(region.usable_low).state == PageState::Free);
    CHECK(arena.page(region.top - kGuestPageSize).state == PageState::Free);
    CHECK(!arena.snapshotRegion(region.base, &still_there));
    CHECK(!arena.snapshotRegion(region.usable_low, &still_there));
    const HostAccessObserved released_guard =
        host_access_at(arena, region.base);
    const HostAccessObserved released_usable =
        host_access_at(arena, region.usable_low);
    print_host_access("released-guard", region.base, released_guard);
    print_host_access("released-usable", region.usable_low, released_usable);
    if (released_guard != HostAccessObserved::Unknown) {
        CHECK(released_guard == HostAccessObserved::None);
    }
    if (released_usable != HostAccessObserved::Unknown) {
        CHECK(released_usable == HostAccessObserved::None);
    }
    CHECK(!arena.releaseStack(region).ok);  // double release fails

    // ---- validation failure paths: out is cleared, no region is left ----
    StackRegion failed;
    failed.base = 0xDEADBEEFu;
    StackRequest invalid = request;
    invalid.usable_bytes = 0;
    CHECK(!arena.reserveStack(invalid, &failed).ok);
    CHECK(failed.base == 0);

    failed.base = 0xDEADBEEFu;
    invalid = request;
    invalid.guard_bytes = 0;
    CHECK(!arena.reserveStack(invalid, &failed).ok);
    CHECK(failed.base == 0);

    failed.base = 0xDEADBEEFu;
    invalid = request;
    invalid.usable_bytes = kGuestPageSize + 1u;
    CHECK(!arena.reserveStack(invalid, &failed).ok);
    CHECK(failed.base == 0);

    failed.base = 0xDEADBEEFu;
    invalid = request;
    invalid.guard_bytes = static_cast<std::uint64_t>(host_page) + 1u;
    CHECK(!arena.reserveStack(invalid, &failed).ok);
    CHECK(failed.base == 0);

    failed.base = 0xDEADBEEFu;
    invalid = request;
    invalid.align = 0;
    CHECK(!arena.reserveStack(invalid, &failed).ok);
    CHECK(failed.base == 0);

    failed.base = 0xDEADBEEFu;
    invalid = request;
    invalid.align = 3;
    CHECK(!arena.reserveStack(invalid, &failed).ok);
    CHECK(failed.base == 0);

    failed.base = 0xDEADBEEFu;
    invalid = request;
    invalid.usable_bytes = std::numeric_limits<std::uint64_t>::max();
    CHECK(!arena.reserveStack(invalid, &failed).ok);
    CHECK(failed.base == 0);

    failed.base = 0xDEADBEEFu;
    invalid = request;
    invalid.guard_bytes = std::numeric_limits<std::uint64_t>::max();
    CHECK(!arena.reserveStack(invalid, &failed).ok);
    CHECK(failed.base == 0);

    CHECK(!arena.reserveStack(request, nullptr).ok);

    // A valid reserve still works after the failures (no half-built region).
    StackRegion after_failures;
    CHECK(arena.reserveStack(request, &after_failures).ok);
    CHECK(after_failures.usable_low ==
          after_failures.base + after_failures.guard_bytes);
    CHECK(arena.releaseStack(after_failures).ok);

    // ---- no-space failure: no partial region and out cleared ----
    ReserveRequest blocker;
    blocker.size =
        static_cast<std::uint64_t>(kUserLimit) - kUserBase - 0x10000ull;
    blocker.align = kGuestPageSize;
    blocker.kind = RegionKind::Other;
    blocker.fixed = true;
    blocker.fixedBase = kUserBase;
    std::uint32_t blocker_base = 0;
    CHECK(arena.reserveRegion(blocker, &blocker_base).ok);
    CHECK(blocker_base == kUserBase);
    // The last 64 KiB stays free. A stack needing more than that cannot fit.
    failed.base = 0xDEADBEEFu;
    StackRequest too_big;
    too_big.guard_bytes = guard_bytes;
    too_big.usable_bytes = 0x20000u;
    too_big.align = 0x10000;
    CHECK(static_cast<std::uint64_t>(too_big.guard_bytes) +
              too_big.usable_bytes >
          0x10000ull);
    CHECK(!arena.reserveStack(too_big, &failed).ok);
    CHECK(failed.base == 0);
    Region probe;
    for (std::uint32_t ea = kUserLimit - 0x10000u; ea < kUserLimit;
         ea += kGuestPageSize) {
        CHECK(arena.page(ea).state == PageState::Free);
    }
    CHECK(!arena.snapshotRegion(kUserLimit - 0x10000u, &probe));
    CHECK(arena.releaseRegion(kUserBase).ok);

    // ---- guard host protection after a prior partial release ----
    // A partial release can leave a free host page accessible (S1 release
    // contract). reserveStack must force the guard host page back to
    // NOACCESS, not merely rely on the arena's initial protection.
    const std::uint32_t forced_base = kUserLimit - 0x40000u;  // 64 KiB aligned
    const std::uint64_t forced_total =
        static_cast<std::uint64_t>(host_page) + host_page;
    CHECK(forced_base % 0x10000u == 0);
    CHECK(static_cast<std::uint64_t>(forced_base) + forced_total <=
          kUserLimit);
    bool poison_attempted = false;
    if (host_page > kGuestPageSize) {
        ReserveRequest poison;
        poison.size = kGuestPageSize;
        poison.align = kGuestPageSize;
        poison.kind = RegionKind::Other;
        poison.fixed = true;
        poison.fixedBase = forced_base + kGuestPageSize;
        std::uint32_t poison_base = 0;
        CHECK(arena.reserveRegion(poison, &poison_base).ok);
        CHECK(poison_base == forced_base + kGuestPageSize);
        CHECK(arena.commit(poison_base, poison.size, Prot::ReadWrite).ok);
        CHECK(arena.releaseRegion(poison_base).ok);
        poison_attempted = true;
        const HostAccessObserved poison_access =
            host_access_at(arena, forced_base);
        print_host_access("poisoned-host-page", forced_base, poison_access);
        if (poison_access != HostAccessObserved::Unknown) {
            CHECK(poison_access == HostAccessObserved::ReadWrite);
        }
    }

    ReserveRequest blocker_above;
    blocker_above.size = static_cast<std::uint64_t>(kUserLimit) -
                         forced_base - forced_total;
    blocker_above.align = kGuestPageSize;
    blocker_above.kind = RegionKind::Other;
    blocker_above.fixed = true;
    blocker_above.fixedBase = forced_base + static_cast<std::uint32_t>(forced_total);
    std::uint32_t blocker_above_base = 0;
    CHECK(arena.reserveRegion(blocker_above, &blocker_above_base).ok);
    CHECK(blocker_above_base ==
          forced_base + static_cast<std::uint32_t>(forced_total));

    StackRequest forced_request;
    forced_request.guard_bytes = host_page;
    forced_request.usable_bytes = host_page;
    forced_request.align = 0x10000;
    StackRegion forced_stack;
    result = arena.reserveStack(forced_request, &forced_stack);
    CHECK(result.ok);
    CHECK(forced_stack.base == forced_base);
    CHECK(forced_stack.usable_low == forced_base + host_page);
    CHECK(forced_stack.top == forced_base + forced_total);
    print_stack_region("forced-region", forced_stack);
    const HostAccessObserved forced_guard =
        host_access_at(arena, forced_stack.base);
    const HostAccessObserved forced_usable =
        host_access_at(arena, forced_stack.usable_low);
    print_host_access("forced-guard", forced_stack.base, forced_guard);
    print_host_access("forced-usable", forced_stack.usable_low, forced_usable);
    if (forced_guard != HostAccessObserved::Unknown) {
        CHECK(forced_guard == HostAccessObserved::None);
        CHECK(forced_usable == HostAccessObserved::ReadWrite);
    }
    if (poison_attempted) {
        CHECK(host_access_at(arena, forced_stack.base) !=
              HostAccessObserved::ReadWrite);
    }
    CHECK(arena.page(forced_stack.base).guard);
    CHECK(arena.page(forced_stack.base).state == PageState::Reserved);
    CHECK(arena.page(forced_stack.usable_low).state == PageState::Committed);
    CHECK(arena.releaseStack(forced_stack).ok);
    CHECK(arena.releaseRegion(blocker_above_base).ok);

    // No final state leaks (explicit reads for the report).
    CHECK(arena.page(kUserLimit - 0x10000u).state == PageState::Free);
    std::printf("[stack] ctest complete\n");

    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-05-stack-region: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-05-stack-region: PASS (all design invariants)\n");
    return 0;
}
