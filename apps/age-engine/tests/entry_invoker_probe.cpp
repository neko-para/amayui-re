// Module 01-S1 EntryInvoker probe (pure synthetic, no AGE asset).
//
// Exercises the 01 product facade age::engine::startup::EntryInvoker /
// EntryCall over the already-existing 05 run_on_guest_stack + acquireMain
// primitives and the 04 Arena. The entry fixtures are hand-written tracked
// test code (tests/entry_invoker_fixture.{h,cpp}) and the typed adapters are
// tests-only (tests/entry_invoker_adapter.{h,cpp}); neither is WinMain, the
// AGE PE entry, a generated entry, or a product adapter. The probe does not
// link age_engine_gen/Zydis, does not load AGE, and is not a startup/CRT/EH
// implementation.
//
// Asserted properties:
//   - unbound/non-acquired ctx, wrong ctx, null/damaged ctx, null entry, bad
//     stack, and an uninitialized arena are rejected by status and never call
//     the adapter;
//   - EntryInvoker never acquires/binds a main ctx (the probe's own
//     acquireMain is the only binding) and leaves the binding unchanged;
//   - the adapter is called exactly once, on the arena stack, with the exact
//     host arena base and opaque args pointer;
//   - the no-argument and WinMain-shaped tests-only 3-arg adapter paths return
//     the exact u32 and perform only the fixture's exact guest writes (hole /
//     surplus / order are handled by the adapter, not 01);
//   - a host C++ exception thrown inside the adapter is contained on the
//     switched stack and reported as HostInvariantFailure, with the host SP
//     and binding restored afterwards;
//   - EntryInvoker does not read/write guest stack args or compute ret n:
//     the guest TEB page is byte-identical after every call, no unexpected
//     guest data bytes are written, and the adapter consumes only host args.
//
// Links age_engine_core only (plus the tests-only fixture/adapter sources).

#include "loader/entry_invoker.h"

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/host_stack_switch.h"
#include "threads/stack_desc.h"
#include "threads/thread_manager.h"

#include "entry_invoker_adapter.h"
#include "entry_invoker_fixture.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32) && defined(_M_X64)
#include <intrin.h>
#endif

namespace {

using age::engine::u8;
using age::engine::u32;
using age::engine::u64;
using age::engine::entry_invoker_fixture::kNoArgReturn;
using age::engine::entry_invoker_test_adapter::AdapterObservation;
using age::engine::entry_invoker_test_adapter::NoArgCall;
using age::engine::entry_invoker_test_adapter::ThreeArgCall;
using age::engine::entry_invoker_test_adapter::ThrowCall;
using age::engine::mem::Arena;
using age::engine::mem::ReserveRequest;
using age::engine::mem::StackRegion;
using age::engine::mem::StackRequest;
using age::engine::startup::EntryCall;
using age::engine::startup::EntryInvokeResult;
using age::engine::startup::EntryInvokeStatus;
using age::engine::startup::EntryInvoker;
using age::engine::startup::invoke_generated_entry;
using age::engine::threads::GuestThreadCtx;
using age::engine::threads::GuestThreadCtxInit;
using age::engine::threads::MainThreadControl;
using age::engine::threads::MainThreadRequest;
using age::engine::threads::StackDesc;
using age::engine::threads::ThreadKind;
using age::engine::threads::ThreadManager;
using age::engine::threads::ThreadManagerStatus;
using age::engine::threads::currentGuestThreadCtx;
using age::engine::threads::destroyGuestThreadCtx;
using age::engine::threads::initGuestThreadCtx;
using age::engine::threads::kHostStackSwitchSupported;
using age::engine::threads::makeStackDesc;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr u32 kProcessId = 0x13572468u;
constexpr u32 kPebHandle = 0x00400000u;
constexpr u64 kGuardBytes = 64 * 1024;
constexpr u64 kUsableBytes = 512 * 1024;
constexpr u32 kStackAlign = 0x10000;
constexpr u32 kOtherTid = 0x2000u;
constexpr u32 kDataPageSize = age::engine::mem::kGuestPageSize;
constexpr u8 kDataFill = 0xA5u;

std::uintptr_t current_host_sp() noexcept {
#if defined(_WIN32) && defined(_M_X64)
    return reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
#elif defined(__APPLE__) && \
    (defined(__arm64__) || defined(__aarch64__))
    std::uintptr_t sp = 0;
    __asm__ __volatile__("mov %0, sp" : "=r"(sp));
    return sp;
#elif defined(__x86_64__)
    std::uintptr_t sp = 0;
    __asm__ __volatile__("movq %%rsp, %0" : "=r"(sp));
    return sp;
#else
    return 0;
#endif
}

// Host usable arena stack range [host_base+guard, host_top). Only host
// addresses; never the guest 32-bit top/usable_low.
bool host_addr_in_usable(const StackDesc& stack, std::uintptr_t addr) noexcept {
    const std::uintptr_t usable_low =
        stack.host_base + static_cast<std::uintptr_t>(stack.guard_bytes);
    return addr >= usable_low && addr < stack.host_top;
}

const char* status_name(EntryInvokeStatus status) noexcept {
    switch (status) {
        case EntryInvokeStatus::Ok: return "Ok";
        case EntryInvokeStatus::InvalidContext: return "InvalidContext";
        case EntryInvokeStatus::InvalidEntry: return "InvalidEntry";
        case EntryInvokeStatus::InvalidStack: return "InvalidStack";
        case EntryInvokeStatus::WrongThread: return "WrongThread";
        case EntryInvokeStatus::NestedSwitch: return "NestedSwitch";
        case EntryInvokeStatus::StackSwitchUnsupported:
            return "StackSwitchUnsupported";
        case EntryInvokeStatus::HostInvariantFailure:
            return "HostInvariantFailure";
    }
    return "Unknown";
}

bool reserve_and_commit(Arena* arena, u32 base, u64 size) {
    ReserveRequest request;
    request.size = size;
    request.align = age::engine::mem::kGuestPageSize;
    request.kind = age::engine::mem::RegionKind::Other;
    request.fixed = true;
    request.fixedBase = base;
    u32 reserved = 0;
    const age::engine::mem::Result reserve =
        arena->reserveRegion(request, &reserved);
    if (!reserve.ok || reserved != base) {
        std::fprintf(stderr, "reserveRegion(0x%x) failed: ok=%d err=0x%x\n",
                     static_cast<unsigned>(base),
                     reserve.ok ? 1 : 0,
                     static_cast<unsigned>(reserve.error));
        return false;
    }
    const age::engine::mem::Result committed =
        arena->commit(base, size, age::engine::mem::Prot::ReadWrite);
    if (!committed.ok) {
        std::fprintf(stderr, "commit(0x%x) failed: ok=%d err=0x%x\n",
                     static_cast<unsigned>(base),
                     committed.ok ? 1 : 0,
                     static_cast<unsigned>(committed.error));
        return false;
    }
    return true;
}

void fill_page(Arena& arena, u32 ea, std::size_t size, u8 value) {
    std::memset(arena.host(ea), value, size);
}

bool page_filled(const u8* page, std::size_t offset, std::size_t count,
                 u8 value) {
    for (std::size_t i = 0; i < count; ++i) {
        if (page[offset + i] != value) return false;
    }
    return true;
}

// Tests-only re-entrant adapter: called through the outer EntryInvoker on the
// main arena stack, it performs a same-ctx EntryInvoker call (05 direct call,
// no second switch) and an other-ctx EntryInvoker call (05 NestedSwitch, no
// adapter call). The results are recorded in mutable probe state.
struct NestedEntryCall {
    GuestThreadCtx* main_ctx = nullptr;
    GuestThreadCtx* other_ctx = nullptr;
    Arena* arena = nullptr;
    AdapterObservation* outer_observation = nullptr;
    AdapterObservation* same_observation = nullptr;
    AdapterObservation* other_observation = nullptr;
    EntryInvokeResult* same_result = nullptr;
    EntryInvokeResult* other_result = nullptr;
    u32* outer_calls = nullptr;
};

u32 nested_entry_adapter(std::uint8_t* base, const void* args) {
    const auto* call = static_cast<const NestedEntryCall*>(args);
    (void)base;
    ++(*call->outer_calls);
    ++call->outer_observation->calls;

    NoArgCall same_call{call->same_observation};
    const EntryCall same_entry{
        &age::engine::entry_invoker_test_adapter::no_arg_adapter, &same_call};
    *call->same_result =
        EntryInvoker::invoke(call->main_ctx, *call->arena, same_entry);

    NoArgCall other_call{call->other_observation};
    const EntryCall other_entry{
        &age::engine::entry_invoker_test_adapter::no_arg_adapter, &other_call};
    *call->other_result =
        EntryInvoker::invoke(call->other_ctx, *call->arena, other_entry);

    return 0x77u;
}

}  // namespace

int main() {
    std::printf("[entryinvoker] platform=%s host_stack_switch_supported=%d\n",
#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
                "macOS-arm64",
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
                "win64",
#else
                "other",
#endif
                static_cast<int>(kHostStackSwitchSupported));

#if defined(_WIN32) && defined(_M_X64)
    CHECK(kHostStackSwitchSupported);
#endif

    if (!kHostStackSwitchSupported) {
        // No stack switch on this platform: the 01 facade must report 05's
        // Unsupported mapping and never call the adapter. The arena is still
        // initialized so the entry/arena pre-checks do not change the mapping.
        Arena arena;
        std::string error;
        const age::engine::mem::Result init =
            arena.init(age::engine::mem::ArenaConfig{}, &error);
        CHECK(init.ok);
        if (!init.ok) {
            std::fprintf(stderr, "arena init failed: %s\n", error.c_str());
            return 1;
        }
        AdapterObservation observation{};
        NoArgCall call_args{&observation};
        EntryCall call{&age::engine::entry_invoker_test_adapter::no_arg_adapter,
                       &call_args};
        const EntryInvokeResult result =
            EntryInvoker::invoke(nullptr, arena, call);
        CHECK(result.status == EntryInvokeStatus::StackSwitchUnsupported);
        CHECK(result.guest_return == 0);
        CHECK(observation.calls == 0);
        std::printf("[entryinvoker] unsupported status=%s adapter_calls=%u\n",
                    status_name(result.status),
                    static_cast<unsigned>(observation.calls));
        if (g_failures != 0) {
            std::fprintf(stderr,
                         "age-engine-01-entry-invoker: FAIL (%d failures)\n",
                         g_failures);
            return 1;
        }
        std::printf("age-engine-01-entry-invoker: PASS (unsupported)\n");
        return 0;
    }

    Arena arena;
    std::string error;
    const age::engine::mem::Result init =
        arena.init(age::engine::mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr, "Arena::init failed: ok=%d err=0x%x %s\n",
                     init.ok ? 1 : 0, static_cast<unsigned>(init.error),
                     error.c_str());
        return 1;
    }
    CHECK(arena.base() != 0);
    if (arena.base() == 0) return 1;

    // Guest data page for the fixture's observable writes (test-only EA).
    if (!reserve_and_commit(&arena,
                            age::engine::entry_invoker_fixture::kGuestWriteEa,
                            kDataPageSize)) {
        return 1;
    }
    fill_page(arena, age::engine::entry_invoker_fixture::kGuestWriteEa,
              kDataPageSize, kDataFill);

    // A second valid, initialized (but unbound) GuestThreadCtx for the
    // unbound / wrong-ctx / bad-stack negatives.
    StackRequest other_request;
    other_request.guard_bytes = kGuardBytes;
    other_request.usable_bytes = kUsableBytes;
    other_request.align = kStackAlign;
    StackRegion other_region;
    CHECK(arena.reserveStack(other_request, &other_region).ok);
    StackDesc other_desc;
    CHECK(makeStackDesc(other_region, &other_desc));
    GuestThreadCtx other_ctx{};
    GuestThreadCtxInit other_init;
    other_init.tid = kOtherTid;
    other_init.process_id = kProcessId;
    other_init.is_main = false;
    other_init.kind = ThreadKind::GuestCreate;
    CHECK(initGuestThreadCtx(arena, other_desc, other_init, &other_ctx));

    CHECK(currentGuestThreadCtx() == nullptr);

    AdapterObservation observation{};
    NoArgCall no_call{&observation};
    EntryCall no_entry{&age::engine::entry_invoker_test_adapter::no_arg_adapter,
                       &no_call};

    // ---- acquireMain absent / unbound / invalid ctx / invalid entry /
    // invalid stack / invalid arena: all fail closed, adapter never called,
    // and no binding is created. ----
    {
        CHECK(currentGuestThreadCtx() == nullptr);

        EntryInvokeResult result =
            EntryInvoker::invoke(&other_ctx, arena, no_entry);
        const int unbound_status = static_cast<int>(result.status);
        CHECK(result.status == EntryInvokeStatus::WrongThread);
        CHECK(result.guest_return == 0);
        CHECK(observation.calls == 0);

        result = EntryInvoker::invoke(nullptr, arena, no_entry);
        const int null_ctx_status = static_cast<int>(result.status);
        CHECK(result.status == EntryInvokeStatus::InvalidContext);
        CHECK(result.guest_return == 0);
        CHECK(observation.calls == 0);

        GuestThreadCtx zero_ctx{};
        result = EntryInvoker::invoke(&zero_ctx, arena, no_entry);
        const int zero_ctx_status = static_cast<int>(result.status);
        CHECK(result.status == EntryInvokeStatus::InvalidContext);
        CHECK(observation.calls == 0);

        GuestThreadCtx incomplete = other_ctx;
        result = EntryInvoker::invoke(&incomplete, arena, no_entry);
        const int incomplete_ctx_status = static_cast<int>(result.status);
        CHECK(result.status == EntryInvokeStatus::InvalidContext);
        CHECK(observation.calls == 0);

        const EntryCall null_entry{nullptr, nullptr};
        result = EntryInvoker::invoke(&other_ctx, arena, null_entry);
        const int null_entry_status = static_cast<int>(result.status);
        CHECK(result.status == EntryInvokeStatus::InvalidEntry);
        CHECK(result.guest_return == 0);
        CHECK(observation.calls == 0);

        Arena uninitialized;
        result = EntryInvoker::invoke(&other_ctx, uninitialized, no_entry);
        const int uninitialized_arena_status = static_cast<int>(result.status);
        CHECK(result.status == EntryInvokeStatus::HostInvariantFailure);
        CHECK(result.guest_return == 0);
        CHECK(observation.calls == 0);

        GuestThreadCtx bad_host_top = other_ctx;
        bad_host_top.stack.owner = &bad_host_top;
        bad_host_top.stack.host_top -= 8;
        result = EntryInvoker::invoke(&bad_host_top, arena, no_entry);
        const int bad_host_top_status = static_cast<int>(result.status);
        CHECK(result.status == EntryInvokeStatus::InvalidStack);
        CHECK(observation.calls == 0);

        GuestThreadCtx bad_top = other_ctx;
        bad_top.stack.owner = &bad_top;
        bad_top.stack.top -= 8;
        result = EntryInvoker::invoke(&bad_top, arena, no_entry);
        const int bad_top_status = static_cast<int>(result.status);
        CHECK(result.status == EntryInvokeStatus::InvalidStack);
        CHECK(observation.calls == 0);

        // Still no binding/acquireMain was performed by EntryInvoker.
        CHECK(currentGuestThreadCtx() == nullptr);
        CHECK(other_ctx.owner == &arena);
        CHECK(other_ctx.stack.owner == &other_ctx);
        std::printf("[entryinvoker] negatives: unbound=%d null_ctx=%d "
                    "zero_ctx=%d incomplete_ctx=%d null_entry=%d "
                    "uninit_arena=%d bad_host_top=%d bad_top=%d "
                    "adapter_calls=%u binding_after=none\n",
                    unbound_status, null_ctx_status, zero_ctx_status,
                    incomplete_ctx_status, null_entry_status,
                    uninitialized_arena_status, bad_host_top_status,
                    bad_top_status,
                    static_cast<unsigned>(observation.calls));
    }

    // The probe's own acquireMain completes the binding required before an
    // entry call; EntryInvoker itself is not involved in this step.
    ThreadManager manager;
    MainThreadRequest main_request;
    main_request.process_id = kProcessId;
    main_request.peb_handle = kPebHandle;
    main_request.stack_usable_bytes = kUsableBytes;
    main_request.stack_guard_bytes = kGuardBytes;
    main_request.stack_align = kStackAlign;
    MainThreadControl main_control;
    CHECK(manager.acquireMain(arena, main_request, &main_control) ==
          ThreadManagerStatus::Ok);
    CHECK(main_control.active);
    CHECK(main_control.context != nullptr);
    if (main_control.context == nullptr) return 1;
    GuestThreadCtx* const main_ctx = main_control.context;
    CHECK(currentGuestThreadCtx() == main_ctx);

    const StackDesc main_stack = main_ctx->stack;
    const std::uintptr_t main_usable_low =
        main_stack.host_base +
        static_cast<std::uintptr_t>(main_stack.guard_bytes);
    std::printf("[entryinvoker] main stack usable=[0x%llx,0x%llx) "
                "binding=main\n",
                static_cast<unsigned long long>(main_usable_low),
                static_cast<unsigned long long>(main_stack.host_top));

    // Snapshot the guest TEB page: the EntryInvoker path never writes it.
    std::array<u8, kDataPageSize> guest_teb_before{};
    const u8* const guest_teb_page = arena.host(main_ctx->teb);
    CHECK(guest_teb_page != nullptr);
    if (guest_teb_page != nullptr) {
        std::memcpy(guest_teb_before.data(), guest_teb_page,
                    guest_teb_before.size());
    }
    const u8* const data_page =
        arena.host(age::engine::entry_invoker_fixture::kGuestWriteEa);
    CHECK(data_page != nullptr);
    if (data_page == nullptr) return 1;
    std::uint8_t* const arena_base =
        reinterpret_cast<std::uint8_t*>(arena.base());

    // ---- wrong ctx while main is bound: rejected, no adapter call. ----
    {
        observation = AdapterObservation{};
        const EntryInvokeResult result =
            EntryInvoker::invoke(&other_ctx, arena, no_entry);
        CHECK(result.status == EntryInvokeStatus::WrongThread);
        CHECK(result.guest_return == 0);
        CHECK(observation.calls == 0);
        CHECK(currentGuestThreadCtx() == main_ctx);
    }

    // ---- no-argument entry: exact return, exact host base/args pass-through,
    // adapter runs once on the arena stack, no guest writes/TEB changes,
    // host SP restored, binding kept. ----
    {
        observation = AdapterObservation{};
        fill_page(arena, age::engine::entry_invoker_fixture::kGuestWriteEa,
                  kDataPageSize, kDataFill);
        const std::uintptr_t host_sp_before = current_host_sp();
        const EntryInvokeResult result =
            EntryInvoker::invoke(main_ctx, arena, no_entry);
        const std::uintptr_t host_sp_after = current_host_sp();

        CHECK(result.status == EntryInvokeStatus::Ok);
        CHECK(result.guest_return == kNoArgReturn);
        CHECK(observation.calls == 1);
        CHECK(observation.observed_base ==
              reinterpret_cast<std::uintptr_t>(
                  reinterpret_cast<std::uint8_t*>(arena.base())));
        CHECK(observation.observed_args ==
              reinterpret_cast<std::uintptr_t>(&no_call));
        CHECK(host_addr_in_usable(main_stack, observation.observed_sp));
        CHECK(observation.observed_sp >= main_usable_low &&
              observation.observed_sp < main_stack.host_top);
        CHECK(host_sp_before == host_sp_after);
        CHECK(currentGuestThreadCtx() == main_ctx);
        CHECK(guest_teb_page != nullptr &&
              std::memcmp(guest_teb_before.data(), guest_teb_page,
                          guest_teb_before.size()) == 0);
        CHECK(page_filled(data_page, 0, kDataPageSize, kDataFill));
        CHECK(main_ctx->stack.host_base == main_stack.host_base);
        CHECK(main_ctx->stack.host_top == main_stack.host_top);
        CHECK(main_ctx->stack.region_low == main_stack.region_low);
        CHECK(main_ctx->stack.usable_low == main_stack.usable_low);
        CHECK(main_ctx->stack.top == main_stack.top);
        CHECK(main_ctx->stack.guard_bytes == main_stack.guard_bytes);
        CHECK(main_ctx->stack.usable_bytes == main_stack.usable_bytes);
        CHECK(main_ctx->stack.owner == main_ctx);
        CHECK(main_ctx->owner == &arena);
        std::printf("[entryinvoker] noarg status=%s return=0x%08x calls=%u "
                    "sp_in_range=%d sp_restored=%d guest_writes=none "
                    "teb_unchanged=%d binding=main\n",
                    status_name(result.status),
                    static_cast<unsigned>(result.guest_return),
                    static_cast<unsigned>(observation.calls),
                    static_cast<int>(host_addr_in_usable(
                        main_stack, observation.observed_sp)),
                    static_cast<int>(host_sp_before == host_sp_after),
                    static_cast<int>(guest_teb_page != nullptr &&
                                     std::memcmp(guest_teb_before.data(),
                                                 guest_teb_page,
                                                 guest_teb_before.size()) ==
                                         0));
    }

    // The design-suggested free-function spelling is the same facade.
    {
        observation = AdapterObservation{};
        const EntryInvokeResult result =
            invoke_generated_entry(main_ctx, arena, no_entry);
        CHECK(result.status == EntryInvokeStatus::Ok);
        CHECK(result.guest_return == kNoArgReturn);
        CHECK(observation.calls == 1);
        CHECK(currentGuestThreadCtx() == main_ctx);
    }

    // ---- re-entrant call from the arena stack: the same ctx is a 05 direct
    // call (no second switch), and another ctx is rejected with NestedSwitch
    // without calling its adapter. EntryInvoker only maps the 05 statuses. ----
    {
        AdapterObservation outer_observation{};
        AdapterObservation same_observation{};
        AdapterObservation other_observation{};
        EntryInvokeResult same_result;
        EntryInvokeResult other_result;
        u32 outer_calls = 0;
        NestedEntryCall nested;
        nested.main_ctx = main_ctx;
        nested.other_ctx = &other_ctx;
        nested.arena = &arena;
        nested.outer_observation = &outer_observation;
        nested.same_observation = &same_observation;
        nested.other_observation = &other_observation;
        nested.same_result = &same_result;
        nested.other_result = &other_result;
        nested.outer_calls = &outer_calls;
        const EntryCall nested_entry{&nested_entry_adapter, &nested};
        const EntryInvokeResult result =
            EntryInvoker::invoke(main_ctx, arena, nested_entry);
        CHECK(result.status == EntryInvokeStatus::Ok);
        CHECK(result.guest_return == 0x77u);
        CHECK(outer_calls == 1);
        CHECK(outer_observation.calls == 1);
        CHECK(same_result.status == EntryInvokeStatus::Ok);
        CHECK(same_result.guest_return == kNoArgReturn);
        CHECK(same_observation.calls == 1);
        CHECK(other_result.status == EntryInvokeStatus::NestedSwitch);
        CHECK(other_result.guest_return == 0);
        CHECK(other_observation.calls == 0);
        CHECK(currentGuestThreadCtx() == main_ctx);
        CHECK(guest_teb_page != nullptr &&
              std::memcmp(guest_teb_before.data(), guest_teb_page,
                          guest_teb_before.size()) == 0);
        std::printf("[entryinvoker] nested same_status=%s same_calls=%u "
                    "other_status=%s other_calls=%u binding=main\n",
                    status_name(same_result.status),
                    static_cast<unsigned>(same_observation.calls),
                    status_name(other_result.status),
                    static_cast<unsigned>(other_observation.calls));
    }

    // ---- WinMain-shaped tests-only 3-arg adapter: the adapter owns the hole
    // (offset 4) / surplus (offset 16) / order mapping; EntryInvoker forwards
    // only base + args. Exact u32 return and exact guest writes. ----
    {
        observation = AdapterObservation{};
        fill_page(arena, age::engine::entry_invoker_fixture::kGuestWriteEa,
                  kDataPageSize, kDataFill);
        ThreeArgCall three_call;
        three_call.hInstance = 0x11223344u;
        three_call.hPrevInstanceHole = 0xDEADBEEFu;
        three_call.lpCmdLine = 0x55667788u;
        three_call.nShowCmd = 0x99AABBCCu;
        three_call.surplus = 0x0BADF00Du;
        three_call.observation = &observation;
        const u32 expected =
            (three_call.hInstance + (three_call.lpCmdLine * 3u)) ^
            (three_call.nShowCmd * 5u) ^ 0x5A5A5A5Au;
        const EntryCall three_entry{
            &age::engine::entry_invoker_test_adapter::three_arg_adapter,
            &three_call};

        // Put contradictory poison words at the top of the guest stack (where
        // a guest-ABI caller would have placed arguments) before the call.
        // EntryInvoker must take the adapter's three values from the host args
        // only; the adapter observes the host values, never this poison.
        const u32 stack_poison0 = 0xDEADBEEFu;
        const u32 stack_poison1 = 0xCAFEBABEu;
        const u32 stack_poison2 = 0x0BADF00Du;
        const u32 stack_poison3 = 0xFEEDFACEu;
        age::engine::mem::wr32(arena_base, main_stack.top - 16u, stack_poison0);
        age::engine::mem::wr32(arena_base, main_stack.top - 12u, stack_poison1);
        age::engine::mem::wr32(arena_base, main_stack.top - 8u, stack_poison2);
        age::engine::mem::wr32(arena_base, main_stack.top - 4u, stack_poison3);

        const std::uintptr_t host_sp_before = current_host_sp();
        const EntryInvokeResult result =
            EntryInvoker::invoke(main_ctx, arena, three_entry);
        const std::uintptr_t host_sp_after = current_host_sp();

        CHECK(result.status == EntryInvokeStatus::Ok);
        CHECK(result.guest_return == expected);
        CHECK(observation.calls == 1);
        CHECK(observation.saw_hinstance == three_call.hInstance);
        CHECK(observation.saw_hprevinstance ==
              three_call.hPrevInstanceHole);
        CHECK(observation.saw_lpcmdline == three_call.lpCmdLine);
        CHECK(observation.saw_nshowcmd == three_call.nShowCmd);
        CHECK(observation.saw_surplus == three_call.surplus);
        CHECK(observation.observed_args ==
              reinterpret_cast<std::uintptr_t>(&three_call));
        CHECK(observation.saw_hinstance != stack_poison0);
        CHECK(observation.saw_lpcmdline != stack_poison1);
        CHECK(observation.saw_nshowcmd != stack_poison2);
        CHECK(host_addr_in_usable(main_stack, observation.observed_sp));
        CHECK(host_sp_before == host_sp_after);
        CHECK(currentGuestThreadCtx() == main_ctx);
        CHECK(main_ctx->stack.top == main_stack.top);
        CHECK(main_ctx->stack.usable_low == main_stack.usable_low);
        CHECK(main_ctx->stack.host_top == main_stack.host_top);

        // Exact guest u32 writes of the three real parameters (offsets 0/4/8)
        // and the fixture result (offset 12); hole/surplus are not written.
        std::uint8_t* const base = arena_base;
        CHECK(age::engine::mem::rd32(base,
                                     age::engine::entry_invoker_fixture::
                                         kGuestWriteEa +
                                         0u) == three_call.hInstance);
        CHECK(age::engine::mem::rd32(base,
                                     age::engine::entry_invoker_fixture::
                                         kGuestWriteEa +
                                         4u) == three_call.lpCmdLine);
        CHECK(age::engine::mem::rd32(base,
                                     age::engine::entry_invoker_fixture::
                                         kGuestWriteEa +
                                         8u) == three_call.nShowCmd);
        CHECK(age::engine::mem::rd32(base,
                                     age::engine::entry_invoker_fixture::
                                         kGuestWriteEa +
                                         12u) == expected);
        CHECK(page_filled(data_page, 16, kDataPageSize - 16, kDataFill));
        CHECK(guest_teb_page != nullptr &&
              std::memcmp(guest_teb_before.data(), guest_teb_page,
                          guest_teb_before.size()) == 0);
        std::printf("[entryinvoker] three-arg return=0x%08x calls=%u "
                    "writes={0x%08x,0x%08x,0x%08x,0x%08x} sp_in_range=%d "
                    "sp_restored=%d teb_unchanged=%d binding=main\n",
                    static_cast<unsigned>(result.guest_return),
                    static_cast<unsigned>(observation.calls),
                    static_cast<unsigned>(three_call.hInstance),
                    static_cast<unsigned>(three_call.lpCmdLine),
                    static_cast<unsigned>(three_call.nShowCmd),
                    static_cast<unsigned>(expected),
                    static_cast<int>(host_addr_in_usable(
                        main_stack, observation.observed_sp)),
                    static_cast<int>(host_sp_before == host_sp_after),
                    static_cast<int>(guest_teb_page != nullptr &&
                                     std::memcmp(guest_teb_before.data(),
                                                 guest_teb_page,
                                                 guest_teb_before.size()) ==
                                         0));
    }

    // ---- host C++ exception thrown by the adapter: contained inside the
    // switched stack, mapped to HostInvariantFailure, host state restored,
    // never unwinds across the manual switch. ----
    {
        observation = AdapterObservation{};
        fill_page(arena, age::engine::entry_invoker_fixture::kGuestWriteEa,
                  kDataPageSize, kDataFill);
        ThrowCall throw_call;
        throw_call.observation = &observation;
        const EntryCall throw_entry{
            &age::engine::entry_invoker_test_adapter::throwing_adapter,
            &throw_call};
        const std::uintptr_t host_sp_before = current_host_sp();
        const EntryInvokeResult result =
            EntryInvoker::invoke(main_ctx, arena, throw_entry);
        const std::uintptr_t host_sp_after = current_host_sp();

        CHECK(result.status == EntryInvokeStatus::HostInvariantFailure);
        CHECK(result.guest_return == 0);
        CHECK(observation.calls == 1);
        CHECK(host_addr_in_usable(main_stack, observation.observed_sp));
        CHECK(host_sp_before == host_sp_after);
        CHECK(currentGuestThreadCtx() == main_ctx);
        CHECK(page_filled(data_page, 0, kDataPageSize, kDataFill));
        CHECK(guest_teb_page != nullptr &&
              std::memcmp(guest_teb_before.data(), guest_teb_page,
                          guest_teb_before.size()) == 0);
        std::printf("[entryinvoker] throw status=%s return=%u calls=%u "
                    "sp_in_range=%d sp_restored=%d binding=main\n",
                    status_name(result.status),
                    static_cast<unsigned>(result.guest_return),
                    static_cast<unsigned>(observation.calls),
                    static_cast<int>(host_addr_in_usable(
                        main_stack, observation.observed_sp)),
                    static_cast<int>(host_sp_before == host_sp_after));
    }

    // After the contained exception the same bound context still works.
    {
        observation = AdapterObservation{};
        const EntryInvokeResult result =
            EntryInvoker::invoke(main_ctx, arena, no_entry);
        CHECK(result.status == EntryInvokeStatus::Ok);
        CHECK(result.guest_return == kNoArgReturn);
        CHECK(observation.calls == 1);
        CHECK(currentGuestThreadCtx() == main_ctx);
    }

    // ---- cleanup: no binding left after the probe releases its own main. ----
    CHECK(destroyGuestThreadCtx(arena, &other_ctx));
    CHECK(manager.releaseMain(arena, &main_control) ==
          ThreadManagerStatus::Ok);
    CHECK(!main_control.active);
    CHECK(main_control.context == nullptr);
    CHECK(currentGuestThreadCtx() == nullptr);

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "age-engine-01-entry-invoker: FAIL (%d failures)\n",
                     g_failures);
        return 1;
    }
    std::printf(
        "age-engine-01-entry-invoker: PASS (synthetic tracked fixture; "
        "not WinMain/PE-entry/CRT)\n");
    return 0;
}
