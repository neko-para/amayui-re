// Module 05 main-thread probe: creates and binds the main GuestThreadCtx on
// the current host thread (design 05 §3.7/§4.2.1). Verifies only this data/
// binding slice: is_main/kind/tid/process_id, 04 StackRegion -> 05 StackDesc,
// guest TEB/TLS pages, zeroed independent TLS/FLS truth, thread_local binding
// via currentThreadCtx()/currentGuestThreadCtx(), release cleanup, duplicate
// acquire/release rejection, failure rollback, no host stack switch, and that
// independent ThreadManager OS threads keep their own bindings/ctx/TLS.
//
// NOT tested/implemented here: guest entry/ABI (02), Win32
// CreateThread/handles/waits (10), ThreadWait/MessagePort, TLS/FLS shim APIs,
// FLS callbacks, PTD, exception/guard handling, Windows, 01 startup wiring, or
// 05 S1 completion. The worker path does run on the arena stack through the
// platform HostStackSwitch (macOS arm64/win64); on win64 the callback also
// checks its own host TEB fields. No game/save/corpus data is used.

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/host_teb_win64.h"
#include "threads/stack_desc.h"
#include "threads/thread_manager.h"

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
using age::engine::mem::RegionKind;
using age::engine::mem::StackRegion;
using age::engine::mem::StackRequest;
using age::engine::threads::GuestTebOffsets;
using age::engine::threads::GuestThreadCtx;
using age::engine::threads::MainThreadControl;
using age::engine::threads::MainThreadRequest;
using age::engine::threads::ThreadControl;
using age::engine::threads::ThreadJoinResult;
using age::engine::threads::ThreadKind;
using age::engine::threads::ThreadManager;
using age::engine::threads::ThreadManagerStatus;
using age::engine::threads::ThreadPrepareRequest;
using age::engine::threads::currentGuestThreadCtx;
using age::engine::threads::currentThreadCtx;
using age::engine::threads::getGuestFlsValue;
using age::engine::threads::getGuestTlsValue;
using age::engine::threads::kThreadManagerSupported;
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

constexpr std::uint32_t kProcessId = 0x2468ACE0u;
constexpr std::uint32_t kPebHandle = 0x00400000u;
constexpr std::uint32_t kMainTls0 = 0x4D41494Eu;  // "MAIN"
constexpr std::uint32_t kMainTls1 = 0x4D41494Fu;
constexpr std::uint32_t kMainFls0 = 0x4D414950u;
constexpr std::uint32_t kWorkerTls0 = 0x574F524Bu;  // "WORK"
constexpr std::uint32_t kWorkerTls1 = 0x574F524Cu;
constexpr std::uint32_t kWorkerFls0 = 0x574F524Du;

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
    // Win64 return-address slot address: on the arena stack inside the switched
    // worker callback, on the OS stack after it returns.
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

bool regions_committed(Arena& arena, const SavedHandles& saved) {
    return saved.teb != 0 && saved.tls_array != 0 &&
           arena.page(saved.teb).state == PageState::Committed &&
           arena.page(saved.tls_array).state == PageState::Committed;
}

void check_main_context(const MainThreadControl& control,
                        const MainThreadRequest& request,
                        std::uint32_t expected_tid,
                        std::uint32_t expected_id) {
    CHECK(control.active);
    CHECK(control.context == &control.context_storage);
    CHECK(control.tid == expected_tid);
    CHECK(control.id == expected_id);
    const GuestThreadCtx& ctx = *control.context;
    CHECK(ctx.tid == control.tid);
    CHECK(ctx.tid != 0);
    CHECK(ctx.process_id == request.process_id);
    CHECK(ctx.is_main);
    CHECK(ctx.kind == ThreadKind::Main);
    CHECK(ctx.peb_handle == request.peb_handle);
    CHECK(ctx.last_error == 0);
    CHECK(ctx.eh_state == nullptr);
    CHECK(ctx.fault_state == nullptr);
    CHECK(ctx.fp_env == nullptr);
    CHECK(ctx.owner != nullptr);
    CHECK(ctx.owner->base() != 0);
    CHECK(ctx.stack.owner == &ctx);
    CHECK(ctx.stack.region_kind == RegionKind::Stack);
    CHECK(ctx.stack.usable_low == ctx.stack.region_low + ctx.stack.guard_bytes);
    CHECK(ctx.stack.top == ctx.stack.usable_low + ctx.stack.usable_bytes);
    CHECK(ctx.teb != 0);
    CHECK(ctx.tls_array != 0);
    CHECK(ctx.teb != ctx.tls_array);
    SavedHandles saved = snapshot_context(ctx);
    CHECK(regions_committed(*ctx.owner, saved));
    CHECK(currentThreadCtx() == control.context);
    CHECK(currentGuestThreadCtx() == control.context);
}

struct WorkerObservation {
    ThreadManager* manager = nullptr;
    Arena* arena = nullptr;
    MainThreadRequest request{};
    MainThreadControl* active_main = nullptr;
    SyncBarrier* barrier = nullptr;
    bool probe_acquire = false;
    bool probe_release_active_main = false;

    std::uint32_t tls0_value = 0;
    std::uint32_t tls1_value = 0;
    std::uint32_t fls0_value = 0;
    std::uint32_t exit_value = 0;

    std::size_t calls = 0;
    GuestThreadCtx* ctx = nullptr;
    std::uint32_t tid = 0;
    std::uint32_t teb = 0;
    std::uint32_t tls_array = 0;
    std::uint32_t process_id = 0;
    bool is_main = true;
    ThreadKind kind = ThreadKind::Main;
    bool ops_ok = true;

    bool bound_initial = false;
    bool alias_initial = false;
    bool bound_after_probes = false;
    bool bound_after_barrier = false;
    bool alias_after_barrier = false;
    bool teb_matches = false;

    std::uint32_t initial_tls0 = 0;
    std::uint32_t initial_tls1 = 0;
    std::uint32_t initial_fls0 = 0;
    std::uint32_t after_tls0 = 0;
    std::uint32_t after_tls1 = 0;
    std::uint32_t after_fls0 = 0;
    std::uint32_t mirror_tls0 = 0;
    std::uint32_t mirror_tls1 = 0;
    std::uintptr_t sp = 0;
    std::uintptr_t local = 0;
    bool sp_in_usable = false;
    bool local_in_usable = false;
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    bool host_teb_matches = false;
#endif

    ThreadManagerStatus acquire_status = ThreadManagerStatus::Unsupported;
    bool temp_cleared = false;
    bool temp_was_released = false;
    ThreadManagerStatus temp_release_status = ThreadManagerStatus::Unsupported;
    ThreadManagerStatus release_main_status = ThreadManagerStatus::Unsupported;
};

std::uint32_t worker_callback(GuestThreadCtx* ctx, void* parameter) {
    auto* obs = static_cast<WorkerObservation*>(parameter);
    if (obs == nullptr || ctx == nullptr || obs->manager == nullptr ||
        obs->arena == nullptr) {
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
    obs->bound_initial = (currentThreadCtx() == ctx);
    obs->alias_initial = (currentGuestThreadCtx() == ctx);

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

    if (obs->probe_acquire) {
        // A bound worker thread must never have its binding replaced by a main
        // acquire. With `active_main` set the duplicate-main rule also rejects.
        MainThreadControl temp;
        obs->acquire_status =
            obs->manager->acquireMain(*obs->arena, obs->request, &temp);
        obs->temp_cleared = !temp.active && temp.context == nullptr;
        if (temp.active) {
            // Only reachable if the rejection invariant was mutated away. Undo
            // it on the same thread so the process does not leak a main ctx.
            obs->temp_was_released = true;
            obs->temp_release_status =
                obs->manager->releaseMain(*obs->arena, &temp);
        }
    }
    if (obs->probe_release_active_main && obs->active_main != nullptr) {
        // The main control belongs to another host thread; release must be
        // rejected without changing its binding/resources.
        obs->release_main_status =
            obs->manager->releaseMain(*obs->arena, obs->active_main);
    }
    obs->bound_after_probes = (currentThreadCtx() == ctx);

    // The worker callback runs on its own arena stack through HostStackSwitch.
    obs->sp = read_sp();
    volatile std::uint64_t local = 0x5a5a5a5a5a5a5a5aULL;
    obs->local = reinterpret_cast<std::uintptr_t>(&local);
    (void)local;
    const std::uintptr_t host_usable_low =
        ctx->stack.host_base +
        static_cast<std::uintptr_t>(ctx->stack.guard_bytes);
    obs->sp_in_usable =
        obs->sp >= host_usable_low && obs->sp < ctx->stack.host_top;
    obs->local_in_usable =
        obs->local >= host_usable_low && obs->local < ctx->stack.host_top;
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    const age::engine::threads::HostTebStackFields host_teb =
        age::engine::threads::readHostTebStackFields();
    obs->host_teb_matches = host_teb.stack_base == ctx->stack.host_top &&
                            host_teb.stack_limit == host_usable_low &&
                            host_teb.deallocation_stack == ctx->stack.host_base;
#endif

    if (obs->barrier != nullptr) obs->barrier->arrive_and_wait();

    if (!getGuestTlsValue(*ctx, 0, &obs->after_tls0)) obs->ops_ok = false;
    if (!getGuestTlsValue(*ctx, 1, &obs->after_tls1)) obs->ops_ok = false;
    if (!getGuestFlsValue(*ctx, 0, &obs->after_fls0)) obs->ops_ok = false;
    obs->bound_after_barrier = (currentThreadCtx() == ctx);
    obs->alias_after_barrier = (currentGuestThreadCtx() == ctx);
    return obs->exit_value;
}

void check_worker_observation(const WorkerObservation& obs,
                              const ThreadControl& control,
                              const SavedHandles& saved) {
    CHECK(obs.calls == 1);
    CHECK(obs.ctx != nullptr);
    CHECK(obs.ops_ok);
    CHECK(obs.tid == control.tid);
    CHECK(obs.tid != 0);
    CHECK(obs.teb == saved.teb);
    CHECK(obs.tls_array == saved.tls_array);
    CHECK(obs.process_id == kProcessId);
    CHECK(obs.is_main == false);
    CHECK(obs.kind == ThreadKind::GuestCreate);
    CHECK(obs.bound_initial);
    CHECK(obs.alias_initial);
    CHECK(obs.bound_after_probes);
    CHECK(obs.bound_after_barrier);
    CHECK(obs.alias_after_barrier);
    CHECK(obs.teb_matches);
    CHECK(obs.initial_tls0 == 0);
    CHECK(obs.initial_tls1 == 0);
    CHECK(obs.initial_fls0 == 0);
    CHECK(obs.after_tls0 == obs.tls0_value);
    CHECK(obs.after_tls1 == obs.tls1_value);
    CHECK(obs.after_fls0 == obs.fls0_value);
    CHECK(obs.mirror_tls0 == obs.tls0_value);
    CHECK(obs.mirror_tls1 == obs.tls1_value);
    CHECK(obs.sp != 0);
    CHECK(obs.local != 0);
    CHECK(obs.sp_in_usable);
    CHECK(obs.local_in_usable);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    CHECK(obs.host_teb_matches);
#endif
}

}  // namespace

int main() {
    std::printf("[mainthread] platform=%s host_page=%u supported=%d\n",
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
        MainThreadRequest request;
        request.process_id = kProcessId;
        MainThreadControl control;
        CHECK(manager.acquireMain(arena, request, &control) ==
              ThreadManagerStatus::Unsupported);
        CHECK(!control.active);
        CHECK(control.context == nullptr);
        CHECK(manager.releaseMain(arena, &control) ==
              ThreadManagerStatus::Unsupported);
        CHECK(currentThreadCtx() == nullptr);
        CHECK(currentGuestThreadCtx() == nullptr);
        if (g_failures != 0) {
            std::fprintf(stderr, "age-engine-05-main-thread: FAIL (%d)\n",
                         g_failures);
            return 1;
        }
        std::printf("age-engine-05-main-thread: PASS (unsupported)\n");
        return 0;
    }

#if AGE_ENGINE_HOST_STACK_SWITCH_SUPPORTED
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
    ThreadPrepareRequest base_request;
    base_request.process_id = kProcessId;
    base_request.stack_usable_bytes = 512 * 1024;
    base_request.stack_guard_bytes = guard_bytes;
    base_request.stack_align = 0x10000;

    MainThreadRequest main_request;
    main_request.process_id = kProcessId;
    main_request.peb_handle = kPebHandle;
    main_request.stack_usable_bytes = base_request.stack_usable_bytes;
    main_request.stack_guard_bytes = base_request.stack_guard_bytes;
    main_request.stack_align = base_request.stack_align;

    CHECK(currentThreadCtx() == nullptr);
    CHECK(currentGuestThreadCtx() == nullptr);
    CHECK(manager.releaseMain(arena, nullptr) ==
          ThreadManagerStatus::InvalidArgument);
    CHECK(manager.acquireMain(arena, main_request, nullptr) ==
          ThreadManagerStatus::InvalidArgument);

    // ---- acquire main on the current host thread ----
    MainThreadControl main_control;
    CHECK(manager.acquireMain(arena, main_request, &main_control) ==
          ThreadManagerStatus::Ok);
    if (!main_control.active) {
        std::fprintf(stderr, "main acquire failed\n");
        return 1;
    }
    const std::uint32_t first_tid = main_control.tid;
    const std::uint32_t first_id = main_control.id;
    check_main_context(main_control, main_request, first_tid, first_id);
    const GuestThreadCtx* main_ctx = main_control.context;
    CHECK(main_ctx->stack.usable_bytes == main_request.stack_usable_bytes);
    CHECK(main_ctx->stack.guard_bytes == main_request.stack_guard_bytes);
    const SavedHandles main_saved = snapshot_context(*main_ctx);

    // Initial TLS/FLS are zero and the TLS mirror page is zero.
    std::uint32_t value = 0xFFFFFFFFu;
    CHECK(getGuestTlsValue(*main_ctx, 0, &value));
    CHECK(value == 0);
    CHECK(getGuestTlsValue(*main_ctx, 1, &value));
    CHECK(value == 0);
    CHECK(getGuestFlsValue(*main_ctx, 0, &value));
    CHECK(value == 0);
    const std::uint8_t* tls_page = arena.host(main_ctx->tls_array);
    CHECK(tls_page != nullptr);
    if (tls_page != nullptr) {
        CHECK(load_u32(tls_page, 0) == 0);
        CHECK(load_u32(tls_page, sizeof(std::uint32_t)) == 0);
    }
    const std::uint8_t* teb_page = arena.host(main_ctx->teb);
    CHECK(teb_page != nullptr);
    if (teb_page != nullptr) {
        CHECK(load_u32(teb_page, GuestTebOffsets::ExceptionList) ==
              0xFFFFFFFFu);
        CHECK(load_u32(teb_page, GuestTebOffsets::StackBase) ==
              main_ctx->stack.top);
        CHECK(load_u32(teb_page, GuestTebOffsets::StackLimit) ==
              main_ctx->stack.usable_low);
        CHECK(load_u32(teb_page, GuestTebOffsets::Self) == main_ctx->teb);
        CHECK(load_u32(teb_page, GuestTebOffsets::UniqueProcess) ==
              kProcessId);
        CHECK(load_u32(teb_page, GuestTebOffsets::UniqueThread) ==
              main_ctx->tid);
        CHECK(load_u32(teb_page, GuestTebOffsets::ThreadLocalStoragePointer) ==
              main_ctx->tls_array);
        CHECK(load_u32(teb_page, GuestTebOffsets::ProcessEnvironmentBlock) ==
              kPebHandle);
        CHECK(load_u32(teb_page, GuestTebOffsets::LastErrorValue) == 0);
    }

    CHECK(setGuestTlsValue(arena, main_control.context, 0, kMainTls0));
    CHECK(setGuestTlsValue(arena, main_control.context, 1, kMainTls1));
    CHECK(setGuestFlsValue(main_control.context, 0, kMainFls0));
    CHECK(getGuestTlsValue(*main_control.context, 0, &value));
    CHECK(value == kMainTls0);
    CHECK(getGuestTlsValue(*main_control.context, 1, &value));
    CHECK(value == kMainTls1);
    CHECK(getGuestFlsValue(*main_control.context, 0, &value));
    CHECK(value == kMainFls0);
    tls_page = arena.host(main_control.context->tls_array);
    CHECK(tls_page != nullptr);
    if (tls_page != nullptr) {
        CHECK(load_u32(tls_page, 0) == kMainTls0);
        CHECK(load_u32(tls_page, sizeof(std::uint32_t)) == kMainTls1);
    }

    // ---- main thread stays on its OS stack (no host stack switch) ----
    {
        const std::uintptr_t sp = read_sp();
        volatile std::uint64_t local = 0x5a5a5a5a5a5a5a5aULL;
        const std::uintptr_t local_addr =
            reinterpret_cast<std::uintptr_t>(&local);
        (void)local;
        CHECK(sp != 0);
        CHECK(!arena.containsHost(sp));
        CHECK(sp < main_ctx->stack.host_base || sp >= main_ctx->stack.host_top);
        CHECK(!arena.containsHost(local_addr));
        CHECK(local_addr < main_ctx->stack.host_base ||
              local_addr >= main_ctx->stack.host_top);
    }

    // ---- duplicate acquire must not disturb the active main ----
    {
        MainThreadControl duplicate;
        CHECK(manager.acquireMain(arena, main_request, &duplicate) ==
              ThreadManagerStatus::InvalidState);
        CHECK(!duplicate.active);
        CHECK(duplicate.context == nullptr);
        CHECK(duplicate.tid == 0);
        CHECK(duplicate.context_storage.teb == 0);
        CHECK(manager.acquireMain(arena, main_request, &main_control) ==
              ThreadManagerStatus::InvalidState);
        CHECK(main_control.active);
        CHECK(main_control.context == main_ctx);
        CHECK(main_control.tid == first_tid);
        CHECK(main_control.id == first_id);
        CHECK(currentThreadCtx() == main_ctx);
        CHECK(currentGuestThreadCtx() == main_ctx);
        CHECK(regions_committed(arena, main_saved));
        CHECK(getGuestTlsValue(*main_ctx, 0, &value));
        CHECK(value == kMainTls0);
        CHECK(getGuestFlsValue(*main_ctx, 0, &value));
        CHECK(value == kMainFls0);
    }

    // ---- release with the wrong control/thread/arena is refused ----
    {
        MainThreadControl other;
        CHECK(manager.releaseMain(arena, &other) ==
              ThreadManagerStatus::InvalidState);
        CHECK(main_control.active);
        CHECK(currentThreadCtx() == main_ctx);
        CHECK(regions_committed(arena, main_saved));

        Arena uninitialized;
        CHECK(manager.releaseMain(uninitialized, &main_control) ==
              ThreadManagerStatus::InvalidState);
        CHECK(main_control.active);
        CHECK(currentThreadCtx() == main_ctx);
        CHECK(regions_committed(arena, main_saved));
    }

    // ---- one independent OS thread while the main ctx is active ----
    {
        SyncBarrier barrier(2);
        WorkerObservation obs;
        obs.manager = &manager;
        obs.arena = &arena;
        obs.request = main_request;
        obs.active_main = &main_control;
        obs.barrier = &barrier;
        obs.probe_acquire = true;
        obs.probe_release_active_main = true;
        obs.tls0_value = kWorkerTls0;
        obs.tls1_value = kWorkerTls1;
        obs.fls0_value = kWorkerFls0;
        obs.exit_value = 0xC0DE0001u;

        ThreadPrepareRequest request = base_request;
        request.callback = &worker_callback;
        request.parameter = &obs;
        ThreadControl* control = nullptr;
        CHECK(manager.prepareGuestThread(arena, request, &control) ==
              ThreadManagerStatus::Ok);
        CHECK(control != nullptr);
        if (control == nullptr) return 1;
        const SavedHandles worker_saved = snapshot_control(control);
        CHECK(worker_saved.teb != main_saved.teb);
        CHECK(worker_saved.tls_array != main_saved.tls_array);
        CHECK(worker_saved.region_low != main_saved.region_low);

        CHECK(manager.startGuestThread(control) == ThreadManagerStatus::Ok);
        CHECK(currentThreadCtx() == main_ctx);
        CHECK(currentGuestThreadCtx() == main_ctx);
        barrier.arrive_and_wait();
        CHECK(currentThreadCtx() == main_ctx);
        CHECK(currentGuestThreadCtx() == main_ctx);
        CHECK(getGuestTlsValue(*main_ctx, 0, &value));
        CHECK(value == kMainTls0);
        CHECK(getGuestTlsValue(*main_ctx, 1, &value));
        CHECK(value == kMainTls1);
        CHECK(getGuestFlsValue(*main_ctx, 0, &value));
        CHECK(value == kMainFls0);
        CHECK(regions_committed(arena, main_saved));

        ThreadJoinResult join_result;
        CHECK(manager.joinGuestThread(control, &join_result) ==
              ThreadManagerStatus::Ok);
        CHECK(join_result.exit_code == obs.exit_value);
        CHECK(join_result.cleanup_ok);
        CHECK(join_result.stack_switch_ok);
        check_worker_observation(obs, *control, worker_saved);
        CHECK(obs.acquire_status == ThreadManagerStatus::InvalidState);
        CHECK(obs.temp_cleared);
        CHECK(!obs.temp_was_released);
        CHECK(obs.release_main_status == ThreadManagerStatus::InvalidState);
        CHECK(obs.ctx != main_ctx);
        CHECK(obs.tid != main_ctx->tid);
        CHECK(obs.teb != main_ctx->teb);
        CHECK(obs.tls_array != main_ctx->tls_array);
        CHECK(obs.tls0_value != kMainTls0);
        CHECK(obs.fls0_value != kMainFls0);
        CHECK(main_control.active);
        CHECK(main_control.context == main_ctx);
        CHECK(currentThreadCtx() == main_ctx);
        CHECK(regions_committed(arena, main_saved));
        CHECK(getGuestTlsValue(*main_ctx, 0, &value));
        CHECK(value == kMainTls0);
        CHECK(regions_released(arena, worker_saved));
        CHECK(manager.releaseThreadControl(control) ==
              ThreadManagerStatus::Ok);
    }

    // ---- release main: unbind, zero, release TEB/TLS/stack ----
    CHECK(manager.releaseMain(arena, &main_control) ==
          ThreadManagerStatus::Ok);
    CHECK(!main_control.active);
    CHECK(main_control.context == nullptr);
    CHECK(main_control.id == 0);
    CHECK(main_control.tid == 0);
    CHECK(main_control.arena == nullptr);
    CHECK(main_control.context_storage.teb == 0);
    CHECK(main_control.context_storage.tls_array == 0);
    CHECK(main_control.context_storage.stack.region_low == 0);
    CHECK(main_control.context_storage.owner == nullptr);
    CHECK(currentThreadCtx() == nullptr);
    CHECK(currentGuestThreadCtx() == nullptr);
    CHECK(regions_released(arena, main_saved));

    // Already-released empty controls are a no-op while no other main exists.
    CHECK(manager.releaseMain(arena, &main_control) ==
          ThreadManagerStatus::Ok);
    {
        MainThreadControl fresh;
        CHECK(manager.releaseMain(arena, &fresh) == ThreadManagerStatus::Ok);
    }

    // ---- re-acquire after release: fresh ids/pages, zero TLS/FLS, no reuse ----
    {
        MainThreadControl next;
        CHECK(manager.acquireMain(arena, main_request, &next) ==
              ThreadManagerStatus::Ok);
        CHECK(next.active);
        if (!next.active) return 1;
        CHECK(next.context != nullptr);
        CHECK(next.tid > first_tid);
        CHECK(next.id > first_id);
        CHECK(next.context != main_ctx);
        check_main_context(next, main_request, next.tid, next.id);
        const SavedHandles next_saved = snapshot_context(*next.context);
        CHECK(regions_committed(arena, next_saved));
        CHECK(getGuestTlsValue(*next.context, 0, &value));
        CHECK(value == 0);
        CHECK(getGuestTlsValue(*next.context, 1, &value));
        CHECK(value == 0);
        CHECK(getGuestFlsValue(*next.context, 0, &value));
        CHECK(value == 0);
        const std::uint8_t* next_tls = arena.host(next.context->tls_array);
        CHECK(next_tls != nullptr);
        if (next_tls != nullptr) {
            CHECK(load_u32(next_tls, 0) == 0);
            CHECK(load_u32(next_tls, sizeof(std::uint32_t)) == 0);
        }
        CHECK(manager.releaseMain(arena, &next) == ThreadManagerStatus::Ok);
        CHECK(currentThreadCtx() == nullptr);
        CHECK(currentGuestThreadCtx() == nullptr);
        CHECK(regions_released(arena, next_saved));
    }

    // ---- a bound worker cannot be turned into a main ctx or swap bindings ----
    {
        SyncBarrier barrier(2);
        WorkerObservation obs;
        obs.manager = &manager;
        obs.arena = &arena;
        obs.request = main_request;
        obs.active_main = nullptr;
        obs.barrier = &barrier;
        obs.probe_acquire = true;
        obs.probe_release_active_main = false;
        obs.tls0_value = kWorkerTls0 + 0x10u;
        obs.tls1_value = kWorkerTls1 + 0x10u;
        obs.fls0_value = kWorkerFls0 + 0x10u;
        obs.exit_value = 0xC0DE0002u;

        ThreadPrepareRequest request = base_request;
        request.callback = &worker_callback;
        request.parameter = &obs;
        ThreadControl* control = nullptr;
        CHECK(manager.prepareGuestThread(arena, request, &control) ==
              ThreadManagerStatus::Ok);
        CHECK(control != nullptr);
        if (control == nullptr) return 1;
        const SavedHandles worker_saved = snapshot_control(control);
        CHECK(manager.startGuestThread(control) == ThreadManagerStatus::Ok);
        CHECK(currentThreadCtx() == nullptr);
        barrier.arrive_and_wait();
        CHECK(currentThreadCtx() == nullptr);
        ThreadJoinResult join_result;
        CHECK(manager.joinGuestThread(control, &join_result) ==
              ThreadManagerStatus::Ok);
        CHECK(join_result.exit_code == obs.exit_value);
        CHECK(join_result.cleanup_ok);
        CHECK(join_result.stack_switch_ok);
        check_worker_observation(obs, *control, worker_saved);
        CHECK(obs.acquire_status == ThreadManagerStatus::InvalidState);
        CHECK(obs.temp_cleared);
        CHECK(!obs.temp_was_released);
        CHECK(currentThreadCtx() == nullptr);
        CHECK(currentGuestThreadCtx() == nullptr);
        CHECK(regions_released(arena, worker_saved));
        CHECK(manager.releaseThreadControl(control) ==
              ThreadManagerStatus::Ok);
    }

    // ---- invalid requests and no-space: no state/binding change, no leak ----
    {
        MainThreadControl bad;
        MainThreadRequest invalid = main_request;

        invalid.process_id = 0;
        CHECK(manager.acquireMain(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(!bad.active);
        CHECK(bad.context == nullptr);
        CHECK(currentThreadCtx() == nullptr);

        invalid = main_request;
        invalid.stack_usable_bytes = 0;
        CHECK(manager.acquireMain(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(!bad.active);
        CHECK(currentThreadCtx() == nullptr);

        invalid = main_request;
        invalid.stack_guard_bytes = 0;
        CHECK(manager.acquireMain(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(!bad.active);
        CHECK(currentThreadCtx() == nullptr);

        invalid = main_request;
        invalid.stack_align = 0;
        CHECK(manager.acquireMain(arena, invalid, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(!bad.active);
        CHECK(currentThreadCtx() == nullptr);

        invalid = main_request;
        invalid.stack_usable_bytes = 1ull << 40;  // beyond the 4 GiB arena
        CHECK(manager.acquireMain(arena, invalid, &bad) ==
              ThreadManagerStatus::StackReserveFailed);
        CHECK(!bad.active);
        CHECK(bad.context == nullptr);
        CHECK(bad.context_storage.teb == 0);
        CHECK(bad.context_storage.tls_array == 0);
        CHECK(bad.context_storage.stack.region_low == 0);
        CHECK(currentThreadCtx() == nullptr);

        Arena uninitialized;
        CHECK(manager.acquireMain(uninitialized, main_request, &bad) ==
              ThreadManagerStatus::InvalidArgument);
        CHECK(!bad.active);
        CHECK(currentThreadCtx() == nullptr);

        // A failed main acquire on this host thread must not disturb another
        // OS thread that is already bound to its own ctx.
        SyncBarrier barrier(2);
        WorkerObservation obs;
        obs.manager = &manager;
        obs.arena = &arena;
        obs.request = main_request;
        obs.barrier = &barrier;
        obs.tls0_value = kWorkerTls0 + 0x20u;
        obs.tls1_value = kWorkerTls1 + 0x20u;
        obs.fls0_value = kWorkerFls0 + 0x20u;
        obs.exit_value = 0xC0DE0003u;

        ThreadPrepareRequest request = base_request;
        request.callback = &worker_callback;
        request.parameter = &obs;
        ThreadControl* control = nullptr;
        CHECK(manager.prepareGuestThread(arena, request, &control) ==
              ThreadManagerStatus::Ok);
        CHECK(control != nullptr);
        if (control == nullptr) return 1;
        const SavedHandles worker_saved = snapshot_control(control);
        CHECK(manager.startGuestThread(control) == ThreadManagerStatus::Ok);
        CHECK(manager.acquireMain(arena, invalid, &bad) ==
              ThreadManagerStatus::StackReserveFailed);
        CHECK(!bad.active);
        CHECK(currentThreadCtx() == nullptr);
        barrier.arrive_and_wait();
        CHECK(currentThreadCtx() == nullptr);
        ThreadJoinResult join_result;
        CHECK(manager.joinGuestThread(control, &join_result) ==
              ThreadManagerStatus::Ok);
        CHECK(join_result.exit_code == obs.exit_value);
        CHECK(join_result.cleanup_ok);
        CHECK(join_result.stack_switch_ok);
        check_worker_observation(obs, *control, worker_saved);
        CHECK(regions_released(arena, worker_saved));
        CHECK(manager.releaseThreadControl(control) ==
              ThreadManagerStatus::Ok);

        // No leaked main resources: a subsequent valid acquire succeeds.
        MainThreadControl after;
        CHECK(manager.acquireMain(arena, main_request, &after) ==
              ThreadManagerStatus::Ok);
        CHECK(after.active);
        if (!after.active) return 1;
        check_main_context(after, main_request, after.tid, after.id);
        const SavedHandles after_saved = snapshot_context(*after.context);
        CHECK(manager.releaseMain(arena, &after) == ThreadManagerStatus::Ok);
        CHECK(currentThreadCtx() == nullptr);
        CHECK(currentGuestThreadCtx() == nullptr);
        CHECK(regions_released(arena, after_saved));
    }

#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    // The main OS thread never switched stacks, and worker stack switches on
    // other OS threads must not disturb the main thread's host TEB.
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

    std::printf("[mainthread] first tid=0x%x id=0x%x teb=0x%x tls=0x%x "
                "stack=[0x%x,0x%x) tls0=0x%x fls0=0x%x\n",
                static_cast<unsigned>(first_tid),
                static_cast<unsigned>(first_id),
                static_cast<unsigned>(main_saved.teb),
                static_cast<unsigned>(main_saved.tls_array),
                static_cast<unsigned>(main_saved.usable_low),
                static_cast<unsigned>(main_saved.top),
                static_cast<unsigned>(kMainTls0),
                static_cast<unsigned>(kMainFls0));
    std::printf("[mainthread] current cleared=%d released=%d "
                "independent_worker_ok=1\n",
                static_cast<int>(currentThreadCtx() == nullptr),
                static_cast<int>(regions_released(arena, main_saved)));

    if (g_failures != 0) {
        std::fprintf(stderr, "age-engine-05-main-thread: FAIL (%d failures)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-05-main-thread: PASS (all design invariants)\n");
    return 0;
#else
    return 1;
#endif
}
