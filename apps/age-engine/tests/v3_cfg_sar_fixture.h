// Module 03/12 tracked synthetic fixture for the v3-cfg-sar CTest.
//
// R4a-2b2 replacement for the old build-time generated v3_sar_leaf.{h,cpp}
// (which came from the legacy V3 facts/inference/generator chain). Same
// symbol / host-call ABI and the same SAR-ZF semantics; hand-written tracked
// C++ only, no generator/CMake custom-command dependency. The 36-byte guest
// fixture is `cmp eax,ecx; sar eax,31; jz zero; ...; two returns`.
#pragma once

#include "age/contracts/types.h"

namespace age::engine::generated {

u32 lift_fn_65535_70002000(std::uint8_t* base, u32 a0, u32 a1, u32 a2);

}  // namespace age::engine::generated
