// Module 12 V1 real-AGE probe-only leaf probe (design 12 §3.1/§3.4.3, §5;
// plan §2.1/§2.3, §3 B1).
//
// Calls the host function generated at build time from the real AGE PE asset.
// The build-time probe-only selection scans non-executable section raw bytes
// for 4-byte aligned address-taken 32-bit absolute candidates, then selects the lowest EA
// whose real bytes form a V1 straight-line leaf returning EAX=0. This is NOT
// product function discovery and NOT a final root classification. The module
// id 1 used in the generated symbol is a probe-only AGE main-module assignment
// (01 manifest/module-id allocation is not implemented in this slice).
//
// The selected byte range is [0x004d3da0, 0x004d3da3) (real AGE bytes, plain
// ret, EAX=0). The x86 integer-semantics expectation is 0, derived from the
// selected instructions; it is not an old-emulator/AOT oracle. No game,
// saves, or corpus writes are involved. The generated header/source live under
// out/gen/v1_real and are not committed.
//
// The generated host function has the base-first ABI
// lift_fn_1_004d3da0(const std::uint8_t* base); this V1 straight-line leaf
// performs no guest memory read, so the probe passes a null base (unused; not
// a guest parameter). The probe links only age_engine_contracts (for the
// shared include path); it does not link age_engine_gen, Zydis, or
// age_engine_core. The build-time generator executable is a separate tool
// target.

#include <cstdio>

#include "v1_real_leaf.h"

int main() {
    const age::engine::u32 result =
        age::engine::generated::lift_fn_1_004d3da0(nullptr);
    constexpr age::engine::u32 kExpected = 0u;
    if (result != kExpected) {
        std::fprintf(stderr,
                     "FAIL v1_real_leaf_probe: lift_fn_1_004d3da0(base) "
                     "returned %u, expected %u\n",
                     static_cast<unsigned>(result),
                     static_cast<unsigned>(kExpected));
        return 1;
    }
    std::printf(
        "v1_real_leaf_probe: lift_fn_1_004d3da0(base)=%u expected=%u (real AGE "
        "bytes at selected EA 0x004d3da0; probe-only address-taken selection; "
        "not product function discovery)\n",
        static_cast<unsigned>(result), static_cast<unsigned>(kExpected));
    return 0;
}
