// Module 05 ThreadManager probe: real OS threads + GuestThreadCtx + arena
// stack entry through HostStackSwitch (design 05 §3.7/§4.2.1, A16).
//
// Verifies only this slice: prepare allocates a GuestCreate ctx (arena TEB,
// TLS mirror page, TLS/FLS truth), one real OS thread per control runs a host
// callback on its own arena stack (SP in [usable_low, top], 16-byte aligned,
// local in arena), each thread binds its own ctx and sets its own TLS/FLS
// values without contaminating the other thread or the main ctx, join returns
// the callback result, and after the callback returns to the OS stack the
// ctx/TEB/TLS/stack are released before the thread exit signal. It also exercises
// repeated create/join/release, prepared rollback, invalid requests, and
// duplicate start/join/release state checks.
//
// NOT tested/implemented here: guest function calls/ABI (02), Win32
// CreateThread/thread handles/waits (10), ThreadWait/MessagePort, FLS
// callbacks, PTD, TLS/FLS shim APIs, exception/guard handling, Windows, or 05
// S1 completion. On win64 the worker callback also checks its own host TEB
// stack fields against its ctx stack (the main thread's values are asserted
// unchanged). No game/save/corpus data is used.

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/host_stack_switch.h"
#include "threads/host_teb_win64.h"
#include "threads/stack_desc.h"
#include "threads/thread_manager.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if defined(_M_X64)
#include <intrin.h>
#endif
#else
#include <unistd.h>
#endif

namespace {

using age::engine::mem::Arena;
using age::engine::mem::ArenaConfig;
using age::engine::mem::PageState;
using age::engine::mem::Region;
using age::engine::mem::StackRegion;
using age::engine::mem::StackRequest;
using age::engine::threads::GuestTebOffsets;
using age::engine::threads::GuestThreadCtx;
using age::engine::threads::GuestThreadCtxInit;
using age::engine::threads::StackDesc;
using age::engine::threads::ThreadControl;
using age::engine::threads::ThreadJoinResult;
using age::engine::threads::ThreadKind;
using age::engine::threads::ThreadLifecycle;
using age::engine::threads::ThreadManager;
using age::engine::threads::ThreadManagerStatus;
using age::engine::threads::ThreadPrepareRequest;
using age::engine::threads::currentThreadCtx;
using age::engine::threads::destroyGuestThreadCtx;
using age::engine::threads::getGuestFlsValue;
using age::engine::threads::getGuestTlsValue;
using age::engine::threads::initGuestThreadCtx;
using age::engine::threads::kThreadManagerSupported;
using age::engine::threads::makeStackDesc;
using age::engine::threads::setGuestFlsValue;
using age::engine::threads::setGuestTlsValue;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr std::uint32_t kProcessId = 0x12345678u;
constexpr std::uint32_t kMainTid = 0x100u;
constexpr std::uint32_t kMainTls0 = 0x4D41494Eu;  // "MAIN"
constexpr std::uint32_t kMainTls1 = 0x4D41494Fu;
constexpr std::uint32_t kMainFls0 = 0x4D414950u;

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

std::uintptr_t read_sp() noexcept {
#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
    std::uintptr_t sp = 0;
    __asm__ __volatile__("mov %0, sp" : "=r"(sp));
    return sp;
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    // Win64 return-address slot address: reaches the arena stack inside the
    // switched worker callback.
    return reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
#else
    return 0;
#endif
}

std::uint32_t load_u32(const std::uint8_t* base, std::uint32_t offset) {
    std::uint32_t value = 0;
    std::memcpy(&value, base + offset, sizeof(value));
    return value;
}

struct SyncBarrier {
    explicit SyncBarrier(std::uint32_t participant_count)
        : participants(participant_count) {}
    SyncBarrier(const SyncBarrier&) = delete;
    SyncBarrier& operator=(const SyncBarrier&) = delete;

    void arrive_and_wait() {
        std::unique_lock<std::mutex> lock(mutex);
        ++arrived;
        if (arrived >= participants) {
            cv.notify_all();
        } else {
            cv.wait(lock, [this] { return arrived >= participants; });
        }
    }

    std::mutex mutex;
    std::condition_variable cv;
    std::uint32_t participants = 0;
    std::uint32_t arrived = 0;
};

struct Observation {
    SyncBarrier* barrier = nullptr;
    std::uint32_t tls0_value = 0;
    std::uint32_t tls1_value = 0;
    std::uint32_t fls0_value = 0;
    std::uint32_t exit_value = 0;

    std::uint32_t calls = 0;
    GuestThreadCtx* ctx = nullptr;
    GuestThreadCtx* bound = nullptr;
    bool bound_matches = false;
    bool bound_after_barrier_matches = false;
    bool ops_ok = true;
    std::uint32_t tid = 0;
    std::uint32_t teb = 0;
    std::uint32_t tls_array = 0;
    std::uint32_t process_id = 0;
    bool is_main = true;
    ThreadKind kind = ThreadKind::Main;
    std::uint32_t initial_tls0 = 0;
    std::uint32_t initial_tls1 = 0;
    std::uint32_t initial_fls0 = 0;
    std::uint32_t after_tls0 = 0;
    std::uint32_t after_tls1 = 0;
    std::uint32_t after_fls0 = 0;
    std::uint32_t mirror_tls0 = 0;
    std::uint32_t mirror_tls1 = 0;
    bool teb_matches = false;
    std::uintptr_t sp = 0;
    std::uintptr_t guest_sp = 0;
    std::uintptr_t local = 0;
    std::uintptr_t guest_local = 0;
    bool sp_in_usable = false;
    bool sp_aligned_16 = false;
    bool local_in_usable = false;
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    bool host_teb_matches = false;
#endif
};

std::uint32_t worker_callback(GuestThreadCtx* ctx, void* parameter) {
    auto* obs = static_cast<Observation*>(parameter);
    if (obs == nullptr || ctx == nullptr || ctx->owner == nullptr) {
        if (obs != nullptr) obs->ops_ok = false;
        return 0;
    }
    ++obs->calls;
    obs->ctx = ctx;
    obs->tid = ctx->tid;
    obs->teb = ctx->teb;
    obs->tls_array = ctx->tls_array;
    obs->process_id = ctx->process_id;
    obs->is_main = ctx->is_main;
    obs->kind = ctx->kind;
    obs->bound = currentThreadCtx();
    obs->bound_matches = (obs->bound == ctx);

    if (!getGuestTlsValue(*ctx, 0, &obs->initial_tls0)) obs->ops_ok = false;
    if (!getGuestTlsValue(*ctx, 1, &obs->initial_tls1)) obs->ops_ok = false;
    if (!getGuestFlsValue(*ctx, 0, &obs->initial_fls0)) obs->ops_ok = false;

    const std::uint8_t* teb_page = ctx->owner->host(ctx->teb);
    if (teb_page != nullptr) {
        obs->teb_matches =
            load_u32(teb_page, GuestTebOffsets::Self) == ctx->teb &&
            load_u32(teb_page, GuestTebOffsets::UniqueThread) == ctx->tid &&
            load_u32(teb_page, GuestTebOffsets::StackBase) ==
                ctx->stack.top &&
            load_u32(teb_page, GuestTebOffsets::StackLimit) ==
                ctx->stack.usable_low &&
            load_u32(teb_page, GuestTebOffsets::ThreadLocalStoragePointer) ==
                ctx->tls_array;
    } else {
        obs->ops_ok = false;
    }

    if (!setGuestTlsValue(*ctx->owner, ctx, 0, obs->tls0_value)) {
        obs->ops_ok = false;
    }
    if (!setGuestTlsValue(*ctx->owner, ctx, 1, obs->tls1_value)) {
        obs->ops_ok = false;
    }
    if (!setGuestFlsValue(ctx, 0, obs->fls0_value)) obs->ops_ok = false;

    const std::uint8_t* tls_page = ctx->owner->host(ctx->tls_array);
    if (tls_page != nullptr) {
        obs->mirror_tls0 = load_u32(tls_page, 0);
        obs->mirror_tls1 = load_u32(tls_page, sizeof(std::uint32_t));
    } else {
        obs->ops_ok = false;
    }

    obs->sp = read_sp();
    volatile std::uint64_t local = 0x5a5a5a5a5a5a5a5aULL;
    obs->local = reinterpret_cast<std::uintptr_t>(&local);
    (void)local;
    const StackDesc& stack = ctx->stack;
    const std::uintptr_t host_usable_low =
        stack.host_base + static_cast<std::uintptr_t>(stack.guard_bytes);
    obs->guest_sp = static_cast<std::uintptr_t>(stack.region_low) +
                    (obs->sp - stack.host_base);
    obs->guest_local = static_cast<std::uintptr_t>(stack.region_low) +
                       (obs->local - stack.host_base);
    obs->sp_in_usable = obs->sp >= host_usable_low &&
                        obs->sp <= stack.host_top &&
                        obs->guest_sp >= stack.usable_low &&
                        obs->guest_sp <= stack.top;
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    // read_sp() is the Win64 return-address slot (entry RSP phase = 8 mod 16).
    obs->sp_aligned_16 = (obs->sp % 16u) == 8u;
#else
    obs->sp_aligned_16 = (obs->sp % 16u) == 0u;
#endif
    obs->local_in_usable = obs->local >= host_usable_low &&
                           obs->local < stack.host_top &&
                           obs->guest_local >= stack.usable_low &&
                           obs->guest_local <= stack.top;
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    const age::engine::threads::HostTebStackFields host_teb =
        age::engine::threads::readHostTebStackFields();
    obs->host_teb_matches = host_teb.stack_base == stack.host_top &&
                            host_teb.stack_limit == host_usable_low &&
                            host_teb.deallocation_stack == stack.host_base;
#endif

    if (obs->barrier != nullptr) obs->barrier->arrive_and_wait();

    if (!getGuestTlsValue(*ctx, 0, &obs->after_tls0)) obs->ops_ok = false;
    if (!getGuestTlsValue(*ctx, 1, &obs->after_tls1)) obs->ops_ok = false;
    if (!getGuestFlsValue(*ctx, 0, &obs->after_fls0)) obs->ops_ok = false;
    obs->bound_after_barrier_matches = (currentThreadCtx() == ctx);
    return obs->exit_value;
}

struct SavedHandles {
    std::uint32_t teb = 0;
    std::uint32_t tls_array = 0;
    std::uint32_t region_low = 0;
    std::uint32_t usable_low = 0;
    std::uint32_t top = 0;
};

SavedHandles snapshot_context(const GuestThreadCtx& ctx) {
    SavedHandles saved;
    saved.teb = ctx.teb;
    saved.tls_array = ctx.tls_array;
    saved.region_low = ctx.stack.region_low;
    saved.usable_low = ctx.stack.usable_low;
    saved.top = ctx.stack.top;
    return saved;
}

SavedHandles snapshot_control(const ThreadControl* control) {
    if (control == nullptr || control->context == nullptr) {
        return SavedHandles{};
    }
    return snapshot_context(*control->context);
}

bool regions_released(Arena& arena, const SavedHandles& saved) {
    if (saved.teb == 0 || saved.tls_array == 0 || saved.region_low == 0 ||
        saved.usable_low == 0 || saved.top == 0) {
        return false;
    }
    Region region;
    const bool no_regions =
        !arena.snapshotRegion(saved.teb, &region) &&
        !arena.snapshotRegion(saved.tls_array, &region) &&
        !arena.snapshotRegion(saved.region_low, &region) &&
        !arena.snapshotRegion(saved.usable_low, &region);
    const bool pages_free =
        arena.page(saved.teb).state == PageState::Free &&
        arena.page(saved.tls_array).state == PageState::Free &&
        arena.page(saved.region_low).state == PageState::Free &&
        arena.page(saved.usable_low).state == PageState::Free;
    return no_regions && pages_free;
}

void check_observation(const Observation& obs, const ThreadControl& control,
                       const SavedHandles& saved) {
    CHECK(obs.calls == 1);
    CHECK(obs.ctx != nullptr);
    CHECK(obs.bound == obs.ctx);
    CHECK(obs.bound_matches);
    CHECK(obs.bound_after_barrier_matches);
    CHECK(obs.ops_ok);
    CHECK(obs.tid == control.tid);
    CHECK(obs.tid != 0);
    CHECK(obs.teb == saved.teb);
    CHECK(obs.tls_array == saved.tls_array);
    CHECK(obs.process_id == kProcessId);
    CHECK(obs.is_main == false);
    CHECK(obs.kind == ThreadKind::GuestCreate);
    CHECK(obs.teb_matches);
    CHECK(obs.initial_tls0 == 0);
    CHECK(obs.initial_tls1 == 0);
    CHECK(obs.initial_fls0 == 0);
    CHECK(obs.after_tls0 == obs.tls0_value);
    CHECK(obs.after_tls1 == obs.tls1_value);
    CHECK(obs.after_fls0 == obs.fls0_value);
    CHECK(obs.mirror_tls0 == obs.tls0_value);
    CHECK(obs.mirror_tls1 == obs.tls1_value);
    CHECK(obs.sp_in_usable);
    CHECK(obs.sp_aligned_16);
    CHECK(obs.local_in_usable);
    CHECK(obs.sp != 0);
    CHECK(obs.local != 0);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    CHECK(obs.host_teb_matches);
#endif
}

}  // namespace

int main() {
    std::printf("[threadmgr] platform=%s host_page=%u supported=%d\n",
#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
                "macOS-arm64",
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
                "win64",
#else
                "other",
#endif
                static_cast<unsigned>(host_page_size()),
                static_cast<int>(kThreadManagerSupported));

    if (!kThreadManagerSupported) {
        ThreadManager manager;
        Arena arena;
        ThreadPrepareRequest request;
        ThreadControl* control = nullptr;
        ThreadJoinResult result;
        CHECK(manager.prepareGuestThread(arena, request, &control) ==
              ThreadManagerStatus::Unsupported);
        CHECK(control == nullptr);
        CHECK(manager.startGuestThread(nullptr) ==
              ThreadManagerStatus::Unsupported);
        CHECK(manager.rollbackPreparedThread(nullptr) ==
              ThreadManagerStatus::Unsupported);
        CHECK(manager.joinGuestThread(nullptr, &result) ==
              ThreadManagerStatus::Unsupported);
        CHECK(manager.releaseThreadControl(nullptr) ==
              ThreadManagerStatus::Unsupported);
        CHECK(currentThreadCtx() == nullptr);
        if (g_failures != 0) {
            std::fprintf(stderr, "age-engine-05-thread-manager: FAIL (%d)\n",
                         g_failures);
            return 1;
        }
        std::printf("age-engine-05-thread-manager: PASS (unsupported)\n");
        return 0;
    }

#if AGE_ENGINE_HOST_STACK_SWITCH_SUPPORTED
    CHECK(kThreadManagerSupported);

    Arena arena;
    ArenaConfig config{};
    std::string error;
    const auto init = arena.init(config, &error);
    CHECK(init.ok);
    if (!init.ok) {
        std::fprintf(stderr, "arena init failed: %s\n", error.c_str());
        return 1;
    }

    const std::uint32_t page = host_page_size();
    CHECK(page != 0);
    const std::uint64_t guard_bytes = (page > 64 * 1024) ? page : 64 * 1024;

#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    const age::engine::threads::HostTebStackFields main_host_teb_before =
        age::engine::threads::readHostTebStackFields();
    CHECK(main_host_teb_before.stack_base != 0);
    CHECK(main_host_teb_before.stack_limit < main_host_teb_before.stack_base);
#endif

    ThreadManager manager;

    // ---- main thread ctx: independent TLS/FLS, not bound to currentThreadCtx ----
    StackRequest main_stack_request;
    main_stack_request.guard_bytes = guard_bytes;
    main_stack_request.usable_bytes = 512 * 1024;
    main_stack_request.align = 0x10000;
    StackRegion main_region;
    CHECK(arena.reserveStack(main_stack_request, &main_region).ok);
    StackDesc main_stack;
    CHECK(makeStackDesc(main_region, &main_stack));
    GuestThreadCtx main_ctx;
    GuestThreadCtxInit main_init;
    main_init.tid = kMainTid;
    main_init.process_id = kProcessId;
    main_init.is_main = true;
    main_init.kind = ThreadKind::Main;
    CHECK(initGuestThreadCtx(arena, main_stack, main_init, &main_ctx));
    CHECK(setGuestTlsValue(arena, &main_ctx, 0, kMainTls0));
    CHECK(setGuestTlsValue(arena, &main_ctx, 1, kMainTls1));
    CHECK(setGuestFlsValue(&main_ctx, 0, kMainFls0));
    const SavedHandles main_saved = snapshot_context(main_ctx);
    CHECK(currentThreadCtx() == nullptr);

    ThreadPrepareRequest base_request;
    base_request.process_id = kProcessId;
    base_request.stack_usable_bytes = 512 * 1024;
    base_request.stack_guard_bytes = guard_bytes;
    base_request.stack_align = 0x10000;

    std::uint32_t last_tid = 0;
    std::uint32_t last_control_id = 0;
    auto note_ids = [&](const ThreadControl* control) {
        CHECK(control->tid > last_tid);
        CHECK(control->id > last_control_id);
        last_tid = control->tid;
        last_control_id = control->id;
    };

    // ---- invalid prepare requests leave nothing allocated ----
    {
        ThreadControl* bad = nullptr;
        ThreadPrepareRequest invalid = base_request;
        invalid.callback = nullptr;
        CHECK(manager.prepareGuestThread(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(bad == nullptr);

        invalid = base_request;
        invalid.callback = &worker_callback;
        invalid.process_id = 0;
        CHECK(manager.prepareGuestThread(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(bad == nullptr);

        invalid = base_request;
        invalid.callback = &worker_callback;
        invalid.stack_usable_bytes = 0;
        CHECK(manager.prepareGuestThread(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(bad == nullptr);

        invalid = base_request;
        invalid.callback = &worker_callback;
        invalid.stack_guard_bytes = 0;
        CHECK(manager.prepareGuestThread(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(bad == nullptr);

        invalid = base_request;
        invalid.callback = &worker_callback;
        invalid.stack_align = 0;
        CHECK(manager.prepareGuestThread(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(bad == nullptr);

        invalid = base_request;
        invalid.callback = &worker_callback;
        invalid.stack_usable_bytes = 1ull << 40;  // out of the 4 GiB arena
        CHECK(manager.prepareGuestThread(arena, invalid, &bad) ==
              ThreadManagerStatus::StackReserveFailed);
        CHECK(bad == nullptr);

        Arena uninitialized;
        ThreadPrepareRequest valid = base_request;
        valid.callback = &worker_callback;
        CHECK(manager.prepareGuestThread(uninitialized, valid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(bad == nullptr);
    }

    // ---- two concurrent OS threads, each on its own arena stack ----
    SyncBarrier barrier(2);
    Observation obs_a;
    obs_a.barrier = &barrier;
    obs_a.tls0_value = 0x1111A0A0u;
    obs_a.tls1_value = 0x1111A0A1u;
    obs_a.fls0_value = 0x1111A0A2u;
    obs_a.exit_value = 0xA0A0A0A1u;
    Observation obs_b;
    obs_b.barrier = &barrier;
    obs_b.tls0_value = 0x2222B0B0u;
    obs_b.tls1_value = 0x2222B0B1u;
    obs_b.fls0_value = 0x2222B0B2u;
    obs_b.exit_value = 0xB0B0B0B2u;

    ThreadPrepareRequest req_a = base_request;
    req_a.callback = &worker_callback;
    req_a.parameter = &obs_a;
    ThreadControl* control_a = nullptr;
    CHECK(manager.prepareGuestThread(arena, req_a, &control_a) ==
          ThreadManagerStatus::Ok);
    CHECK(control_a != nullptr);
    if (control_a == nullptr) return 1;
    note_ids(control_a);

    ThreadPrepareRequest req_b = base_request;
    req_b.callback = &worker_callback;
    req_b.parameter = &obs_b;
    ThreadControl* control_b = nullptr;
    CHECK(manager.prepareGuestThread(arena, req_b, &control_b) ==
          ThreadManagerStatus::Ok);
    CHECK(control_b != nullptr);
    if (control_b == nullptr) return 1;
    note_ids(control_b);

    CHECK(control_a->state.load() == ThreadLifecycle::Prepared);
    CHECK(control_b->state.load() == ThreadLifecycle::Prepared);
    CHECK(!control_a->joinable);
    CHECK(!control_b->joinable);
    CHECK(!control_a->exit_signaled.load());
    CHECK(!control_b->exit_signaled.load());
    CHECK(control_a->context != nullptr);
    CHECK(control_b->context != nullptr);
    CHECK(control_a->context != control_b->context);
    CHECK(control_a->context->tid == control_a->tid);
    CHECK(control_b->context->tid == control_b->tid);
    CHECK(control_a->context->is_main == false);
    CHECK(control_b->context->is_main == false);
    CHECK(control_a->context->kind == ThreadKind::GuestCreate);
    CHECK(control_b->context->kind == ThreadKind::GuestCreate);
    CHECK(control_a->context->process_id == kProcessId);
    CHECK(control_b->context->process_id == kProcessId);
    CHECK(control_a->context->teb != 0);
    CHECK(control_b->context->teb != 0);
    CHECK(control_a->context->tls_array != 0);
    CHECK(control_b->context->tls_array != 0);
    CHECK(control_a->context->stack.owner == control_a->context);
    CHECK(control_b->context->stack.owner == control_b->context);

    const SavedHandles saved_a = snapshot_control(control_a);
    const SavedHandles saved_b = snapshot_control(control_b);
    CHECK(saved_a.teb != saved_b.teb);
    CHECK(saved_a.tls_array != saved_b.tls_array);
    CHECK(saved_a.region_low != saved_b.region_low);
    CHECK(saved_a.usable_low != saved_b.usable_low);
    CHECK(saved_a.top != saved_b.top);
    CHECK(saved_a.teb != main_saved.teb);
    CHECK(saved_a.tls_array != main_saved.tls_array);
    CHECK(saved_a.region_low != main_saved.region_low);
    CHECK(arena.page(saved_a.teb).state == PageState::Committed);
    CHECK(arena.page(saved_a.tls_array).state == PageState::Committed);
    CHECK(arena.page(saved_b.teb).state == PageState::Committed);
    CHECK(arena.page(saved_b.tls_array).state == PageState::Committed);

    // ---- state checks before start ----
    ThreadJoinResult join_result;
    CHECK(manager.joinGuestThread(control_a, &join_result) ==
          ThreadManagerStatus::InvalidState);
    CHECK(manager.releaseThreadControl(control_a) ==
          ThreadManagerStatus::InvalidState);
    CHECK(control_a->state.load() == ThreadLifecycle::Prepared);

    CHECK(manager.startGuestThread(control_a) == ThreadManagerStatus::Ok);
    CHECK(manager.startGuestThread(control_b) == ThreadManagerStatus::Ok);
    CHECK(manager.startGuestThread(control_a) ==
          ThreadManagerStatus::InvalidState);
    CHECK(manager.startGuestThread(control_b) ==
          ThreadManagerStatus::InvalidState);
    CHECK(manager.rollbackPreparedThread(control_a) ==
          ThreadManagerStatus::InvalidState);
    CHECK(manager.releaseThreadControl(control_a) ==
          ThreadManagerStatus::InvalidState);
    CHECK(control_a->joinable || control_a->state.load() ==
                                     ThreadLifecycle::Completed);
    CHECK(control_b->joinable || control_b->state.load() ==
                                     ThreadLifecycle::Completed);

    // ---- join: waits for completion and returns result/status ----
    CHECK(manager.joinGuestThread(control_a, &join_result) ==
          ThreadManagerStatus::Ok);
    CHECK(join_result.exit_code == obs_a.exit_value);
    CHECK(join_result.cleanup_ok);
    CHECK(join_result.stack_switch_ok);
    CHECK(control_a->state.load() == ThreadLifecycle::Joined);
    CHECK(!control_a->joinable);
    CHECK(control_a->exit_signaled.load());
    CHECK(control_a->cleanup_ok);
    CHECK(control_a->stack_switch_ok);
    CHECK(control_a->context == nullptr);
    CHECK(manager.joinGuestThread(control_a, &join_result) ==
          ThreadManagerStatus::InvalidState);
    CHECK(manager.startGuestThread(control_a) ==
          ThreadManagerStatus::InvalidState);

    ThreadJoinResult join_result_b;
    CHECK(manager.joinGuestThread(control_b, &join_result_b) ==
          ThreadManagerStatus::Ok);
    CHECK(join_result_b.exit_code == obs_b.exit_value);
    CHECK(join_result_b.cleanup_ok);
    CHECK(join_result_b.stack_switch_ok);
    CHECK(control_b->state.load() == ThreadLifecycle::Joined);
    CHECK(!control_b->joinable);
    CHECK(control_b->exit_signaled.load());
    CHECK(control_b->cleanup_ok);
    CHECK(control_b->stack_switch_ok);
    CHECK(control_b->context == nullptr);
    CHECK(manager.joinGuestThread(control_b, &join_result_b) ==
          ThreadManagerStatus::InvalidState);

    check_observation(obs_a, *control_a, saved_a);
    check_observation(obs_b, *control_b, saved_b);
    CHECK(obs_a.ctx != obs_b.ctx);
    CHECK(obs_a.tid != obs_b.tid);
    CHECK(obs_a.teb != obs_b.teb);
    CHECK(obs_a.tls_array != obs_b.tls_array);
    CHECK(obs_a.sp != obs_b.sp);
    CHECK(obs_a.guest_sp != obs_b.guest_sp);
    CHECK(obs_a.tls0_value != obs_b.tls0_value);
    CHECK(obs_a.fls0_value != obs_b.fls0_value);
    CHECK(obs_a.tls0_value != kMainTls0);
    CHECK(obs_a.fls0_value != kMainFls0);
    CHECK(obs_b.tls0_value != kMainTls0);
    CHECK(obs_b.fls0_value != kMainFls0);

    // ---- threads released ctx/TEB/TLS/stack after switching back ----
    CHECK(regions_released(arena, saved_a));
    CHECK(regions_released(arena, saved_b));
    CHECK(arena.page(saved_a.teb).state == PageState::Free);
    CHECK(arena.page(saved_b.teb).state == PageState::Free);

    // ---- main ctx/TLS/FLS untouched ----
    std::uint32_t main_tls0 = 0;
    std::uint32_t main_tls1 = 0;
    std::uint32_t main_fls0 = 0;
    CHECK(getGuestTlsValue(main_ctx, 0, &main_tls0));
    CHECK(getGuestTlsValue(main_ctx, 1, &main_tls1));
    CHECK(getGuestFlsValue(main_ctx, 0, &main_fls0));
    CHECK(main_tls0 == kMainTls0);
    CHECK(main_tls1 == kMainTls1);
    CHECK(main_fls0 == kMainFls0);
    CHECK(main_ctx.teb == main_saved.teb);
    CHECK(main_ctx.tls_array == main_saved.tls_array);
    CHECK(arena.page(main_ctx.teb).state == PageState::Committed);
    CHECK(arena.page(main_ctx.tls_array).state == PageState::Committed);
    CHECK(currentThreadCtx() == nullptr);

    CHECK(manager.releaseThreadControl(control_a) == ThreadManagerStatus::Ok);
    CHECK(manager.releaseThreadControl(control_b) == ThreadManagerStatus::Ok);

    // ---- prepared rollback: releases everything, idempotent, no thread ----
    {
        Observation obs_c;
        obs_c.tls0_value = 0x3333C0C0u;
        obs_c.tls1_value = 0x3333C0C1u;
        obs_c.fls0_value = 0x3333C0C2u;
        obs_c.exit_value = 0xC0C0C0C3u;
        ThreadPrepareRequest req_c = base_request;
        req_c.callback = &worker_callback;
        req_c.parameter = &obs_c;
        ThreadControl* control_c = nullptr;
        CHECK(manager.prepareGuestThread(arena, req_c, &control_c) ==
              ThreadManagerStatus::Ok);
        CHECK(control_c != nullptr);
        if (control_c == nullptr) return 1;
        note_ids(control_c);
        const SavedHandles saved_c = snapshot_control(control_c);
        CHECK(control_c->state.load() == ThreadLifecycle::Prepared);
        CHECK(manager.joinGuestThread(control_c, &join_result) ==
              ThreadManagerStatus::InvalidState);
        CHECK(manager.releaseThreadControl(control_c) ==
              ThreadManagerStatus::InvalidState);
        CHECK(manager.rollbackPreparedThread(control_c) ==
              ThreadManagerStatus::Ok);
        CHECK(control_c->state.load() == ThreadLifecycle::Aborted);
        CHECK(control_c->context == nullptr);
        CHECK(control_c->cleanup_ok);
        CHECK(!control_c->joinable);
        CHECK(regions_released(arena, saved_c));
        CHECK(manager.startGuestThread(control_c) ==
              ThreadManagerStatus::InvalidState);
        CHECK(manager.joinGuestThread(control_c, &join_result) ==
              ThreadManagerStatus::InvalidState);
        CHECK(manager.rollbackPreparedThread(control_c) ==
              ThreadManagerStatus::Ok);
        CHECK(control_c->state.load() == ThreadLifecycle::Aborted);
        CHECK(manager.releaseThreadControl(control_c) ==
              ThreadManagerStatus::Ok);
    }

    // ---- repeated create/join/release rounds: no residual regions ----
    constexpr int kRounds = 4;
    for (int round = 0; round < kRounds; ++round) {
        SyncBarrier round_barrier(2);
        const std::uint32_t base_value =
            0x30000000u + static_cast<std::uint32_t>(round) * 0x1000u;
        Observation obs_1;
        obs_1.barrier = &round_barrier;
        obs_1.tls0_value = base_value + 0x11u;
        obs_1.tls1_value = base_value + 0x12u;
        obs_1.fls0_value = base_value + 0x13u;
        obs_1.exit_value = 0xE0000000u +
                           static_cast<std::uint32_t>(round) * 2u + 1u;
        Observation obs_2;
        obs_2.barrier = &round_barrier;
        obs_2.tls0_value = base_value + 0x21u;
        obs_2.tls1_value = base_value + 0x22u;
        obs_2.fls0_value = base_value + 0x23u;
        obs_2.exit_value = 0xE0000000u +
                           static_cast<std::uint32_t>(round) * 2u + 2u;

        ThreadPrepareRequest round_req_1 = base_request;
        round_req_1.callback = &worker_callback;
        round_req_1.parameter = &obs_1;
        ThreadPrepareRequest round_req_2 = base_request;
        round_req_2.callback = &worker_callback;
        round_req_2.parameter = &obs_2;

        ThreadControl* round_control_1 = nullptr;
        ThreadControl* round_control_2 = nullptr;
        CHECK(manager.prepareGuestThread(arena, round_req_1,
                                         &round_control_1) ==
              ThreadManagerStatus::Ok);
        CHECK(manager.prepareGuestThread(arena, round_req_2,
                                         &round_control_2) ==
              ThreadManagerStatus::Ok);
        CHECK(round_control_1 != nullptr);
        CHECK(round_control_2 != nullptr);
        if (round_control_1 == nullptr || round_control_2 == nullptr) {
            return 1;
        }
        note_ids(round_control_1);
        note_ids(round_control_2);
        const SavedHandles round_saved_1 =
            snapshot_control(round_control_1);
        const SavedHandles round_saved_2 =
            snapshot_control(round_control_2);
        CHECK(round_saved_1.teb != round_saved_2.teb);
        CHECK(round_saved_1.tls_array != round_saved_2.tls_array);
        CHECK(round_saved_1.region_low != round_saved_2.region_low);

        CHECK(manager.startGuestThread(round_control_1) ==
              ThreadManagerStatus::Ok);
        CHECK(manager.startGuestThread(round_control_2) ==
              ThreadManagerStatus::Ok);
        ThreadJoinResult round_join_1;
        ThreadJoinResult round_join_2;
        CHECK(manager.joinGuestThread(round_control_1, &round_join_1) ==
              ThreadManagerStatus::Ok);
        CHECK(manager.joinGuestThread(round_control_2, &round_join_2) ==
              ThreadManagerStatus::Ok);
        CHECK(round_join_1.exit_code == obs_1.exit_value);
        CHECK(round_join_2.exit_code == obs_2.exit_value);
        CHECK(round_join_1.cleanup_ok);
        CHECK(round_join_2.cleanup_ok);
        CHECK(round_join_1.stack_switch_ok);
        CHECK(round_join_2.stack_switch_ok);
        check_observation(obs_1, *round_control_1, round_saved_1);
        check_observation(obs_2, *round_control_2, round_saved_2);
        CHECK(obs_1.ctx != obs_2.ctx);
        CHECK(obs_1.tid != obs_2.tid);
        CHECK(obs_1.teb != obs_2.teb);
        CHECK(obs_1.tls0_value != obs_2.tls0_value);
        CHECK(obs_1.tls0_value != kMainTls0);
        CHECK(obs_2.tls0_value != kMainTls0);
        CHECK(regions_released(arena, round_saved_1));
        CHECK(regions_released(arena, round_saved_2));
        CHECK(manager.releaseThreadControl(round_control_1) ==
              ThreadManagerStatus::Ok);
        CHECK(manager.releaseThreadControl(round_control_2) ==
              ThreadManagerStatus::Ok);
        CHECK(getGuestTlsValue(main_ctx, 0, &main_tls0));
        CHECK(main_tls0 == kMainTls0);
    }

    // ---- final main ctx release and leak checks ----
    CHECK(manager.releaseThreadControl(nullptr) ==
          ThreadManagerStatus::InvalidArgument);
    CHECK(destroyGuestThreadCtx(arena, &main_ctx));
    CHECK(regions_released(arena, main_saved));
    CHECK(currentThreadCtx() == nullptr);

#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    // Per-OS-thread host TEB: after all worker threads ran/joined, the main
    // thread's host TEB stack fields are exactly what they were before.
    {
        const age::engine::threads::HostTebStackFields main_host_teb_after =
            age::engine::threads::readHostTebStackFields();
        CHECK(main_host_teb_after.stack_base ==
              main_host_teb_before.stack_base);
        CHECK(main_host_teb_after.stack_limit ==
              main_host_teb_before.stack_limit);
        CHECK(main_host_teb_after.deallocation_stack ==
              main_host_teb_before.deallocation_stack);
    }
#endif

    std::printf("[threadmgr] primary A tid=0x%x teb=0x%x tls=0x%x "
                "exit=0x%x guest_sp=0x%llx in_range=%d aligned=%d "
                "tls0=0x%x fls0=0x%x\n",
                static_cast<unsigned>(obs_a.tid),
                static_cast<unsigned>(obs_a.teb),
                static_cast<unsigned>(obs_a.tls_array),
                static_cast<unsigned>(obs_a.exit_value),
                static_cast<unsigned long long>(obs_a.guest_sp),
                static_cast<int>(obs_a.sp_in_usable),
                static_cast<int>(obs_a.sp_aligned_16),
                static_cast<unsigned>(obs_a.after_tls0),
                static_cast<unsigned>(obs_a.after_fls0));
    std::printf("[threadmgr] primary B tid=0x%x teb=0x%x tls=0x%x "
                "exit=0x%x guest_sp=0x%llx in_range=%d aligned=%d "
                "tls0=0x%x fls0=0x%x\n",
                static_cast<unsigned>(obs_b.tid),
                static_cast<unsigned>(obs_b.teb),
                static_cast<unsigned>(obs_b.tls_array),
                static_cast<unsigned>(obs_b.exit_value),
                static_cast<unsigned long long>(obs_b.guest_sp),
                static_cast<int>(obs_b.sp_in_usable),
                static_cast<int>(obs_b.sp_aligned_16),
                static_cast<unsigned>(obs_b.after_tls0),
                static_cast<unsigned>(obs_b.after_fls0));
    std::printf("[threadmgr] main tls0=0x%x fls0=0x%x unchanged=1 "
                "rounds=%d max_tid=0x%x\n",
                static_cast<unsigned>(main_tls0),
                static_cast<unsigned>(kMainFls0),
                kRounds, static_cast<unsigned>(last_tid));

    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-05-thread-manager: FAIL (%d failures)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-05-thread-manager: PASS (all design invariants)\n");
    return 0;
#else
    return 1;
#endif
}
