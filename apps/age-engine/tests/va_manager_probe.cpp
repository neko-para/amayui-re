// Module 04 (memory/arena) S2 probe: VA manager core semantics
// (reserve/commit/decommit/protect/query/release) over the S1 Arena.
// It asserts design invariants and structural consistency between the
// VaManager query results and Arena region/page state; it does not use a game,
// save, corpus, or old emulator/AOT as an oracle.

#include "memory/arena.h"
#include "memory/va_manager.h"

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
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_param.h>
#include <mach/vm_region.h>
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
using age::engine::mem::VaError;
using age::engine::mem::VaManager;
using age::engine::mem::VaQueryResult;
using age::engine::mem::VaReserveRequest;
using age::engine::mem::VaResult;
using age::engine::mem::VaType;
using age::engine::mem::kGuestArenaSize;
using age::engine::mem::kGuestPageSize;
using age::engine::mem::kSystemBase;
using age::engine::mem::kUserBase;
using age::engine::mem::kUserLimit;
using age::engine::mem::kVirtualAllocGranularity;

constexpr std::uint32_t kPage = kGuestPageSize;
constexpr std::uint32_t kGran = kVirtualAllocGranularity;
constexpr std::uint32_t kImageBase = 0x00400000u;
constexpr std::uint64_t kImageSize = 0x00040000u;
constexpr std::uint32_t kVaBase = 0x50000000u;
constexpr std::uint32_t kFreeBase = 0x60000000u;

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

const char* type_name(VaType type) {
    switch (type) {
        case VaType::None:
            return "none";
        case VaType::Private:
            return "private";
        case VaType::Image:
            return "image";
    }
    return "?";
}

const char* error_name(VaError error) {
    switch (error) {
        case VaError::Ok:
            return "ok";
        case VaError::NotInitialized:
            return "not_initialized";
        case VaError::InvalidArgument:
            return "invalid_argument";
        case VaError::InvalidAlignment:
            return "invalid_alignment";
        case VaError::OutOfRange:
            return "out_of_range";
        case VaError::NullAddress:
            return "null_address";
        case VaError::SystemWindow:
            return "system_window";
        case VaError::Conflict:
            return "conflict";
        case VaError::NoSpace:
            return "no_space";
        case VaError::NotReserved:
            return "not_reserved";
        case VaError::InvalidBase:
            return "invalid_base";
        case VaError::CrossReservation:
            return "cross_reservation";
        case VaError::NotCommitted:
            return "not_committed";
        case VaError::RegionMismatch:
            return "region_mismatch";
        case VaError::PlatformFailure:
            return "platform_failure";
        case VaError::OutOfMemory:
            return "out_of_memory";
        case VaError::Internal:
            return "internal";
    }
    return "?";
}

void fill_guest_page(const Arena& arena, std::uint32_t ea, std::uint8_t value) {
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

bool host_executable_at(const Arena& arena, std::uint32_t ea) {
#if defined(__APPLE__)
    mach_vm_address_t address = static_cast<mach_vm_address_t>(
        reinterpret_cast<std::uintptr_t>(arena.host(ea)));
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object_name = MACH_PORT_NULL;
    const kern_return_t result = ::mach_vm_region(
        ::mach_task_self(), &address, &size, VM_REGION_BASIC_INFO_64,
        reinterpret_cast<vm_region_info_t>(&info), &count, &object_name);
    if (object_name != MACH_PORT_NULL) {
        ::mach_port_deallocate(::mach_task_self(), object_name);
    }
    if (result != KERN_SUCCESS) return false;
    return (info.protection & VM_PROT_EXECUTE) != 0;
#elif defined(_WIN32)
    MEMORY_BASIC_INFORMATION mbi{};
    if (::VirtualQuery(arena.host(ea), &mbi, sizeof(mbi)) == 0) return false;
    const DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ |
                             PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & executable) != 0;
#else
    (void)arena;
    (void)ea;
    return false;
#endif
}

void print_query(const char* label, std::uint32_t ea,
                 const VaQueryResult& result) {
    if (!result.ok) {
        std::printf("[va] %s ea=0x%08x ok=no error=%s\n", label, ea,
                    error_name(result.error));
        return;
    }
    std::printf(
        "[va] %s ea=0x%08x base=0x%08x alloc=0x%08x size=0x%llx state=%s "
        "prot=%s type=%s\n",
        label, ea, result.info.base_address, result.info.allocation_base,
        static_cast<unsigned long long>(result.info.region_size),
        state_name(result.info.state), prot_name(result.info.protect),
        type_name(result.info.type));
}

// Query must agree with the Arena page/region tables and the RegionSize must
// end exactly where an attribute/allocation/type boundary begins.
void check_query_matches_arena(const Arena& arena, const VaManager& va,
                               std::uint32_t ea) {
    const VaQueryResult result = va.query(ea);
    if (!result.ok) {
        std::fprintf(stderr, "FAIL line %d: query(0x%08x) error=%s\n", __LINE__,
                     ea, error_name(result.error));
        ++g_failures;
        return;
    }
    const PageInfo page = arena.page(ea);
    CHECK(result.info.base_address ==
          (ea & ~(static_cast<std::uint32_t>(kGuestPageSize) - 1u)));
    CHECK(result.info.state == page.state);
    CHECK(result.info.protect == page.prot);
    CHECK(result.info.region_size > 0);
    CHECK((result.info.region_size % kGuestPageSize) == 0);
    const std::uint64_t user_limit = kUserLimit;
    CHECK((result.info.base_address % kGuestPageSize) == 0);
    CHECK(result.info.base_address < user_limit);
    const std::uint64_t end = static_cast<std::uint64_t>(
                                  result.info.base_address) +
                              result.info.region_size;
    CHECK(end <= user_limit);
    if (page.state == PageState::Free) {
        CHECK(result.info.allocation_base == 0);
        CHECK(result.info.type == VaType::None);
    } else {
        CHECK(result.info.allocation_base >= kUserBase);
        CHECK(result.info.allocation_base < user_limit);
        Region region{};
        const bool has_region = arena.snapshotRegion(ea, &region);
        CHECK(has_region);
        if (has_region) {
            CHECK(result.info.allocation_base == region.begin);
            const VaType expected =
                region.kind == RegionKind::Image ? VaType::Image
                                                 : VaType::Private;
            CHECK(result.info.type == expected);
        }
    }
    if (end < user_limit) {
        const VaQueryResult next =
            va.query(static_cast<std::uint32_t>(end));
        CHECK(next.ok);
        if (next.ok) {
            CHECK(next.info.state != result.info.state ||
                  next.info.protect != result.info.protect ||
                  next.info.allocation_base != result.info.allocation_base ||
                  next.info.type != result.info.type);
        }
    }
}

}  // namespace

int main() {
    Arena arena;
    ArenaConfig config;
    std::string error;
    const Result init = arena.init(config, &error);
    if (!init.ok) {
        std::fprintf(stderr, "age-engine-va: Arena::init failed: %s (0x%08x)\n",
                     error.c_str(), init.error);
        return 1;
    }
    const std::uint32_t user_base = kUserBase;
    const std::uint32_t user_limit = kUserLimit;
    std::printf(
        "[va] base=0x%llx align4g=%s user=0x%08x..0x%08x guest_page=0x%x "
        "va_granularity=0x%x\n",
        static_cast<unsigned long long>(arena.base()),
        (arena.base() % kGuestArenaSize) == 0 ? "yes" : "no", user_base,
        user_limit, kPage, kGran);
    CHECK(arena.base() != 0);
    CHECK((arena.base() % kGuestArenaSize) == 0);

    VaManager va(arena);
    VaResult va_result;

    // An Arena that is not initialized must not look like a usable VA space.
    {
        Arena uninitialized;
        VaManager guarded(uninitialized);
        VaReserveRequest request;
        request.size = kPage;
        std::uint32_t out = 0xFFFFFFu;
        const VaResult reserve_result = guarded.reserve(request, &out);
        CHECK(!reserve_result.ok);
        CHECK(reserve_result.error == VaError::NotInitialized);
        CHECK(out == 0);
        const VaQueryResult query_result = guarded.query(kUserBase);
        CHECK(!query_result.ok);
        CHECK(query_result.error == VaError::NotInitialized);
        const VaResult commit_result =
            guarded.commit(kUserBase, kPage, Prot::ReadWrite);
        CHECK(!commit_result.ok);
        CHECK(commit_result.error == VaError::NotInitialized);
        const VaResult decommit_result = guarded.decommit(kUserBase, kPage);
        CHECK(!decommit_result.ok);
        CHECK(decommit_result.error == VaError::NotInitialized);
        const VaResult protect_result =
            guarded.protect(kUserBase, kPage, Prot::Read);
        CHECK(!protect_result.ok);
        CHECK(protect_result.error == VaError::NotInitialized);
        const VaResult release_result = guarded.release(kUserBase);
        CHECK(!release_result.ok);
        CHECK(release_result.error == VaError::NotInitialized);
    }

    // Fixed image region owned by the 01 L1 shape (not a VA allocation).
    ReserveRequest image_request;
    image_request.size = kImageSize;
    image_request.align = kPage;
    image_request.kind = RegionKind::Image;
    image_request.fixed = true;
    image_request.fixedBase = kImageBase;
    image_request.preferHigh = true;
    std::uint32_t image_base = 0;
    Result image_result = arena.reserveRegion(image_request, &image_base);
    CHECK(image_result.ok);
    CHECK(image_base == kImageBase);
    CHECK(arena.commit(kImageBase, kPage, Prot::ReadWrite).ok);
    arena.host(kImageBase)[0] = 0x5A;
    CHECK(arena.protect(kImageBase, kPage, Prot::Read).ok);

    const VaQueryResult image_page0 = va.query(kImageBase);
    CHECK(image_page0.ok);
    CHECK(image_page0.info.base_address == kImageBase);
    CHECK(image_page0.info.allocation_base == kImageBase);
    CHECK(image_page0.info.region_size == kPage);
    CHECK(image_page0.info.state == PageState::Committed);
    CHECK(image_page0.info.protect == Prot::Read);
    CHECK(image_page0.info.type == VaType::Image);
    print_query("image-page0", kImageBase, image_page0);
    const VaQueryResult image_page1 = va.query(kImageBase + kPage);
    CHECK(image_page1.ok);
    CHECK(image_page1.info.base_address == kImageBase + kPage);
    CHECK(image_page1.info.allocation_base == kImageBase);
    CHECK(image_page1.info.region_size == kImageSize - kPage);
    CHECK(image_page1.info.state == PageState::Reserved);
    CHECK(image_page1.info.protect == Prot::NoAccess);
    CHECK(image_page1.info.type == VaType::Image);
    print_query("image-tail-reserved", kImageBase + kPage, image_page1);
    check_query_matches_arena(arena, va, kImageBase);
    check_query_matches_arena(arena, va, kImageBase + kPage);

    // No-hint reservations: size rounds up to 64 KiB, and top_down is a
    // placement preference (not a promised address).
    VaReserveRequest low_request;
    low_request.size = 0x1234;  // rounds up to one 64 KiB granule
    low_request.has_hint = false;
    low_request.top_down = false;
    std::uint32_t low_base = 0;
    va_result = va.reserve(low_request, &low_base);
    CHECK(va_result.ok);
    CHECK(low_base >= user_base);
    CHECK(static_cast<std::uint64_t>(low_base) + kGran <= user_limit);
    CHECK((low_base % kGran) == 0);
    CHECK(!(low_base < kImageBase + kImageSize &&
            kImageBase < low_base + kGran));
    {
        const Region* region = arena.regionOf(low_base);
        CHECK(region != nullptr);
        if (region != nullptr) {
            CHECK(region->kind == RegionKind::Virtual);
            CHECK(region->begin == low_base);
            CHECK(region->end == low_base + kGran);
        }
        CHECK(arena.page(low_base).state == PageState::Reserved);
        CHECK(arena.page(low_base).prot == Prot::NoAccess);
        CHECK(arena.page(low_base).region == RegionKind::Virtual);
    }
    const VaQueryResult low_query = va.query(low_base);
    CHECK(low_query.ok);
    CHECK(low_query.info.base_address == low_base);
    CHECK(low_query.info.allocation_base == low_base);
    CHECK(low_query.info.region_size == kGran);
    CHECK(low_query.info.state == PageState::Reserved);
    CHECK(low_query.info.protect == Prot::NoAccess);
    CHECK(low_query.info.type == VaType::Private);
    print_query("reserve-no-hint-low", low_base, low_query);
    check_query_matches_arena(arena, va, low_base);

    VaReserveRequest high_request = low_request;
    high_request.top_down = true;
    std::uint32_t high_base = 0;
    va_result = va.reserve(high_request, &high_base);
    CHECK(va_result.ok);
    CHECK(high_base >= user_base);
    CHECK(static_cast<std::uint64_t>(high_base) + kGran <= user_limit);
    CHECK((high_base % kGran) == 0);
    CHECK(high_base > low_base);
    CHECK(high_base >= low_base + kGran);
    {
        const Region* region = arena.regionOf(high_base);
        CHECK(region != nullptr);
        if (region != nullptr) {
            CHECK(region->kind == RegionKind::Virtual);
            CHECK(region->begin == high_base);
            CHECK(region->end == high_base + kGran);
        }
    }
    const VaQueryResult high_query = va.query(high_base);
    CHECK(high_query.ok);
    CHECK(high_query.info.allocation_base == high_base);
    CHECK(high_query.info.region_size == kGran);
    CHECK(high_query.info.state == PageState::Reserved);
    CHECK(high_query.info.type == VaType::Private);
    print_query("reserve-no-hint-top-down", high_base, high_query);
    check_query_matches_arena(arena, va, high_base);

    // Release both no-hint reservations.
    CHECK(va.release(low_base).ok);
    CHECK(va.release(high_base).ok);
    CHECK(arena.regionOf(low_base) == nullptr);
    CHECK(arena.regionOf(high_base) == nullptr);
    CHECK(arena.page(low_base).state == PageState::Free);
    CHECK(arena.page(high_base).state == PageState::Free);
    const VaQueryResult low_free = va.query(low_base);
    CHECK(low_free.ok);
    CHECK(low_free.info.state == PageState::Free);
    CHECK(low_free.info.allocation_base == 0);
    CHECK(low_free.info.type == VaType::None);
    CHECK(low_free.info.protect == Prot::NoAccess);
    print_query("released-no-hint-low", low_base, low_free);
    check_query_matches_arena(arena, va, low_base);

    // Exact hint: returned base is exactly the hint (never moved silently).
    VaReserveRequest hint_request;
    hint_request.size = 0x2000;  // rounds up to 0x10000
    hint_request.has_hint = true;
    hint_request.hint = kVaBase;
    hint_request.top_down = false;
    std::uint32_t va_base = 0;
    va_result = va.reserve(hint_request, &va_base);
    CHECK(va_result.ok);
    CHECK(va_base == kVaBase);
    {
        const Region* region = arena.regionOf(kVaBase);
        CHECK(region != nullptr);
        if (region != nullptr) {
            CHECK(region->kind == RegionKind::Virtual);
            CHECK(region->begin == kVaBase);
            CHECK(region->end == kVaBase + kGran);
        }
        CHECK(arena.page(kVaBase).state == PageState::Reserved);
    }
    const VaQueryResult hint_query = va.query(kVaBase);
    CHECK(hint_query.ok);
    CHECK(hint_query.info.base_address == kVaBase);
    CHECK(hint_query.info.allocation_base == kVaBase);
    CHECK(hint_query.info.region_size == kGran);
    CHECK(hint_query.info.state == PageState::Reserved);
    CHECK(hint_query.info.protect == Prot::NoAccess);
    CHECK(hint_query.info.type == VaType::Private);
    print_query("reserve-hint", kVaBase, hint_query);
    const VaQueryResult hint_last_reserved =
        va.query(kVaBase + kGran - kPage);
    CHECK(hint_last_reserved.ok);
    CHECK(hint_last_reserved.info.base_address == kVaBase + kGran - kPage);
    CHECK(hint_last_reserved.info.allocation_base == kVaBase);
    CHECK(hint_last_reserved.info.region_size == kPage);
    CHECK(hint_last_reserved.info.state == PageState::Reserved);
    print_query("hint-last-reserved", kVaBase + kGran - kPage,
                hint_last_reserved);
    check_query_matches_arena(arena, va, kVaBase);
    check_query_matches_arena(arena, va, kVaBase + kGran - kPage);

    // Hint conflicts: existing VA allocation, its interior, and the fixed image.
    {
        VaReserveRequest conflict = hint_request;
        std::uint32_t out = 0xFFFFFFFFu;
        va_result = va.reserve(conflict, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::Conflict);
        CHECK(out == 0);
        conflict.hint = kImageBase;
        conflict.size = kGran;
        va_result = va.reserve(conflict, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::Conflict);
        CHECK(arena.page(kImageBase).state == PageState::Committed);
        CHECK(arena.page(kImageBase).prot == Prot::Read);
        CHECK(arena.host(kImageBase)[0] == 0x5A);
        CHECK(arena.page(kVaBase).state == PageState::Reserved);
        CHECK(arena.regionOf(kVaBase) != nullptr);
    }

    // Hint alignment and outside-window failures.
    {
        VaReserveRequest bad = hint_request;
        std::uint32_t out = 0;
        bad.hint = kFreeBase + 0x8000;
        bad.size = kGran;
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::InvalidAlignment);
        CHECK(out == 0);
        bad.hint = kFreeBase + kPage;
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::InvalidAlignment);
        bad.hint = 0;
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::NullAddress);
        bad.hint = kSystemBase;
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::SystemWindow);
        bad.hint = 0x7FFF0000u;
        bad.size = 0x20000;
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::OutOfRange);
        const VaQueryResult still_free = va.query(0x7FFF0000u);
        CHECK(still_free.ok);
        CHECK(still_free.info.state == PageState::Free);
        CHECK(still_free.info.allocation_base == 0);
    }

    // Bad sizes, including 64-bit arithmetic without wrap-around.
    {
        VaReserveRequest bad;
        bad.has_hint = false;
        std::uint32_t out = 0;
        bad.size = 0;
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::InvalidArgument);
        bad.size = std::numeric_limits<std::uint64_t>::max();
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::OutOfRange);
        bad.size = 0x100000001ull;
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::OutOfRange);
        bad.size = 0x100000000ull;  // 4 GiB cannot fit in the user window
        va_result = va.reserve(bad, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::NoSpace);
        CHECK(arena.regionOf(kUserBase) == nullptr);
    }

    // Hint + size rounding + release round trip elsewhere in the user window.
    {
        VaReserveRequest rounded;
        rounded.size = 0x10001;
        rounded.has_hint = true;
        rounded.hint = kFreeBase;
        std::uint32_t rounded_base = 0;
        va_result = va.reserve(rounded, &rounded_base);
        CHECK(va_result.ok);
        CHECK(rounded_base == kFreeBase);
        const Region* region = arena.regionOf(kFreeBase);
        CHECK(region != nullptr);
        if (region != nullptr) {
            CHECK(region->end == kFreeBase + 0x20000);
        }
        const VaQueryResult rounded_query = va.query(kFreeBase);
        CHECK(rounded_query.ok);
        CHECK(rounded_query.info.region_size == 0x20000);
        CHECK(rounded_query.info.allocation_base == kFreeBase);
        {
            VaReserveRequest overlap = hint_request;
            overlap.hint = kFreeBase + kGran;
            overlap.size = kGran;
            std::uint32_t conflict_out = 0;
            va_result = va.reserve(overlap, &conflict_out);
            CHECK(!va_result.ok);
            CHECK(va_result.error == VaError::Conflict);
            CHECK(conflict_out == 0);
        }
        CHECK(va.release(rounded_base).ok);
        CHECK(arena.regionOf(kFreeBase) == nullptr);
    }

    // User-window upper boundary: reservation ends exactly at 0x80000000
    // with 64-bit arithmetic and no 32-bit wrap.
    VaReserveRequest edge_request;
    edge_request.size = kGran;
    edge_request.has_hint = true;
    edge_request.hint = 0x7FFF0000u;
    std::uint32_t edge_base = 0;
    va_result = va.reserve(edge_request, &edge_base);
    CHECK(va_result.ok);
    CHECK(edge_base == 0x7FFF0000u);
    {
        const Region* region = arena.regionOf(edge_base);
        CHECK(region != nullptr);
        if (region != nullptr) {
            CHECK(region->kind == RegionKind::Virtual);
            CHECK(region->begin == 0x7FFF0000u);
            CHECK(region->end == 0x80000000u);
        }
    }
    CHECK(va.commit(0x7FFFF000u, kPage, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, 0x7FFFF000u));
    fill_guest_page(arena, 0x7FFFF000u, 0x7E);
    const VaQueryResult edge_last = va.query(0x7FFFF000u);
    CHECK(edge_last.ok);
    CHECK(edge_last.info.base_address == 0x7FFFF000u);
    CHECK(edge_last.info.allocation_base == edge_base);
    CHECK(edge_last.info.region_size == kPage);
    CHECK(edge_last.info.state == PageState::Committed);
    CHECK(edge_last.info.protect == Prot::ReadWrite);
    CHECK(edge_last.info.type == VaType::Private);
    print_query("edge-last-committed", 0x7FFFF000u, edge_last);
    const VaQueryResult edge_first = va.query(edge_base);
    CHECK(edge_first.ok);
    CHECK(edge_first.info.base_address == edge_base);
    CHECK(edge_first.info.allocation_base == edge_base);
    CHECK(edge_first.info.region_size == kGran - kPage);
    CHECK(edge_first.info.state == PageState::Reserved);
    CHECK(edge_first.info.protect == Prot::NoAccess);
    const VaQueryResult edge_unaligned = va.query(0x7FFFFFFFu);
    CHECK(edge_unaligned.ok);
    CHECK(edge_unaligned.info.base_address == 0x7FFFF000u);
    CHECK(edge_unaligned.info.region_size == kPage);
    CHECK(edge_unaligned.info.state == PageState::Committed);
    check_query_matches_arena(arena, va, 0x7FFFF000u);
    check_query_matches_arena(arena, va, edge_base);

    // Requests that would run past the user-window end fail without touching
    // the committed page.
    CHECK(!va.commit(0x7FFFF000u, 0x2000, Prot::ReadWrite).ok);
    CHECK(va.commit(0x7FFFF000u, 0x2000, Prot::ReadWrite).error ==
          VaError::OutOfRange);
    CHECK(arena.page(0x7FFFF000u).state == PageState::Committed);
    CHECK(guest_page_is_filled(arena, 0x7FFFF000u, 0x7E));
    CHECK(!va.decommit(0x7FFFF000u, 0x2000).ok);
    CHECK(va.decommit(0x7FFFF000u, 0x2000).error == VaError::OutOfRange);
    CHECK(arena.page(0x7FFFF000u).state == PageState::Committed);
    CHECK(!va.protect(0x7FFFF000u, 0x2000, Prot::Read).ok);
    CHECK(va.protect(0x7FFFF000u, 0x2000, Prot::Read).error ==
          VaError::OutOfRange);
    CHECK(arena.page(0x7FFFF000u).prot == Prot::ReadWrite);

    // Null/low query addresses are Free gap pages (never mapped), not query
    // errors; the system window fails. Mutations still reject null/low.
    {
        VaQueryResult query_result = va.query(0);
        CHECK(query_result.ok);
        CHECK(query_result.info.base_address == 0);
        CHECK(query_result.info.allocation_base == 0);
        CHECK(query_result.info.region_size == kImageBase);
        CHECK(query_result.info.state == PageState::Free);
        CHECK(query_result.info.protect == Prot::NoAccess);
        CHECK(query_result.info.type == VaType::None);
        print_query("null-page-free-gap", 0, query_result);
        query_result = va.query(0xFFFFu);
        CHECK(query_result.ok);
        CHECK(query_result.info.base_address == 0xF000u);
        CHECK(query_result.info.allocation_base == 0);
        CHECK(query_result.info.region_size == kImageBase - 0xF000u);
        CHECK(query_result.info.state == PageState::Free);
        CHECK(query_result.info.protect == Prot::NoAccess);
        CHECK(query_result.info.type == VaType::None);
        check_query_matches_arena(arena, va, 0);
        check_query_matches_arena(arena, va, 0xFFFFu);
        query_result = va.query(kSystemBase);
        CHECK(!query_result.ok);
        CHECK(query_result.error == VaError::SystemWindow);
        query_result = va.query(0xFFFFFFFFu);
        CHECK(!query_result.ok);
        CHECK(query_result.error == VaError::SystemWindow);
        CHECK(!va.commit(0, kPage, Prot::ReadWrite).ok);
        CHECK(va.commit(0, kPage, Prot::ReadWrite).error ==
              VaError::NullAddress);
        CHECK(!va.commit(kSystemBase, kPage, Prot::ReadWrite).ok);
        CHECK(va.commit(kSystemBase, kPage, Prot::ReadWrite).error ==
              VaError::SystemWindow);
    }

    // Decommit the last page and recommit it (new commit is zeroed), then
    // release the whole boundary allocation.
    CHECK(va.decommit(0x7FFFF000u, kPage).ok);
    CHECK(arena.page(0x7FFFF000u).state == PageState::Reserved);
    CHECK(arena.page(0x7FFFF000u).prot == Prot::NoAccess);
    CHECK(va.commit(0x7FFFF000u, kPage, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, 0x7FFFF000u));
    CHECK(va.release(edge_base).ok);
    CHECK(arena.regionOf(edge_base) == nullptr);
    CHECK(arena.page(edge_base).state == PageState::Free);
    CHECK(arena.page(0x7FFFF000u).state == PageState::Free);
    {
        VaReserveRequest over = edge_request;
        over.size = 0x10001;  // rounds to 0x20000, end 0x80010000
        std::uint32_t out = 0;
        va_result = va.reserve(over, &out);
        CHECK(!va_result.ok);
        CHECK(va_result.error == VaError::OutOfRange);
        CHECK(out == 0);
    }

    // Commit inside the 0x50000000 VA allocation: zero new pages, preserve
    // already committed content, and keep query state in step with Arena.
    CHECK(va.commit(kVaBase, 2 * kPage, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, kVaBase));
    CHECK(guest_page_is_zero(arena, kVaBase + kPage));
    CHECK(arena.page(kVaBase).state == PageState::Committed);
    CHECK(arena.page(kVaBase + kPage).state == PageState::Committed);
    fill_guest_page(arena, kVaBase, 0xA1);
    fill_guest_page(arena, kVaBase + kPage, 0xB2);
    const VaQueryResult committed_two = va.query(kVaBase);
    CHECK(committed_two.ok);
    CHECK(committed_two.info.base_address == kVaBase);
    CHECK(committed_two.info.allocation_base == kVaBase);
    CHECK(committed_two.info.region_size == 2 * kPage);
    CHECK(committed_two.info.state == PageState::Committed);
    CHECK(committed_two.info.protect == Prot::ReadWrite);
    CHECK(committed_two.info.type == VaType::Private);
    print_query("hint-committed-2pages", kVaBase, committed_two);
    const VaQueryResult reserved_tail = va.query(kVaBase + 2 * kPage);
    CHECK(reserved_tail.ok);
    CHECK(reserved_tail.info.base_address == kVaBase + 2 * kPage);
    CHECK(reserved_tail.info.allocation_base == kVaBase);
    CHECK(reserved_tail.info.region_size == kGran - 2 * kPage);
    CHECK(reserved_tail.info.state == PageState::Reserved);
    CHECK(reserved_tail.info.protect == Prot::NoAccess);
    print_query("hint-reserved-tail", kVaBase + 2 * kPage, reserved_tail);
    check_query_matches_arena(arena, va, kVaBase);
    check_query_matches_arena(arena, va, kVaBase + kPage);
    check_query_matches_arena(arena, va, kVaBase + 2 * kPage);
    check_query_matches_arena(arena, va, kVaBase + kGran - kPage);

    // Recommit of an already committed page keeps its content and updates its
    // protection.
    CHECK(va.commit(kVaBase, kPage, Prot::Read).ok);
    CHECK(guest_page_is_filled(arena, kVaBase, 0xA1));
    CHECK(guest_page_is_filled(arena, kVaBase + kPage, 0xB2));
    CHECK(arena.page(kVaBase).prot == Prot::Read);
    const VaQueryResult page0_read = va.query(kVaBase);
    CHECK(page0_read.ok);
    CHECK(page0_read.info.protect == Prot::Read);
    CHECK(page0_read.info.region_size == kPage);
    CHECK(va.query(kVaBase + kPage).info.protect == Prot::ReadWrite);
    CHECK(va.query(kVaBase + kPage).info.region_size == kPage);
    CHECK(va.commit(kVaBase, kPage, Prot::ReadWrite).ok);
    CHECK(guest_page_is_filled(arena, kVaBase, 0xA1));
    CHECK(va.query(kVaBase).info.region_size == 2 * kPage);

    // 4 KiB page rounding on commit/decommit.
    CHECK(va.commit(kVaBase + 3 * kPage + 0x100, 0x100, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, kVaBase + 3 * kPage));
    CHECK(arena.page(kVaBase + 3 * kPage).state == PageState::Committed);
    CHECK(arena.page(kVaBase + 4 * kPage).state == PageState::Reserved);
    fill_guest_page(arena, kVaBase + 3 * kPage, 0xC3);
    CHECK(va.decommit(kVaBase + 3 * kPage + 0x100, 0x100).ok);
    CHECK(arena.page(kVaBase + 3 * kPage).state == PageState::Reserved);
    CHECK(arena.page(kVaBase + 3 * kPage).prot == Prot::NoAccess);
    CHECK(va.query(kVaBase + 3 * kPage).info.region_size ==
          kGran - 3 * kPage);
    CHECK(va.commit(kVaBase + 3 * kPage, kPage, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, kVaBase + 3 * kPage));
    fill_guest_page(arena, kVaBase + 3 * kPage, 0xC4);

    // Decommit a committed page: reservation record remains and neighbor
    // content survives; a later commit zeroes the page.
    CHECK(va.decommit(kVaBase + kPage, kPage).ok);
    CHECK(arena.page(kVaBase + kPage).state == PageState::Reserved);
    CHECK(arena.page(kVaBase + kPage).prot == Prot::NoAccess);
    CHECK(guest_page_is_filled(arena, kVaBase, 0xA1));
    {
        const Region* region = arena.regionOf(kVaBase);
        CHECK(region != nullptr);
        if (region != nullptr) {
            CHECK(region->kind == RegionKind::Virtual);
            CHECK(region->begin == kVaBase);
            CHECK(region->end == kVaBase + kGran);
        }
    }
    CHECK(va.query(kVaBase + kPage).info.state == PageState::Reserved);
    CHECK(va.commit(kVaBase + kPage, kPage, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, kVaBase + kPage));
    fill_guest_page(arena, kVaBase + kPage, 0xB3);

    // Decommit multiple committed pages, then a range that was already
    // reserved (success with no state change; the record stays).
    CHECK(va.commit(kVaBase + 2 * kPage, kPage, Prot::ReadWrite).ok);
    CHECK(guest_page_is_zero(arena, kVaBase + 2 * kPage));
    fill_guest_page(arena, kVaBase + 2 * kPage, 0xD4);
    CHECK(va.decommit(kVaBase, 3 * kPage).ok);
    for (std::uint32_t i = 0; i < 3; ++i) {
        CHECK(arena.page(kVaBase + i * kPage).state == PageState::Reserved);
        CHECK(arena.page(kVaBase + i * kPage).prot == Prot::NoAccess);
    }
    CHECK(guest_page_is_filled(arena, kVaBase + 3 * kPage, 0xC4));
    CHECK(va.decommit(kVaBase + 4 * kPage, 2 * kPage).ok);
    CHECK(arena.page(kVaBase + 4 * kPage).state == PageState::Reserved);
    CHECK(arena.page(kVaBase + 4 * kPage).prot == Prot::NoAccess);
    CHECK(arena.regionOf(kVaBase) != nullptr);
    CHECK(va.commit(kVaBase, 3 * kPage, Prot::ReadWrite).ok);
    for (std::uint32_t i = 0; i < 3; ++i) {
        CHECK(guest_page_is_zero(arena, kVaBase + i * kPage));
    }
    fill_guest_page(arena, kVaBase, 0xE1);
    fill_guest_page(arena, kVaBase + kPage, 0xE2);
    fill_guest_page(arena, kVaBase + 2 * kPage, 0xE3);

    // Commit/decommit failures leave Arena page state and existing mappings
    // unchanged.
    {
        CHECK(!va.commit(kFreeBase, kPage, Prot::ReadWrite).ok);
        CHECK(va.commit(kFreeBase, kPage, Prot::ReadWrite).error ==
              VaError::NotReserved);
        CHECK(arena.page(kFreeBase).state == PageState::Free);
        CHECK(!va.commit(kVaBase - kPage, kPage, Prot::ReadWrite).ok);
        CHECK(va.commit(kVaBase - kPage, kPage, Prot::ReadWrite).error ==
              VaError::NotReserved);
        CHECK(!va.commit(kVaBase + 15 * kPage, 2 * kPage, Prot::ReadWrite).ok);
        CHECK(va.commit(kVaBase + 15 * kPage, 2 * kPage, Prot::ReadWrite)
                  .error == VaError::CrossReservation);
        CHECK(arena.page(kVaBase + 15 * kPage).state == PageState::Reserved);
        CHECK(!va.commit(kImageBase, kPage, Prot::ReadWrite).ok);
        CHECK(va.commit(kImageBase, kPage, Prot::ReadWrite).error ==
              VaError::NotReserved);
        CHECK(arena.page(kImageBase).state == PageState::Committed);
        CHECK(arena.page(kImageBase).prot == Prot::Read);
        CHECK(!va.commit(kImageBase + kPage, kPage, Prot::ReadWrite).ok);
        CHECK(va.commit(kImageBase + kPage, kPage, Prot::ReadWrite).error ==
              VaError::NotReserved);
        CHECK(arena.page(kImageBase + kPage).state == PageState::Reserved);
        CHECK(!va.commit(kVaBase, 0, Prot::ReadWrite).ok);
        CHECK(va.commit(kVaBase, 0, Prot::ReadWrite).error ==
              VaError::InvalidArgument);
        CHECK(!va.commit(kVaBase, std::numeric_limits<std::uint64_t>::max(),
                         Prot::ReadWrite)
                   .ok);
        CHECK(va.commit(kVaBase, std::numeric_limits<std::uint64_t>::max(),
                        Prot::ReadWrite)
                  .error == VaError::OutOfRange);
        CHECK(!va.commit(kVaBase, kPage, static_cast<Prot>(0x7F)).ok);
        CHECK(va.commit(kVaBase, kPage, static_cast<Prot>(0x7F)).error ==
              VaError::InvalidArgument);
        CHECK(arena.page(kVaBase).state == PageState::Committed);

        CHECK(!va.decommit(kFreeBase, kPage).ok);
        CHECK(va.decommit(kFreeBase, kPage).error == VaError::NotReserved);
        CHECK(va.query(kFreeBase).info.state == PageState::Free);
        CHECK(!va.decommit(kVaBase + 15 * kPage, 2 * kPage).ok);
        CHECK(va.decommit(kVaBase + 15 * kPage, 2 * kPage).error ==
              VaError::CrossReservation);
        CHECK(arena.page(kVaBase + 15 * kPage).state == PageState::Reserved);
        CHECK(!va.decommit(kVaBase - kPage, kPage).ok);
        CHECK(va.decommit(kVaBase - kPage, kPage).error ==
              VaError::NotReserved);
        CHECK(!va.decommit(kImageBase, kPage).ok);
        CHECK(va.decommit(kImageBase, kPage).error == VaError::NotReserved);
        CHECK(arena.page(kImageBase).state == PageState::Committed);
        CHECK(!va.decommit(kVaBase, 0).ok);
        CHECK(va.decommit(kVaBase, 0).error == VaError::InvalidArgument);
        CHECK(!va.decommit(kVaBase, std::numeric_limits<std::uint64_t>::max())
                   .ok);
        CHECK(va.decommit(kVaBase,
                          std::numeric_limits<std::uint64_t>::max())
                  .error == VaError::OutOfRange);
        CHECK(!va.decommit(kVaBase, 0x100000000ull).ok);
        CHECK(va.decommit(kVaBase, 0x100000000ull).error ==
              VaError::OutOfRange);
    }

    // Protect: committed-only, old value returned, failure leaves protection
    // unchanged, and execute is guest-state only (host never executable).
    Prot old_prot = Prot::NoAccess;
    CHECK(va.protect(kVaBase, kPage, Prot::Read, &old_prot).ok);
    CHECK(old_prot == Prot::ReadWrite);
    CHECK(arena.page(kVaBase).prot == Prot::Read);
    CHECK(guest_page_is_filled(arena, kVaBase, 0xE1));
    {
        const VaQueryResult protected_page = va.query(kVaBase);
        CHECK(protected_page.ok);
        CHECK(protected_page.info.state == PageState::Committed);
        CHECK(protected_page.info.protect == Prot::Read);
        CHECK(protected_page.info.region_size == kPage);
        print_query("hint-protect-read", kVaBase, protected_page);
    }
    CHECK(va.protect(kVaBase, 2 * kPage, Prot::NoAccess, &old_prot).ok);
    CHECK(old_prot == Prot::Read);
    CHECK(arena.page(kVaBase).prot == Prot::NoAccess);
    CHECK(arena.page(kVaBase + kPage).prot == Prot::NoAccess);
    {
        const VaQueryResult noaccess_range = va.query(kVaBase);
        CHECK(noaccess_range.ok);
        CHECK(noaccess_range.info.state == PageState::Committed);
        CHECK(noaccess_range.info.protect == Prot::NoAccess);
        CHECK(noaccess_range.info.region_size == 2 * kPage);
        print_query("hint-protect-noaccess-range", kVaBase, noaccess_range);
    }
    CHECK(va.protect(kVaBase, 2 * kPage, Prot::ReadWrite, &old_prot).ok);
    CHECK(old_prot == Prot::NoAccess);
    CHECK(guest_page_is_filled(arena, kVaBase, 0xE1));
    CHECK(guest_page_is_filled(arena, kVaBase + kPage, 0xE2));
    CHECK(va.query(kVaBase).info.protect == Prot::ReadWrite);
    CHECK(va.query(kVaBase).info.region_size == 4 * kPage);

    // Page rounding on protect and old_out untouched on failure.
    CHECK(va.protect(kVaBase + kPage + 0x100, 0x100, Prot::Read, &old_prot)
              .ok);
    CHECK(old_prot == Prot::ReadWrite);
    CHECK(arena.page(kVaBase + kPage).prot == Prot::Read);
    CHECK(guest_page_is_filled(arena, kVaBase + kPage, 0xE2));
    CHECK(va.query(kVaBase).info.region_size == kPage);
    old_prot = Prot::Read;
    CHECK(!va.protect(kVaBase, kPage, static_cast<Prot>(0x7F), &old_prot)
               .ok);
    CHECK(va.protect(kVaBase, kPage, static_cast<Prot>(0x7F), &old_prot)
              .error == VaError::InvalidArgument);
    CHECK(old_prot == Prot::Read);
    CHECK(arena.page(kVaBase).prot == Prot::ReadWrite);
    CHECK(va.protect(kVaBase + kPage, kPage, Prot::ReadWrite, &old_prot).ok);
    CHECK(old_prot == Prot::Read);

    // Uncommitted/free ranges fail without changing any page.
    CHECK(!va.protect(kVaBase + 4 * kPage, kPage, Prot::Read).ok);
    CHECK(va.protect(kVaBase + 4 * kPage, kPage, Prot::Read).error ==
          VaError::NotCommitted);
    CHECK(arena.page(kVaBase + 4 * kPage).state == PageState::Reserved);
    CHECK(arena.page(kVaBase + 4 * kPage).prot == Prot::NoAccess);
    CHECK(!va.protect(kFreeBase, kPage, Prot::Read).ok);
    CHECK(va.protect(kFreeBase, kPage, Prot::Read).error ==
          VaError::NotReserved);
    CHECK(arena.page(kFreeBase).state == PageState::Free);
    CHECK(!va.protect(kVaBase + 3 * kPage, 2 * kPage, Prot::Read).ok);
    CHECK(va.protect(kVaBase + 3 * kPage, 2 * kPage, Prot::Read).error ==
          VaError::NotCommitted);
    CHECK(arena.page(kVaBase + 3 * kPage).prot == Prot::ReadWrite);

    // Execute is recorded on the guest page; the host mapping must not become
    // executable.
    CHECK(va.protect(kVaBase + 3 * kPage, kPage, Prot::Execute, &old_prot)
              .ok);
    CHECK(old_prot == Prot::ReadWrite);
    CHECK(arena.page(kVaBase + 3 * kPage).prot == Prot::Execute);
    {
        const bool executable = host_executable_at(arena, kVaBase + 3 * kPage);
        std::printf("[va] execute-protect ea=0x%08x host_executable=%s\n",
                    kVaBase + 3 * kPage, executable ? "yes" : "no");
        CHECK(!executable);
        const VaQueryResult execute_page = va.query(kVaBase + 3 * kPage);
        CHECK(execute_page.ok);
        CHECK(execute_page.info.state == PageState::Committed);
        CHECK(execute_page.info.protect == Prot::Execute);
        CHECK(execute_page.info.allocation_base == kVaBase);
        CHECK(execute_page.info.region_size == kPage);
        print_query("hint-protect-execute", kVaBase + 3 * kPage,
                    execute_page);
    }
    CHECK(va.protect(kVaBase + 3 * kPage, kPage, Prot::ReadWrite, &old_prot)
              .ok);
    CHECK(old_prot == Prot::Execute);
    CHECK(guest_page_is_filled(arena, kVaBase + 3 * kPage, 0xC4));

    // Protect also applies to other committed Arena pages (image code page
    // protection is guest state only). Restore the image protection after.
    const std::uint8_t image_byte = arena.host(kImageBase)[0];
    CHECK(va.protect(kImageBase, kPage, Prot::ReadWrite, &old_prot).ok);
    CHECK(old_prot == Prot::Read);
    CHECK(arena.page(kImageBase).prot == Prot::ReadWrite);
    CHECK(arena.host(kImageBase)[0] == image_byte);
    {
        const VaQueryResult image_protected = va.query(kImageBase);
        CHECK(image_protected.ok);
        CHECK(image_protected.info.type == VaType::Image);
        CHECK(image_protected.info.allocation_base == kImageBase);
        CHECK(image_protected.info.state == PageState::Committed);
        CHECK(image_protected.info.protect == Prot::ReadWrite);
        print_query("image-protect-readwrite", kImageBase, image_protected);
    }
    CHECK(va.protect(kImageBase, kPage, Prot::Read, &old_prot).ok);
    CHECK(old_prot == Prot::ReadWrite);
    CHECK(arena.page(kImageBase).prot == Prot::Read);

    // Protect failure cases: zero length, huge length, null/system addresses.
    CHECK(!va.protect(kVaBase, 0, Prot::Read).ok);
    CHECK(va.protect(kVaBase, 0, Prot::Read).error ==
          VaError::InvalidArgument);
    CHECK(!va.protect(kVaBase, std::numeric_limits<std::uint64_t>::max(),
                      Prot::Read)
               .ok);
    CHECK(va.protect(kVaBase, std::numeric_limits<std::uint64_t>::max(),
                     Prot::Read)
              .error == VaError::OutOfRange);
    CHECK(!va.protect(0, kPage, Prot::Read).ok);
    CHECK(va.protect(0, kPage, Prot::Read).error == VaError::NullAddress);
    CHECK(!va.protect(kSystemBase, kPage, Prot::Read).ok);
    CHECK(va.protect(kSystemBase, kPage, Prot::Read).error ==
          VaError::SystemWindow);

    // Query cross-page / cross-attribute boundaries and unaligned EA.
    // Pages 0..3 are committed ReadWrite, page 4 is Reserved.
    {
        const VaQueryResult whole = va.query(kVaBase);
        CHECK(whole.ok);
        CHECK(whole.info.region_size == 4 * kPage);
        CHECK(whole.info.state == PageState::Committed);
        CHECK(whole.info.protect == Prot::ReadWrite);
        const VaQueryResult unaligned =
            va.query(kVaBase + kPage + 0x500);
        CHECK(unaligned.ok);
        CHECK(unaligned.info.base_address == kVaBase + kPage);
        CHECK(unaligned.info.allocation_base == kVaBase);
        CHECK(unaligned.info.region_size == 3 * kPage);
        CHECK(unaligned.info.state == PageState::Committed);
        CHECK(unaligned.info.protect == Prot::ReadWrite);
        const VaQueryResult tail = va.query(kVaBase + 4 * kPage);
        CHECK(tail.ok);
        CHECK(tail.info.base_address == kVaBase + 4 * kPage);
        CHECK(tail.info.allocation_base == kVaBase);
        CHECK(tail.info.region_size == kGran - 4 * kPage);
        CHECK(tail.info.state == PageState::Reserved);
        CHECK(tail.info.protect == Prot::NoAccess);
        const VaQueryResult last = va.query(kVaBase + kGran - kPage);
        CHECK(last.ok);
        CHECK(last.info.region_size == kPage);
        print_query("hint-committed-band", kVaBase, whole);
        print_query("hint-unaligned", kVaBase + kPage + 0x500, unaligned);
        print_query("hint-reserved-tail-2", kVaBase + 4 * kPage, tail);
    }
    check_query_matches_arena(arena, va, kVaBase);
    check_query_matches_arena(arena, va, kVaBase + kPage + 0x500);
    check_query_matches_arena(arena, va, kVaBase + 4 * kPage);
    check_query_matches_arena(arena, va, kVaBase + kGran - kPage);

    // Release validation: whole allocation only, base only, size must be 0.
    {
        CHECK(!va.release(kVaBase, 1).ok);
        CHECK(va.release(kVaBase, 1).error == VaError::InvalidArgument);
        CHECK(arena.regionOf(kVaBase) != nullptr);
        CHECK(!va.release(kVaBase + kPage, 0).ok);
        CHECK(va.release(kVaBase + kPage, 0).error == VaError::InvalidBase);
        CHECK(arena.regionOf(kVaBase) != nullptr);
        CHECK(!va.release(kVaBase, kGran).ok);
        CHECK(va.release(kVaBase, kGran).error == VaError::InvalidArgument);
        CHECK(!va.release(kFreeBase, 0).ok);
        CHECK(va.release(kFreeBase, 0).error == VaError::NotReserved);
        CHECK(!va.release(kImageBase, 0).ok);
        CHECK(va.release(kImageBase, 0).error == VaError::NotReserved);
        CHECK(arena.regionOf(kImageBase) != nullptr);
        CHECK(!va.release(0, 0).ok);
        CHECK(va.release(0, 0).error == VaError::NullAddress);
        CHECK(!va.release(kSystemBase, 0).ok);
        CHECK(va.release(kSystemBase, 0).error == VaError::SystemWindow);
        const VaQueryResult before_release = va.query(kVaBase);
        CHECK(before_release.ok);
        CHECK(before_release.info.state == PageState::Committed);
    }

    CHECK(va.release(kVaBase).ok);
    CHECK(arena.regionOf(kVaBase) == nullptr);
    CHECK(arena.page(kVaBase).state == PageState::Free);
    CHECK(arena.page(kVaBase + kPage).state == PageState::Free);
    CHECK(arena.page(kVaBase + 3 * kPage).state == PageState::Free);
    CHECK(arena.page(kVaBase + kGran - kPage).state == PageState::Free);
    {
        const VaResult again = va.release(kVaBase);
        CHECK(!again.ok);
        CHECK(again.error == VaError::NotReserved);
        CHECK(!va.commit(kVaBase, kPage, Prot::ReadWrite).ok);
        CHECK(va.commit(kVaBase, kPage, Prot::ReadWrite).error ==
              VaError::NotReserved);
        CHECK(!va.decommit(kVaBase, kPage).ok);
        CHECK(va.decommit(kVaBase, kPage).error == VaError::NotReserved);
        CHECK(!va.protect(kVaBase, kPage, Prot::Read).ok);
        CHECK(va.protect(kVaBase, kPage, Prot::Read).error ==
              VaError::NotReserved);
        const VaQueryResult after_release = va.query(kVaBase);
        CHECK(after_release.ok);
        CHECK(after_release.info.base_address == kVaBase);
        CHECK(after_release.info.allocation_base == 0);
        CHECK(after_release.info.region_size == kUserLimit - kVaBase);
        CHECK(after_release.info.state == PageState::Free);
        CHECK(after_release.info.protect == Prot::NoAccess);
        CHECK(after_release.info.type == VaType::None);
        print_query("released-hint", kVaBase, after_release);
        check_query_matches_arena(arena, va, kVaBase);
    }

    // Free/gap queries and boundaries around the only remaining region (image).
    {
        const VaQueryResult low_free_run = va.query(kUserBase);
        CHECK(low_free_run.ok);
        CHECK(low_free_run.info.base_address == kUserBase);
        CHECK(low_free_run.info.allocation_base == 0);
        CHECK(low_free_run.info.region_size == kImageBase - kUserBase);
        CHECK(low_free_run.info.state == PageState::Free);
        CHECK(low_free_run.info.protect == Prot::NoAccess);
        CHECK(low_free_run.info.type == VaType::None);
        print_query("free-below-image", kUserBase, low_free_run);

        const VaQueryResult page_before_image = va.query(kImageBase - 1);
        CHECK(page_before_image.ok);
        CHECK(page_before_image.info.base_address == kImageBase - kPage);
        CHECK(page_before_image.info.region_size == kPage);
        CHECK(page_before_image.info.state == PageState::Free);
        CHECK(page_before_image.info.allocation_base == 0);

        const VaQueryResult after_image = va.query(kImageBase + kImageSize);
        CHECK(after_image.ok);
        CHECK(after_image.info.base_address == kImageBase + kImageSize);
        CHECK(after_image.info.allocation_base == 0);
        CHECK(after_image.info.region_size ==
              kUserLimit - (kImageBase + kImageSize));
        CHECK(after_image.info.state == PageState::Free);
        print_query("free-above-image", kImageBase + kImageSize, after_image);

        const VaQueryResult top_free = va.query(0x7FFFF000u);
        CHECK(top_free.ok);
        CHECK(top_free.info.base_address == 0x7FFFF000u);
        CHECK(top_free.info.region_size == kPage);
        CHECK(top_free.info.state == PageState::Free);
        const VaQueryResult top_free_unaligned = va.query(0x7FFFFFFFu);
        CHECK(top_free_unaligned.ok);
        CHECK(top_free_unaligned.info.base_address == 0x7FFFF000u);
        CHECK(top_free_unaligned.info.region_size == kPage);
        CHECK(top_free_unaligned.info.state == PageState::Free);
        print_query("free-top", 0x7FFFF000u, top_free);

        check_query_matches_arena(arena, va, kUserBase);
        check_query_matches_arena(arena, va, kImageBase - 1);
        check_query_matches_arena(arena, va, kImageBase + kImageSize);
        check_query_matches_arena(arena, va, 0x7FFFFFFFu);
    }

    // Image page query remains consistent after all VA operations.
    {
        const VaQueryResult image0 = va.query(kImageBase);
        CHECK(image0.ok);
        CHECK(image0.info.base_address == kImageBase);
        CHECK(image0.info.allocation_base == kImageBase);
        CHECK(image0.info.region_size == kPage);
        CHECK(image0.info.state == PageState::Committed);
        CHECK(image0.info.protect == Prot::Read);
        CHECK(image0.info.type == VaType::Image);
        CHECK(arena.host(kImageBase)[0] == 0x5A);
        check_query_matches_arena(arena, va, kImageBase);
    }

    // Release the image region and verify the whole user window is free/gap.
    CHECK(arena.releaseRegion(kImageBase).ok);
    CHECK(arena.regionOf(kImageBase) == nullptr);
    CHECK(arena.page(kImageBase).state == PageState::Free);
    {
        const VaQueryResult all_free = va.query(kUserBase);
        CHECK(all_free.ok);
        CHECK(all_free.info.base_address == kUserBase);
        CHECK(all_free.info.allocation_base == 0);
        CHECK(all_free.info.region_size == kUserLimit - kUserBase);
        CHECK(all_free.info.state == PageState::Free);
        CHECK(all_free.info.type == VaType::None);
        print_query("all-free-from-user-base", kUserBase, all_free);
        const VaQueryResult all_free_null = va.query(0);
        CHECK(all_free_null.ok);
        CHECK(all_free_null.info.base_address == 0);
        CHECK(all_free_null.info.allocation_base == 0);
        CHECK(all_free_null.info.region_size == kUserLimit);
        CHECK(all_free_null.info.state == PageState::Free);
        CHECK(all_free_null.info.protect == Prot::NoAccess);
        CHECK(all_free_null.info.type == VaType::None);
        print_query("all-free-null-page", 0, all_free_null);
        const VaQueryResult all_free_low = va.query(0xFFFFu);
        CHECK(all_free_low.ok);
        CHECK(all_free_low.info.base_address == 0xF000u);
        CHECK(all_free_low.info.allocation_base == 0);
        CHECK(all_free_low.info.region_size == kUserLimit - 0xF000u);
        CHECK(all_free_low.info.state == PageState::Free);
        CHECK(all_free_low.info.type == VaType::None);
        const VaQueryResult image_free = va.query(kImageBase);
        CHECK(image_free.ok);
        CHECK(image_free.info.base_address == kImageBase);
        CHECK(image_free.info.region_size == kUserLimit - kImageBase);
        CHECK(image_free.info.state == PageState::Free);
        check_query_matches_arena(arena, va, 0);
        check_query_matches_arena(arena, va, 0xFFFFu);
        check_query_matches_arena(arena, va, kUserBase);
        check_query_matches_arena(arena, va, kImageBase);
    }

    if (g_failures == 0) {
        std::printf("age-engine-va: PASS (all design invariants)\n");
        return 0;
    }
    std::printf("age-engine-va: FAIL (%d failed checks)\n", g_failures);
    return 1;
}
