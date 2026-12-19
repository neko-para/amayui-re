// Module 05 R0 probe: run_on_guest_stack + win64/macOS HostStackSwitch.
//
// Runs the tracked synthetic fixture function
// (age::engine::generated::lift_fn_65535_70001000) as a typed host thunk on a
// 05 arena stack, verifying the design 05 §5/§6.2 state machine:
//   - unbound thread is rejected (WrongThread; never auto-acquires main);
//   - bound context on the OS stack switches to its arena stack, returns the
//     generated function's value 15, observes host SP/local in the arena
//     range, reads the win64 host TEB stack fields while switched, restores
//     the old host SP/TEB, leaves the guest TEB page bytes unchanged, and
//     keeps the binding;
//   - same ctx already on its arena stack -> direct call (no second switch);
//   - another ctx while on the bound ctx's arena stack -> NestedSwitch;
//   - null/incomplete ctx, null entry, malformed stacks, unbound/other ctx do
//     not call entry and do not write TEB.
//
// NOT a WinMain/PE-entry/startup/CRT/shim/EH implementation: the fixture is
// hand-written tracked C++ (formerly the V1 generated mov eax,7; add eax,8;
// ret leaf), not AGE.EXE; no real asset, 01 startup, 02 typed ABI, 06 EH, 10
// shim or 11 CRT is involved.
//
// Target links only age_engine_core + the tracked fixture source (no
// age_engine_gen/Zydis and no V1 generated files).

#include "memory/arena.h"
#include "threads/guest_thread_ctx.h"
#include "threads/host_stack_switch.h"
#include "threads/host_teb_win64.h"
#include "threads/run_guest_stack.h"
#include "threads/stack_desc.h"
#include "threads/thread_manager.h"

#include "run_on_guest_stack_fixture.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32) && defined(_M_X64)
#include <intrin.h>
#endif

namespace {

using age::engine::mem::Arena;
using age::engine::mem::ArenaConfig;
using age::engine::mem::StackRegion;
using age::engine::mem::StackRequest;
using age::engine::threads::GuestThreadCtx;
using age::engine::threads::GuestThreadCtxInit;
using age::engine::threads::HostStackEntry;
using age::engine::threads::MainThreadControl;
using age::engine::threads::MainThreadRequest;
using age::engine::threads::RunOnGuestStackResult;
using age::engine::threads::RunOnGuestStackStatus;
using age::engine::threads::StackDesc;
using age::engine::threads::ThreadKind;
using age::engine::threads::ThreadManager;
using age::engine::threads::ThreadManagerStatus;
using age::engine::threads::currentGuestThreadCtx;
using age::engine::threads::destroyGuestThreadCtx;
using age::engine::threads::initGuestThreadCtx;
using age::engine::threads::kHostStackSwitchSupported;
using age::engine::threads::makeStackDesc;
using age::engine::threads::run_on_guest_stack;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr std::uint32_t kProcessId = 0x13572468u;
constexpr std::uint32_t kPebHandle = 0x00400000u;
constexpr std::uint64_t kGuardBytes = 64 * 1024;
constexpr std::uint64_t kUsableBytes = 512 * 1024;
constexpr std::uint32_t kStackAlign = 0x10000;
constexpr std::uint32_t kOtherTid = 0x2000u;

// Current host stack address for region membership only. On win64 this is the
// return-address slot (stable under optimization); on arm64 SP directly.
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
bool host_addr_in_usable(const StackDesc& stack, std::uintptr_t addr) {
    const std::uintptr_t usable_low =
        stack.host_base + static_cast<std::uintptr_t>(stack.guard_bytes);
    return addr >= usable_low && addr < stack.host_top;
}

#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
bool host_teb_matches(const StackDesc& stack) {
    const age::engine::threads::HostTebStackFields fields =
        age::engine::threads::readHostTebStackFields();
    return fields.stack_base == stack.host_top &&
           fields.stack_limit ==
               stack.host_base + static_cast<std::uintptr_t>(stack.guard_bytes) &&
           fields.deallocation_stack == stack.host_base;
}

bool host_teb_restored(
    const age::engine::threads::HostTebStackFields& before) {
    const age::engine::threads::HostTebStackFields now =
        age::engine::threads::readHostTebStackFields();
    return now.stack_base == before.stack_base &&
           now.stack_limit == before.stack_limit &&
           now.deallocation_stack == before.deallocation_stack;
}
#endif

struct EntryState {
    const StackDesc* stack = nullptr;
    std::uintptr_t observed_sp = 0;
    std::uintptr_t local_address = 0;
    bool sp_in_usable = false;
    bool local_in_usable = false;
    bool host_teb_ok = false;
    std::uint32_t generated_result = 0;
    bool generated_ok = false;
    std::uint32_t calls = 0;
};

bool host_stack_entry_ok(const EntryState& state, const StackDesc& stack) {
    bool ok = state.sp_in_usable && state.local_in_usable;
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    ok = ok && state.host_teb_ok;
#else
    (void)stack;
#endif
    return ok;
}

std::uintptr_t positive_entry(void* arg) {
    auto* state = static_cast<EntryState*>(arg);
    ++state->calls;
    const std::uintptr_t sp = current_host_sp();
    volatile std::uint64_t local = 0x5a5a5a5a5a5a5a5aULL;
    (void)local;
    state->observed_sp = sp;
    state->local_address = reinterpret_cast<std::uintptr_t>(&local);
    state->sp_in_usable = host_addr_in_usable(*state->stack, sp);
    state->local_in_usable =
        host_addr_in_usable(*state->stack, state->local_address);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    state->host_teb_ok = host_teb_matches(*state->stack);
#else
    state->host_teb_ok = true;
#endif
    const age::engine::u32 generated =
        age::engine::generated::lift_fn_65535_70001000(nullptr);
    state->generated_result = generated;
    state->generated_ok = (generated == 15u);
    return 15u;
}

struct InnerState {
    const StackDesc* stack = nullptr;
    std::uintptr_t observed_sp = 0;
    std::uintptr_t local_address = 0;
    bool sp_in_usable = false;
    bool local_in_usable = false;
    bool host_teb_ok = false;
    std::uint32_t calls = 0;
};

std::uintptr_t inner_entry(void* arg) {
    auto* state = static_cast<InnerState*>(arg);
    ++state->calls;
    const std::uintptr_t sp = current_host_sp();
    volatile std::uint64_t local = 0x6b6b6b6b6b6b6b6bULL;
    (void)local;
    state->observed_sp = sp;
    state->local_address = reinterpret_cast<std::uintptr_t>(&local);
    state->sp_in_usable = host_addr_in_usable(*state->stack, sp);
    state->local_in_usable =
        host_addr_in_usable(*state->stack, state->local_address);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    state->host_teb_ok = host_teb_matches(*state->stack);
#else
    state->host_teb_ok = true;
#endif
    return 0x1234u;
}

struct NestedState {
    GuestThreadCtx* ctx = nullptr;
    GuestThreadCtx* other = nullptr;
    const StackDesc* stack = nullptr;
    std::uintptr_t outer_sp = 0;
    bool outer_sp_in_usable = false;
    bool outer_teb_ok = false;
    bool after_teb_ok = false;
    RunOnGuestStackResult direct_inner_result;
    InnerState inner_direct;
    RunOnGuestStackResult other_result;
    InnerState inner_other;
    std::uint32_t calls = 0;
};

std::uintptr_t nested_entry(void* arg) {
    auto* state = static_cast<NestedState*>(arg);
    ++state->calls;
    state->outer_sp = current_host_sp();
    state->outer_sp_in_usable =
        host_addr_in_usable(*state->stack, state->outer_sp);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    state->outer_teb_ok = host_teb_matches(*state->stack);
#else
    state->outer_teb_ok = true;
#endif

    // Same ctx while already on its arena stack: direct call, no switch.
    state->inner_direct.stack = state->stack;
    state->direct_inner_result =
        run_on_guest_stack(state->ctx, &inner_entry, &state->inner_direct);

    // Another ctx while on this ctx's arena stack: forbidden arena->arena.
    state->inner_other.stack = state->stack;
    state->other_result =
        run_on_guest_stack(state->other, &inner_entry, &state->inner_other);

#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    state->after_teb_ok = host_teb_matches(*state->stack);
#else
    state->after_teb_ok = true;
#endif
    return 0x55u;
}

}  // namespace

int main() {
    std::printf("[runonstack] platform=%s host_stack_switch_supported=%d\n",
#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
                "macOS-arm64",
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
                "win64",
#else
                "other",
#endif
                static_cast<int>(kHostStackSwitchSupported));

#if defined(_WIN32) && defined(_M_X64)
    // Win64 must never pass through the unsupported path.
    CHECK(kHostStackSwitchSupported);
#endif

    if (!kHostStackSwitchSupported) {
        EntryState state{};
        const RunOnGuestStackResult result =
            run_on_guest_stack(nullptr, &positive_entry, &state);
        CHECK(result.status == RunOnGuestStackStatus::Unsupported);
        CHECK(result.value == 0);
        CHECK(state.calls == 0);
        std::printf("[runonstack] unsupported status=%d entry_called=%u\n",
                    static_cast<int>(result.status),
                    static_cast<unsigned>(state.calls));
        if (g_failures != 0) {
            std::fprintf(stderr,
                         "age-engine-05-run-on-guest-stack: FAIL (%d)\n",
                         g_failures);
            return 1;
        }
        std::printf(
            "age-engine-05-run-on-guest-stack: PASS (unsupported)\n");
        return 0;
    }

    Arena arena;
    ArenaConfig config{};
    std::string error;
    const auto init = arena.init(config, &error);
    CHECK(init.ok);
    if (!init.ok) {
        std::fprintf(stderr, "arena init failed: %s\n", error.c_str());
        return 1;
    }

    // A second, valid, initialized (but unbound) GuestThreadCtx for the
    // unbound / wrong-thread / nested-switch negatives.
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

    // Unbound negative: even with a valid ctx, run_on_guest_stack refuses and
    // never auto-acquires/binds main.
    {
        EntryState state{};
        state.stack = &other_ctx.stack;
        const RunOnGuestStackResult result =
            run_on_guest_stack(&other_ctx, &positive_entry, &state);
        CHECK(result.status == RunOnGuestStackStatus::WrongThread);
        CHECK(result.value == 0);
        CHECK(state.calls == 0);
        std::printf("[runonstack] unbound status=%d entry_called=%u\n",
                    static_cast<int>(result.status),
                    static_cast<unsigned>(state.calls));
    }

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
    CHECK(main_ctx->stack.owner == main_ctx);
    CHECK(main_ctx->teb != 0);
    CHECK(main_ctx->tls_array != 0);

    const StackDesc main_stack = main_ctx->stack;
    const std::uintptr_t main_usable_low =
        main_stack.host_base +
        static_cast<std::uintptr_t>(main_stack.guard_bytes);
    std::printf("[runonstack] main stack host=[0x%llx,0x%llx) "
                "usable_low=0x%llx guard=0x%x\n",
                static_cast<unsigned long long>(main_stack.host_base),
                static_cast<unsigned long long>(main_stack.host_top),
                static_cast<unsigned long long>(main_usable_low),
                static_cast<unsigned>(main_stack.guard_bytes));

#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    const age::engine::threads::HostTebStackFields host_teb_before =
        age::engine::threads::readHostTebStackFields();
    CHECK(host_teb_before.stack_base != 0);
    CHECK(host_teb_before.stack_limit < host_teb_before.stack_base);
#endif

    // Snapshot the arena guest TEB page; it must never be written by the host
    // stack switch (host TEB and guest TEB are separate tables/pages).
    std::array<std::uint8_t, age::engine::mem::kGuestPageSize> guest_teb_before{};
    const std::uint8_t* guest_teb_page = arena.host(main_ctx->teb);
    CHECK(guest_teb_page != nullptr);
    if (guest_teb_page != nullptr) {
        std::memcpy(guest_teb_before.data(), guest_teb_page,
                    guest_teb_before.size());
    }

    // ---- negative cases: no entry call, no TEB write, no state change ----
    {
        EntryState neg{};
        neg.stack = &main_stack;

        RunOnGuestStackResult result =
            run_on_guest_stack(nullptr, &positive_entry, &neg);
        const int null_ctx_status = static_cast<int>(result.status);
        CHECK(result.status == RunOnGuestStackStatus::InvalidContext);
        CHECK(neg.calls == 0);

        GuestThreadCtx zero_ctx{};
        result = run_on_guest_stack(&zero_ctx, &positive_entry, &neg);
        const int zero_ctx_status = static_cast<int>(result.status);
        CHECK(result.status == RunOnGuestStackStatus::InvalidContext);
        CHECK(neg.calls == 0);

        GuestThreadCtx incomplete = *main_ctx;
        // stack.owner still points at main_ctx, not the copy.
        result = run_on_guest_stack(&incomplete, &positive_entry, &neg);
        const int incomplete_ctx_status = static_cast<int>(result.status);
        CHECK(result.status == RunOnGuestStackStatus::InvalidContext);
        CHECK(neg.calls == 0);

        result = run_on_guest_stack(main_ctx, nullptr, &neg);
        const int null_entry_status = static_cast<int>(result.status);
        CHECK(result.status == RunOnGuestStackStatus::InvalidEntry);
        CHECK(neg.calls == 0);

        GuestThreadCtx bad = *main_ctx;
        bad.stack.owner = &bad;
        bad.stack.host_top -= 8;
        result = run_on_guest_stack(&bad, &positive_entry, &neg);
        const int bad_host_top_status = static_cast<int>(result.status);
        CHECK(result.status == RunOnGuestStackStatus::InvalidStack);
        CHECK(neg.calls == 0);

        bad = *main_ctx;
        bad.stack.owner = &bad;
        bad.stack.top -= 8;
        result = run_on_guest_stack(&bad, &positive_entry, &neg);
        const int bad_top_status = static_cast<int>(result.status);
        CHECK(result.status == RunOnGuestStackStatus::InvalidStack);
        CHECK(neg.calls == 0);

        // Bound to main_ctx but passing another valid unbound ctx while on
        // the OS stack: WrongThread (never auto-bind/switch).
        EntryState other_neg{};
        other_neg.stack = &other_ctx.stack;
        result = run_on_guest_stack(&other_ctx, &positive_entry, &other_neg);
        const int wrong_ctx_status = static_cast<int>(result.status);
        CHECK(result.status == RunOnGuestStackStatus::WrongThread);
        CHECK(other_neg.calls == 0);
        CHECK(neg.calls == 0);
        CHECK(currentGuestThreadCtx() == main_ctx);
        std::printf("[runonstack] negatives: null_ctx=%d zero_ctx=%d "
                    "incomplete_ctx=%d null_entry=%d bad_host_top=%d "
                    "bad_top=%d wrong_ctx=%d entry_calls=%u\n",
                    null_ctx_status, zero_ctx_status, incomplete_ctx_status,
                    null_entry_status, bad_host_top_status, bad_top_status,
                    wrong_ctx_status,
                    static_cast<unsigned>(other_neg.calls));
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
        CHECK(host_teb_restored(host_teb_before));
#endif
    }

    // ---- positive: OS stack -> main arena stack -> generated function ----
    {
        EntryState state{};
        state.stack = &main_stack;
        const std::uintptr_t outer_sp_before = current_host_sp();
        const RunOnGuestStackResult result =
            run_on_guest_stack(main_ctx, &positive_entry, &state);
        const std::uintptr_t outer_sp_after = current_host_sp();
        CHECK(result.status == RunOnGuestStackStatus::Ok);
        CHECK(result.value == 15u);
        CHECK(state.calls == 1);
        CHECK(state.generated_ok);
        CHECK(state.generated_result == 15u);
        CHECK(state.sp_in_usable);
        CHECK(state.local_in_usable);
        CHECK(state.sp_in_usable &&
              state.observed_sp >= main_usable_low &&
              state.observed_sp < main_stack.host_top);
        CHECK(state.local_address >= main_usable_low &&
              state.local_address < main_stack.host_top);
        CHECK(host_stack_entry_ok(state, main_stack));
        CHECK(outer_sp_before == outer_sp_after);
        CHECK(currentGuestThreadCtx() == main_ctx);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
        CHECK(state.host_teb_ok);
        const bool teb_restored_after_positive =
            host_teb_restored(host_teb_before);
        CHECK(teb_restored_after_positive);
#else
        const bool teb_restored_after_positive = true;
#endif
        std::printf("[runonstack] positive status=%d value=%llu calls=%u "
                    "sp=0x%llx local=0x%llx sp_in_range=%d local_in_range=%d "
                    "generated=%u sp_restored=%d host_teb_ok=%d "
                    "host_teb_restored=%d\n",
                    static_cast<int>(result.status),
                    static_cast<unsigned long long>(result.value),
                    static_cast<unsigned>(state.calls),
                    static_cast<unsigned long long>(state.observed_sp),
                    static_cast<unsigned long long>(state.local_address),
                    static_cast<int>(state.sp_in_usable),
                    static_cast<int>(state.local_in_usable),
                    static_cast<unsigned>(state.generated_result),
                    static_cast<int>(outer_sp_before == outer_sp_after),
                    static_cast<int>(state.host_teb_ok),
                    static_cast<int>(teb_restored_after_positive));
    }

    // ---- nested direct + forbidden nested switch ----
    {
        NestedState nested{};
        nested.ctx = main_ctx;
        nested.other = &other_ctx;
        nested.stack = &main_stack;
        const RunOnGuestStackResult result =
            run_on_guest_stack(main_ctx, &nested_entry, &nested);
        CHECK(result.status == RunOnGuestStackStatus::Ok);
        CHECK(result.value == 0x55u);
        CHECK(nested.calls == 1);
        CHECK(nested.outer_sp_in_usable);
        CHECK(nested.outer_teb_ok);
        CHECK(nested.after_teb_ok);
        CHECK(nested.direct_inner_result.status == RunOnGuestStackStatus::Ok);
        CHECK(nested.direct_inner_result.value == 0x1234u);
        CHECK(nested.inner_direct.calls == 1);
        CHECK(nested.inner_direct.sp_in_usable);
        CHECK(nested.inner_direct.local_in_usable);
        CHECK(nested.inner_direct.observed_sp < nested.outer_sp);
        CHECK(nested.inner_direct.observed_sp >= main_usable_low);
        CHECK(nested.inner_direct.observed_sp < main_stack.host_top);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
        CHECK(nested.inner_direct.host_teb_ok);
#endif
        CHECK(nested.other_result.status ==
              RunOnGuestStackStatus::NestedSwitch);
        CHECK(nested.other_result.value == 0);
        CHECK(nested.inner_other.calls == 0);
        CHECK(currentGuestThreadCtx() == main_ctx);
        std::printf("[runonstack] nested direct_status=%d direct_value=0x%llx "
                    "direct_call_count=%u inner_sp=0x%llx outer_sp=0x%llx "
                    "other_status=%d other_calls=%u\n",
                    static_cast<int>(nested.direct_inner_result.status),
                    static_cast<unsigned long long>(
                        nested.direct_inner_result.value),
                    static_cast<unsigned>(nested.inner_direct.calls),
                    static_cast<unsigned long long>(
                        nested.inner_direct.observed_sp),
                    static_cast<unsigned long long>(nested.outer_sp),
                    static_cast<int>(nested.other_result.status),
                    static_cast<unsigned>(nested.inner_other.calls));
    }

    // ---- postconditions: binding kept, guest TEB bytes unchanged, old SP/TEB
    // restored ----
    CHECK(currentGuestThreadCtx() == main_ctx);
    CHECK(main_ctx->stack.host_base == main_stack.host_base);
    CHECK(main_ctx->stack.host_top == main_stack.host_top);
    CHECK(main_ctx->stack.guard_bytes == main_stack.guard_bytes);
    CHECK(guest_teb_page != nullptr);
    if (guest_teb_page != nullptr) {
        CHECK(std::memcmp(guest_teb_before.data(), guest_teb_page,
                          guest_teb_before.size()) == 0);
    }
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    CHECK(host_teb_restored(host_teb_before));
    std::printf("[runonstack] host_teb stack_base=0x%llx stack_limit=0x%llx "
                "dealloc=0x%llx restored=%d guest_teb_unchanged=%d\n",
                static_cast<unsigned long long>(host_teb_before.stack_base),
                static_cast<unsigned long long>(host_teb_before.stack_limit),
                static_cast<unsigned long long>(
                    host_teb_before.deallocation_stack),
                static_cast<int>(host_teb_restored(host_teb_before)),
                static_cast<int>(guest_teb_page != nullptr &&
                                 std::memcmp(guest_teb_before.data(),
                                             guest_teb_page,
                                             guest_teb_before.size()) == 0));
#endif

    // ---- cleanup: other ctx/stack, then release main; no binding left ----
    CHECK(destroyGuestThreadCtx(arena, &other_ctx));
    CHECK(manager.releaseMain(arena, &main_control) ==
          ThreadManagerStatus::Ok);
    CHECK(!main_control.active);
    CHECK(main_control.context == nullptr);
    CHECK(currentGuestThreadCtx() == nullptr);

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "age-engine-05-run-on-guest-stack: FAIL (%d failures)\n",
                     g_failures);
        return 1;
    }
    std::printf(
        "age-engine-05-run-on-guest-stack: PASS (all design invariants)\n");
    return 0;
}
