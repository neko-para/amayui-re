// Module 12 V2 real-AGE FP probe (design 12 §3.1/§3.4.3, §5; design 03
// §3.10/§3.8/§3.9; design 09 §3.1/§3.2/§8.4 first probe slice).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004D9E30. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): root_kind=OtherAddressTaken is
// only a placeholder and is NOT an address-taken fact. The target is not an
// Entry/Export. The direct calls at .text:0x004DD56D and .text:0x004DD937 are
// seed/identity evidence only. module id 1 is a probe-only AGE main-module
// assignment. The generated header/source live under out/gen/v2_fp and are not
// committed.
//
// Real AGE bytes (body length 24 = 0x18, range [0x4D9E30, 0x4D9E48), final ret
// at 0x4D9E47):
//   55 8B EC 8B 45 08 25 00 00 80 BF 0D 00 00 80 3F 89 45 08 D9 45 08 5D C3
//   push ebp; mov ebp,esp; mov eax,[ebp+8];
//   and eax,0xBF800000; or eax,0x3F800000; mov [ebp+8],eax;
//   fld dword ptr [ebp+8]; pop ebp; ret
// Semantics: x = (a0 & 0xBF800000) | 0x3F800000; the arg-slot write puts x
// into [ebp+8]; x87 fld dword loads that binary32 bit pattern and widens it to
// double/ST0, which is the guest return value. The mask/or preserves a0's sign
// bit and forces exponent = binary32 1.0 with a zero mantissa, so the result is
// +1.0 when bit31 is clear and -1.0 when set. Note that the .c view writes
// `a1 & 0x80000000 | 0x3F800000`, but the real bytes `25 00 00 80 BF` are
// `and eax,0xBF800000`. Expected values below are hand-computed from the real
// x86 bytes, not from the .c mask/old emulator/AOT or an old .lst oracle.
//
// This probe calls the generated base-first host function as
// lift_fn_1_004d9e30(nullptr, a0): base is the first host argument (not a guest
// parameter); the target reads no guest memory, so base is unused and nullptr
// is passed. The return type is host double, mapping the guest ST0/F64 value.
// The generated code has no guest stack, no global base, no mem helper, no 09
// FP helper/fenv/MXCSR/x87 stack model and no 07 fault site. and/or flags are
// facts only and not materialized. The probe links only age_engine_contracts
// plus the generated source (no age_engine_gen, Zydis, or core/Arena linkage).
// Only normal paths are exercised; Windows is not run here.

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <type_traits>

#include "v2_fp_leaf.h"

namespace {

using age::engine::u32;

// The generated host signature is base-first and returns the guest ST0/F64
// value as host double.
using LiftFn = double (*)(const std::uint8_t* base, u32 a0);
static_assert(std::is_same_v<
                  decltype(&age::engine::generated::lift_fn_1_004d9e30),
                  LiftFn>,
              "generated V2 FP lift function must be "
              "double(const std::uint8_t*, u32)");

int g_failures = 0;

void expect_equal(const char* label, u32 a0, double expected,
                  std::uint64_t expected_bits) {
    const double actual =
        age::engine::generated::lift_fn_1_004d9e30(nullptr, a0);
    const std::uint64_t actual_bits = std::bit_cast<std::uint64_t>(actual);
    if (actual != expected || actual_bits != expected_bits ||
        std::isnan(actual)) {
        std::fprintf(stderr,
                     "FAIL v2_real_fp_probe: %s a0=0x%08x returned "
                     "%.17g (bits 0x%016llx), expected %.17g "
                     "(bits 0x%016llx)\n",
                     label, static_cast<unsigned>(a0), actual,
                     static_cast<unsigned long long>(actual_bits), expected,
                     static_cast<unsigned long long>(expected_bits));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_fp_probe: %s a0=0x%08x -> %.17g (bits 0x%016llx; "
            "expected 0x%016llx)\n",
            label, static_cast<unsigned>(a0), actual,
            static_cast<unsigned long long>(actual_bits),
            static_cast<unsigned long long>(expected_bits));
    }
}

}  // namespace

int main() {
    // Hand-computed normal cases from x = (a0 & 0xBF800000) | 0x3F800000 and
    // x87 fld dword -> double (binary64 bits: +1.0 = 0x3ff0000000000000,
    // -1.0 = 0xbff0000000000000).
    expect_equal("zero sign bit", 0x00000000u, 1.0, 0x3ff0000000000000ull);
    expect_equal("all ones / negative sign", 0xFFFFFFFFu, -1.0,
                 0xbff0000000000000ull);
    expect_equal("one point zero bits", 0x3F800000u, 1.0,
                 0x3ff0000000000000ull);
    expect_equal("negative zero bits", 0x80000000u, -1.0,
                 0xbff0000000000000ull);
    // Additional bit-pattern boundaries: bit30 set still ends up at +-1.0
    // because the real sequence ends with `or eax,0x3F800000`, which forces
    // the binary32 exponent of 1.0.
    expect_equal("bit30 set (positive sign)", 0x40000000u, 1.0,
                 0x3ff0000000000000ull);
    expect_equal("bit30 set (negative sign)", 0xC0000000u, -1.0,
                 0xbff0000000000000ull);
    // NaN/infinity input bit patterns are also reduced by the real and/or mask
    // to a finite +-1.0; the probe therefore never returns a NaN.
    expect_equal("quiet NaN bits (positive sign)", 0x7FC00000u, 1.0,
                 0x3ff0000000000000ull);
    expect_equal("quiet NaN bits (negative sign)", 0xFFC00000u, -1.0,
                 0xbff0000000000000ull);
    expect_equal("positive infinity bits", 0x7F800000u, 1.0,
                 0x3ff0000000000000ull);
    expect_equal("negative infinity bits", 0xFF800000u, -1.0,
                 0xbff0000000000000ull);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_fp_probe: OK (real AGE bytes at EA 0x004d9e30; probe-only V2 "
        "FP leaf/root seed; real mask and 0xBF800000; fld dword -> ST0 -> host "
        "double; base-first with nullptr base; no guest memory/helper/fenv/"
        "07; not product function discovery)\n");
    return 0;
}
