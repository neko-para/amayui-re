// Module 04 (memory/arena) S1 probe: 4 GiB-aligned 4 GiB reservation, guest
// page state, region reserve/release, commit/decommit/protect invariants.
// It asserts design invariants only (no game, save, or corpus data; no value
// of the final base is hard-coded) and prints the observed readings.

#include "memory/arena.h"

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
#include <sys/mman.h>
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
using age::engine::mem::kGuestArenaSize;
using age::engine::mem::kGuestPageSize;
using age::engine::mem::kUserBase;
using age::engine::mem::kUserLimit;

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

void fill_guest_page(const Arena& arena, std::uint32_t ea,
                     std::uint8_t value) {
    std::memset(arena.host(ea), value, kGuestPageSize);
}

bool guest_page_is_filled(const Arena& arena, std::uint32_t ea,
                          std::uint8_t value) {
    const std::uint8_t* bytes = arena.host(ea);
    for (std::uint32_t i = 0; i < kGuestPageSize; ++i) {
        if (bytes[i] != value) return false;
    }
    return true;
}

bool guest_page_is_zero(const Arena& arena, std::uint32_t ea) {
    return guest_page_is_filled(arena, ea, 0);
}

void print_page(const char* label, std::uint32_t ea,
                const PageInfo& info) {
    std::printf(
        "[arena] %s ea=0x%08x state=%s prot=%s region=%s guard=%s "
        "image_code=%s\n",
        label, ea, state_name(info.state), prot_name(info.prot),
        region_name(info.region), info.guard ? "yes" : "no",
        info.image_code ? "yes" : "no");
}

void print_host_access(const char* label, std::uint32_t ea,
                       HostAccessObserved access) {
    std::printf("[arena] %s ea=0x%08x host_access=%s\n", label, ea,
                host_access_name(access));
}

}  // namespace

int main() {
    Arena arena;
    ArenaConfig config;
    std::string error;
    Result result = arena.init(config, &error);
    if (!result.ok) {
        std::fprintf(stderr,
                     "age-engine-arena-e1: Arena::init failed: %s "
                     "(error=0x%08x)\n",
                     error.c_str(), result.error);
        return 1;
    }

    const std::uint32_t host_page = host_page_size();
    const std::uint32_t guest_pages_per_host =
        host_page >= kGuestPageSize ? host_page / kGuestPageSize : 0u;
    std::printf(
        "[arena] base=0x%llx size=0x%llx align4g=%s host_page=%u "
        "guest_page=%u guest_pages_per_host=%u\n",
        static_cast<unsigned long long>(arena.base()),
        static_cast<unsigned long long>(kGuestArenaSize),
        (arena.base() % kGuestArenaSize) == 0 ? "yes" : "no", host_page,
        kGuestPageSize, guest_pages_per_host);
    CHECK(arena.base() != 0);
    CHECK(arena.base() % kGuestArenaSize == 0);
    CHECK(arena.base() >= kGuestArenaSize);
    CHECK(host_page >= kGuestPageSize);
    CHECK(guest_pages_per_host >= 1);
    CHECK((guest_pages_per_host & (guest_pages_per_host - 1)) == 0);

    // base + handle low-32-bit relationship and guestOf/containsHost.
    const std::uint32_t address_samples[] = {0u, 0x1000u, 0x400000u,
                                             0x7FFFFFFFu, 0xFFFFFFFFu};
    for (std::uint32_t ea : address_samples) {
        const std::uintptr_t host_address =
            reinterpret_cast<std::uintptr_t>(arena.host(ea));
        CHECK(host_address == arena.base() + ea);
        CHECK((host_address & 0xFFFFFFFFu) == ea);
        CHECK(arena.containsHost(host_address));
        std::uint32_t round_trip = 0xFFFFFFFFu;
        CHECK(arena.guestOf(arena.host(ea), &round_trip).ok);
        CHECK(round_trip == ea);
    }
    std::printf(
        "[arena] base_low32=0x%llx host(0x400000) low32=0x%08llx\n",
        static_cast<unsigned long long>(arena.base() & 0xFFFFFFFFu),
        static_cast<unsigned long long>(
            reinterpret_cast<std::uintptr_t>(arena.host(0x400000)) &
            0xFFFFFFFFu));
    CHECK(!arena.containsHost(arena.base() - 1));
    CHECK(!arena.containsHost(arena.base() + kGuestArenaSize));
    std::uint32_t unused = 0;
    CHECK(!arena.guestOf(
               reinterpret_cast<const void*>(arena.base() - 1), &unused)
               .ok);
    CHECK(!arena.guestOf(
               reinterpret_cast<const void*>(arena.base() + kGuestArenaSize),
               &unused)
               .ok);
    CHECK(!arena.guestOf(nullptr, &unused).ok);
    CHECK(!arena.guestOf(arena.host(0), nullptr).ok);

    PageInfo initial = arena.page(0x400000);
    CHECK(initial.state == PageState::Free);
    print_page("initial", 0x400000, initial);

    // Fixed image region at 0x400000.
    ReserveRequest image_request;
    image_request.size = 0x40000;
    image_request.align = 0x1000;
    image_request.kind = RegionKind::Image;
    image_request.fixed = true;
    image_request.fixedBase = 0x400000;
    image_request.preferHigh = true;
    std::uint32_t image_base = 0;
    result = arena.reserveRegion(image_request, &image_base);
    CHECK(result.ok);
    CHECK(image_base == 0x400000);
    const Region* image_region = arena.regionOf(0x400000);
    CHECK(image_region != nullptr);
    if (image_region != nullptr) {
        std::printf(
            "[arena] region=0x%08x..0x%08x kind=%s name=%s\n",
            image_region->begin, image_region->end,
            region_name(image_region->kind),
            image_region->name != nullptr ? image_region->name : "(none)");
        CHECK(image_region->begin == 0x400000);
        CHECK(image_region->end == 0x440000);
        CHECK(image_region->kind == RegionKind::Image);
    }
    CHECK(arena.regionOf(0x3FFFFF) == nullptr);
    CHECK(arena.regionOf(0x440000) == nullptr);
    PageInfo reserved_page = arena.page(0x400000);
    CHECK(reserved_page.state == PageState::Reserved);
    CHECK(reserved_page.prot == Prot::NoAccess);
    CHECK(reserved_page.region == RegionKind::Image);
    CHECK(reserved_page.guard == false);
    CHECK(reserved_page.image_code == false);
    print_page("reserved", 0x400000, reserved_page);

    // Negative region requests: overlap, out of range, null page, bad size or
    // alignment, system window.
    {
        ReserveRequest bad = image_request;
        std::uint32_t out = 0;
        CHECK(!arena.reserveRegion(bad, &out).ok);
        bad.fixedBase = 0x401000;
        CHECK(!arena.reserveRegion(bad, &out).ok);
        bad.fixedBase = 0x410000;
        CHECK(!arena.reserveRegion(bad, &out).ok);

        ReserveRequest out_of_range = image_request;
        out_of_range.fixedBase = 0x7FFFF000;
        out_of_range.size = 0x2000;
        CHECK(!arena.reserveRegion(out_of_range, &out).ok);

        ReserveRequest system_window = image_request;
        system_window.fixedBase = 0x80000000;
        CHECK(!arena.reserveRegion(system_window, &out).ok);

        ReserveRequest null_page = image_request;
        null_page.fixedBase = 0x0;
        CHECK(!arena.reserveRegion(null_page, &out).ok);

        ReserveRequest zero_size = image_request;
        zero_size.size = 0;
        CHECK(!arena.reserveRegion(zero_size, &out).ok);

        ReserveRequest bad_align = image_request;
        bad_align.align = 3;
        CHECK(!arena.reserveRegion(bad_align, &out).ok);

        ReserveRequest zero_align = image_request;
        zero_align.align = 0;
        CHECK(!arena.reserveRegion(zero_align, &out).ok);

        ReserveRequest bad_fixed_align = image_request;
        bad_fixed_align.align = 0x10000;
        CHECK(!arena.reserveRegion(bad_fixed_align, &out).ok);
    }

    // Non-fixed allocation, both placement preferences, and release/reuse.
    {
        ReserveRequest high;
        high.size = 0x4000;
        high.align = 0x4000;
        high.kind = RegionKind::Heap;
        high.preferHigh = true;
        std::uint32_t high_base = 0;
        result = arena.reserveRegion(high, &high_base);
        CHECK(result.ok);
        CHECK(high_base >= kUserBase);
        CHECK(high_base <= kUserLimit);
        CHECK((high_base % 0x4000) == 0);
        CHECK(high_base + high.size <= kUserLimit);
        CHECK(!(high_base < 0x440000 && 0x400000 < high_base + high.size));
        CHECK(arena.regionOf(high_base) != nullptr);
        CHECK(arena.page(high_base).state == PageState::Reserved);
        CHECK(arena.page(high_base).region == RegionKind::Heap);
        std::printf("[arena] nonfixed high base=0x%08x size=0x%llx\n",
                    high_base,
                    static_cast<unsigned long long>(high.size));
        CHECK(arena.releaseRegion(high_base).ok);
        CHECK(arena.regionOf(high_base) == nullptr);
        CHECK(arena.page(high_base).state == PageState::Free);

        ReserveRequest low;
        low.size = 0x1000;
        low.align = 0x1000;
        low.kind = RegionKind::Heap;
        low.preferHigh = false;
        std::uint32_t low_base = 0;
        result = arena.reserveRegion(low, &low_base);
        CHECK(result.ok);
        CHECK(low_base >= kUserBase);
        CHECK(low_base + low.size <= kUserLimit);
        CHECK((low_base % 0x1000) == 0);
        CHECK(!(low_base < 0x440000 && 0x400000 < low_base + low.size));
        std::printf("[arena] nonfixed low base=0x%08x size=0x%llx\n",
                    low_base,
                    static_cast<unsigned long long>(low.size));
        CHECK(arena.releaseRegion(low_base).ok);
    }

    // RegionKind::StackGuard maps to the per-page guard flag; image_code is
    // not set by S1 (there is no section-marking API in this slice).
    {
        ReserveRequest guard;
        guard.size = kGuestPageSize;
        guard.align = kGuestPageSize;
        guard.kind = RegionKind::StackGuard;
        guard.preferHigh = true;
        std::uint32_t guard_base = 0;
        result = arena.reserveRegion(guard, &guard_base);
        CHECK(result.ok);
        const PageInfo guard_page = arena.page(guard_base);
        CHECK(guard_page.state == PageState::Reserved);
        CHECK(guard_page.region == RegionKind::StackGuard);
        CHECK(guard_page.guard);
        CHECK(!guard_page.image_code);
        print_page("stackguard-reserved", guard_base, guard_page);
        CHECK(arena.releaseRegion(guard_base).ok);
    }

    // Commit/zero/read/write. Guest page 0 and 1 share a host page on 16 KiB
    // systems; committing page 1 must not clear page 0.
    const std::uint32_t page0 = 0x400000;
    const std::uint32_t page1 = page0 + kGuestPageSize;
    const std::uint32_t page2 = page0 + 2 * kGuestPageSize;
    const std::uint32_t page3 = page0 + 3 * kGuestPageSize;

    CHECK(arena.commit(page0, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, page0));
    fill_guest_page(arena, page0, 0xA5);
    CHECK(guest_page_is_filled(arena, page0, 0xA5));
    std::printf("[arena] commit page0 new_zero=yes state=%s prot=%s\n",
                state_name(arena.page(page0).state),
                prot_name(arena.page(page0).prot));

    CHECK(arena.commit(page1, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, page1));
    fill_guest_page(arena, page1, 0x5A);
    CHECK(guest_page_is_filled(arena, page0, 0xA5));
    CHECK(guest_page_is_filled(arena, page1, 0x5A));

    // Re-commit of an already committed page keeps its content.
    CHECK(arena.commit(page0, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(guest_page_is_filled(arena, page0, 0xA5));

    // Protection: individual guest page prot, old value returned, and host
    // page coarsening (mixed => RW, uniform => mapped access).
    Prot old_prot = Prot::ReadWrite;
    CHECK(arena.protect(page0, kGuestPageSize, Prot::Read, &old_prot).ok);
    CHECK(old_prot == Prot::ReadWrite);
    CHECK(arena.page(page0).prot == Prot::Read);
    CHECK(guest_page_is_filled(arena, page0, 0xA5));
    print_page("protect-read", page0, arena.page(page0));
    HostAccessObserved host_access = host_access_at(arena, page0);
    print_host_access("mixed-page0-read", page0, host_access);
    if (guest_pages_per_host > 1) {
        CHECK(host_access == HostAccessObserved::ReadWrite);
    } else {
        CHECK(host_access == HostAccessObserved::Read);
    }

    CHECK(arena.protect(page1, kGuestPageSize, Prot::Read, &old_prot).ok);
    CHECK(old_prot == Prot::ReadWrite);
    host_access = host_access_at(arena, page0);
    print_host_access("uniform-read", page0, host_access);
    CHECK(host_access == HostAccessObserved::Read);

    CHECK(arena.protect(page0, kGuestPageSize, Prot::NoAccess, &old_prot)
              .ok);
    CHECK(old_prot == Prot::Read);
    host_access = host_access_at(arena, page0);
    print_host_access("mixed-page0-noaccess", page0, host_access);
    if (guest_pages_per_host > 1) {
        CHECK(host_access == HostAccessObserved::ReadWrite);
    } else {
        CHECK(host_access == HostAccessObserved::None);
    }
    CHECK(arena.protect(page0, kGuestPageSize, Prot::Read, &old_prot).ok);
    CHECK(old_prot == Prot::NoAccess);

    CHECK(arena.protect(page0, 2 * kGuestPageSize, Prot::NoAccess,
                        &old_prot)
              .ok);
    CHECK(old_prot == Prot::Read);
    host_access = host_access_at(arena, page0);
    print_host_access("uniform-noaccess", page0, host_access);
    CHECK(host_access == HostAccessObserved::None);
    CHECK(arena.protect(page0, 2 * kGuestPageSize, Prot::ReadWrite,
                        &old_prot)
              .ok);
    CHECK(old_prot == Prot::NoAccess);
    CHECK(guest_page_is_filled(arena, page0, 0xA5));
    CHECK(guest_page_is_filled(arena, page1, 0x5A));

    // Commit/decommit of a neighbouring guest page must not erase pages 0/1.
    CHECK(arena.commit(page2, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, page2));
    fill_guest_page(arena, page2, 0x3C);
    CHECK(arena.decommit(page2, kGuestPageSize).ok);
    PageInfo decommitted = arena.page(page2);
    CHECK(decommitted.state == PageState::Reserved);
    CHECK(decommitted.prot == Prot::NoAccess);
    CHECK(decommitted.region == RegionKind::Image);
    print_page("decommitted", page2, decommitted);
    CHECK(guest_page_is_filled(arena, page0, 0xA5));
    CHECK(guest_page_is_filled(arena, page1, 0x5A));
    host_access = host_access_at(arena, page2);
    print_host_access("after-partial-decommit", page2, host_access);
    if (guest_pages_per_host > 1) {
        CHECK(host_access == HostAccessObserved::ReadWrite);
    } else {
        CHECK(host_access == HostAccessObserved::None);
    }

    // Re-commit of a decommitted guest page is zeroed (old 0x3C must be gone).
    CHECK(arena.commit(page2, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, page2));
    CHECK(guest_page_is_filled(arena, page0, 0xA5));
    CHECK(guest_page_is_filled(arena, page1, 0x5A));

    // protect on a reserved (uncommitted) guest page: allowed, state stays
    // Reserved (used by the design's guard pattern later).
    CHECK(arena.protect(page3, kGuestPageSize, Prot::ReadWrite, &old_prot)
              .ok);
    CHECK(old_prot == Prot::NoAccess);
    PageInfo reserved_protected = arena.page(page3);
    CHECK(reserved_protected.state == PageState::Reserved);
    CHECK(reserved_protected.prot == Prot::ReadWrite);
    CHECK(arena.commit(page3, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, page3));

    // Full host page decommit and re-commit: all pages are zeroed again and
    // the committed pages in the earlier host page keep their content.
    // Offset 0x10000 is aligned for 4 KiB / 16 KiB / 64 KiB host pages and
    // was not committed by the earlier single-page probes.
    const std::uint32_t host_page1 = page0 + 0x10000;
    CHECK(host_page1 + host_page <= 0x440000);
    CHECK(arena.commit(host_page1, host_page, Prot::ReadWrite).ok);
    for (std::uint32_t offset = 0; offset < host_page;
         offset += kGuestPageSize) {
        CHECK(guest_page_is_zero(arena, host_page1 + offset));
    }
    fill_guest_page(arena, host_page1, 0x11);
    fill_guest_page(arena, host_page1 + host_page - kGuestPageSize, 0x22);
    CHECK(arena.decommit(host_page1, host_page).ok);
    for (std::uint32_t offset = 0; offset < host_page;
         offset += kGuestPageSize) {
        const PageInfo page_info = arena.page(host_page1 + offset);
        CHECK(page_info.state == PageState::Reserved);
        CHECK(page_info.prot == Prot::NoAccess);
        CHECK(page_info.region == RegionKind::Image);
    }
    HostAccessObserved host_page_access = host_access_at(arena, host_page1);
    print_host_access("full-host-page-decommit", host_page1,
                      host_page_access);
    CHECK(host_page_access == HostAccessObserved::None);
    CHECK(arena.commit(host_page1, host_page, Prot::ReadWrite).ok);
    for (std::uint32_t offset = 0; offset < host_page;
         offset += kGuestPageSize) {
        CHECK(guest_page_is_zero(arena, host_page1 + offset));
    }
    CHECK(guest_page_is_filled(arena, page0, 0xA5));

    // Guest Execute protection is page state only: the host never maps arena
    // memory executable (design 04 §3.3).
    const std::uint32_t execute_page = page0 + 0x20000;  // 0x420000
    CHECK(arena.page(execute_page).state == PageState::Reserved);
    CHECK(arena.commit(execute_page, kGuestPageSize, Prot::Execute).ok);
    CHECK(arena.page(execute_page).prot == Prot::Execute);
    HostAccessObserved execute_access = host_access_at(arena, execute_page);
    print_host_access("execute-prot", execute_page, execute_access);
    CHECK(execute_access == HostAccessObserved::None);
    CHECK(arena.decommit(execute_page, kGuestPageSize).ok);

    // decommit clears prot even on a Reserved page that protect() changed;
    // a later commit is a new commit and must still be zeroed.
    const std::uint32_t reserved_guest = page0 + 0x30000;  // 0x430000
    CHECK(reserved_guest < 0x440000);
    CHECK(arena.page(reserved_guest).state == PageState::Reserved);
    CHECK(arena.commit(reserved_guest, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, reserved_guest));
    fill_guest_page(arena, reserved_guest, 0x6B);
    CHECK(arena.decommit(reserved_guest, kGuestPageSize).ok);
    CHECK(arena.page(reserved_guest).state == PageState::Reserved);
    CHECK(arena.page(reserved_guest).prot == Prot::NoAccess);
    CHECK(arena.protect(reserved_guest, kGuestPageSize, Prot::ReadWrite,
                        &old_prot)
              .ok);
    CHECK(old_prot == Prot::NoAccess);
    CHECK(arena.page(reserved_guest).state == PageState::Reserved);
    CHECK(arena.page(reserved_guest).prot == Prot::ReadWrite);
    CHECK(arena.decommit(reserved_guest, kGuestPageSize).ok);
    const PageInfo after_reserved_decommit = arena.page(reserved_guest);
    CHECK(after_reserved_decommit.state == PageState::Reserved);
    CHECK(after_reserved_decommit.prot == Prot::NoAccess);
    CHECK(after_reserved_decommit.region == RegionKind::Image);
    CHECK(!after_reserved_decommit.guard);
    CHECK(!after_reserved_decommit.image_code);
    print_page("reserved-decommit", reserved_guest,
               after_reserved_decommit);
    CHECK(arena.commit(reserved_guest, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, reserved_guest));
    CHECK(arena.decommit(reserved_guest, kGuestPageSize).ok);
    CHECK(arena.page(reserved_guest).state == PageState::Reserved);

    // 64-bit length arithmetic: requests that would wrap/truncate in 32-bit
    // must fail without changing the target page state.
    CHECK(arena.page(reserved_guest).state == PageState::Reserved);
    const std::uint64_t over_4g = 0x100000000ull + 0x1000ull;
    CHECK(!arena.commit(reserved_guest, over_4g, Prot::ReadWrite).ok);
    CHECK(arena.page(reserved_guest).state == PageState::Reserved);
    CHECK(!arena.commit(reserved_guest, 0x100000000ull, Prot::ReadWrite)
               .ok);
    CHECK(!arena.commit(reserved_guest,
                        std::numeric_limits<std::uint64_t>::max(),
                        Prot::ReadWrite)
               .ok);
    CHECK(!arena.decommit(reserved_guest, over_4g).ok);
    CHECK(arena.page(reserved_guest).state == PageState::Reserved);
    CHECK(!arena.decommit(reserved_guest, 0x100000000ull).ok);
    CHECK(!arena.protect(reserved_guest, over_4g, Prot::Read, &old_prot)
               .ok);
    CHECK(arena.page(reserved_guest).state == PageState::Reserved);
    CHECK(!arena.protect(reserved_guest, 0x100000000ull, Prot::Read,
                         &old_prot)
               .ok);
    CHECK(!arena.commit(0x7FFFF000, 0x2000, Prot::ReadWrite).ok);
    CHECK(!arena.commit(0x0, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(!arena.commit(0x440000, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(!arena.decommit(0x440000, kGuestPageSize).ok);
    CHECK(!arena.protect(0x440000, kGuestPageSize, Prot::Read, &old_prot)
               .ok);
    CHECK(!arena.releaseRegion(0x12345000).ok);

    // Release the fixed region: pages return to Free and the host mapping is
    // fully discarded; the same fixed base can be reserved again.
    CHECK(arena.releaseRegion(0x400000).ok);
    CHECK(arena.regionOf(0x400000) == nullptr);
    CHECK(arena.page(0x400000).state == PageState::Free);
    CHECK(arena.page(0x400000).prot == Prot::NoAccess);
    host_access = host_access_at(arena, 0x400000);
    print_host_access("after-release", 0x400000, host_access);
    CHECK(host_access == HostAccessObserved::None);
    CHECK(!arena.commit(0x400000, kGuestPageSize, Prot::ReadWrite).ok);
    std::uint32_t reused = 0;
    CHECK(arena.reserveRegion(image_request, &reused).ok);
    CHECK(reused == 0x400000);
    CHECK(arena.releaseRegion(0x400000).ok);
    CHECK(!arena.releaseRegion(0x400000).ok);

    if (g_failures == 0) {
        std::printf("age-engine-arena-e1: PASS (all design invariants)\n");
        return 0;
    }
    std::printf("age-engine-arena-e1: FAIL (%d failed checks)\n", g_failures);
    return 1;
}
