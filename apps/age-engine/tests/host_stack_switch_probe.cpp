// Module 05 host stack switch probe: OS stack -> Arena StackDesc.host_top ->
// host C++ callback -> back to the OS stack (macOS arm64 or win64 assembly
// stub).
//
// Verifies only the design 05 §3.3 host SP switch slice: the callback observes
// SP inside the usable [usable_low, top] range with the platform entry phase;
// the host C++ return value propagates; SP and the callee-saved sentinels
// (arm64: x19-x28, x29, d8-d15; win64: RBX/RBP/RDI/RSI/R12-R15, XMM6-XMM15)
// are restored; the stub's own old SP is restored; the stack is reusable
// across multiple enters; the guard is not entered; the public entry validates
// its StackDesc. On win64 the callback verifies the three host TEB stack
// fields (GS:[0x08]/[0x10]/[0x1478]) match the arena stack, the old host TEB
// values are restored after return, and validation failures write no TEB. A
// large-frame callback exercises the arena stack.
//
// NOT tested/implemented here: guest entry/ABI, OS threads/thread entry,
// ThreadControl, TLS/FLS services or PTD, exception/longjmp crossing the
// switch, guard-fault handling/signals, or 05 S1 completion. No game/save/
// corpus data is used.

#include "memory/arena.h"
#include "threads/host_stack_switch.h"
#include "threads/host_teb_win64.h"
#include "threads/stack_desc.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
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
using age::engine::mem::PageInfo;
using age::engine::mem::PageState;
using age::engine::mem::Prot;
using age::engine::mem::RegionKind;
using age::engine::mem::StackRegion;
using age::engine::mem::StackRequest;
using age::engine::threads::HostStackBounds;
using age::engine::threads::HostStackEntry;
using age::engine::threads::HostStackSwitch;
using age::engine::threads::HostStackSwitchResult;
using age::engine::threads::HostStackSwitchStatus;
using age::engine::threads::HostTebStackFields;
using age::engine::threads::StackDesc;
using age::engine::threads::kHostStackSwitchSupported;
using age::engine::threads::makeHostStackBounds;
using age::engine::threads::makeStackDesc;
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
using age::engine::threads::readHostTebStackFields;
#endif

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

std::uintptr_t read_sp() noexcept {
#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
    std::uintptr_t sp = 0;
    __asm__ __volatile__("mov %0, sp" : "=r"(sp));
    return sp;
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    // Return-address slot address: stable under optimization and in the arena
    // stack range when called from the switched callback. Its phase is 8 mod
    // 16 at a Win64 function entry (the raw helper asserts RSP%16==8 and the
    // 32-byte shadow separately).
    return reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
#else
    return 0;
#endif
}

// Expected stack pointer phase for the platform. arm64 reads SP directly
// (16-byte aligned); win64 read_sp() is the entry return-address slot
// (RSP%16==8 at entry).
bool sp_phase_ok(std::uintptr_t sp) noexcept {
#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
    return (sp % 16u) == 0u;
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    return (sp % 16u) == 8u;
#else
    (void)sp;
    return false;
#endif
}

std::uintptr_t host_usable_low(const StackDesc& stack) noexcept {
    return stack.host_base + static_cast<std::uintptr_t>(stack.guard_bytes);
}

bool host_in_usable(const StackDesc& stack, std::uintptr_t host_address) {
    return host_address >= host_usable_low(stack) &&
           host_address <= stack.host_top;
}

std::uintptr_t guest_of_host(const StackDesc& stack,
                             std::uintptr_t host_address) {
    // host_base is host(region_low), so guest = region_low + (host - host_base).
    return static_cast<std::uintptr_t>(stack.region_low) +
           (host_address - stack.host_base);
}

struct SwitchState {
    const StackDesc* stack = nullptr;
    std::uintptr_t expected = 0;
    std::uintptr_t observed_sp = 0;
    std::uintptr_t observed_guest_sp = 0;
    std::uintptr_t local_address = 0;
    std::uintptr_t arg_received = 0;
    std::uint32_t calls = 0;
    bool sp_in_host_usable = false;
    bool sp_in_guest_usable = false;
    bool sp_aligned_16 = false;
    bool local_in_host_usable = false;
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    HostTebStackFields observed_host_teb{};
    bool host_teb_matches = false;
#endif
};

void record_observation(SwitchState* state, std::uintptr_t sp,
                        std::uintptr_t local_address) {
    const StackDesc& stack = *state->stack;
    state->observed_sp = sp;
    state->observed_guest_sp = guest_of_host(stack, sp);
    state->local_address = local_address;
    state->sp_in_host_usable = host_in_usable(stack, sp);
    state->sp_in_guest_usable =
        state->observed_guest_sp >= stack.usable_low &&
        state->observed_guest_sp <= stack.top;
    state->sp_aligned_16 = sp_phase_ok(sp);
    state->local_in_host_usable = host_in_usable(stack, local_address);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    state->observed_host_teb = readHostTebStackFields();
    state->host_teb_matches =
        state->observed_host_teb.stack_base == stack.host_top &&
        state->observed_host_teb.stack_limit == host_usable_low(stack) &&
        state->observed_host_teb.deallocation_stack == stack.host_base;
#endif
    ++state->calls;
}

std::uintptr_t basic_callback(void* arg) {
    auto* state = static_cast<SwitchState*>(arg);
    const std::uintptr_t sp = read_sp();
    volatile std::uint64_t local = 0x5a5a5a5aULL;
    (void)local;
    state->arg_received = reinterpret_cast<std::uintptr_t>(arg);
    record_observation(state, sp,
                       reinterpret_cast<std::uintptr_t>(&local));
    return state->expected;
}

__attribute__((noinline)) std::uintptr_t large_callback(void* arg) {
    auto* state = static_cast<SwitchState*>(arg);
    volatile std::uint8_t buffer[64 * 1024];
    for (std::size_t i = 0; i < sizeof(buffer); i += 4096) {
        buffer[i] = static_cast<std::uint8_t>(i / 4096);
    }
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < sizeof(buffer); i += 4096) {
        sum += buffer[i];
    }
    (void)sum;
    const std::uintptr_t sp = read_sp();
    state->arg_received = reinterpret_cast<std::uintptr_t>(arg);
    record_observation(state, sp,
                       reinterpret_cast<std::uintptr_t>(&buffer[0]));
    return state->expected;
}

#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
// Raw report filled by host_stack_switch_probe_arm64.S.
struct RawSwitchReport {
    std::uintptr_t result;
    std::uintptr_t sp_before;
    std::uintptr_t sp_after;
    std::uint64_t gpr_mismatch;
    std::uint64_t fpr_mismatch;
};

static_assert(sizeof(std::uintptr_t) == 8, "macOS arm64 uses 64-bit SP");
static_assert(offsetof(RawSwitchReport, result) == 0,
              "raw report layout (result)");
static_assert(offsetof(RawSwitchReport, sp_before) == 8,
              "raw report layout (sp_before)");
static_assert(offsetof(RawSwitchReport, sp_after) == 16,
              "raw report layout (sp_after)");
static_assert(offsetof(RawSwitchReport, gpr_mismatch) == 24,
              "raw report layout (gpr_mismatch)");
static_assert(offsetof(RawSwitchReport, fpr_mismatch) == 32,
              "raw report layout (fpr_mismatch)");

extern "C" int ageTestHostStackSwitchCalleeSaved(RawSwitchReport* report,
                                                 std::uintptr_t new_sp,
                                                 HostStackEntry entry,
                                                 void* arg);
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
// Raw report filled by host_stack_switch_probe_win64.S. The helper calls the
// win64 stub directly (not through HostStackSwitch::enter), with sentinels in
// all Win64 callee-saved GPRs/XMMs, then verifies them and records the entry
// RSP/RBP and the 32-byte shadow write-back.
struct Win64RawSwitchReport {
    std::uintptr_t result;          // +0
    std::uintptr_t sp_before;       // +8
    std::uintptr_t sp_after;        // +16
    std::uint64_t gpr_mismatch;     // +24
    std::uint64_t xmm_mismatch;     // +32
    std::uintptr_t entry_sp;        // +40
    std::uintptr_t entry_rbp;       // +48
    std::uint64_t shadow_ok;        // +56
};

static_assert(sizeof(std::uintptr_t) == 8, "win64 uses 64-bit SP");
static_assert(offsetof(Win64RawSwitchReport, result) == 0,
              "win64 raw report layout (result)");
static_assert(offsetof(Win64RawSwitchReport, sp_before) == 8,
              "win64 raw report layout (sp_before)");
static_assert(offsetof(Win64RawSwitchReport, sp_after) == 16,
              "win64 raw report layout (sp_after)");
static_assert(offsetof(Win64RawSwitchReport, gpr_mismatch) == 24,
              "win64 raw report layout (gpr_mismatch)");
static_assert(offsetof(Win64RawSwitchReport, xmm_mismatch) == 32,
              "win64 raw report layout (xmm_mismatch)");
static_assert(offsetof(Win64RawSwitchReport, entry_sp) == 40,
              "win64 raw report layout (entry_sp)");
static_assert(offsetof(Win64RawSwitchReport, entry_rbp) == 48,
              "win64 raw report layout (entry_rbp)");
static_assert(offsetof(Win64RawSwitchReport, shadow_ok) == 56,
              "win64 raw report layout (shadow_ok)");

struct Win64SwitchRequest {
    std::uintptr_t new_sp;                  // +0
    HostStackEntry entry;                   // +8
    void* arg;                              // +16
    const HostStackBounds* bounds;          // +24
};

static_assert(offsetof(Win64SwitchRequest, new_sp) == 0,
              "win64 switch request layout (new_sp)");
static_assert(offsetof(Win64SwitchRequest, entry) == 8,
              "win64 switch request layout (entry)");
static_assert(offsetof(Win64SwitchRequest, arg) == 16,
              "win64 switch request layout (arg)");
static_assert(offsetof(Win64SwitchRequest, bounds) == 24,
              "win64 switch request layout (bounds)");

extern "C" int ageTestHostStackSwitchWin64(Win64RawSwitchReport* report,
                                           const Win64SwitchRequest* request);
// Assembly entry called by the stub on the arena stack. arg = report pointer.
extern "C" std::uintptr_t ageTestHostStackSwitchWin64Entry(void* arg);
#endif

}  // namespace

int main() {
    std::printf("[switch] platform=%s host_page=%u host_stack_switch_supported=%d\n",
#if defined(__APPLE__) && (defined(__arm64__) || defined(__aarch64__))
                "macOS-arm64",
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
                "win64",
#else
                "other",
#endif
                static_cast<unsigned>(host_page_size()),
                static_cast<int>(kHostStackSwitchSupported));

    if (!kHostStackSwitchSupported) {
        // Explicit unsupported result; no C++ fallback may call the entry.
        StackDesc dummy{};
        SwitchState state{};
        state.stack = &dummy;
        state.expected = 0x1111u;
        const HostStackSwitchResult result =
            HostStackSwitch::enter(dummy, &basic_callback, &state);
        CHECK(result.status == HostStackSwitchStatus::Unsupported);
        CHECK(result.value == 0);
        CHECK(state.calls == 0);
        std::printf("[switch] unsupported status=%d entry_called=%u\n",
                    static_cast<int>(result.status), state.calls);
        if (g_failures != 0) {
            std::fprintf(stderr, "age-engine-05-host-stack-switch: FAIL (%d)\n",
                         g_failures);
            return 1;
        }
        std::printf("age-engine-05-host-stack-switch: PASS (unsupported)\n");
        return 0;
    }

#if AGE_ENGINE_HOST_STACK_SWITCH_SUPPORTED
    CHECK(kHostStackSwitchSupported);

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
    StackRequest request;
    request.guard_bytes = (page > 64 * 1024) ? page : 64 * 1024;
    request.usable_bytes = 512 * 1024;
    request.align = 0x10000;
    StackRegion region;
    const auto reserve = arena.reserveStack(request, &region);
    CHECK(reserve.ok);
    if (!reserve.ok) {
        std::fprintf(stderr, "reserveStack failed\n");
        return 1;
    }

    StackDesc desc;
    CHECK(makeStackDesc(region, &desc));
    CHECK(desc.usable_low != region.base);
    CHECK(desc.usable_low == static_cast<std::uint32_t>(
                               static_cast<std::uint64_t>(region.base) +
                               region.guard_bytes));
    CHECK((desc.top % 16u) == 0);
    CHECK((desc.host_top % 16u) == 0);
    CHECK(desc.host_top - desc.host_base ==
          static_cast<std::uintptr_t>(desc.guard_bytes) + desc.usable_bytes);
    CHECK(host_usable_low(desc) == desc.host_base + desc.guard_bytes);

    const PageInfo guard_info = arena.page(desc.region_low);
    const PageInfo usable_info = arena.page(desc.usable_low);
    CHECK(guard_info.state == PageState::Reserved);
    CHECK(guard_info.prot == Prot::NoAccess);
    CHECK(guard_info.region == RegionKind::StackGuard);
    CHECK(guard_info.guard);
    CHECK(usable_info.state == PageState::Committed);
    CHECK(usable_info.prot == Prot::ReadWrite);
    CHECK(usable_info.region == RegionKind::Stack);
    CHECK(!usable_info.guard);

    std::printf("[switch] desc region_low=0x%x usable_low=0x%x top=0x%x "
                "guard=0x%x usable=0x%x host_base=0x%llx host_top=0x%llx\n",
                static_cast<unsigned>(desc.region_low),
                static_cast<unsigned>(desc.usable_low),
                static_cast<unsigned>(desc.top),
                static_cast<unsigned>(desc.guard_bytes),
                static_cast<unsigned>(desc.usable_bytes),
                static_cast<unsigned long long>(desc.host_base),
                static_cast<unsigned long long>(desc.host_top));

#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    // Original OS-thread host TEB fields; every normal switch must restore
    // these exact values, and rejected calls must leave them untouched.
    const HostTebStackFields host_teb_before = readHostTebStackFields();
    CHECK(host_teb_before.stack_base != 0);
    CHECK(host_teb_before.stack_limit != 0);
    CHECK(host_teb_before.stack_limit < host_teb_before.stack_base);
    const auto host_teb_restored = [&]() {
        const HostTebStackFields now = readHostTebStackFields();
        return now.stack_base == host_teb_before.stack_base &&
               now.stack_limit == host_teb_before.stack_limit &&
               now.deallocation_stack == host_teb_before.deallocation_stack;
    };
#endif

    // First enter: basic callback, guest-SP range, alignment, return value,
    // outer OS-stack SP preserved, and outer code keeps running afterward.
    SwitchState state{};
    state.stack = &desc;
    state.expected = static_cast<std::uintptr_t>(0x1122334455667788ULL);
    const std::uintptr_t outer_sp_before = read_sp();
    const HostStackSwitchResult first =
        HostStackSwitch::enter(desc, &basic_callback, &state);
    const std::uintptr_t outer_sp_after = read_sp();
    CHECK(first.status == HostStackSwitchStatus::Ok);
    CHECK(first.value == state.expected);
    CHECK(state.calls == 1);
    CHECK(state.arg_received ==
          reinterpret_cast<std::uintptr_t>(&state));
    CHECK(state.sp_in_host_usable);
    CHECK(state.sp_in_guest_usable);
    CHECK(state.sp_aligned_16);
    CHECK(state.local_in_host_usable);
    CHECK(outer_sp_before == outer_sp_after);
    CHECK(sp_phase_ok(read_sp()));
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    CHECK(state.host_teb_matches);
    CHECK(host_teb_restored());
#endif
    std::printf("[switch] basic result=0x%llx status=%d calls=%u "
                "guest_sp=0x%llx guest_sp_in_range=%d aligned16=%d "
                "local_in_stack=%d outer_sp_restored=%d\n",
                static_cast<unsigned long long>(first.value),
                static_cast<int>(first.status),
                static_cast<unsigned>(state.calls),
                static_cast<unsigned long long>(state.observed_guest_sp),
                static_cast<int>(state.sp_in_guest_usable),
                static_cast<int>(state.sp_aligned_16),
                static_cast<int>(state.local_in_host_usable),
                static_cast<int>(outer_sp_before == outer_sp_after));
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    std::printf("[switch] host teb base=0x%llx limit=0x%llx dealloc=0x%llx "
                "callback_match=%d restored=%d\n",
                static_cast<unsigned long long>(state.observed_host_teb.stack_base),
                static_cast<unsigned long long>(state.observed_host_teb.stack_limit),
                static_cast<unsigned long long>(
                    state.observed_host_teb.deallocation_stack),
                static_cast<int>(state.host_teb_matches),
                static_cast<int>(host_teb_restored()));
#endif

    // Second and third enters on the same stack: reusable, different values.
    SwitchState state2{};
    state2.stack = &desc;
    state2.expected = static_cast<std::uintptr_t>(0x0f0e0d0c0b0a0908ULL);
    const HostStackSwitchResult second =
        HostStackSwitch::enter(desc, &basic_callback, &state2);
    CHECK(second.status == HostStackSwitchStatus::Ok);
    CHECK(second.value == state2.expected);
    CHECK(state2.calls == 1);
    CHECK(state2.sp_in_guest_usable);
    CHECK(state2.sp_aligned_16);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    CHECK(state2.host_teb_matches);
    CHECK(host_teb_restored());
#endif

    SwitchState state3{};
    state3.stack = &desc;
    state3.expected = static_cast<std::uintptr_t>(0x55667788aabbccddULL);
    const HostStackSwitchResult third =
        HostStackSwitch::enter(desc, &large_callback, &state3);
    CHECK(third.status == HostStackSwitchStatus::Ok);
    CHECK(third.value == state3.expected);
    CHECK(state3.calls == 1);
    CHECK(state3.sp_in_host_usable);
    CHECK(state3.sp_in_guest_usable);
    CHECK(state3.sp_aligned_16);
    CHECK(state3.local_in_host_usable);
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    CHECK(state3.host_teb_matches);
    CHECK(host_teb_restored());
#endif
    const std::uintptr_t large_guest_local =
        guest_of_host(desc, state3.local_address);
    CHECK(large_guest_local >= desc.usable_low);
    CHECK(large_guest_local <= desc.top);
    CHECK(state3.local_address >= host_usable_low(desc));
    CHECK(state3.local_address < desc.host_top);
    std::printf("[switch] multi large result=0x%llx calls=%u "
                "guest_sp=0x%llx local_guest=0x%llx local_in_stack=%d\n",
                static_cast<unsigned long long>(third.value),
                static_cast<unsigned>(state3.calls),
                static_cast<unsigned long long>(state3.observed_guest_sp),
                static_cast<unsigned long long>(large_guest_local),
                static_cast<int>(state3.local_in_host_usable));

    // Guard was never entered: its page state/protection is unchanged and
    // every observed SP/local stayed above usable_low.
    const PageInfo guard_after = arena.page(desc.region_low);
    CHECK(guard_after.state == PageState::Reserved);
    CHECK(guard_after.prot == Prot::NoAccess);
    CHECK(guard_after.region == RegionKind::StackGuard);
    CHECK(guard_after.guard);
    CHECK(state.observed_sp > desc.host_base + desc.guard_bytes);
    CHECK(state2.observed_sp > desc.host_base + desc.guard_bytes);
    CHECK(state3.observed_sp > desc.host_base + desc.guard_bytes);
    CHECK(state3.local_address > desc.host_base + desc.guard_bytes);
    CHECK(state.observed_guest_sp > desc.usable_low);
    CHECK(state3.local_address > host_usable_low(desc));
    std::printf("[switch] guard state=%d prot=%d guard=%d "
                "min_local_guest=0x%llx\n",
                static_cast<int>(guard_after.state),
                static_cast<int>(guard_after.prot),
                static_cast<int>(guard_after.guard),
                static_cast<unsigned long long>(large_guest_local));

    // Direct stub call with sentinels in the platform callee-saved state:
    // verifies the stub restores all callee-saved state and its own old SP,
    // and propagates the callback return value. The helper itself saves/
    // restores the test caller's own callee-saved state.
#if AGE_ENGINE_HOST_STACK_SWITCH_MACOS_ARM64
    SwitchState raw_state{};
    raw_state.stack = &desc;
    raw_state.expected = static_cast<std::uintptr_t>(0xa5a5a5a55a5a5a5aULL);
    RawSwitchReport report{};
    const int raw_ok = ageTestHostStackSwitchCalleeSaved(
        &report, desc.host_top, &basic_callback, &raw_state);
    CHECK(raw_ok == 1);
    CHECK(report.result == raw_state.expected);
    CHECK(report.sp_before == report.sp_after);
    CHECK(report.gpr_mismatch == 0);
    CHECK(report.fpr_mismatch == 0);
    CHECK(raw_state.calls == 1);
    CHECK(raw_state.sp_in_guest_usable);
    CHECK(raw_state.sp_aligned_16);
    std::printf("[switch] stub result=0x%llx gpr_mask=0x%llx "
                "fpr_mask=0x%llx sp_before=0x%llx sp_after=0x%llx "
                "sp_restored=%d calls=%u\n",
                static_cast<unsigned long long>(report.result),
                static_cast<unsigned long long>(report.gpr_mismatch),
                static_cast<unsigned long long>(report.fpr_mismatch),
                static_cast<unsigned long long>(report.sp_before),
                static_cast<unsigned long long>(report.sp_after),
                static_cast<int>(report.sp_before == report.sp_after),
                static_cast<unsigned>(raw_state.calls));
#elif AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    Win64RawSwitchReport raw_report{};
    Win64SwitchRequest raw_request{};
    raw_request.new_sp = desc.host_top;
    raw_request.entry = &ageTestHostStackSwitchWin64Entry;
    raw_request.arg = &raw_report;
    const HostStackBounds raw_bounds = makeHostStackBounds(desc);
    raw_request.bounds = &raw_bounds;
    const int raw_ok = ageTestHostStackSwitchWin64(&raw_report, &raw_request);
    const std::uintptr_t raw_expected =
        static_cast<std::uintptr_t>(0x1122334455667788ULL);
    CHECK(raw_ok == 1);
    CHECK(raw_report.result == raw_expected);
    CHECK(raw_report.sp_before == raw_report.sp_after);
    CHECK(raw_report.gpr_mismatch == 0);
    CHECK(raw_report.xmm_mismatch == 0);
    CHECK((raw_report.entry_sp % 16u) == 8u);
    CHECK(raw_report.entry_sp == desc.host_top - 40u);
    CHECK(raw_report.entry_rbp == 0);
    CHECK(raw_report.shadow_ok == 1);
    CHECK(host_teb_restored());
    std::printf("[switch] win64 stub result=0x%llx gpr_mask=0x%llx "
                "xmm_mask=0x%llx sp_before=0x%llx sp_after=0x%llx "
                "sp_restored=%d entry_sp=0x%llx entry_rsp_mod16=%llu "
                "entry_rbp=0x%llx shadow_ok=%llu\n",
                static_cast<unsigned long long>(raw_report.result),
                static_cast<unsigned long long>(raw_report.gpr_mismatch),
                static_cast<unsigned long long>(raw_report.xmm_mismatch),
                static_cast<unsigned long long>(raw_report.sp_before),
                static_cast<unsigned long long>(raw_report.sp_after),
                static_cast<int>(raw_report.sp_before == raw_report.sp_after),
                static_cast<unsigned long long>(raw_report.entry_sp),
                static_cast<unsigned long long>(raw_report.entry_sp % 16u),
                static_cast<unsigned long long>(raw_report.entry_rbp),
                static_cast<unsigned long long>(raw_report.shadow_ok));
#endif

    // Public API validation: malformed StackDesc and null entry never run the
    // callback and report explicit statuses.
    SwitchState invalid_state{};
    invalid_state.stack = &desc;
    invalid_state.expected = 1;
    StackDesc bad = desc;
    bad.usable_low = bad.region_low;  // classic A8/P4 mistake
    HostStackSwitchResult result =
        HostStackSwitch::enter(bad, &basic_callback, &invalid_state);
    CHECK(result.status == HostStackSwitchStatus::InvalidStack);
    CHECK(invalid_state.calls == 0);

    bad = desc;
    bad.host_top -= 8;  // host bounds / alignment no longer valid
    result = HostStackSwitch::enter(bad, &basic_callback, &invalid_state);
    CHECK(result.status == HostStackSwitchStatus::InvalidStack);
    CHECK(invalid_state.calls == 0);

    bad = desc;
    bad.top -= 8;  // 16-byte top alignment broken
    result = HostStackSwitch::enter(bad, &basic_callback, &invalid_state);
    CHECK(result.status == HostStackSwitchStatus::InvalidStack);
    CHECK(invalid_state.calls == 0);

    bad = desc;
    bad.region_kind = RegionKind::Heap;
    result = HostStackSwitch::enter(bad, &basic_callback, &invalid_state);
    CHECK(result.status == HostStackSwitchStatus::InvalidStack);
    CHECK(invalid_state.calls == 0);
    const int invalid_stack_status = static_cast<int>(result.status);

    result = HostStackSwitch::enter(desc, nullptr, &invalid_state);
    CHECK(result.status == HostStackSwitchStatus::InvalidEntry);
    CHECK(invalid_state.calls == 0);
    std::printf("[switch] invalid_stack_status=%d invalid_entry_status=%d "
                "entry_calls=%u\n",
                invalid_stack_status,
                static_cast<int>(result.status),
                static_cast<unsigned>(invalid_state.calls));
#if AGE_ENGINE_HOST_STACK_SWITCH_WIN64
    // Validation failures return before the stub: the host TEB is untouched.
    CHECK(host_teb_restored());
#endif

    // Post-switch host code still runs and the arena stack remains usable.
    CHECK(arena.page(desc.usable_low).state == PageState::Committed);
    std::printf("[switch] post-switch host code continued; guard pages untouched\n");

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "age-engine-05-host-stack-switch: FAIL (%d failures)\n",
                     g_failures);
        return 1;
    }
    std::printf("age-engine-05-host-stack-switch: PASS (all design invariants)\n");
    return 0;
#else
    return 1;
#endif
}
