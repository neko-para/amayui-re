// Module 12 V2 real-AGE flag straight-line probe (design 12 §3.1/§3.4.3, §5;
// design 03 §3.8/§3.9; design 04 §3.4).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004D9AA0. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): its OtherAddressTaken root has
// address-taken evidence at .text:0x004D9B85 (push 0x004D9AA0; parent
// evidence: qsort comparator); it is not an Entry/Export and has no direct
// call. module id 1 is a probe-only AGE main-module assignment. The generated
// header/source live under out/gen/v2_flag_compare and are not committed.
//
// Real AGE bytes (body length 27; the listed byte sequence has 27 bytes and
// the actual asset body ends with 5D C3):
//   55 8B EC 8B 45 08 8B 08 8B 55 0C 8B 02 8B 09 39 08 1B D2 F7 DA
//   8D 44 12 FF 5D C3
//   push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
//   mov edx,[ebp+0Ch]; mov eax,[edx]; mov ecx,[ecx]; cmp [eax],ecx;
//   sbb edx,edx; neg edx; lea eax,[edx+edx-1]; pop ebp; ret
// Semantics: 2*(**second < **first)-1, where the first guest stack argument is
// at [ebp+8] and the second at [ebp+0Ch]; u32 return is 1 or 0xFFFFFFFF
// (equal values -> 0xFFFFFFFF). cmp [eax],ecx is a read-only 32-bit memory
// compare defining CF; sbb edx,edx reads CF; neg edx writes flags with no
// later consumer; lea is 32-bit arithmetic (no memory read). Expected values
// are hand-computed from x86 integer semantics, not from the old emulator/AOT
// or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits a real guest page,
// caches the arena base in a local pointer, writes two-level pointer data
// through Arena::host (host test setup only), and calls the generated function
// as lift_fn_1_004d9aa0(base, a0, a1): base is the first host argument (not a
// guest parameter), while a0/a1 stay the guest stack arguments. The generated
// code reads guest memory only through age::engine::mem::rd32(base, ea)
// (src/core/mem_helper.h); it never loads a global base and never uses a host
// pointer in the guest value domain. The probe links age_engine_core for the
// Arena; it does not link age_engine_gen or Zydis. The helper is the unchecked
// minimal 04 S5 increment: no page-state/protection check and no module 07
// fault bridge. Only normal (mapped) reads are exercised. Windows is not run
// here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v2_flag_compare_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;

int g_failures = 0;

void write_u32(mem::Arena* arena, u32 ea, u32 value) {
    std::memcpy(arena->host(ea), &value, sizeof(value));
}

void expect_equal(const char* label, u32 actual, u32 expected) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_flag_compare_probe: %s returned 0x%x, "
                     "expected 0x%x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_flag_compare_probe: %s = 0x%x (expected 0x%x)\n", label,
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
                     "v2_real_flag_compare_probe: Arena::init failed: %s\n",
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
                     "v2_real_flag_compare_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v2_real_flag_compare_probe: commit(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(commit.error));
        return 1;
    }

    // Cache the 04 Arena base locally and pass it as the first host argument
    // of the generated function (not a guest parameter; not reloaded per
    // call). Guest EAs are 32-bit values in the guest domain; the helper
    // converts them with the supplied base at the read site.
    const std::uint8_t* base =
        reinterpret_cast<const std::uint8_t*>(arena.base());

    // Guest memory layout inside the committed page:
    //   0x00100010 -> 0x00100040 (first value cell pointer)
    //   0x00100014 -> 0x00100044 (second value cell pointer)
    //   0x00100040 / 0x00100044 hold the two u32 values for each case.
    // So a0/a1 are guest addresses of cells whose contents are the addresses
    // of the u32 values; **a0 / **a1 are the values themselves.
    const u32 a0 = kGuestPage + 0x10u;
    const u32 a1 = kGuestPage + 0x14u;
    const u32 first_value_ea = kGuestPage + 0x40u;
    const u32 second_value_ea = kGuestPage + 0x44u;
    write_u32(&arena, a0, first_value_ea);
    write_u32(&arena, a1, second_value_ea);

    auto run = [&](const char* label, u32 first, u32 second, u32 expected) {
        write_u32(&arena, first_value_ea, first);
        write_u32(&arena, second_value_ea, second);
        const u32 actual =
            age::engine::generated::lift_fn_1_004d9aa0(base, a0, a1);
        expect_equal(label, actual, expected);
    };

    // Hand-computed normal cases (2*(second < first)-1):
    //   first=5, second=3   -> 3<5 true  -> 2*1-1 = 1
    //   first=3, second=5   -> 5<3 false -> 2*0-1 = 0xFFFFFFFF
    //   first=4, second=4   -> equal     -> 0xFFFFFFFF
    //   first=0, second=0xFFFFFFFF -> false -> 0xFFFFFFFF
    //   first=0xFFFFFFFF, second=0 -> true  -> 1
    //   first=0x80000000, second=0x7FFFFFFF (unsigned) -> true -> 1
    //   first=0x7FFFFFFF, second=0x80000000 -> false -> 0xFFFFFFFF
    run("first=5 second=3", 5u, 3u, 1u);
    run("first=3 second=5", 3u, 5u, 0xFFFFFFFFu);
    run("first=4 second=4", 4u, 4u, 0xFFFFFFFFu);
    run("first=0 second=0xffffffff", 0u, 0xFFFFFFFFu, 0xFFFFFFFFu);
    run("first=0xffffffff second=0", 0xFFFFFFFFu, 0u, 1u);
    run("first=0x80000000 second=0x7fffffff", 0x80000000u, 0x7FFFFFFFu, 1u);
    run("first=0x7fffffff second=0x80000000", 0x7FFFFFFFu, 0x80000000u,
        0xFFFFFFFFu);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_flag_compare_probe: OK (real AGE bytes at EA 0x004d9aa0; "
        "probe-only V2 flag straight-line leaf/root seed; read-only 32-bit "
        "guest memory via age::engine::mem::rd32(base, ea); CF via cmp->sbb; "
        "neg/lea; checked with a real 04 Arena; not product function "
        "discovery)\n");
    return 0;
}
