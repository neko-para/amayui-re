// Module 12 V3 real-AGE compare CFG probe.
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x00401000 (RVA 0x1000, .text start, body length 118/0x76 bytes):
// length-limited signed comparison; equal -> 0, not equal -> (diff >> 31) | 1
// (1 or -1). It is NOT memcpy and NOT the Entry (Entry RVA 0xEDBDE).
//
// Probe-only root seed (NOT product function discovery, NOT a final root
// classification): the root uses module id/owner 1 (probe-only assignment)
// and root_kind OtherAddressTaken as a placeholder; .text:0x00401584 is a
// direct call E8 77 FA FF FF -> 0x401000 used only as seed evidence, and no
// address-taken fact is claimed. The generated header/source live under
// out/gen/v3_compare and are not committed.
//
// Real AGE bytes (118 bytes):
//   55 8B EC 8B 4D 0C 8B 55 08 56 8B 75 10 57 83 FE 04 72 14
//   8B 02 3B 01 75 12 83 EE 04 83 C1 04 83 C2 04 83 FE 04 73 EC
//   85 F6 74 45 0F B6 02 0F B6 39 2B C7 75 31 83 FE 01 76 36
//   0F B6 42 01 0F B6 79 01 2B C7 75 20 83 FE 02 76 25 0F B6
//   42 02 0F B6 79 02 2B C7 75 0F 83 FE 03 76 14 0F B6 42 03
//   0F B6 49 03 2B C1 C1 F8 1F 5F 83 C8 01 5E 5D C3 5F 33 C0
//   5E 5D C3
//   push ebp; mov ebp,esp; mov ecx,[ebp+0Ch]; mov edx,[ebp+8];
//   push esi; mov esi,[ebp+10h]; push edi; ... two returns at 0x40106F and
//   0x401075. Expected values below are hand-computed from x86 integer
//   semantics (u32 wrap; diff >> 31 with or 1), not from the old
//   emulator/AOT or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits real guest pages,
// caches the arena base in a local pointer, writes test byte arrays through
// Arena::host (host test setup only), and calls
// lift_fn_1_00401000(base, a0, a1, a2): the base is the first host argument
// (not a guest parameter), while a0/a1/a2 stay the three guest stack
// arguments. The generated code reads guest memory only through
// age::engine::mem::rd32(base, ea)/rd8(base, ea) (src/core/mem_helper.h); it
// never loads a global base. The probe links age_engine_core for Arena; it
// does not link age_engine_gen or Zydis. The helper is the unchecked minimal
// 04 S5 increment: no page-state/protection check and no module 07 fault
// bridge. Only normal (mapped) reads are exercised. Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v3_compare_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;

int g_failures = 0;

void write_bytes(mem::Arena* arena, u32 ea,
                 std::initializer_list<std::uint8_t> bytes) {
    std::memcpy(arena->host(ea), bytes.begin(), bytes.size());
}

void expect_equal(const char* label, u32 actual, u32 expected) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v3_real_compare_probe: %s returned 0x%x, expected "
                     "0x%x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v3_real_compare_probe: %s = 0x%x (expected 0x%x)\n", label,
            static_cast<unsigned>(actual), static_cast<unsigned>(expected));
    }
}

}  // namespace

int main() {
    mem::Arena arena;
    std::string error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr, "v3_real_compare_probe: Arena::init failed: %s\n",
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
                     "v3_real_compare_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v3_real_compare_probe: commit(0x%x) failed (err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(commit.error));
        return 1;
    }

    // Cache the 04 Arena base locally and pass it as the first host argument
    // of the generated function (not a guest parameter; not reloaded per
    // call).
    const std::uint8_t* base =
        reinterpret_cast<const std::uint8_t*>(arena.base());

    const u32 a = kGuestPage + 0x100u;
    const u32 b = kGuestPage + 0x140u;
    const u32 large_a = kGuestPage + 0x200u;
    const u32 large_b = kGuestPage + 0x700u;

    // Equal 4 bytes -> 0.
    write_bytes(&arena, a, {0x01, 0x02, 0x03, 0x04});
    write_bytes(&arena, b, {0x01, 0x02, 0x03, 0x04});
    expect_equal("equal4",
                 age::engine::generated::lift_fn_1_00401000(base, a, b, 4),
                 0u);

    // Equal 5 bytes -> 0.
    write_bytes(&arena, a, {0x01, 0x02, 0x03, 0x04, 0x05});
    write_bytes(&arena, b, {0x01, 0x02, 0x03, 0x04, 0x05});
    expect_equal("equal5",
                 age::engine::generated::lift_fn_1_00401000(base, a, b, 5),
                 0u);

    // First byte differs: a[0] < b[0] -> -1 (0xFFFFFFFF), a[0] > b[0] -> 1.
    write_bytes(&arena, a, {0x01, 0x02, 0x03, 0x04});
    write_bytes(&arena, b, {0x02, 0x02, 0x03, 0x04});
    expect_equal("first_byte_less",
                 age::engine::generated::lift_fn_1_00401000(base, a, b, 4),
                 0xFFFFFFFFu);
    write_bytes(&arena, a, {0x02, 0x02, 0x03, 0x04});
    write_bytes(&arena, b, {0x01, 0x02, 0x03, 0x04});
    expect_equal("first_byte_greater",
                 age::engine::generated::lift_fn_1_00401000(base, a, b, 4),
                 1u);

    // Length < 4: compare only the length-limited tail, including the last
    // byte of the shorter range.
    write_bytes(&arena, a, {0x0A, 0x14, 0x1E});
    write_bytes(&arena, b, {0x0A, 0x14, 0x1F});
    expect_equal("len3_last_byte_less",
                 age::engine::generated::lift_fn_1_00401000(base, a, b, 3),
                 0xFFFFFFFFu);
    write_bytes(&arena, a, {0x07, 0x08, 0x63});
    write_bytes(&arena, b, {0x07, 0x08, 0x01});
    expect_equal("len2_ignores_tail",
                 age::engine::generated::lift_fn_1_00401000(base, a, b, 2),
                 0u);

    // Length 5 with the first 4 equal and the 5th byte (index 4) different.
    write_bytes(&arena, a, {0x01, 0x02, 0x03, 0x04, 0x05});
    write_bytes(&arena, b, {0x01, 0x02, 0x03, 0x04, 0x06});
    expect_equal("len5_index4_less",
                 age::engine::generated::lift_fn_1_00401000(base, a, b, 5),
                 0xFFFFFFFFu);

    // Length 0 -> 0 (no byte read).
    expect_equal("len0",
                 age::engine::generated::lift_fn_1_00401000(base, a, b, 0),
                 0u);

    // Large equal arrays (1024 bytes) exercise the 4-byte loop.
    for (u32 i = 0; i < 1024; ++i) {
        const std::uint8_t value = static_cast<std::uint8_t>(i & 0xFFu);
        std::memcpy(arena.host(large_a + i), &value, 1);
        std::memcpy(arena.host(large_b + i), &value, 1);
    }
    expect_equal("large_equal",
                 age::engine::generated::lift_fn_1_00401000(
                     base, large_a, large_b, 1024),
                 0u);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v3_real_compare_probe: OK (real AGE bytes at EA 0x00401000; "
        "probe-only V3 CFG leaf/root seed; 3xI32 stack params, CFG loop and "
        "two returns, callee-saved ESI/EDI save/restore, rd32/rd8 memory "
        "reads; checked with a real 04 Arena; not product function "
        "discovery)\n");
    return 0;
}
