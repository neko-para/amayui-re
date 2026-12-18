// Module 12 V2 real-AGE memory simple-frame probe (design 12
// §3.1/§3.4.3, §5; design 03 §3.6; design 04 §3.4/§4.6).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004E4BD0. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): its OtherAddressTaken root has
// address-taken evidence at .text:0x004E4CAF (push 0x004E4BD0), with the
// callback passed to the call at .text:0x004E4CBE (parent evidence: _qsort).
// module id 1 is a probe-only AGE main-module assignment. The generated
// header/source live under out/gen/v2_mem and are not committed.
//
// Real AGE bytes (body length 21):
//   55 8B EC 8B 45 08 8B 08 8B 55 0C 8B 02 8B 09 2B 08 8B C1 5D C3
//   push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax];
//   mov edx,[ebp+0Ch]; mov eax,[edx]; mov ecx,[ecx]; sub ecx,[eax];
//   mov eax,ecx; pop ebp; ret
// Semantics: u32 (**a1 - **a2); flags are not consumed. Expected values are
// hand-computed from the x86 integer semantics (u32 wrap subtraction), not
// from the old emulator/AOT or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits real guest pages,
// caches the arena base in a local pointer, writes the two-level pointer data
// through Arena::host (host test setup only), and then calls the generated
// function as lift_fn_1_004e4bd0(base, a1, a2): the base is the first host
// argument (not a guest parameter), while a1/a2 stay the guest stack
// arguments. The generated code reads guest memory only through
// age::engine::mem::rd32(base, ea) (src/core/mem_helper.h); it never loads a
// global base and never uses a host pointer in the guest value domain. The
// probe links age_engine_core for the Arena; it does not link age_engine_gen
// or Zydis. The helper is the unchecked minimal 04 S5 increment: no
// page-state/protection check and no module 07 fault bridge. Only normal
// (mapped) reads are exercised. Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v2_mem_leaf.h"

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
                     "FAIL v2_real_memory_probe: %s returned 0x%x, expected "
                     "0x%x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_memory_probe: %s = 0x%x (expected 0x%x)\n", label,
            static_cast<unsigned>(actual), static_cast<unsigned>(expected));
    }
}

}  // namespace

int main() {
    mem::Arena arena;
    std::string error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr, "v2_real_memory_probe: Arena::init failed: %s\n",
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
                     "v2_real_memory_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v2_real_memory_probe: commit(0x%x) failed (err=0x%x)\n",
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
    //   0x00100010 -> 0x00100030 (x1), 0x00100014 -> 0x00100034 (y1)
    //   0x00100018 -> 0x00100038 (x2), 0x0010001C -> 0x0010003C (y2)
    //   0x00100030 = 0x10, 0x00100034 = 0x20
    //   0x00100038 = 0x89ABCDEF, 0x0010003C = 0
    // So a1/a2 are guest addresses of cells whose contents are the addresses
    // of the u32 values; **a1 / **a2 are the values themselves.
    const u32 a1_case1 = kGuestPage + 0x10u;
    const u32 a2_case1 = kGuestPage + 0x14u;
    const u32 a1_case2 = kGuestPage + 0x18u;
    const u32 a2_case2 = kGuestPage + 0x1Cu;
    write_u32(&arena, a1_case1, kGuestPage + 0x30u);
    write_u32(&arena, a2_case1, kGuestPage + 0x34u);
    write_u32(&arena, a1_case2, kGuestPage + 0x38u);
    write_u32(&arena, a2_case2, kGuestPage + 0x3Cu);
    write_u32(&arena, kGuestPage + 0x30u, 0x10u);
    write_u32(&arena, kGuestPage + 0x34u, 0x20u);
    write_u32(&arena, kGuestPage + 0x38u, 0x89ABCDEFu);
    write_u32(&arena, kGuestPage + 0x3Cu, 0x0u);

    const u32 result1 =
        age::engine::generated::lift_fn_1_004e4bd0(base, a1_case1, a2_case1);
    // 0x10 - 0x20 = 0xFFFFFFF0 (u32 wrap / negative result).
    expect_equal("lift_fn_1_004e4bd0(base, a1_case1, a2_case1)", result1,
                 0xFFFFFFF0u);

    const u32 result2 =
        age::engine::generated::lift_fn_1_004e4bd0(base, a1_case2, a2_case2);
    // 0x89ABCDEF - 0 = 0x89ABCDEF (large value minus zero).
    expect_equal("lift_fn_1_004e4bd0(base, a1_case2, a2_case2)", result2,
                 0x89ABCDEFu);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_memory_probe: OK (real AGE bytes at EA 0x004e4bd0; "
        "probe-only V2 memory simple-frame leaf/root seed; general guest "
        "memory reads via age::engine::mem::rd32(base, ea); checked with a real 04 "
        "Arena; not product function discovery)\n");
    return 0;
}
