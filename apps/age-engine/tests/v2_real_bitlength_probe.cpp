// Module 12 V2 real-AGE single-ECX frameless CFG probe (fastcall scope)
// (design 12 §3.1/§3.4.3, §5; design 03 §3.6/§3.8/§3.9; design 04 §3.4).
//
// This probe covers the bit-length target 0x4E4810 with `inc r32` support,
// reusing the same probe-only single Register ECX parameter equivalence class
// as the 0x4E2FD0 popcount target.
//
// This is the probe-only single Register ECX parameter equivalence class:
// a single-argument fastcall and a zero-stack thiscall are behavior-equivalent
// and are deliberately not distinguished. It is NOT a general fastcall
// classifier. Corpus research found that most `__fastcall` annotations are
// actually thiscall/single-ECX; the only separate true two-register case is
// 0x4DCD50, which is not implemented by this probe.
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004E4810. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): root_kind=OtherAddressTaken is
// only a placeholder and is NOT an address-taken fact. The target is not an
// Entry/Export. The direct calls at .text:0x004E3054, 0x004E3287, 0x004E5E24,
// 0x004E5E47, 0x004E623E and 0x004E6256 are seed/identity evidence only.
// module id 1 is a probe-only AGE main-module assignment. The generated
// header/source live under out/gen/v2_bitlength and are not committed.
//
// Real AGE bytes (body length 12 = 0x0C, range [0x4E4810,0x4E481C), plain ret
// at 0x4E481B):
//   33 C0 85 C9 74 05 40 D1 E9 75 FB C3
//   xor eax,eax; test ecx,ecx; jz ret;
//   loop: inc eax; shr ecx,1; jnz loop; ret
// Semantics: EAX starts at 0; while ECX != 0 the body increments EAX and
// shifts ECX right by one logically; the early jz returns 0 when ECX starts at
// 0. The return EAX is the bit-length of the 32-bit ECX value (0->0, 1->1,
// 2->2, 3->2, 4->3, 0x80000000->32, 0xFFFFFFFF->32). Expected values below are
// hand-computed from these x86 integer semantics, not from the old emulator/AOT
// or an old .lst oracle.
//
// This probe calls the generated base-first host function as
// lift_fn_1_004e4810(nullptr, a0): base is the first host argument (not a guest
// parameter); the target reads no guest memory, so base is unused and nullptr
// is passed. a0 maps to the single Register ECX parameter (the probe-only
// single-ECX equivalence class; no fastcall-vs-thiscall call-site/method-slot
// classification is claimed); the generated code has no EBP frame/guest stack,
// no global base,
// no memory helper and no host pointer in the guest value domain. Import of the
// target's CFG flags is ZF; the codegen materializes only live flags. The probe
// links only age_engine_contracts plus the generated source (no
// age_engine_gen, Zydis, or core/Arena linkage). Only normal paths are
// exercised; Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <type_traits>

#include "v2_bitlength_leaf.h"

namespace {

using age::engine::u32;

// The generated host signature is base-first with the single Register ECX
// parameter as a0 and the guest EAX value returned as host u32.
using LiftFn = u32 (*)(std::uint8_t* base, u32 a0);
static_assert(std::is_same_v<
                  decltype(&age::engine::generated::lift_fn_1_004e4810),
                  LiftFn>,
              "generated V2 single-ECX lift function must be "
              "u32(std::uint8_t*, u32)");

int g_failures = 0;

void expect_equal(const char* label, u32 a0, u32 expected) {
    const u32 actual =
        age::engine::generated::lift_fn_1_004e4810(nullptr, a0);
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_bitlength_probe: %s a0=0x%08x returned "
                     "0x%08x, expected 0x%08x\n",
                     label, static_cast<unsigned>(a0),
                     static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_bitlength_probe: %s a0=0x%08x -> 0x%08x (expected)\n",
            label, static_cast<unsigned>(a0), static_cast<unsigned>(actual));
    }
}

}  // namespace

int main() {
    // Hand-computed bit-length cases for the 32-bit ECX value.
    expect_equal("zero", 0x00000000u, 0u);
    expect_equal("one", 0x00000001u, 1u);
    expect_equal("two", 0x00000002u, 2u);
    expect_equal("three", 0x00000003u, 2u);
    expect_equal("four", 0x00000004u, 3u);
    expect_equal("0x80000000", 0x80000000u, 32u);
    expect_equal("0xFFFFFFFF", 0xFFFFFFFFu, 32u);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_bitlength_probe: OK (real AGE bytes at EA 0x004e4810; "
        "probe-only V2 single-ECX frameless CFG leaf/root seed; ECX register "
        "parameter -> host a0 (single-ECX equivalence class; single-argument "
        "fastcall and zero-stack thiscall not distinguished; no general "
        "fastcall classification; corpus 0x4DCD50 not implemented); bit-length "
        "loop with inc/shr/ZF; base-first with nullptr base; no guest "
        "memory/stack/EBP/g_base; not product function discovery; Windows "
        "not_run)\n");
    return 0;
}
