// Module 10 (win32-shim), slice 10-S1a: typed kernel32 startup wrapper probe.
//
// Uses a real 04 Arena, real 05 GuestThreadCtx (via ThreadManager::acquireMain,
// which calls initGuestThreadCtx), a fixed-readout TimeService and the typed
// wrappers. Verifies design 10 §2.3 group A behavior and the S1a failure
// contracts: time/ID/LastError (truth + TEB+0x34 mirror, other TEB bytes
// unchanged), Encode/Decode round-trips, process-level UEF storage, fatal sink
// for missing env/context, trap sink for invalid guest pointers (NULL,
// uncommitted, read-only, guard; no memory change), no wrapper bound to any
// non-Implemented declaration, and a separate check of the host std::chrono
// TimeService (qpf > 0, monotonic uptime/qpc, wall near host system time).
// No real AGE asset, game, save or corpus data is used.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/thread_manager.h"
#include "win32-shim/guest_mem.h"
#include "win32-shim/kernel32_startup.h"
#include "win32-shim/kernel32_startup_catalog.h"
#include "win32-shim/shim_runtime.h"
#include "win32-shim/time_service.h"

namespace k32 = age::engine::win32_shim::kernel32;
using age::engine::mem::Arena;
using age::engine::mem::ArenaConfig;
using age::engine::mem::PageState;
using age::engine::mem::Prot;
using age::engine::mem::RegionKind;
using age::engine::mem::ReserveRequest;
using age::engine::mem::kGuestPageSize;
using age::engine::threads::GuestThreadCtx;
using age::engine::threads::GuestTebOffsets;
using age::engine::threads::MainThreadControl;
using age::engine::threads::MainThreadRequest;
using age::engine::threads::ThreadManager;
using age::engine::threads::ThreadManagerStatus;
using age::engine::threads::currentGuestThreadCtx;
using age::engine::win32_shim::ArenaGuestMem;
using age::engine::win32_shim::ExportState;
using age::engine::win32_shim::FatalSink;
using age::engine::win32_shim::HostTimeService;
using age::engine::win32_shim::ShimDecl;
using age::engine::win32_shim::ShimEnv;
using age::engine::win32_shim::ShimTrapInfo;
using age::engine::win32_shim::TimeService;
using age::engine::win32_shim::TrapSink;
using age::engine::win32_shim::current_fatal_sink;
using age::engine::win32_shim::current_shim_env;
using age::engine::win32_shim::install_fatal_sink;
using age::engine::win32_shim::install_shim_env;
using age::engine::win32_shim::kernel32_startup_catalog;

namespace {

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

struct TrapThrown {};
struct FatalThrown {};

class RecordingTrapSink final : public TrapSink {
public:
    ShimTrapInfo last{};
    int count = 0;
    [[noreturn]] void trap(const ShimTrapInfo& info) override {
        last = info;
        ++count;
        throw TrapThrown{};
    }
};

class RecordingFatalSink final : public FatalSink {
public:
    std::string last_reason;
    int count = 0;
    [[noreturn]] void fatal(const char* reason) override {
        last_reason = reason != nullptr ? reason : "";
        ++count;
        throw FatalThrown{};
    }
};

class FixedTimeService final : public TimeService {
public:
    std::uint64_t wall = 0;
    std::uint64_t uptime = 0;
    std::uint64_t counter = 0;
    std::uint64_t frequency = 10000000ull;

    std::uint64_t wall_100ns() const noexcept override { return wall; }
    std::uint64_t uptime_100ns() const noexcept override { return uptime; }
    std::uint64_t qpc() const noexcept override { return counter; }
    std::uint64_t qpf() const noexcept override { return frequency; }
};

std::uint32_t read_u32(const std::uint8_t* p, std::size_t offset) {
    std::uint32_t value = 0;
    std::memcpy(&value, p + offset, sizeof(value));
    return value;
}

bool bytes_equal_except(const std::vector<std::uint8_t>& before,
                        const std::uint8_t* now, std::size_t slot,
                        std::size_t slot_len) {
    if (before.size() < slot + slot_len) return false;
    for (std::size_t i = 0; i < before.size(); ++i) {
        if (i >= slot && i < slot + slot_len) continue;
        if (before[i] != now[i]) return false;
    }
    return true;
}

template <typename Fn>
bool expect_trap(RecordingTrapSink& sink, Fn&& fn) {
    const int before_count = sink.count;
    bool threw = false;
    try {
        fn();
    } catch (const TrapThrown&) {
        threw = true;
    }
    return threw && sink.count == before_count + 1;
}

template <typename Fn>
bool expect_fatal(RecordingFatalSink& sink, Fn&& fn) {
    const int before_count = sink.count;
    bool threw = false;
    try {
        fn();
    } catch (const FatalThrown&) {
        threw = true;
    }
    return threw && sink.count == before_count + 1;
}

bool same_trap_identity(const ShimTrapInfo& info, const char* name,
                        std::uint32_t symbol_id) {
    return info.module != nullptr && std::strcmp(info.module, "kernel32") == 0 &&
           info.name != nullptr && std::strcmp(info.name, name) == 0 &&
           info.symbol_id == symbol_id && info.reason != nullptr &&
           info.reason[0] != '\0';
}

}  // namespace

int main() {
    // ---- 1. no env/sink/context in a fresh process ----
    CHECK(current_shim_env() == nullptr);
    CHECK(current_fatal_sink() == nullptr);
    CHECK(currentGuestThreadCtx() == nullptr);
    CHECK(!install_shim_env(nullptr));
    CHECK(!install_fatal_sink(nullptr));

    RecordingFatalSink fatal_sink;
    CHECK(install_fatal_sink(&fatal_sink));
    CHECK(!install_fatal_sink(&fatal_sink));  // one-time installation
    CHECK(current_fatal_sink() == &fatal_sink);

    // Missing env -> fatal sink, never a fabricated return value.
    CHECK(expect_fatal(fatal_sink, [] { (void)k32::GetTickCount(); }));
    CHECK(fatal_sink.count == 1);
    CHECK(fatal_sink.last_reason.find("ShimEnv") != std::string::npos);
    CHECK(expect_fatal(fatal_sink,
                       [] { (void)k32::SetUnhandledExceptionFilter(1); }));

    // ---- 2. arena, fixed time, guest memory, env installation ----
    Arena arena;
    ArenaConfig cfg;
    std::string err;
    const auto init_result = arena.init(cfg, &err);
    CHECK(init_result.ok);
    if (!init_result.ok) {
        std::fprintf(stderr, "arena init failed: %s\n", err.c_str());
        return 1;
    }

    ArenaGuestMem guest_mem(arena);
    FixedTimeService fixed_time;
    RecordingTrapSink trap_sink;
    ShimEnv env;
    env.time = &fixed_time;
    env.guest_mem = &guest_mem;
    env.trap_sink = &trap_sink;
    CHECK(install_shim_env(&env));
    CHECK(!install_shim_env(&env));  // one-time installation
    CHECK(current_shim_env() == &env);

    // Missing context -> fatal sink (env exists but no thread binding yet).
    CHECK(expect_fatal(fatal_sink, [] { (void)k32::GetCurrentProcessId(); }));
    CHECK(fatal_sink.last_reason.find("context") != std::string::npos);
    CHECK(expect_fatal(fatal_sink, [] { (void)k32::GetCurrentThreadId(); }));
    CHECK(expect_fatal(fatal_sink, [] { (void)k32::GetLastError(); }));
    CHECK(expect_fatal(fatal_sink, [] { (void)k32::EncodePointer(1); }));
    CHECK(expect_fatal(fatal_sink,
                       [] { (void)k32::SetUnhandledExceptionFilter(1); }));

    // ---- 4. bind a real 05 main ctx and a 4-page synthetic region ----
    ReserveRequest region_request;
    region_request.size = 4ull * kGuestPageSize;
    region_request.align = kGuestPageSize;
    region_request.kind = RegionKind::Other;
    region_request.preferHigh = false;
    std::uint32_t page_base = 0;
    CHECK(arena.reserveRegion(region_request, &page_base).ok);
    CHECK(page_base != 0);
    CHECK((page_base % kGuestPageSize) == 0);
    CHECK(arena.commit(page_base, 3ull * kGuestPageSize, Prot::ReadWrite, true)
              .ok);

    for (std::uint32_t i = 0; i < 3u * kGuestPageSize; ++i) {
        arena.host(page_base)[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 0xFFu);
    }
    const std::uint32_t uncommitted_ea = page_base + 3u * kGuestPageSize;
    CHECK(arena.page(uncommitted_ea).state == PageState::Reserved);

    MainThreadControl main_control;
    MainThreadRequest main_request;
    main_request.process_id = 0x00001234u;
    main_request.peb_handle = 0x70000000u;
    main_request.stack_usable_bytes = 0x10000;
    main_request.stack_guard_bytes = 0x10000;
    main_request.stack_align = 0x10000;
    const ThreadManagerStatus acquired =
        ThreadManager{}.acquireMain(arena, main_request, &main_control);
    CHECK(acquired == ThreadManagerStatus::Ok);
    GuestThreadCtx* ctx = currentGuestThreadCtx();
    CHECK(ctx != nullptr);
    if (acquired != ThreadManagerStatus::Ok || ctx == nullptr) {
        std::fprintf(stderr, "acquireMain failed (status=%d)\n",
                     static_cast<int>(acquired));
        return 1;
    }
    CHECK(ctx->is_main);
    CHECK(ctx->process_id == main_request.process_id);
    CHECK(ctx->tid != 0);

    // ---- 4b. process-level UEF storage ----
    // Do not pin the initial value: only return-old semantics and storage.
    const std::uint32_t sentinel_a = 0xA1A2A3A4u;
    const std::uint32_t sentinel_b = 0xB1B2B3B4u;
    const std::uint32_t uef_initial =
        k32::SetUnhandledExceptionFilter(sentinel_a);
    CHECK(env.uef_filter.load(std::memory_order_acquire) == sentinel_a);
    const std::uint32_t uef_first_old =
        k32::SetUnhandledExceptionFilter(sentinel_b);
    CHECK(uef_first_old == sentinel_a);
    CHECK(env.uef_filter.load(std::memory_order_acquire) == sentinel_b);
    const std::uint32_t uef_second_old =
        k32::SetUnhandledExceptionFilter(uef_initial);
    CHECK(uef_second_old == sentinel_b);
    CHECK(env.uef_filter.load(std::memory_order_acquire) == uef_initial);

    // ---- 5. IDs ----
    CHECK(k32::GetCurrentProcessId() == ctx->process_id);
    CHECK(k32::GetCurrentThreadId() == ctx->tid);
    CHECK(!expect_fatal(fatal_sink, [] { (void)k32::GetCurrentProcessId(); }));
    CHECK(k32::GetCurrentProcess() == 0xFFFFFFFFu);
    CHECK(k32::GetCurrentThread() == 0xFFFFFFFEu);

    // ---- 6. GetTickCount: uptime / truncation / DWORD wrap ----
    fixed_time.uptime = 0xFFFFFFFEull * 10000ull;
    CHECK(k32::GetTickCount() == 0xFFFFFFFEu);
    fixed_time.uptime = 0x100000000ull * 10000ull + 5ull * 10000ull;
    CHECK(k32::GetTickCount() == 5u);
    fixed_time.uptime = 0x100000000ull * 10000ull + 9ull * 10000ull + 9999ull;
    CHECK(k32::GetTickCount() == 9u);

    // ---- 7. FILETIME / QPC / QPF guest writes ----
    std::vector<std::uint8_t> before_region(3u * kGuestPageSize);
    std::memcpy(before_region.data(), arena.host(page_base),
                before_region.size());
    fixed_time.wall = 0x0123456789ABCDEFull;
    const std::uint64_t kFiletimeEpochDelta = 0x019DB1DED53E8000ull;
    const std::uint64_t expected_filetime =
        fixed_time.wall + kFiletimeEpochDelta;
    const std::uint32_t time_slot = page_base + 0x100u;
    k32::GetSystemTimeAsFileTime(time_slot);
    {
        std::uint64_t observed = 0;
        CHECK(guest_mem.read_u64(time_slot, &observed));
        CHECK(observed == expected_filetime);
        CHECK(bytes_equal_except(before_region, arena.host(page_base),
                                 time_slot - page_base, 8));
    }

    fixed_time.counter = 0x1122334455667788ull;
    const std::uint32_t qpc_slot = page_base + 0x180u;
    CHECK(k32::QueryPerformanceCounter(qpc_slot) != 0);
    {
        std::uint64_t observed = 0;
        CHECK(guest_mem.read_u64(qpc_slot, &observed));
        CHECK(observed == fixed_time.counter);
    }
    fixed_time.counter = 0x8877665544332211ull;
    CHECK(k32::QueryPerformanceCounter(qpc_slot) != 0);
    {
        std::uint64_t observed = 0;
        CHECK(guest_mem.read_u64(qpc_slot, &observed));
        CHECK(observed == fixed_time.counter);
    }
    fixed_time.frequency = 0x0000000000989680ull;  // 10,000,000 Hz injected
    const std::uint32_t qpf_slot = page_base + 0x200u;
    CHECK(k32::QueryPerformanceFrequency(qpf_slot) != 0);
    {
        std::uint64_t observed = 0;
        CHECK(guest_mem.read_u64(qpf_slot, &observed));
        CHECK(observed == fixed_time.frequency);
    }

    // ---- 8. narrow GuestMem adapter: u32/u64, page crossing, failures ----
    {
        const std::uint32_t u32_slot = page_base + 0x40u;
        CHECK(guest_mem.write_u32(u32_slot, 0xDEADBEEFu));
        std::uint32_t observed32 = 0;
        CHECK(guest_mem.read_u32(u32_slot, &observed32));
        CHECK(observed32 == 0xDEADBEEFu);

        // u64 spanning two adjacent committed pages.
        const std::uint32_t span_slot = page_base + kGuestPageSize - 4u;
        const std::uint64_t span_value = 0x0102030405060708ull;
        CHECK(guest_mem.write_u64(span_slot, span_value));
        std::uint64_t observed64 = 0;
        CHECK(guest_mem.read_u64(span_slot, &observed64));
        CHECK(observed64 == span_value);

        // One read-only page in a two-page write: all pages are validated
        // before any byte changes.
        std::vector<std::uint8_t> before_span(2u * kGuestPageSize);
        std::memcpy(before_span.data(), arena.host(page_base),
                    before_span.size());
        const std::uint32_t page1 = page_base + kGuestPageSize;
        CHECK(arena.protect(page1, kGuestPageSize, Prot::Read).ok);
        CHECK(!guest_mem.write_u64(page_base + kGuestPageSize - 4u,
                                   0x1111111122222222ull));
        CHECK(!guest_mem.write_u32(page1 + 0x20u, 0x33333333u));
        CHECK(std::memcmp(before_span.data(), arena.host(page_base),
                          before_span.size()) == 0);
        // Reading the read-only page is allowed; guard/reserved reads are not.
        CHECK(guest_mem.read_u64(page1 + 0x20u, &observed64));
        CHECK(arena.protect(page1, kGuestPageSize, Prot::ReadWrite).ok);
        const std::uint32_t guard_ea = ctx->stack.region_low;
        CHECK(!guest_mem.read_u64(guard_ea, &observed64));
        CHECK(!guest_mem.write_u64(guard_ea, 0x4444444444444444ull));
        CHECK(!guest_mem.read_u64(uncommitted_ea, &observed64));
        CHECK(!guest_mem.write_u64(uncommitted_ea, 0x5555555555555555ull));
        CHECK(guest_mem.read_u64(0, &observed64) == false);
    }

    // ---- 9. invalid guest pointers -> trap sink, no memory change ----
    {
        CHECK(expect_trap(trap_sink, [] { k32::GetSystemTimeAsFileTime(0); }));
        CHECK(same_trap_identity(
            trap_sink.last, "GetSystemTimeAsFileTime",
            age::engine::win32_shim::kernel32_startup_ids::
                GetSystemTimeAsFileTime));
        CHECK(trap_sink.last.guest_thread_id == ctx->tid);
        CHECK(trap_sink.last.caller_site == 0 && trap_sink.last.site_id == 0);

        CHECK(expect_trap(trap_sink, [] {
            (void)k32::QueryPerformanceCounter(0);
        }));
        CHECK(same_trap_identity(
            trap_sink.last, "QueryPerformanceCounter",
            age::engine::win32_shim::kernel32_startup_ids::
                QueryPerformanceCounter));
        CHECK(expect_trap(trap_sink, [] {
            (void)k32::QueryPerformanceFrequency(0);
        }));
        CHECK(same_trap_identity(
            trap_sink.last, "QueryPerformanceFrequency",
            age::engine::win32_shim::kernel32_startup_ids::
                QueryPerformanceFrequency));

        CHECK(expect_trap(trap_sink, [&] {
            k32::GetSystemTimeAsFileTime(uncommitted_ea);
        }));
        CHECK(same_trap_identity(
            trap_sink.last, "GetSystemTimeAsFileTime",
            age::engine::win32_shim::kernel32_startup_ids::
                GetSystemTimeAsFileTime));
        CHECK(arena.page(uncommitted_ea).state == PageState::Reserved);

        const std::uint32_t page1 = page_base + kGuestPageSize;
        const std::uint32_t ro_slot = page1 + 0x200u;
        std::vector<std::uint8_t> page1_before(kGuestPageSize);
        std::memcpy(page1_before.data(), arena.host(page1), kGuestPageSize);
        CHECK(arena.protect(page1, kGuestPageSize, Prot::Read).ok);
        CHECK(expect_trap(trap_sink,
                          [&] { k32::GetSystemTimeAsFileTime(ro_slot); }));
        CHECK(std::memcmp(page1_before.data(), arena.host(page1),
                          kGuestPageSize) == 0);
        CHECK(expect_trap(trap_sink,
                          [&] { (void)k32::QueryPerformanceCounter(ro_slot); }));
        CHECK(std::memcmp(page1_before.data(), arena.host(page1),
                          kGuestPageSize) == 0);
        CHECK(arena.protect(page1, kGuestPageSize, Prot::ReadWrite).ok);

        // Guard page: a void/BOOL pointer API has no error channel; trap.
        CHECK(expect_trap(trap_sink, [&] {
            k32::GetSystemTimeAsFileTime(ctx->stack.region_low);
        }));
    }

    // ---- 10. LastError: ctx truth + TEB+0x34 mirror, other bytes unchanged ----
    {
        std::uint8_t* teb = arena.host(ctx->teb);
        CHECK(teb != nullptr);
        teb[0x100] = 0xA5;
        teb[kGuestPageSize - 1] = 0x5A;
        std::vector<std::uint8_t> teb_before(kGuestPageSize);
        std::memcpy(teb_before.data(), teb, kGuestPageSize);
        CHECK(k32::GetLastError() == ctx->last_error);

        const std::uint32_t err1 = 0x1234ABCDu;
        k32::SetLastError(err1);
        CHECK(ctx->last_error == err1);
        CHECK(read_u32(teb, GuestTebOffsets::LastErrorValue) == err1);
        CHECK(k32::GetLastError() == err1);
        CHECK(bytes_equal_except(teb_before, teb,
                                 GuestTebOffsets::LastErrorValue, 4));
        CHECK(teb[0x100] == 0xA5);
        CHECK(teb[kGuestPageSize - 1] == 0x5A);

        // GetLastError reads the ctx truth, not the mirror.
        ctx->last_error = 0xABCDEF01u;
        CHECK(k32::GetLastError() == 0xABCDEF01u);
        const std::uint32_t err2 = 0x13572468u;
        k32::SetLastError(err2);
        CHECK(ctx->last_error == err2);
        CHECK(read_u32(teb, GuestTebOffsets::LastErrorValue) == err2);
        std::memcpy(teb_before.data(), teb, kGuestPageSize);

        // Non-writable TEB page -> host fatal (exit-4 side), truth and bytes
        // stay unchanged.
        CHECK(arena.protect(ctx->teb, kGuestPageSize, Prot::Read).ok);
        const std::uint32_t truth_before = ctx->last_error;
        CHECK(expect_fatal(fatal_sink,
                           [] { k32::SetLastError(0x99999999u); }));
        CHECK(fatal_sink.last_reason.find("SetLastError") !=
              std::string::npos);
        CHECK(ctx->last_error == truth_before);
        CHECK(std::memcmp(teb_before.data(), arena.host(ctx->teb),
                          kGuestPageSize) == 0);
        CHECK(arena.protect(ctx->teb, kGuestPageSize, Prot::ReadWrite).ok);
    }

    // ---- 11. Encode/Decode: reversible, non-identity, 0 -> 0 ----
    {
        const std::uint32_t values[] = {0u, 1u, 0x12345678u, 0x80000000u,
                                        0xFFFFFFFFu, 0x0F0F0F0Fu};
        for (std::uint32_t v : values) {
            CHECK(k32::DecodePointer(k32::EncodePointer(v)) == v);
            CHECK(k32::EncodePointer(k32::DecodePointer(v)) == v);
            CHECK(k32::DecodeSystemPointer(k32::EncodeSystemPointer(v)) == v);
            CHECK(k32::EncodeSystemPointer(k32::DecodeSystemPointer(v)) == v);
        }
        CHECK(k32::EncodePointer(0) == 0);
        CHECK(k32::DecodePointer(0) == 0);
        CHECK(k32::EncodeSystemPointer(0) == 0);
        CHECK(k32::DecodeSystemPointer(0) == 0);
        CHECK(k32::EncodePointer(1) != 1);
        CHECK(k32::DecodePointer(1) != 1);
        CHECK(k32::EncodeSystemPointer(1) != 1);
        CHECK(k32::DecodeSystemPointer(1) != 1);
        CHECK(k32::EncodePointer(0x12345678u) != 0x12345678u);
    }

    // ---- 12. every non-Implemented catalog declaration is a trap target ----
    // Test-only helper: it directly calls the TrapSink with the declaration's
    // identity (simulating the trap target the 03 generator would emit). The
    // product does not implement a generic dispatcher.
    for (const ShimDecl& decl : kernel32_startup_catalog().declarations()) {
        if (decl.state == ExportState::Implemented) continue;
        CHECK(decl.wrapper_symbol == nullptr);
        CHECK(decl.gap_reason != nullptr && decl.gap_reason[0] != '\0');
        std::string decl_name(decl.key.name);
        const std::string decl_module(decl.key.module);
        ShimTrapInfo info;
        info.module = decl_module.c_str();
        info.name = decl_name.c_str();
        info.symbol_id = decl.symbol_id;
        info.caller_site = 0;
        info.site_id = 0;
        info.guest_thread_id = ctx->tid;
        info.reason = decl.gap_reason;
        const int before_count = trap_sink.count;
        bool threw = false;
        try {
            trap_sink.trap(info);
        } catch (const TrapThrown&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(trap_sink.count == before_count + 1);
        CHECK(trap_sink.last.symbol_id == decl.symbol_id);
        CHECK(trap_sink.last.name != nullptr &&
              std::strcmp(trap_sink.last.name, decl_name.c_str()) == 0);
    }

    // ---- 13. host std::chrono TimeService (explicit qpf, no fixed default) ----
    {
        HostTimeService host_time(1000000ull);  // explicit 1 MHz injection
        CHECK(host_time.qpf() == 1000000ull);
        CHECK(host_time.qpf() > 0);
        const std::uint64_t u1 = host_time.uptime_100ns();
        const std::uint64_t c1 = host_time.qpc();
        const std::uint64_t u2 = host_time.uptime_100ns();
        const std::uint64_t c2 = host_time.qpc();
        CHECK(u2 >= u1);
        CHECK(c2 >= c1);
        const auto now_ticks = std::chrono::duration_cast<
            std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>>(
            std::chrono::system_clock::now().time_since_epoch())
                                   .count();
        const std::uint64_t wall = host_time.wall_100ns();
        const std::uint64_t now_unsigned =
            now_ticks > 0 ? static_cast<std::uint64_t>(now_ticks) : 0ull;
        const std::uint64_t diff = wall > now_unsigned ? wall - now_unsigned
                                                       : now_unsigned - wall;
        CHECK(diff < 5ull * 10000000ull);  // within 5 s of host wall clock
    }

    // ---- 14. release binding: wrappers needing ctx fatal again ----
    CHECK(ThreadManager{}.releaseMain(arena, &main_control) ==
          ThreadManagerStatus::Ok);
    CHECK(currentGuestThreadCtx() == nullptr);
    CHECK(expect_fatal(fatal_sink, [] { (void)k32::GetCurrentProcessId(); }));
    // Wrapper calls require a bound context; the stored UEF value itself is
    // still process-level in the installed env.
    CHECK(expect_fatal(fatal_sink,
                       [] { (void)k32::SetUnhandledExceptionFilter(1); }));
    CHECK(env.uef_filter.load(std::memory_order_acquire) == uef_initial);

    std::printf("[kernel32-startup] fatal=%d trap=%d failures=%d\n",
                fatal_sink.count, trap_sink.count, g_failures);
    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-10-kernel32-startup: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-10-kernel32-startup: PASS\n");
    return 0;
}
