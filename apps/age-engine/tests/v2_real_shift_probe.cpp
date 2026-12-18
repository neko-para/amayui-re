// Module 12 V2 real-AGE memory+shift probe (design 12 §3.1/§3.4.3, §5; design
// 03 §3.8/§3.9; design 04 §3.4).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004D7190. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): root_kind=OtherAddressTaken is
// only a placeholder and is NOT an address-taken fact. The target is not an
// Entry/Export. The direct call at .text:0x004D7680 is seed/identity evidence
// only. module id 1 is a probe-only AGE main-module assignment. The generated
// header/source live under out/gen/v2_shift and are not committed.
//
// Real AGE bytes (body length 41 = 0x29, range [0x4D7190, 0x4D71B9)):
//   55 8B EC 8B 45 08 8B 08 0F B6 41 11 0F B6 51 10 C1 E0 08 0B C2
//   0F B6 51 0F 0F B6 49 0E C1 E0 08 0B C2 C1 E0 08 0B C1 5D C3
//   push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
//   movzx eax, byte ptr [ecx+11h]; movzx edx, byte ptr [ecx+10h];
//   shl eax,8; or eax,edx; movzx edx, byte ptr [ecx+0Fh];
//   movzx ecx, byte ptr [ecx+0Eh]; shl eax,8; or eax,edx; shl eax,8;
//   or eax,ecx; pop ebp; ret
// Semantics: block = *(u32*)a0; bytes at block offsets 0x0E..0x11 are
// assembled into a 32-bit value with b11 most significant and b0E least
// significant: value = b11<<24 | b10<<16 | b0F<<8 | b0E, returned in EAX.
// Expected values are hand-computed from these x86 integer semantics, not
// from the old emulator/AOT or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits a real guest page,
// caches the arena base in a local pointer, writes two-level pointer data
// (a0 -> block -> bytes) through Arena::host (host test setup only), and calls
// the generated function as lift_fn_1_004d7190(base, a0): base is the first
// host argument (not a guest parameter) and the return type is host u32. The
// generated code reads guest memory only through age::engine::mem::rd32/rd8
// (src/core/mem_helper.h); it never loads a global base and never uses a host
// pointer in the guest value domain. Guest GPRs are function-local u32s and
// the generated code has no guest stack. shl is a 32-bit wrapping shift with
// the imm8 count masked by 0x1F. Flags are facts only and are not
// materialized. The probe links age_engine_core for the Arena; it does not
// link age_engine_gen or Zydis. The helper is the unchecked minimal 04 S5
// increment: no page-state/protection check and no module 07 fault bridge.
// Only normal (mapped) reads are exercised. Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v2_shift_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;
using age::engine::u8;

// The generated host signature is base-first and returns the guest EAX value
// as host u32.
using LiftFn = u32 (*)(const std::uint8_t* base, u32 a0);
static_assert(std::is_same_v<
                  decltype(&age::engine::generated::lift_fn_1_004d7190),
                  LiftFn>,
              "generated V2 shift lift function must be "
              "u32(const std::uint8_t*, u32)");

int g_failures = 0;

void write_u32(mem::Arena* arena, u32 ea, u32 value) {
    std::memcpy(arena->host(ea), &value, sizeof(value));
}

void expect_equal(const char* label, u32 actual, u32 expected) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_shift_probe: %s returned 0x%08x, "
                     "expected 0x%08x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_shift_probe: %s = 0x%08x (expected 0x%08x)\n", label,
            static_cast<unsigned>(actual), static_cast<unsigned>(expected));
    }
}

}  // namespace

int main() {
    mem::Arena arena;
    std::string error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr,
                     "v2_real_shift_probe: Arena::init failed: %s\n",
                     error.c_str());
        return 1;
    }

    constexpr u32 kGuestPage = 0x00100000u;
    mem::ReserveRequest request;
    request.size = mem::kGuestPageSize;
    request.align = mem::kGuestPageSize;
    request.kind = mem::RegionKind::Heap;
    request.fixed = true;
    request.fixedBase = kGuestPage;
    u32 reserved = 0;
    const mem::Result reserve = arena.reserveRegion(request, &reserved);
    if (!reserve.ok || reserved != kGuestPage) {
        std::fprintf(stderr,
                     "v2_real_shift_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v2_real_shift_probe: commit(0x%x) failed (err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(commit.error));
        return 1;
    }

    // Cache the 04 Arena base locally and pass it as the first host argument
    // of the generated function (not a guest parameter; not reloaded per
    // call).
    const std::uint8_t* base =
        reinterpret_cast<const std::uint8_t*>(arena.base());

    // Guest memory layout inside the committed page:
    //   0x00100010 -> 0x00100040 (block pointer)
    //   0x00100040 holds the 32-byte block; the function reads block+0x0E..11.
    const u32 a0 = kGuestPage + 0x10u;
    const u32 block_ea = kGuestPage + 0x40u;
    write_u32(&arena, a0, block_ea);

    auto run = [&](const char* label, const u8 b0e, const u8 b0f,
                   const u8 b10, const u8 b11, u32 expected) {
        // Fill a 32-byte block with 0xEE so bytes outside 0x0E..0x11 are
        // visibly different from the payload; only offsets 0x0E..0x11 may
        // affect the result.
        std::uint8_t block[32];
        std::memset(block, 0xEE, sizeof(block));
        block[0x0E] = b0e;
        block[0x0F] = b0f;
        block[0x10] = b10;
        block[0x11] = b11;
        std::memcpy(arena.host(block_ea), block, sizeof(block));
        const u32 actual =
            age::engine::generated::lift_fn_1_004d7190(base, a0);
        expect_equal(label, actual, expected);
    };

    // Hand-computed normal cases (value = b11<<24 | b10<<16 | b0F<<8 | b0E):
    //   b0E..b11 = 11,22,33,44 -> 0x44332211.
    run("b0E..b11=11,22,33,44", 0x11, 0x22, 0x33, 0x44, 0x44332211u);
    //   b0E..b11 = 00,FF,80,01 -> 0x0180FF00.
    run("b0E..b11=00,FF,80,01", 0x00, 0xFF, 0x80, 0x01, 0x0180FF00u);
    //   all 0x00 -> 0 (no stray byte outside 0x0E..0x11 leaks into the value).
    run("b0E..b11=00..00", 0x00, 0x00, 0x00, 0x00, 0x00000000u);
    //   all 0xFF -> 0xFFFFFFFF.
    run("b0E..b11=FF..FF", 0xFF, 0xFF, 0xFF, 0xFF, 0xFFFFFFFFu);
    //   high byte MSB set, low byte all ones -> 0x800000FF.
    run("b0E..b11=FF,00,00,80", 0xFF, 0x00, 0x00, 0x80, 0x800000FFu);
    //   single low byte -> 0x00000001 (shift chain keeps the low byte).
    run("b0E..b11=01,00,00,00", 0x01, 0x00, 0x00, 0x00, 0x00000001u);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_shift_probe: OK (real AGE bytes at EA 0x004d7190; probe-only "
        "V2 memory+shift straight-line leaf/root seed; EAX -> host u32; "
        "mov/movzx/shl/or; read-only 32/8-bit guest memory via "
        "age::engine::mem::rd32/rd8(base, ea); checked with a real 04 Arena; "
        "not product function discovery)\n");
    return 0;
}
