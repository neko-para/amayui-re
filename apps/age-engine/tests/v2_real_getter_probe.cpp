// Module 12 V2 real-AGE getter probe (design 12 §3.1/§3.4.3, §5; design 03
// §3.6; design 04 §3.4/§4.6).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004D7090. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): its OtherAddressTaken root_kind
// is a placeholder only; the target has direct-call evidence at
// .text:0x004D7650 (call rel32 -> 0x004D7090) and is NOT address-taken.
// module id 1 is a probe-only AGE main-module assignment. The generated
// header/source live under out/gen/v2_getter and are not committed.
//
// Real AGE bytes (body length 14):
//   55 8B EC 8B 45 08 8B 08 0F B6 41 04 5D C3
//   push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
//   movzx eax, byte ptr [ecx+4]; pop ebp; ret
// Semantics: u32(*(u8*)((*(u32*)a0) + 4)), i.e. the 8-bit byte at block+4,
// zero-extended by movzx; flags are not consumed. Expected values are
// hand-computed from the x86 integer semantics, not from the old emulator/AOT
// or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits real guest pages,
// caches the arena base in a local pointer, writes the two-level pointer data
// through Arena::host (host test setup only), and then calls the generated
// function as lift_fn_1_004d7090(base, a0): the base is the first host
// argument (not a guest parameter). The generated code reads guest memory only
// through age::engine::mem::rd32(base, ea) (the u32 pointer load) and
// age::engine::mem::rd8(base, ea) (the movzx byte load) from
// src/core/mem_helper.h; it never loads a global base. The probe links
// age_engine_core for the Arena; it does not link age_engine_gen or Zydis. The
// helpers are the unchecked minimal 04 S5 increment: no page-state/protection
// check and no module 07 fault bridge. Only normal (mapped) reads are
// exercised. Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v2_getter_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;

int g_failures = 0;

void write_u32(mem::Arena* arena, u32 ea, u32 value) {
    std::memcpy(arena->host(ea), &value, sizeof(value));
}

void write_bytes(mem::Arena* arena, u32 ea, const unsigned char* bytes,
                 std::size_t count) {
    std::memcpy(arena->host(ea), bytes, count);
}

void expect_equal(const char* label, u32 actual, u32 expected) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_getter_probe: %s returned 0x%x, expected "
                     "0x%x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_getter_probe: %s = 0x%x (expected 0x%x)\n", label,
            static_cast<unsigned>(actual), static_cast<unsigned>(expected));
    }
}

}  // namespace

int main() {
    mem::Arena arena;
    std::string error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr, "v2_real_getter_probe: Arena::init failed: %s\n",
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
                     "v2_real_getter_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v2_real_getter_probe: commit(0x%x) failed (err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(commit.error));
        return 1;
    }

    // Cache the 04 Arena base locally and pass it as the first host argument
    // of the generated function (not a guest parameter; not reloaded per
    // call). Guest EAs stay 32-bit guest values; the helpers add them to the
    // supplied base at the read sites.
    const std::uint8_t* base =
        reinterpret_cast<const std::uint8_t*>(arena.base());

    // Case 1: a0 -> [a0] = block; byte at block+4 = 0xAB. The three following
    // bytes are non-zero so a 32-bit load would give 0x01EFCDAB, not 0xAB.
    // This checks the movzx byte width and zero extension.
    const u32 a0_case1 = kGuestPage + 0x10u;
    const u32 block_case1 = kGuestPage + 0x30u;
    write_u32(&arena, a0_case1, block_case1);
    const unsigned char kCase1Bytes[4] = {0xAB, 0xCD, 0xEF, 0x01};
    write_bytes(&arena, block_case1 + 4u, kCase1Bytes, sizeof(kCase1Bytes));

    const u32 result1 =
        age::engine::generated::lift_fn_1_004d7090(base, a0_case1);
    expect_equal("lift_fn_1_004d7090(base, a0_case1)", result1, 0x000000ABu);

    // Case 2 (boundary + high bit): a0 -> [a0] = block where block+4 is the
    // unaligned byte just before the end of the committed 4 KiB page
    // (0x00100FFB). The byte value 0x80 must come back as 0x00000080
    // (zero-extended, not 0xFFFFFF80); the following bytes are 0xAA so a
    // 32-bit load would differ.
    const u32 a0_case2 = kGuestPage + 0x14u;
    const u32 block_case2 = kGuestPage + 0xFF7u;
    write_u32(&arena, a0_case2, block_case2);
    const unsigned char kCase2Bytes[5] = {0x80, 0xAA, 0xAA, 0xAA, 0xAA};
    write_bytes(&arena, block_case2 + 4u, kCase2Bytes, sizeof(kCase2Bytes));

    const u32 result2 =
        age::engine::generated::lift_fn_1_004d7090(base, a0_case2);
    expect_equal("lift_fn_1_004d7090(base, a0_case2)", result2, 0x00000080u);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_getter_probe: OK (real AGE bytes at EA 0x004d7090; "
        "probe-only V2 memory simple-frame leaf/root seed; 1xI32 stack param; "
        "32-bit read via age::engine::mem::rd32(base, ea) and movzx byte "
        "read via age::engine::mem::rd8(base, ea); checked with a real 04 "
        "Arena; not product "
        "function discovery)\n");
    return 0;
}
