// Module 12 V2 real-AGE I64 probe (design 12 §3.1/§3.4.3, §5; design 03
// §3.8/§3.9; design 04 §3.4).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004D7100. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): root_kind=OtherAddressTaken is
// only a placeholder and is NOT an address-taken fact. The target is not an
// Entry/Export. The direct caller at .text:0x004D7674 consumes both EAX and
// EDX (0x4D767A stores EAX, 0x4D767D stores EDX), so the semantic return is
// I64/EDX:EAX, not the `int` prototype in the .lst/.c view. module id 1 is a
// probe-only AGE main-module assignment. The generated header/source live
// under out/gen/v2_i64 and are not committed.
//
// Real AGE bytes (body length 135 = 0x87; parent text said about 134/0x86,
// but the asset's ret is at 0x4D7186 so the actual body is 135 bytes):
//   55 8B EC 8B 45 08 8B 08 0F B6 41 0D 99 0F A4 C2 08 ...
//   ... 0B C6 0B D7 5F 5E 5D C3
//   push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
//   movzx eax, byte ptr [ecx+0Dh]; cdq; shld edx,eax,8; push esi; ...
//   or eax,esi; or edx,edi; pop edi; pop esi; pop ebp; ret
// Semantics: block = *(u32*)a0; bytes at block offsets 6..13 are assembled
// into a 64-bit value with b13 most significant and b6 least significant:
// value = b13<<56 | b12<<48 | ... | b7<<8 | b6, returned in EDX:EAX.
// Expected values are hand-computed from these x86 integer semantics, not
// from the old emulator/AOT or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits a real guest page,
// caches the arena base in a local pointer, writes two-level pointer data
// (a0 -> block -> bytes) through Arena::host (host test setup only), and calls
// the generated function as lift_fn_1_004d7100(base, a0): base is the first
// host argument (not a guest parameter) and the return type is host u64. The
// generated code reads guest memory only through age::engine::mem::rd32/rd8
// (src/core/mem_helper.h); it never loads a global base and never uses a host
// pointer in the guest value domain. Guest ESI/EDI are function-local save/
// restore values and the generated code has no guest stack. The probe links
// age_engine_core for the Arena; it does not link age_engine_gen or Zydis. The
// helper is the unchecked minimal 04 S5 increment: no page-state/protection
// check and no module 07 fault bridge. Only normal (mapped) reads are
// exercised. Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v2_i64_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;

// The generated host signature is base-first and returns the guest EDX:EAX
// pair as host u64.
using LiftFn = u64 (*)(const std::uint8_t* base, u32 a0);
static_assert(std::is_same_v<
                  decltype(&age::engine::generated::lift_fn_1_004d7100),
                  LiftFn>,
              "generated V2 I64 lift function must be "
              "u64(const std::uint8_t*, u32)");

int g_failures = 0;

void write_u32(mem::Arena* arena, u32 ea, u32 value) {
    std::memcpy(arena->host(ea), &value, sizeof(value));
}

void expect_equal(const char* label, u64 actual, u64 expected) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_i64_probe: %s returned 0x%016llx, "
                     "expected 0x%016llx\n",
                     label, static_cast<unsigned long long>(actual),
                     static_cast<unsigned long long>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_i64_probe: %s = 0x%016llx (expected 0x%016llx)\n", label,
            static_cast<unsigned long long>(actual),
            static_cast<unsigned long long>(expected));
    }
}

}  // namespace

int main() {
    mem::Arena arena;
    std::string error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr,
                     "v2_real_i64_probe: Arena::init failed: %s\n",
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
                     "v2_real_i64_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v2_real_i64_probe: commit(0x%x) failed (err=0x%x)\n",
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
    //   0x00100040 holds the 16-byte block; the function reads block+6..13.
    const u32 a0 = kGuestPage + 0x10u;
    const u32 block_ea = kGuestPage + 0x40u;
    write_u32(&arena, a0, block_ea);

    auto run = [&](const char* label, const u8 b6, const u8 b7, const u8 b8,
                   const u8 b9, const u8 b10, const u8 b11, const u8 b12,
                   const u8 b13, u64 expected) {
        // Fill the whole 16-byte block with 0xEE so bytes outside 6..13 are
        // visibly different from the payload; only offsets 6..13 may affect
        // the result.
        std::uint8_t block[16];
        std::memset(block, 0xEE, sizeof(block));
        block[6] = b6;
        block[7] = b7;
        block[8] = b8;
        block[9] = b9;
        block[10] = b10;
        block[11] = b11;
        block[12] = b12;
        block[13] = b13;
        std::memcpy(arena.host(block_ea), block, sizeof(block));
        const u64 actual =
            age::engine::generated::lift_fn_1_004d7100(base, a0);
        expect_equal(label, actual, expected);
    };

    // Hand-computed normal cases:
    //   b6..b13 = 01..08 -> b13..b6 = 08 07 06 05 04 03 02 01
    //     -> 0x0807060504030201
    run("b6..b13=01..08", 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x0807060504030201ull);
    //   b6..b13 = 00 80 FF 00 11 22 33 44
    //     high 32 = b13 b12 b11 b10 = 44 33 22 11
    //     low  32 = b9 b8 b7 b6     = 00 FF 80 00
    //     -> 0x4433221100FF8000
    run("b6..b13=00,80,FF,00,11,22,33,44", 0x00, 0x80, 0xFF, 0x00, 0x11,
        0x22, 0x33, 0x44, 0x4433221100FF8000ull);
    //   all 0xFF -> 0xFFFFFFFFFFFFFFFF (high and low halves both full).
    run("b6..b13=FF..FF", 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFFFFFFFFFFFFFFFFull);
    //   all 0x00 -> 0 (no stray byte outside 6..13 leaks into the value).
    run("b6..b13=00..00", 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x0000000000000000ull);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_i64_probe: OK (real AGE bytes at EA 0x004d7100; probe-only "
        "V2 I64 straight-line leaf/root seed; EDX:EAX -> host u64; "
        "cdq/shl/shld/or; ESI/EDI save/restore; read-only 32/8-bit guest "
        "memory via age::engine::mem::rd32/rd8(base, ea); checked with a real "
        "04 Arena; not product function discovery)\n");
    return 0;
}
