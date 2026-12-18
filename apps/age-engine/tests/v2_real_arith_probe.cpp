// Module 12 V2 real-AGE probe-only simple-frame leaf probe (design 12
// §3.1/§3.4.3, §5; plan §2.1/§2.3/§3 B1/B2).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004CC2D0. The target is a probe-only seed (NOT product function
// discovery, NOT a final root classification; its root_kind
// OtherAddressTaken is a placeholder and NOT an address-taken fact). module id
// 1 is a probe-only AGE main-module assignment. The generated header/source
// live under out/gen/v2_real and are not committed.
//
// Real AGE bytes (body length 16):
//   55 8B EC 8B 45 08 83 C0 A0 33 D2 F7 75 0C 5D C3
//   push ebp; mov ebp,esp; mov eax,[ebp+8]; add eax,0xFFFFFFA0;
//   xor edx,edx; div [ebp+0Ch]; pop ebp; ret
// Semantics: return (u32(a1) - 0x60) / u32(a2), unsigned 32-bit division with
// EDX=0. Expected values below are hand-computed from the x86 integer
// semantics, not from the old emulator/AOT or an old .lst oracle.
//
// The generated host function has the base-first ABI
// lift_fn_1_004cc2d0(const std::uint8_t* base, u32 a0, u32 a1); this V2
// arithmetic leaf performs no guest memory read, so the probe passes a null
// base (it is not used and is not a guest parameter). The probe links only
// age_engine_contracts (shared include path). The div helper is header-only
// (src/core/div_helper.h is on the include path); it does not link
// age_engine_gen, Zydis, or age_engine_core. The build-time generator
// executable is a separate tool target. Windows is not run here.

#include <cstdio>

#include "v2_real_leaf.h"

int main() {
    using age::engine::u32;
    int failures = 0;
    struct Case {
        u32 a1;
        u32 a2;
        u32 expected;
        const char* note;
    };
    const Case cases[2] = {
        // (0x120 - 0x60) = 0xC0; 0xC0 / 3 = 0x40.
        {0x120u, 3u, 0x40u, "0x120-0x60=0xC0, 0xC0/3=0x40"},
        // (0x100 - 0x60) = 0xA0 = 160; 160 / 7 = 22 = 0x16 remainder 6.
        {0x100u, 7u, 0x16u, "0x100-0x60=0xA0, 0xA0/7=0x16 r6"},
    };
    for (const Case& c : cases) {
        const u32 result =
            age::engine::generated::lift_fn_1_004cc2d0(nullptr, c.a1, c.a2);
        if (result != c.expected) {
            std::fprintf(stderr,
                         "FAIL v2_real_arith_probe: "
                         "lift_fn_1_004cc2d0(nullptr, 0x%x, %u) returned 0x%x, "
                         "expected 0x%x (%s)\n",
                         static_cast<unsigned>(c.a1),
                         static_cast<unsigned>(c.a2),
                         static_cast<unsigned>(result),
                         static_cast<unsigned>(c.expected), c.note);
            ++failures;
        } else {
            std::printf(
                "v2_real_arith_probe: "
                "lift_fn_1_004cc2d0(nullptr, 0x%x, %u)=0x%x "
                "expected=0x%x (%s)\n",
                static_cast<unsigned>(c.a1), static_cast<unsigned>(c.a2),
                static_cast<unsigned>(result),
                static_cast<unsigned>(c.expected), c.note);
        }
    }
    if (failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_arith_probe: OK (real AGE bytes at EA 0x004cc2d0; "
        "probe-only V2 simple-frame leaf/root seed; not product function "
        "discovery)\n");
    return 0;
}
