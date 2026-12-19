// 01-S1 tests-only typed entry adapters. See entry_invoker_adapter.h for the
// tests-only / non-product / non-WinMain boundary.
#include "entry_invoker_adapter.h"

#include "entry_invoker_fixture.h"

#include <cstdint>

#if defined(_WIN32) && defined(_M_X64)
#include <intrin.h>
#endif

namespace age::engine::entry_invoker_test_adapter {
namespace {

struct TestHostException {};

// Host SP for test observation only (same platform recipe as the 05 probes).
// The value proves the adapter ran on the arena stack and is never a guest
// value or written to guest memory.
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

void record_entry(AdapterObservation* observation,
                  std::uint8_t* base,
                  const void* args) noexcept {
    ++observation->calls;
    observation->observed_base =
        reinterpret_cast<std::uintptr_t>(base);
    observation->observed_args =
        reinterpret_cast<std::uintptr_t>(args);
    observation->observed_sp = current_host_sp();
}

}  // namespace

u32 three_arg_adapter(std::uint8_t* base, const void* args) {
    const auto* call = static_cast<const ThreeArgCall*>(args);
    if (call == nullptr || call->observation == nullptr) return 0;
    record_entry(call->observation, base, args);
    call->observation->saw_hinstance = call->hInstance;
    call->observation->saw_hprevinstance = call->hPrevInstanceHole;
    call->observation->saw_lpcmdline = call->lpCmdLine;
    call->observation->saw_nshowcmd = call->nShowCmd;
    call->observation->saw_surplus = call->surplus;

    // The adapter owns the WinMain-shaped mapping and the exact typed call:
    // hole (offset 4) and surplus (offset 16) are ignored; the three real
    // parameters are forwarded in the fixture's order. No guest stack read and
    // no ret-n cleanup occurs anywhere.
    return age::engine::entry_invoker_fixture::tracked_three_arg_entry(
        base, call->hInstance, call->lpCmdLine, call->nShowCmd);
}

u32 no_arg_adapter(std::uint8_t* base, const void* args) {
    const auto* call = static_cast<const NoArgCall*>(args);
    if (call == nullptr || call->observation == nullptr) return 0;
    record_entry(call->observation, base, args);
    return age::engine::entry_invoker_fixture::tracked_no_arg_entry(base);
}

u32 throwing_adapter(std::uint8_t* base, const void* args) {
    const auto* call = static_cast<const ThrowCall*>(args);
    if (call == nullptr || call->observation == nullptr) return 0;
    record_entry(call->observation, base, args);
    (void)base;
    throw TestHostException{};
}

}  // namespace age::engine::entry_invoker_test_adapter
