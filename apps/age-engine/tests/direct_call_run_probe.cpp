// Module 03/12 synthetic 03-S2a-2 direct-call probe: compiles/links the
// generated caller+callee source and calls the generated caller.
//
// SYNTHETIC fixture; not AGE.EXE; unrelated to any real AGE function; no real
// AGE bytes/pin/function discovery. Only the normal path is asserted here:
//   lift_fn_1_70001000(nullptr, 10, 3) == 7
//   lift_fn_1_70001000(nullptr, 3, 10) == 0xFFFFFFF9
// The second call catches an argument-order reversal (a0 - a1).
#include <cstdint>
#include <cstdio>

#include "direct_call_leaf.h"

namespace {

int g_failures = 0;

void expect_equal(const char* label, std::uint32_t actual,
                  std::uint32_t expected) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL direct_call_run_probe: %s returned 0x%x, expected "
                     "0x%x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf("direct_call_run_probe: %s = 0x%x (expected 0x%x)\n",
                    label, static_cast<unsigned>(actual),
                    static_cast<unsigned>(expected));
    }
}

}  // namespace

int main() {
    using age::engine::generated::lift_fn_1_70001000;
    expect_equal("a0=10,a1=3", lift_fn_1_70001000(nullptr, 10u, 3u), 7u);
    expect_equal("a0=3,a1=10", lift_fn_1_70001000(nullptr, 3u, 10u),
                 0xFFFFFFF9u);
    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "direct_call_run_probe: OK (SYNTHETIC 03-S2a-2 fixture; not AGE.EXE; "
        "lift_fn_1_70001000(nullptr,10,3)=7; (nullptr,3,10)=0xfffffff9)\n");
    return 0;
}
