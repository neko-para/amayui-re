// Module 03/12 synthetic V3 CFG SAR-ZF probe: compiles/links the generated
// fixture source and executes it. SYNTHETIC fixture; not AGE.EXE; unrelated
// to any real AGE function; no real AGE bytes/pin/function discovery.
//
// The fixture is `cmp eax,ecx; sar eax,31; jz zero; mov eax,1; ...; ret`
// with two returns. SAR count 31 writes CF and ZF; ZF = (result == 0).
// Therefore x in [0, 0x7FFFFFFF] -> 0 and x >= 0x80000000 -> 1. The cmp is
// deliberately overwritten by SAR: (x=5, ecx=6) and (x=0x80000000,
// ecx=0x80000000) would expose a missing/wrong SAR ZF definition.
// The generated function has the base-first host ABI
// lift_fn_65535_70002000(const std::uint8_t* base, u32 a0, u32 a1, u32 a2);
// this fixture performs no guest memory read, so the base is passed as
// nullptr (unused; not a guest parameter).
#include <cstdint>
#include <cstdio>

#include "v3_sar_leaf.h"

namespace {

int g_failures = 0;

void expect_equal(const char* label, std::uint32_t actual,
                  std::uint32_t expected) {
    if (actual != expected) {
        std::fprintf(stderr, "FAIL v3_cfg_sar_probe: %s returned 0x%x, "
                             "expected 0x%x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf("v3_cfg_sar_probe: %s = 0x%x (expected 0x%x)\n", label,
                    static_cast<unsigned>(actual),
                    static_cast<unsigned>(expected));
    }
}

}  // namespace

int main() {
    using age::engine::generated::lift_fn_65535_70002000;
    expect_equal("x=5,ecx=6", lift_fn_65535_70002000(nullptr, 5u, 6u, 0u),
                 0u);
    expect_equal("x=0", lift_fn_65535_70002000(nullptr, 0u, 1u, 0u), 0u);
    expect_equal("x=0x7fffffff",
                 lift_fn_65535_70002000(nullptr, 0x7FFFFFFFu, 0u, 0u), 0u);
    expect_equal("x=0x80000000,ecx=same",
                 lift_fn_65535_70002000(nullptr, 0x80000000u, 0x80000000u,
                                       0u),
                 1u);
    expect_equal("x=0xffffffff",
                 lift_fn_65535_70002000(nullptr, 0xFFFFFFFFu, 0u, 0u), 1u);
    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v3_cfg_sar_probe: OK (SYNTHETIC V3 CFG SAR-ZF fixture; not AGE.EXE; "
        "x=5/0 -> 0; x=0x80000000/0xffffffff -> 1; SAR ZF overwrites cmp)\n");
    return 0;
}
