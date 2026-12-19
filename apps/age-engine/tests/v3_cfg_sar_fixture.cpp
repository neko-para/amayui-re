// Module 03/12 tracked synthetic fixture for the v3-cfg-sar CTest.
//
// Hand-written equivalent of the old generated V3 CFG SAR-ZF fixture
// (0x70002000, 36 bytes: cmp eax,ecx; sar eax,31; jz zero; mov eax,1; ret;
// xor eax,eax; ret). SAR count 31 sign-fills EAX and writes CF/ZF; only the
// following jz's ZF is consumed, so x in [0, 0x7FFFFFFF] returns 0 and
// x >= 0x80000000 returns 1. The cmp's flags are overwritten by the SAR.
#include "v3_cfg_sar_fixture.h"

namespace age::engine::generated {

u32 lift_fn_65535_70002000(std::uint8_t* base, u32 a0, u32 a1, u32 a2) {
    (void)base;
    (void)a1;
    (void)a2;
    const u32 sign = a0 >> 31;
    const u32 t0 = (sign != 0u) ? (sign | (0xffffffffu << 1)) : sign;
    const bool f_zf = (t0 == 0u);
    if (f_zf) {
        return 0u;
    }
    return 1u;
}

}  // namespace age::engine::generated
