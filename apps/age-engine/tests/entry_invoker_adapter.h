// 01-S1 tests-only typed entry adapters.
//
// These adapters stand in for the product typed entry adapter owned by
// 03/12-E (EntryCall). They are compiled ONLY into the 01-S1 probe target and
// are never linked into age_engine_core or the product executable. They are
// not WinMain, not a PE entry, and not a generated entry wrapper.
//
// The WinMain-shaped 3-argument test adapter below owns the hole/surplus and
// parameter-order handling itself; the product EntryInvoker only forwards the
// host base and the opaque args pointer. The adapter passes only the three
// real guest parameters to the tracked 3-argument fixture. No guest stack is
// read and no `ret n` cleanup is computed by the product code.
#pragma once

#include <cstdint>

#include "age/contracts/types.h"

namespace age::engine::entry_invoker_test_adapter {

// Host-side observations recorded by the test adapters. The observation
// pointer is owned by the probe and kept alive for the whole call.
struct AdapterObservation {
    u32 calls = 0;
    u32 saw_hinstance = 0;
    u32 saw_hprevinstance = 0;
    u32 saw_lpcmdline = 0;
    u32 saw_nshowcmd = 0;
    u32 saw_surplus = 0;
    std::uintptr_t observed_base = 0;
    std::uintptr_t observed_args = 0;
    std::uintptr_t observed_sp = 0;
};

// Tests-only WinMain-shaped argument block: slot 0 (hInstance), slot 4
// (hPrevInstance hole, ignored), slot 8 (lpCmdLine), slot 12 (nShowCmd), plus
// an in-layout surplus slot at 16 (ignored). The adapter, not 01, maps these
// to the tracked 3-argument fixture. The values are synthetic test data, not
// real WinMain arguments.
struct ThreeArgCall {
    u32 hInstance = 0;
    u32 hPrevInstanceHole = 0;
    u32 lpCmdLine = 0;
    u32 nShowCmd = 0;
    u32 surplus = 0;
    AdapterObservation* observation = nullptr;
};

struct NoArgCall {
    AdapterObservation* observation = nullptr;
};

struct ThrowCall {
    AdapterObservation* observation = nullptr;
};

// Tests-only typed adapters matching EntryCall::invoke's host signature
// (base first, opaque host args, u32 guest return).
u32 three_arg_adapter(std::uint8_t* base, const void* args);
u32 no_arg_adapter(std::uint8_t* base, const void* args);

// Deliberately throws a host C++ exception from inside the switched stack so
// the probe can verify that EntryInvoker contains it and reports
// HostInvariantFailure instead of unwinding across the manual stack switch.
u32 throwing_adapter(std::uint8_t* base, const void* args);

}  // namespace age::engine::entry_invoker_test_adapter
