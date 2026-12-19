// Module 05 third data slice probe: per-thread TLS/FLS truth arrays and the
// TEB+0x2C TLS mirror synchronization.
//
// Verifies the design 05 §3.9.1/§3.9.2/§4.1.2/U4/A10 data invariants only:
// init zeroes both truth arrays and the mirror, TLS set updates the ctx truth
// and the arena mirror slot (32-bit guest value), FLS set updates only ctx
// truth, index 0/63 accepted and 64 rejected without partial mutation, page
// write guards, per-thread isolation, reset cleanup, destroy cleanup, and no
// host pointer into guest pages.
//
// NOT tested here because they are not implemented in this slice: TLS/FLS
// shim APIs, index allocators, FLS callbacks, PTD, host SP switching, thread
// entry/OS threads, host TEB fields (win64 GS), PEB creation, exception/guard
// handling, or guest FS/GS bases. No game/save/corpus data is used.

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
using age::engine::mem::PageState;
using age::engine::mem::Prot;
using age::engine::mem::StackRegion;
using age::engine::mem::StackRequest;
using age::engine::mem::kGuestPageSize;
using age::engine::threads::GuestTebOffsets;
using age::engine::threads::GuestThreadCtx;
using age::engine::threads::GuestThreadCtxInit;
using age::engine::threads::StackDesc;
using age::engine::threads::ThreadKind;
using age::engine::threads::kGuestFlsSlotCount;
using age::engine::threads::kGuestTlsSlotCount;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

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

bool truth_arrays_zero(const GuestThreadCtx& ctx) {
    for (std::uint32_t i = 0; i < kGuestTlsSlotCount; ++i) {
        if (ctx.tls_values[i] != 0) return false;
    }
    for (std::uint32_t i = 0; i < kGuestFlsSlotCount; ++i) {
        if (ctx.fls_values[i] != 0) return false;
    }
    return true;
}

// Equal pages apart from the 4-byte TEB LastErrorValue mirror at +0x34.
bool page_equal_except_last_error(const std::uint8_t* a,
                                  const std::uint8_t* b) {
    for (std::uint32_t i = 0; i < kGuestPageSize; ++i) {
        if (i >= GuestTebOffsets::LastErrorValue &&
            i < GuestTebOffsets::LastErrorValue + sizeof(std::uint32_t)) {
            continue;
        }
        if (a[i] != b[i]) return false;
    }
    return true;
}

bool truth_arrays_equal(const GuestThreadCtx& a, const GuestThreadCtx& b) {
    return std::memcmp(a.tls_values, b.tls_values,
                       sizeof(a.tls_values)) == 0 &&
           std::memcmp(a.fls_values, b.fls_values,
                       sizeof(a.fls_values)) == 0;
}

bool page_contains_u32(const std::uint8_t* page, std::uint32_t value) {
    for (std::uint32_t i = 0; i + 4 <= kGuestPageSize; ++i) {
        if (read_u32(page, i) == value) return true;
    }
    return false;
}

bool page_contains_u64(const std::uint8_t* page, std::uint64_t value) {
    for (std::uint32_t i = 0; i + 8 <= kGuestPageSize; ++i) {
        std::uint64_t observed = 0;
        std::memcpy(&observed, page + i, sizeof(observed));
        if (observed == value) return true;
    }
    return false;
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
    StackRegion region1;
    StackRegion region2;
    CHECK(arena.reserveStack(stack_request, &region1).ok);
    CHECK(arena.reserveStack(stack_request, &region2).ok);
    StackDesc desc1;
    StackDesc desc2;
    CHECK(age::engine::threads::makeStackDesc(region1, &desc1));
    CHECK(age::engine::threads::makeStackDesc(region2, &desc2));

    GuestThreadCtxInit params1;
    params1.tid = 0x1111u;
    params1.process_id = 0x5678u;
    params1.is_main = false;
    params1.kind = ThreadKind::GuestCreate;
    params1.peb_handle = 0x10000000u;
    params1.last_error = 0xDEADBEEFu;
    GuestThreadCtxInit params2 = params1;
    params2.tid = 0x2222u;

    GuestThreadCtx ctx1;
    GuestThreadCtx ctx2;
    CHECK(age::engine::threads::initGuestThreadCtx(arena, desc1, params1,
                                                   &ctx1));
    CHECK(age::engine::threads::initGuestThreadCtx(arena, desc2, params2,
                                                   &ctx2));
    CHECK(ctx1.teb != 0 && ctx1.tls_array != 0);
    CHECK(ctx2.teb != 0 && ctx2.tls_array != 0);
    CHECK(ctx1.tls_array != ctx2.tls_array);
    CHECK(ctx1.teb != ctx2.teb);

    const std::uint8_t* teb1 = arena.host(ctx1.teb);
    const std::uint8_t* tls1 = arena.host(ctx1.tls_array);
    const std::uint8_t* teb2 = arena.host(ctx2.teb);
    const std::uint8_t* tls2 = arena.host(ctx2.tls_array);
    CHECK(teb1 != nullptr && tls1 != nullptr);
    CHECK(teb2 != nullptr && tls2 != nullptr);

    // ---- init: both truth arrays and the TLS mirror are zero ----
    CHECK(truth_arrays_zero(ctx1));
    CHECK(truth_arrays_zero(ctx2));
    CHECK(bytes_are_zero(tls1, 0, kGuestPageSize));
    CHECK(bytes_are_zero(tls2, 0, kGuestPageSize));
    CHECK(read_u32(teb1, GuestTebOffsets::ThreadLocalStoragePointer) ==
          ctx1.tls_array);
    CHECK(read_u32(teb2, GuestTebOffsets::ThreadLocalStoragePointer) ==
          ctx2.tls_array);
    std::uint32_t out = 0xAAAAAAAAu;
    CHECK(age::engine::threads::getGuestTlsValue(ctx1, 0, &out));
    CHECK(out == 0);
    CHECK(age::engine::threads::getGuestTlsValue(
        ctx1, kGuestTlsSlotCount - 1, &out));
    CHECK(out == 0);
    CHECK(age::engine::threads::getGuestFlsValue(ctx1, 0, &out));
    CHECK(out == 0);
    CHECK(age::engine::threads::getGuestFlsValue(
        ctx1, kGuestFlsSlotCount - 1, &out));
    CHECK(out == 0);
    std::printf("[tlsfls] init: truth arrays and mirror zero\n");

    // ---- TLS truth and TEB+0x2C mirror stay in sync at index boundaries ----
    const std::uint32_t tls0 = 0x11223344u;
    const std::uint32_t tls63 = 0x55667788u;
    CHECK(age::engine::threads::setGuestTlsValue(arena, &ctx1, 0, tls0));
    CHECK(ctx1.tls_values[0] == tls0);
    CHECK(age::engine::threads::getGuestTlsValue(ctx1, 0, &out));
    CHECK(out == tls0);
    CHECK(read_u32(tls1, 0) == tls0);
    CHECK(read_u32(teb1, GuestTebOffsets::ThreadLocalStoragePointer) ==
          ctx1.tls_array);
    CHECK(ctx1.tls_values[1] == 0);
    CHECK(ctx1.tls_values[kGuestTlsSlotCount - 1] == 0);
    CHECK(age::engine::threads::setGuestTlsValue(
        arena, &ctx1, kGuestTlsSlotCount - 1, tls63));
    CHECK(ctx1.tls_values[kGuestTlsSlotCount - 1] == tls63);
    CHECK(age::engine::threads::getGuestTlsValue(
        ctx1, kGuestTlsSlotCount - 1, &out));
    CHECK(out == tls63);
    CHECK(read_u32(tls1, (kGuestTlsSlotCount - 1) * sizeof(std::uint32_t)) ==
          tls63);
    CHECK(read_u32(tls1, 0) == tls0);
    CHECK(bytes_are_zero(tls1, kGuestTlsSlotCount * sizeof(std::uint32_t),
                         kGuestPageSize));
    std::printf("[tlsfls] tls: index 0/63 truth<->mirror sync (mirror=0x%08x)\n",
                ctx1.tls_array);

    // ---- FLS values are per-thread truth only; no guest mirror ----
    const std::uint32_t fls0 = 0x99AABBCCu;
    const std::uint32_t fls63 = 0xDDEEFF00u;
    CHECK(age::engine::threads::setGuestFlsValue(&ctx1, 0, fls0));
    CHECK(age::engine::threads::setGuestFlsValue(
        &ctx1, kGuestFlsSlotCount - 1, fls63));
    CHECK(ctx1.fls_values[0] == fls0);
    CHECK(ctx1.fls_values[kGuestFlsSlotCount - 1] == fls63);
    CHECK(age::engine::threads::getGuestFlsValue(ctx1, 0, &out));
    CHECK(out == fls0);
    CHECK(age::engine::threads::getGuestFlsValue(
        ctx1, kGuestFlsSlotCount - 1, &out));
    CHECK(out == fls63);
    CHECK(ctx1.tls_values[0] == tls0);
    CHECK(ctx1.tls_values[kGuestTlsSlotCount - 1] == tls63);
    CHECK(read_u32(tls1, 0) == tls0);
    CHECK(read_u32(tls1, (kGuestTlsSlotCount - 1) * sizeof(std::uint32_t)) ==
          tls63);
    CHECK(read_u32(teb1, GuestTebOffsets::ThreadLocalStoragePointer) ==
          ctx1.tls_array);
    CHECK(!page_contains_u32(teb1, fls0));
    CHECK(!page_contains_u32(tls1, fls0));
    CHECK(!page_contains_u32(teb1, fls63));
    CHECK(!page_contains_u32(tls1, fls63));

    // TLS and FLS index spaces are independent even at the same index.
    CHECK(age::engine::threads::setGuestTlsValue(arena, &ctx1, 5,
                                                0x55551111u));
    CHECK(age::engine::threads::setGuestFlsValue(&ctx1, 5, 0x55552222u));
    CHECK(age::engine::threads::getGuestTlsValue(ctx1, 5, &out));
    CHECK(out == 0x55551111u);
    CHECK(age::engine::threads::getGuestFlsValue(ctx1, 5, &out));
    CHECK(out == 0x55552222u);
    CHECK(read_u32(tls1, 5 * sizeof(std::uint32_t)) == 0x55551111u);
    CHECK(!page_contains_u32(tls1, 0x55552222u));
    CHECK(!page_contains_u32(teb1, 0x55552222u));
    std::printf("[tlsfls] fls: per-thread truth only, no TEB/TLS mirror\n");

    // ---- per-thread isolation: ctx2 has its own truth arrays and mirror ----
    CHECK(truth_arrays_zero(ctx2));
    CHECK(bytes_are_zero(tls2, 0, kGuestPageSize));
    CHECK(age::engine::threads::setGuestTlsValue(arena, &ctx2, 0,
                                                0xAAAA0001u));
    CHECK(age::engine::threads::setGuestFlsValue(&ctx2, 0,
                                                0xBBBB0002u));
    CHECK(ctx2.tls_values[0] == 0xAAAA0001u);
    CHECK(ctx2.fls_values[0] == 0xBBBB0002u);
    CHECK(read_u32(tls2, 0) == 0xAAAA0001u);
    CHECK(ctx1.tls_values[0] == tls0);
    CHECK(ctx1.fls_values[0] == fls0);
    CHECK(read_u32(tls1, 0) == tls0);
    CHECK(read_u32(teb2, GuestTebOffsets::ThreadLocalStoragePointer) ==
          ctx2.tls_array);
    CHECK(ctx2.tls_values[kGuestTlsSlotCount - 1] == 0);
    CHECK(ctx2.fls_values[kGuestFlsSlotCount - 1] == 0);
    std::printf("[tlsfls] isolation: ctx1/ctx2 truth and mirrors independent\n");

    // ---- setGuestLastError: truth + TEB+0x34 mirror only ----
    std::uint8_t* teb1_mut = arena.host(ctx1.teb);
    std::uint8_t* teb2_mut = arena.host(ctx2.teb);
    CHECK(teb1_mut != nullptr && teb2_mut != nullptr);
    // Marker bytes outside the defined TEB fields must survive the setter.
    teb1_mut[kGuestPageSize - 1] = 0xA5;
    teb1_mut[0x100] = 0x5A;
    teb2_mut[kGuestPageSize - 1] = 0x3C;
    teb2_mut[0x100] = 0xC3;
    std::uint8_t teb1_before_last_error[kGuestPageSize];
    std::uint8_t teb2_before_last_error[kGuestPageSize];
    std::memcpy(teb1_before_last_error, teb1, kGuestPageSize);
    std::memcpy(teb2_before_last_error, teb2, kGuestPageSize);
    const std::uint32_t ctx2_truth_before = ctx2.last_error;

    const std::uint32_t le1 = 0x1234ABCDu;
    CHECK(age::engine::threads::setGuestLastError(&ctx1, le1));
    CHECK(ctx1.last_error == le1);
    CHECK(read_u32(teb1, GuestTebOffsets::LastErrorValue) == le1);
    CHECK(page_equal_except_last_error(teb1, teb1_before_last_error));
    CHECK(std::memcmp(teb1, teb1_before_last_error, kGuestPageSize) != 0);
    CHECK(teb1_mut[kGuestPageSize - 1] == 0xA5);
    CHECK(teb1_mut[0x100] == 0x5A);
    // The other thread's truth and TEB are untouched.
    CHECK(ctx2.last_error == ctx2_truth_before);
    CHECK(std::memcmp(teb2, teb2_before_last_error, kGuestPageSize) == 0);

    std::uint8_t teb1_after_first[kGuestPageSize];
    std::memcpy(teb1_after_first, teb1, kGuestPageSize);
    const std::uint32_t le2 = 0xCAFE1234u;
    CHECK(age::engine::threads::setGuestLastError(&ctx2, le2));
    CHECK(ctx2.last_error == le2);
    CHECK(read_u32(teb2, GuestTebOffsets::LastErrorValue) == le2);
    CHECK(page_equal_except_last_error(teb2, teb2_before_last_error));
    CHECK(teb2_mut[kGuestPageSize - 1] == 0x3C);
    CHECK(teb2_mut[0x100] == 0xC3);
    CHECK(ctx1.last_error == le1);
    CHECK(std::memcmp(teb1, teb1_after_first, kGuestPageSize) == 0);

    CHECK(!age::engine::threads::setGuestLastError(nullptr, 0x9999u));
    GuestThreadCtx ownerless = ctx1;
    ownerless.owner = nullptr;
    const std::uint32_t ownerless_truth = ownerless.last_error;
    CHECK(!age::engine::threads::setGuestLastError(&ownerless, 0x8888u));
    CHECK(ownerless.last_error == ownerless_truth);

    // A non-writable TEB page rejects the setter without changing truth or
    // any TEB byte (including the old mirror at +0x34).
    std::uint8_t teb1_before_ro[kGuestPageSize];
    std::memcpy(teb1_before_ro, teb1, kGuestPageSize);
    const std::uint32_t truth_before_ro = ctx1.last_error;
    CHECK(arena.protect(ctx1.teb, kGuestPageSize, Prot::Read).ok);
    CHECK(!age::engine::threads::setGuestLastError(&ctx1, 0x5555AAAAu));
    CHECK(ctx1.last_error == truth_before_ro);
    CHECK(std::memcmp(teb1, teb1_before_ro, kGuestPageSize) == 0);
    CHECK(arena.protect(ctx1.teb, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(page_equal_except_last_error(teb1, teb1_before_ro));
    std::printf("[tlsfls] last-error: truth+mirror sync, other TEB bytes kept, "
                "ctx isolation, RO guard\n");

    // ---- out-of-range get/set: reject, no partial change ----
    const GuestThreadCtx before_out_of_range = ctx1;
    std::uint8_t teb_before[kGuestPageSize];
    std::uint8_t tls_before[kGuestPageSize];
    std::memcpy(teb_before, teb1, kGuestPageSize);
    std::memcpy(tls_before, tls1, kGuestPageSize);
    out = 0x5A5A5A5Au;
    CHECK(!age::engine::threads::getGuestTlsValue(
        ctx1, kGuestTlsSlotCount, &out));
    CHECK(out == 0x5A5A5A5Au);
    CHECK(!age::engine::threads::getGuestFlsValue(
        ctx1, kGuestFlsSlotCount, &out));
    CHECK(out == 0x5A5A5A5Au);
    CHECK(!age::engine::threads::getGuestTlsValue(ctx1, 0, nullptr));
    CHECK(!age::engine::threads::getGuestFlsValue(ctx1, 0, nullptr));
    CHECK(!age::engine::threads::setGuestTlsValue(
        arena, &ctx1, kGuestTlsSlotCount, 0x99999999u));
    CHECK(!age::engine::threads::setGuestFlsValue(
        &ctx1, kGuestFlsSlotCount, 0x88888888u));
    CHECK(!age::engine::threads::setGuestTlsValue(arena, nullptr, 0, 1u));
    CHECK(!age::engine::threads::setGuestFlsValue(nullptr, 0, 1u));
    CHECK(truth_arrays_equal(before_out_of_range, ctx1));
    CHECK(std::memcmp(teb_before, teb1, kGuestPageSize) == 0);
    CHECK(std::memcmp(tls_before, tls1, kGuestPageSize) == 0);
    std::printf("[tlsfls] bounds: index 64 rejected, ctx/pages unchanged\n");

    // ---- TLS mirror write guard: read-only and reserved pages refused ----
    const std::uint32_t old_truth0 = ctx1.tls_values[0];
    const std::uint32_t old_mirror0 = read_u32(tls1, 0);
    CHECK(arena.protect(ctx1.tls_array, kGuestPageSize, Prot::Read).ok);
    CHECK(!age::engine::threads::setGuestTlsValue(arena, &ctx1, 0,
                                                 0xBAD00001u));
    CHECK(ctx1.tls_values[0] == old_truth0);
    CHECK(read_u32(tls1, 0) == old_mirror0);
    // FLS never writes guest memory, so it still succeeds while TLS is RO.
    CHECK(age::engine::threads::setGuestFlsValue(&ctx1, 1, 0x01010101u));
    CHECK(ctx1.fls_values[1] == 0x01010101u);
    CHECK(arena.protect(ctx1.tls_array, kGuestPageSize, Prot::ReadWrite).ok);
    CHECK(age::engine::threads::setGuestTlsValue(arena, &ctx1, 0, 0u));
    CHECK(ctx1.tls_values[0] == 0);
    CHECK(read_u32(tls1, 0) == 0);

    CHECK(arena.decommit(ctx1.tls_array, kGuestPageSize).ok);
    CHECK(arena.page(ctx1.tls_array).state == PageState::Reserved);
    CHECK(!age::engine::threads::setGuestTlsValue(arena, &ctx1, 0,
                                                 0xBAD00002u));
    CHECK(ctx1.tls_values[0] == 0);
    CHECK(age::engine::threads::setGuestFlsValue(&ctx1, 2, 0x02020202u));
    CHECK(ctx1.fls_values[2] == 0x02020202u);
    CHECK(arena.commit(ctx1.tls_array, kGuestPageSize, Prot::ReadWrite, true)
              .ok);
    tls1 = arena.host(ctx1.tls_array);
    CHECK(tls1 != nullptr);
    CHECK(bytes_are_zero(tls1, 0, kGuestPageSize));
    CHECK(age::engine::threads::setGuestTlsValue(arena, &ctx1, 0,
                                                0x0A0A0A0Au));
    CHECK(age::engine::threads::setGuestTlsValue(
        arena, &ctx1, kGuestTlsSlotCount - 1, 0x0B0B0B0Bu));
    CHECK(read_u32(tls1, 0) == 0x0A0A0A0Au);
    CHECK(read_u32(tls1, (kGuestTlsSlotCount - 1) * sizeof(std::uint32_t)) ==
          0x0B0B0B0Bu);
    std::printf("[tlsfls] guard: RO/reserved TLS mirror refused; truth kept\n");

    // ---- no host pointer in guest TEB/TLS pages ----
    const std::uint64_t host_values[] = {
        static_cast<std::uint64_t>(arena.base()),
        static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(arena.host(ctx1.teb))),
        static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(arena.host(ctx1.tls_array))),
        static_cast<std::uint64_t>(ctx1.stack.host_base),
        static_cast<std::uint64_t>(ctx1.stack.host_top),
        static_cast<std::uint64_t>(ctx2.stack.host_base),
        static_cast<std::uint64_t>(ctx2.stack.host_top),
    };
    for (std::uint64_t value : host_values) {
        CHECK(!page_contains_u64(teb1, value));
        CHECK(!page_contains_u64(tls1, value));
        CHECK(!page_contains_u64(teb2, value));
        CHECK(!page_contains_u64(tls2, value));
    }
    std::printf("[tlsfls] host pointer scan on TEB/TLS pages: clean\n");

    // ---- reset: last_error/TLS/FLS truth and mirror cleared; stack/slots kept ----
    int eh_object = 0;
    int fault_object = 0;
    int fp_object = 0;
    ctx1.eh_state = &eh_object;
    ctx1.fault_state = &fault_object;
    ctx1.fp_env = &fp_object;
    ctx1.last_error = 0xCAFEBABEu;
    CHECK(age::engine::threads::setGuestFlsValue(&ctx1, 0, fls0));
    CHECK(age::engine::threads::setGuestFlsValue(
        &ctx1, kGuestFlsSlotCount - 1, fls63));
    arena.host(ctx1.teb)[0x100] = 0xA5;
    arena.host(ctx1.tls_array)[0x200] = 0xCC;
    const std::uint32_t saved_teb = ctx1.teb;
    const std::uint32_t saved_tls = ctx1.tls_array;
    const StackDesc saved_stack = ctx1.stack;
    CHECK(age::engine::threads::resetGuestThreadCtx(arena, &ctx1));
    CHECK(ctx1.last_error == 0);
    CHECK(truth_arrays_zero(ctx1));
    CHECK(bytes_are_zero(tls1, 0, kGuestPageSize));
    CHECK(bytes_are_zero(teb1, GuestTebOffsets::FieldsEnd, kGuestPageSize));
    CHECK(read_u32(teb1, GuestTebOffsets::LastErrorValue) == 0);
    CHECK(read_u32(teb1, GuestTebOffsets::StackBase) == ctx1.stack.top);
    CHECK(read_u32(teb1, GuestTebOffsets::StackLimit) == ctx1.stack.usable_low);
    CHECK(read_u32(teb1, GuestTebOffsets::Self) == ctx1.teb);
    CHECK(read_u32(teb1, GuestTebOffsets::ThreadLocalStoragePointer) ==
          ctx1.tls_array);
    CHECK(ctx1.teb == saved_teb);
    CHECK(ctx1.tls_array == saved_tls);
    CHECK(ctx1.stack.region_low == saved_stack.region_low);
    CHECK(ctx1.stack.owner == &ctx1);
    CHECK(ctx1.eh_state == &eh_object);
    CHECK(ctx1.fault_state == &fault_object);
    CHECK(ctx1.fp_env == &fp_object);
    std::printf("[tlsfls] reset: last_error/TLS/FLS truth and mirror cleared\n");

    // reset failure (TLS page not writable) leaves truth and TEB unchanged.
    CHECK(age::engine::threads::setGuestTlsValue(arena, &ctx1, 0, tls0));
    CHECK(age::engine::threads::setGuestFlsValue(&ctx1, 0, fls0));
    ctx1.last_error = 0x4444u;
    const GuestThreadCtx before_reset_failure = ctx1;
    const std::uint32_t kept_mirror0 = read_u32(tls1, 0);
    CHECK(arena.decommit(ctx1.tls_array, kGuestPageSize).ok);
    CHECK(!age::engine::threads::resetGuestThreadCtx(arena, &ctx1));
    CHECK(ctx1.last_error == 0x4444u);
    CHECK(truth_arrays_equal(before_reset_failure, ctx1));
    CHECK(read_u32(teb1, GuestTebOffsets::LastErrorValue) == 0);
    CHECK(arena.commit(ctx1.tls_array, kGuestPageSize, Prot::ReadWrite, true)
              .ok);
    tls1 = arena.host(ctx1.tls_array);
    CHECK(tls1 != nullptr);
    CHECK(kept_mirror0 == tls0);
    CHECK(bytes_are_zero(tls1, 0, kGuestPageSize));
    CHECK(age::engine::threads::resetGuestThreadCtx(arena, &ctx1));
    CHECK(ctx1.last_error == 0);
    CHECK(truth_arrays_zero(ctx1));
    std::printf("[tlsfls] reset guard: failed reset leaves truth untouched\n");

    // ---- destroy: arrays cleared, pages freed ----
    CHECK(age::engine::threads::setGuestTlsValue(arena, &ctx1, 0, tls0));
    CHECK(age::engine::threads::setGuestFlsValue(&ctx1, 0, fls0));
    const std::uint32_t old_teb = ctx1.teb;
    const std::uint32_t old_tls = ctx1.tls_array;
    CHECK(age::engine::threads::destroyGuestThreadCtx(arena, &ctx1));
    CHECK(truth_arrays_zero(ctx1));
    CHECK(ctx1.teb == 0 && ctx1.tls_array == 0 && ctx1.owner == nullptr);
    CHECK(ctx1.last_error == 0);
    CHECK(ctx1.eh_state == nullptr && ctx1.fault_state == nullptr &&
          ctx1.fp_env == nullptr);
    CHECK(arena.page(old_teb).state == PageState::Free);
    CHECK(arena.page(old_tls).state == PageState::Free);

    CHECK(age::engine::threads::setGuestFlsValue(&ctx2, 0, 0xBBBB0002u));
    const std::uint32_t old_teb2 = ctx2.teb;
    const std::uint32_t old_tls2 = ctx2.tls_array;
    CHECK(age::engine::threads::destroyGuestThreadCtx(arena, &ctx2));
    CHECK(truth_arrays_zero(ctx2));
    CHECK(ctx2.teb == 0 && ctx2.tls_array == 0 && ctx2.owner == nullptr);
    CHECK(arena.page(old_teb2).state == PageState::Free);
    CHECK(arena.page(old_tls2).state == PageState::Free);
    std::printf("[tlsfls] destroy: truth arrays cleared, TEB/TLS pages freed\n");

    // ---- reset/get on a destroyed ctx is rejected ----
    CHECK(!age::engine::threads::resetGuestThreadCtx(arena, &ctx1));
    out = 0x77777777u;
    CHECK(age::engine::threads::getGuestTlsValue(ctx1, 0, &out));
    CHECK(out == 0);
    CHECK(age::engine::threads::getGuestFlsValue(ctx1, 0, &out));
    CHECK(out == 0);
    std::printf("[tlsfls] ctest complete\n");
    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-05-tls-fls-data: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-05-tls-fls-data: PASS (all design invariants)\n");
    return 0;
}
