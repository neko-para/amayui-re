// Probe-only 32-bit unsigned division helper for generated V2 simple-frame
// code (module 03's div lowering).
//
// V2 simple-frame scope is the x86 `div m32` form with EDX=0, i.e. the
// dividend is the 32-bit EAX value and the result is the 32-bit unsigned
// quotient EAX / divisor with the remainder in EDX. The helper deliberately
// takes the dividend and divisor as u32 (the caller has proven EDX == 0) and
// uses unsigned arithmetic only. No host signed division or implicit `/` is
// used to stand in for unsigned/semantics, and the divisor-zero case is an
// explicit trap, never host SIGFPE or C++ UB.
//
// This is a probe-only local termination point. Module 07's fault bridge is
// not implemented yet; when 07 lands, this trap site is the place to route to
// fault_bridge_raise/terminate_guest_fault. Normal inputs (divisor != 0) are
// fully defined here; the quotient always fits in 32 bits because the
// dividend is 32 bits and divisor >= 1.
#pragma once

#include <cstdlib>

#include "age/contracts/types.h"

namespace age::engine::rt {

struct U32DivResult {
    u32 quotient = 0;
    u32 remainder = 0;
};

// Pure, UB-free check/computation. Returns false (and leaves *out untouched)
// when divisor == 0. Used by tests and by div_u32_zero_edx below.
inline bool div_u32_zero_edx_ok(u32 dividend, u32 divisor,
                                U32DivResult* out) noexcept {
    if (divisor == 0) {
        return false;
    }
    const u64 numerator = static_cast<u64>(dividend);
    const u64 denominator = static_cast<u64>(divisor);
    if (out != nullptr) {
        out->quotient = static_cast<u32>(numerator / denominator);
        out->remainder = static_cast<u32>(numerator % denominator);
    }
    return true;
}

// Explicit, visible termination for the divisor-zero case. Probe-only until
// module 07 provides the fault bridge; it is never reached for a normal
// non-zero divisor.
[[noreturn]] inline void div_u32_zero_divisor_trap(u32 divisor) noexcept {
    (void)divisor;
    std::abort();
}

// x86 `div m32` with EDX=0: returns quotient and remainder, or traps when
// divisor == 0.
inline U32DivResult div_u32_zero_edx(u32 dividend, u32 divisor) noexcept {
    U32DivResult result{};
    if (!div_u32_zero_edx_ok(dividend, divisor, &result)) {
        div_u32_zero_divisor_trap(divisor);
    }
    return result;
}

}  // namespace age::engine::rt
