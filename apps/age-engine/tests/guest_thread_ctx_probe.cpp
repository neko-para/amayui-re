// Module 05 data slice probe: GuestThreadCtx, guest x86 TEB data object, and
// the zero-initialized TLS array mirror.
//
// Verifies the design 05 §3.9.2/§4.1.2/§4.2.1 data mapping: guest TEB offsets,
// StackBase=top, StackLimit=usable_low (not base), Self, TLS pointer, PEB
// handle, LastErrorValue, null eh/fault/fp slots, TEB/TLS page allocation and
// page state, zero-initialized TLS mirror, host pointers absent from guest
// pages, reset/init/destroy and failure rollback.
//
// NOT tested here because they are not implemented in this slice: host SP
// switching, thread entry/OS threads, real FLS callbacks, TLS/FLS shim APIs,
// PTD, host TEB fields (win64 GS), PEB creation, exception/guard handling, or
// any guest FS/GS base. It asserts data invariants only (no game/save/corpus
// data; no final arena base or allocated placement is hard-coded).

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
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
using age::engine::mem::StackRegion;
using age::engine::mem::StackRequest;
using age::engine::mem::kGuestPageSize;
using age::engine::mem::kUserBase;
using age::engine::mem::kUserLimit;
using age::engine::threads::GuestTebFields;
using age::engine::threads::GuestTebOffsets;
using age::engine::threads::GuestThreadCtx;
using age::engine::threads::GuestThreadCtxInit;
using age::engine::threads::StackDesc;
using age::engine::threads::ThreadKind;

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

std::uint32_t read_u32(const std::uint8_t* page, std::uint32_t offset) {
    std::uint32_t value = 0;
    std::memcpy(&value, page + offset, sizeof(value));
    return value;
}

bool bytes_are_zero(const std::uint8_t* page, std::uint32_t begin,
                    std::uint32_t end) {
    for (std::uint32_t i = begin; i < end; ++i) {
        if (page[i] != 0) return false;
    }
    return true;
}

bool page_contains_u64(const std::uint8_t* page, std::uint64_t value) {
    for (std::uint32_t i = 0; i + 8 <= kGuestPageSize; ++i) {
        std::uint64_t observed = 0;
        std::memcpy(&observed, page + i, sizeof(observed));
        if (observed == value) return true;
    }
    return false;
}

void print_page(const char* label, std::uint32_t ea, const PageInfo& info) {
    std::printf(
        "[tebctx] %s ea=0x%08x state=%s prot=%s region=%s guard=%s\n",
        label, ea, state_name(info.state), prot_name(info.prot),
        region_name(info.region), info.guard ? "yes" : "no");
}

bool stack_region_matches(const Arena& arena, const StackRegion& region,
                          const StackDesc& desc, const GuestThreadCtx& ctx) {
    if (desc.region_low != region.base ||
        desc.usable_low != region.usable_low ||
        desc.top != region.top) {
        return false;
    }
    if (desc.usable_low == region.base) return false;
    if (ctx.stack.region_low != desc.region_low ||
        ctx.stack.usable_low != desc.usable_low ||
        ctx.stack.top != desc.top) {
        return false;
    }
    Region guard;
    Region usable;
    if (!arena.snapshotRegion(region.base, &guard)) return false;
    if (!arena.snapshotRegion(region.usable_low, &usable)) return false;
    return guard.kind == RegionKind::StackGuard &&
           usable.kind == RegionKind::Stack;
}

bool top_level_slots_null(const GuestThreadCtx& ctx) {
    return ctx.eh_state == nullptr && ctx.fault_state == nullptr &&
           ctx.fp_env == nullptr;
}

std::uint8_t* host_at(const Arena& arena, std::uint32_t ea) {
    return arena.host(ea);
}

}  // namespace

int main() {
    const std::uint32_t host_page = host_page_size();
    CHECK(host_page >= kGuestPageSize);

    Arena arena;
    ArenaConfig cfg;
    std::string err;
    const auto init_result = arena.init(cfg, &err);
    CHECK(init_result.ok);
    if (!init_result.ok) {
        std::fprintf(stderr, "arena init failed: %s\n", err.c_str());
        return 1;
    }

    StackRequest stack_request;
    stack_request.guard_bytes = host_page;
    stack_request.usable_bytes = 0x10000u;
    stack_request.align = 0x10000u;
    StackRegion region;
    CHECK(arena.reserveStack(stack_request, &region).ok);
    StackDesc desc;
    CHECK(age::engine::threads::makeStackDesc(region, &desc));
    CHECK(desc.usable_low != desc.region_low);
    CHECK(desc.usable_low == desc.region_low + desc.guard_bytes);

    GuestThreadCtxInit params;
    params.tid = 0x1234u;
    params.process_id = 0x5678u;
    params.is_main = false;
    params.kind = ThreadKind::GuestCreate;
    params.peb_handle = 0x10000000u;
    params.last_error = 0xDEADBEEFu;

    GuestThreadCtx ctx;
    CHECK(age::engine::threads::initGuestThreadCtx(arena, desc, params, &ctx));
    std::printf(
        "[tebctx] stack base=0x%08x usable_low=0x%08x top=0x%08x host_page=0x%x\n",
        region.base, region.usable_low, region.top, host_page);

    // ---- ctx fields / slots / stack ownership ----
    CHECK(ctx.tid == params.tid);
    CHECK(ctx.process_id == params.process_id);
    CHECK(ctx.is_main == params.is_main);
    CHECK(ctx.kind == params.kind);
    CHECK(ctx.peb_handle == params.peb_handle);
    CHECK(ctx.last_error == params.last_error);
    CHECK(ctx.owner == &arena);
    CHECK(ctx.teb != 0);
    CHECK(ctx.tls_array != 0);
    CHECK(ctx.teb != ctx.tls_array);
    CHECK((ctx.teb % kGuestPageSize) == 0);
    CHECK((ctx.tls_array % kGuestPageSize) == 0);
    CHECK(stack_region_matches(arena, region, desc, ctx));
    CHECK(ctx.stack.owner == &ctx);
    CHECK(top_level_slots_null(ctx));
    // The TEB/TLS pages must not steal the stack reservation.
    CHECK(ctx.teb < region.base || ctx.teb >= region.top);
    CHECK(ctx.tls_array < region.base || ctx.tls_array >= region.top);

    // ---- TEB/TLS pages: region kind, commit state, page placement ----
    CHECK(arena.page(ctx.teb).state == PageState::Committed);
    CHECK(arena.page(ctx.teb).prot == Prot::ReadWrite);
    CHECK(arena.page(ctx.teb).region == RegionKind::Teb);
    CHECK(!arena.page(ctx.teb).guard);
    CHECK(arena.page(ctx.tls_array).state == PageState::Committed);
    CHECK(arena.page(ctx.tls_array).prot == Prot::ReadWrite);
    CHECK(arena.page(ctx.tls_array).region == RegionKind::Tls);
    CHECK(!arena.page(ctx.tls_array).guard);
    Region teb_region;
    Region tls_region;
    CHECK(arena.snapshotRegion(ctx.teb, &teb_region));
    CHECK(teb_region.begin == ctx.teb);
    CHECK(teb_region.end == ctx.teb + kGuestPageSize);
    CHECK(teb_region.kind == RegionKind::Teb);
    CHECK(arena.snapshotRegion(ctx.tls_array, &tls_region));
    CHECK(tls_region.begin == ctx.tls_array);
    CHECK(tls_region.end == ctx.tls_array + kGuestPageSize);
    CHECK(tls_region.kind == RegionKind::Tls);
    print_page("teb-page", ctx.teb, arena.page(ctx.teb));
    print_page("tls-page", ctx.tls_array, arena.page(ctx.tls_array));

    // ---- guest x86 TEB layout offsets (design 05 §3.9.2) ----
    CHECK(GuestTebOffsets::ExceptionList == 0x00u);
    CHECK(GuestTebOffsets::StackBase == 0x04u);
    CHECK(GuestTebOffsets::StackLimit == 0x08u);
    CHECK(GuestTebOffsets::SubSystemTib == 0x0Cu);
    CHECK(GuestTebOffsets::FiberData == 0x10u);
    CHECK(GuestTebOffsets::ArbitraryUserPointer == 0x14u);
    CHECK(GuestTebOffsets::Self == 0x18u);
    CHECK(GuestTebOffsets::EnvironmentPointer == 0x1Cu);
    CHECK(GuestTebOffsets::UniqueProcess == 0x20u);
    CHECK(GuestTebOffsets::UniqueThread == 0x24u);
    CHECK(GuestTebOffsets::ActiveRpcHandle == 0x28u);
    CHECK(GuestTebOffsets::ThreadLocalStoragePointer == 0x2Cu);
    CHECK(GuestTebOffsets::ProcessEnvironmentBlock == 0x30u);
    CHECK(GuestTebOffsets::LastErrorValue == 0x34u);
    CHECK(GuestTebOffsets::FieldsEnd == 0x38u);
    CHECK(age::engine::threads::kGuestTebStackBaseOffset == 0x04u);
    CHECK(age::engine::threads::kGuestTebStackLimitOffset == 0x08u);

    // ---- raw guest TEB contents: only guest handles/ids, never host pointers ----
    const std::uint8_t* teb = arena.host(ctx.teb);
    CHECK(teb != nullptr);
    CHECK(read_u32(teb, GuestTebOffsets::ExceptionList) == 0xFFFFFFFFu);
    CHECK(read_u32(teb, GuestTebOffsets::StackBase) == ctx.stack.top);
    CHECK(read_u32(teb, GuestTebOffsets::StackLimit) == ctx.stack.usable_low);
    CHECK(read_u32(teb, GuestTebOffsets::StackLimit) != ctx.stack.region_low);
    CHECK(read_u32(teb, GuestTebOffsets::StackBase) == region.top);
    CHECK(read_u32(teb, GuestTebOffsets::StackLimit) == region.usable_low);
    CHECK(read_u32(teb, GuestTebOffsets::SubSystemTib) == 0);
    CHECK(read_u32(teb, GuestTebOffsets::FiberData) == 0);
    CHECK(read_u32(teb, GuestTebOffsets::ArbitraryUserPointer) == 0);
    CHECK(read_u32(teb, GuestTebOffsets::Self) == ctx.teb);
    CHECK(read_u32(teb, GuestTebOffsets::EnvironmentPointer) == 0);
    CHECK(read_u32(teb, GuestTebOffsets::UniqueProcess) == params.process_id);
    CHECK(read_u32(teb, GuestTebOffsets::UniqueThread) == params.tid);
    CHECK(read_u32(teb, GuestTebOffsets::ActiveRpcHandle) == 0);
    CHECK(read_u32(teb, GuestTebOffsets::ThreadLocalStoragePointer) ==
          ctx.tls_array);
    CHECK(read_u32(teb, GuestTebOffsets::ProcessEnvironmentBlock) ==
          params.peb_handle);
    CHECK(read_u32(teb, GuestTebOffsets::LastErrorValue) ==
          params.last_error);
    CHECK(bytes_are_zero(teb, GuestTebOffsets::FieldsEnd, kGuestPageSize));
    std::printf(
        "[tebctx] teb self=0x%08x stack_base=0x%08x stack_limit=0x%08x "
        "tls=0x%08x peb=0x%08x last_error=0x%08x\n",
        read_u32(teb, GuestTebOffsets::Self),
        read_u32(teb, GuestTebOffsets::StackBase),
        read_u32(teb, GuestTebOffsets::StackLimit),
        read_u32(teb, GuestTebOffsets::ThreadLocalStoragePointer),
        read_u32(teb, GuestTebOffsets::ProcessEnvironmentBlock),
        read_u32(teb, GuestTebOffsets::LastErrorValue));

    // TLS array mirror page is zero-initialized and its handle is reachable
    // through TEB+0x2C; no host pointer is written into either guest page.
    const std::uint8_t* tls_page = arena.host(ctx.tls_array);
    CHECK(tls_page != nullptr);
    CHECK(bytes_are_zero(tls_page, 0, kGuestPageSize));
    CHECK(tls_page != teb);
    const std::uint64_t host_values[] = {
        static_cast<std::uint64_t>(arena.base()),
        static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(arena.host(ctx.teb))),
        static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(arena.host(ctx.tls_array))),
        static_cast<std::uint64_t>(ctx.stack.host_base),
        static_cast<std::uint64_t>(ctx.stack.host_top),
    };
    for (std::uint64_t value : host_values) {
        CHECK(!page_contains_u64(teb, value));
        CHECK(!page_contains_u64(tls_page, value));
    }
    std::printf("[tebctx] host pointer scan on teb/tls pages: clean\n");

    // ---- reset: guest data refreshed, slots/stack preserved ----
    int eh_object = 0;
    int fault_object = 0;
    int fp_object = 0;
    ctx.eh_state = &eh_object;
    ctx.fault_state = &fault_object;
    ctx.fp_env = &fp_object;
    ctx.last_error = 0xCAFEBABEu;
    host_at(arena, ctx.teb)[0x100] = 0xA5;
    host_at(arena, ctx.tls_array)[0] = 0xCC;
    host_at(arena, ctx.tls_array)[0xFF] = 0xDD;
    const std::uint32_t saved_teb = ctx.teb;
    const std::uint32_t saved_tls = ctx.tls_array;
    const StackDesc saved_stack = ctx.stack;
    CHECK(age::engine::threads::resetGuestThreadCtx(arena, &ctx));
    CHECK(ctx.last_error == 0);
    CHECK(ctx.teb == saved_teb);
    CHECK(ctx.tls_array == saved_tls);
    CHECK(ctx.stack.region_low == saved_stack.region_low);
    CHECK(ctx.stack.owner == &ctx);
    CHECK(ctx.eh_state == &eh_object);
    CHECK(ctx.fault_state == &fault_object);
    CHECK(ctx.fp_env == &fp_object);
    CHECK(read_u32(teb, GuestTebOffsets::LastErrorValue) == 0);
    CHECK(read_u32(teb, GuestTebOffsets::StackBase) == ctx.stack.top);
    CHECK(read_u32(teb, GuestTebOffsets::StackLimit) == ctx.stack.usable_low);
    CHECK(read_u32(teb, GuestTebOffsets::Self) == ctx.teb);
    CHECK(read_u32(teb, GuestTebOffsets::ThreadLocalStoragePointer) ==
          ctx.tls_array);
    CHECK(read_u32(teb, GuestTebOffsets::ProcessEnvironmentBlock) ==
          ctx.peb_handle);
    CHECK(bytes_are_zero(teb, GuestTebOffsets::FieldsEnd, kGuestPageSize));
    CHECK(bytes_are_zero(tls_page, 0, kGuestPageSize));
    std::printf("[tebctx] reset: last_error/TEB/TLS data refreshed; slots kept\n");

    // ---- write guard: a reserved/read-only TEB/TLS page is refused ----
    CHECK(arena.decommit(ctx.teb, kGuestPageSize).ok);
    CHECK(arena.page(ctx.teb).state == PageState::Reserved);
    ctx.last_error = 0x1111u;
    CHECK(!age::engine::threads::resetGuestThreadCtx(arena, &ctx));
    CHECK(ctx.last_error == 0x1111u);
    CHECK(arena.page(ctx.teb).state == PageState::Reserved);
    CHECK(bytes_are_zero(tls_page, 0, kGuestPageSize));
    CHECK(arena.commit(ctx.teb, kGuestPageSize, Prot::ReadWrite, true).ok);
    CHECK(age::engine::threads::resetGuestThreadCtx(arena, &ctx));
    CHECK(ctx.last_error == 0);

    CHECK(arena.protect(ctx.teb, kGuestPageSize, Prot::Read).ok);
    ctx.last_error = 0x2222u;
    CHECK(!age::engine::threads::resetGuestThreadCtx(arena, &ctx));
    CHECK(ctx.last_error == 0x2222u);
    CHECK(arena.page(ctx.teb).prot == Prot::Read);
    CHECK(arena.protect(ctx.teb, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(age::engine::threads::resetGuestThreadCtx(arena, &ctx));
    CHECK(ctx.last_error == 0);

    CHECK(arena.decommit(ctx.tls_array, kGuestPageSize).ok);
    CHECK(arena.page(ctx.tls_array).state == PageState::Reserved);
    ctx.last_error = 0x3333u;
    CHECK(!age::engine::threads::resetGuestThreadCtx(arena, &ctx));
    CHECK(ctx.last_error == 0x3333u);
    CHECK(read_u32(teb, GuestTebOffsets::LastErrorValue) == 0);
    CHECK(arena.commit(ctx.tls_array, kGuestPageSize, Prot::ReadWrite, true)
              .ok);
    CHECK(age::engine::threads::resetGuestThreadCtx(arena, &ctx));
    CHECK(ctx.last_error == 0);
    std::printf("[tebctx] write guard: reserved/read-only pages refused\n");

    // ---- repeated init and invalid inputs: no half-built ctx ----
    GuestThreadCtxInit second_params = params;
    second_params.tid = 0x2222u;
    GuestThreadCtx before_second = ctx;
    CHECK(!age::engine::threads::initGuestThreadCtx(arena, desc, second_params,
                                                    &ctx));
    CHECK(ctx.teb == before_second.teb);
    CHECK(ctx.tls_array == before_second.tls_array);
    CHECK(ctx.stack.region_low == before_second.stack.region_low);
    CHECK(ctx.stack.owner == &ctx);
    CHECK(ctx.last_error == before_second.last_error);
    CHECK(ctx.eh_state == before_second.eh_state);
    CHECK(ctx.owner == &arena);

    GuestThreadCtx empty;
    CHECK(!age::engine::threads::initGuestThreadCtx(arena, desc, second_params,
                                                    nullptr));
    GuestThreadCtxInit bad_params = second_params;
    bad_params.tid = 0;
    CHECK(!age::engine::threads::initGuestThreadCtx(arena, desc, bad_params,
                                                    &empty));
    CHECK(empty.teb == 0 && empty.tls_array == 0 && empty.owner == nullptr);
    bad_params = second_params;
    bad_params.process_id = 0;
    CHECK(!age::engine::threads::initGuestThreadCtx(arena, desc, bad_params,
                                                    &empty));
    bad_params = second_params;
    bad_params.is_main = true;  // inconsistent with GuestCreate kind
    CHECK(!age::engine::threads::initGuestThreadCtx(arena, desc, bad_params,
                                                    &empty));
    StackDesc bad_stack = desc;
    bad_stack.owner = nullptr;
    bad_stack.usable_low = bad_stack.region_low;  // classic StackLimit=base bug
    CHECK(!age::engine::threads::initGuestThreadCtx(arena, bad_stack,
                                                    second_params, &empty));
    CHECK(empty.teb == 0 && empty.tls_array == 0 && empty.owner == nullptr);
    CHECK(empty.stack.region_low == 0);
    CHECK(top_level_slots_null(empty));

    // ---- destroy: release TEB/TLS + stack, clear all data; idempotent ----
    const std::uint32_t old_teb = ctx.teb;
    const std::uint32_t old_tls = ctx.tls_array;
    CHECK(age::engine::threads::destroyGuestThreadCtx(arena, &ctx));
    CHECK(ctx.teb == 0 && ctx.tls_array == 0 && ctx.owner == nullptr);
    CHECK(ctx.tid == 0 && ctx.process_id == 0 && ctx.last_error == 0);
    CHECK(!ctx.is_main);
    CHECK(ctx.stack.region_low == 0 && ctx.stack.owner == nullptr);
    CHECK(top_level_slots_null(ctx));
    CHECK(arena.page(old_teb).state == PageState::Free);
    CHECK(arena.page(old_tls).state == PageState::Free);
    Region gone;
    CHECK(!arena.snapshotRegion(old_teb, &gone));
    CHECK(!arena.snapshotRegion(old_tls, &gone));
    CHECK(arena.page(region.base).state == PageState::Free);
    CHECK(arena.page(region.usable_low).state == PageState::Free);
    CHECK(arena.page(region.top - kGuestPageSize).state == PageState::Free);
    CHECK(!arena.snapshotRegion(region.base, &gone));
    CHECK(!arena.snapshotRegion(region.usable_low, &gone));
    CHECK(age::engine::threads::destroyGuestThreadCtx(arena, &ctx));
    CHECK(ctx.teb == 0 && ctx.owner == nullptr);
    CHECK(!age::engine::threads::resetGuestThreadCtx(arena, &ctx));
    CHECK(!age::engine::threads::destroyGuestThreadCtx(arena, nullptr));
    std::printf("[tebctx] destroy: teb/tls/stack freed; ctx cleared\n");

    // ---- reuse after destroy with a fresh stack (main-thread variant) ----
    GuestThreadCtxInit main_params = second_params;
    main_params.kind = ThreadKind::Main;
    main_params.is_main = true;
    StackRegion region2;
    CHECK(arena.reserveStack(stack_request, &region2).ok);
    StackDesc desc2;
    CHECK(age::engine::threads::makeStackDesc(region2, &desc2));
    GuestThreadCtx ctx2;
    CHECK(age::engine::threads::initGuestThreadCtx(arena, desc2, main_params,
                                                   &ctx2));
    CHECK(ctx2.teb != 0 && ctx2.tls_array != 0);
    CHECK(ctx2.stack.region_low == region2.base);
    CHECK(ctx2.is_main && ctx2.kind == ThreadKind::Main);
    CHECK(read_u32(arena.host(ctx2.teb), GuestTebOffsets::StackLimit) ==
          region2.usable_low);
    CHECK(read_u32(arena.host(ctx2.teb), GuestTebOffsets::Self) == ctx2.teb);
    CHECK(read_u32(arena.host(ctx2.teb), GuestTebOffsets::UniqueProcess) ==
          main_params.process_id);
    CHECK(read_u32(arena.host(ctx2.teb), GuestTebOffsets::UniqueThread) ==
          main_params.tid);
    CHECK(age::engine::threads::destroyGuestThreadCtx(arena, &ctx2));
    CHECK(arena.page(region2.base).state == PageState::Free);
    CHECK(arena.page(region2.usable_low).state == PageState::Free);

    // ---- no-space rollback: TEB allocated, TLS fails, TEB released ----
    Arena small;
    ArenaConfig small_cfg;
    small_cfg.user_base = kUserBase;
    small_cfg.user_limit = 0x40000u;
    std::string small_err;
    const auto small_init = small.init(small_cfg, &small_err);
    CHECK(small_init.ok);
    if (!small_init.ok) {
        std::fprintf(stderr, "small arena init failed: %s\n",
                     small_err.c_str());
        return 1;
    }
    StackRequest small_request;
    small_request.guard_bytes = host_page;
    small_request.usable_bytes = 0x10000u;
    small_request.align = 0x10000u;
    StackRegion small_region;
    CHECK(small.reserveStack(small_request, &small_region).ok);
    StackDesc small_desc;
    CHECK(age::engine::threads::makeStackDesc(small_region, &small_desc));
    CHECK(small_region.base > kUserBase + kGuestPageSize);
    const std::uint32_t one_free_page =
        small_region.base - kGuestPageSize;

    ReserveRequest left_block;
    left_block.fixed = true;
    left_block.align = kGuestPageSize;
    left_block.kind = RegionKind::Other;
    left_block.fixedBase = kUserBase;
    left_block.size = one_free_page - kUserBase;
    std::uint32_t left_base = 0;
    if (left_block.size != 0) {
        CHECK(small.reserveRegion(left_block, &left_base).ok);
        CHECK(left_base == kUserBase);
    }
    ReserveRequest right_block;
    right_block.fixed = true;
    right_block.align = kGuestPageSize;
    right_block.kind = RegionKind::Other;
    right_block.fixedBase = small_region.top;
    right_block.size = small_cfg.user_limit - small_region.top;
    std::uint32_t right_base = 0;
    if (right_block.size != 0) {
        CHECK(small.reserveRegion(right_block, &right_base).ok);
        CHECK(right_base == small_region.top);
    }
    CHECK(small.page(one_free_page).state == PageState::Free);

    GuestThreadCtx small_ctx;
    CHECK(!age::engine::threads::initGuestThreadCtx(small, small_desc, params,
                                                    &small_ctx));
    CHECK(small_ctx.teb == 0 && small_ctx.tls_array == 0);
    CHECK(small_ctx.owner == nullptr);
    CHECK(small_ctx.stack.region_low == 0);
    CHECK(top_level_slots_null(small_ctx));
    CHECK(small.page(one_free_page).state == PageState::Free);
    Region small_gone;
    CHECK(!small.snapshotRegion(one_free_page, &small_gone));
    std::printf(
        "[tebctx] no-space failure: TEB rolled back, page 0x%08x free\n",
        one_free_page);

    if (left_block.size != 0) {
        CHECK(small.releaseRegion(kUserBase).ok);
    }
    if (right_block.size != 0) {
        CHECK(small.releaseRegion(small_region.top).ok);
    }
    CHECK(age::engine::threads::initGuestThreadCtx(small, small_desc, params,
                                                   &small_ctx));
    CHECK(small_ctx.teb != 0 && small_ctx.tls_array != 0);
    CHECK(age::engine::threads::destroyGuestThreadCtx(small, &small_ctx));
    CHECK(small.page(small_region.base).state == PageState::Free);
    CHECK(small.page(small_region.usable_low).state == PageState::Free);

    std::printf("[tebctx] ctest complete\n");
    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-05-teb-context: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-05-teb-context: PASS (all design invariants)\n");
    return 0;
}
