// Module 05 tracked synthetic fixture for run_on_guest_stack.
//
// This replaces the build-time V1 generated source for the 05 probe only. It
// keeps the same symbol and host-call ABI as the old synthetic V1 leaf
// (mov eax,7; add eax,8; ret) and returns 15 without touching guest memory or
// the guest stack. It is not a product driver, generator, or WinMain path.
#pragma once

#include "age/contracts/types.h"

namespace age::engine::generated {

u32 lift_fn_65535_70001000(std::uint8_t* base);

}  // namespace age::engine::generated
