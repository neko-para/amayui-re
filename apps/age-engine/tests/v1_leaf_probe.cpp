// Module 12 V1 probe-only pipeline probe (design 12 §3.1/§3.4.3, §5;
// plan §2.3, §3 B1).
//
// SYNTHETIC probe fixture; not AGE.EXE; unrelated to any real AGE function;
// no real AGE bytes/pin/function discovery.
// Calls the host function generated at build time from the synthetic PE's
// single Entry leaf function (mov eax,7; add eax,8; ret) and asserts the
// x86 integer-semantics result 7 + 8 = 15. No game, saves, or corpus are
// involved. The generated header/source live under out/gen/v1 and are not
// committed.
//
// The generated host function has the base-first ABI
// lift_fn_65535_70001000(const std::uint8_t* base); this synthetic leaf performs
// no guest memory read, so the probe passes a null base (unused; not a guest
// parameter). The probe links only age_engine_contracts (for the shared
// include path); it does not link age_engine_gen, Zydis, or age_engine_core.
// The build-time generator executable is a separate tool target.

#include <cstdio>

#include "v1_leaf.h"

int main() {
    const age::engine::u32 result =
        age::engine::generated::lift_fn_65535_70001000(nullptr);
    constexpr age::engine::u32 kExpected = 15u;  // 7 + 8, x86 add eax,8
    if (result != kExpected) {
        std::fprintf(stderr,
                     "FAIL v1_leaf_probe: lift_fn_65535_70001000(base) "
                     "returned %u, expected %u\n",
                     static_cast<unsigned>(result),
                     static_cast<unsigned>(kExpected));
        return 1;
    }
    std::printf(
        "v1_leaf_probe: lift_fn_65535_70001000(base)=%u expected=%u "
        "(mov eax,7; add eax,8; ret; base unused)\n",
        static_cast<unsigned>(result), static_cast<unsigned>(kExpected));
    return 0;
}
