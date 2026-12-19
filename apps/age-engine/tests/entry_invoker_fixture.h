// 01-S1 EntryInvoker tracked synthetic fixture.
//
// This is a hand-written, tracked test fixture with the same host-call shape as
// a generated guest entry (first parameter is the host arena base, guest
// parameters are u32, return is u32). It is NOT WinMain, NOT the AGE PE entry,
// NOT generated code, NOT a product typed entry adapter, and NOT a CRT/startup
// implementation. Only the 01-S1 probe links it; the product library and
// product executable never do.
#pragma once

#include <cstdint>

#include "age/contracts/types.h"

namespace age::engine::entry_invoker_fixture {

// Guest EA that the probe reserves and commits for the fixture's observable
// guest-memory writes. Test-only; this is not a module/image address.
inline constexpr u32 kGuestWriteEa = 0x00020000u;

// Exact synthetic return value of the no-argument fixture.
inline constexpr u32 kNoArgReturn = 0x13579BDFu;

// Same shape as a generated no-argument entry: base first, returns guest u32.
// It touches no guest memory and ignores base.
u32 tracked_no_arg_entry(std::uint8_t* base);

// Same shape as a generated 3-parameter entry (three u32 guest parameters,
// base first). Writes the exact three parameter values and its return value to
// the probe's guest data page at kGuestWriteEa (offsets 0/4/8/12) and returns
// a test-defined u32. The hole/surplus/ordering that a WinMain-shaped test
// adapter handles never reaches this function. Not WinMain.
u32 tracked_three_arg_entry(std::uint8_t* base,
                            u32 arg0,
                            u32 arg1,
                            u32 arg2);

}  // namespace age::engine::entry_invoker_fixture
