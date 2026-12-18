// Module 12 V2 real-AGE stdcall read/write copy probe (design 12
// §3.1/§3.4.3, §5; design 03 §3.6/§3.8/§3.9; design 04 §3.4).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004D1820. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): root_kind=OtherAddressTaken is
// backed by independently verified data address-taken evidence .data:0x52F318
// (RVA 0x12F318) = dd offset 0x4D1820, but it is still only a probe seed. The
// target is not an Entry/Export. module id 1 is a probe-only AGE main-module
// assignment. The generated header/source live under out/gen/v2_stdcall and are
// not committed.
//
// Real AGE bytes (body length 20 = 0x14, range
// [0x4D1820, 0x4D1834), retn 8 at 0x4D1831):
//   55 8B EC 8B 45 08 8B 48 0C 8B 55 0C 89 0A 33 C0 5D C2 08 00
//   push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax+0Ch];
//   mov edx,[ebp+0Ch]; mov [edx],ecx; xor eax,eax; pop ebp; retn 8
// Semantics: *(u32*)a1 = *(u32*)(a0 + 0x0C), return EAX = 0 (I32). Two I32
// stack parameters and stdcall cleanup (Callee pop 8 / ret_imm 8). Expected
// values are hand-computed from these x86 integer semantics, not from the old
// emulator/AOT or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits a real guest page,
// caches the mutable arena base in a local pointer, prepares guest source and
// destination data through Arena::host (host test setup only), and calls the
// generated function as lift_fn_1_004d1820(base, a0, a1): base is the first
// host argument (not a guest parameter, and mutable because this target writes
// guest memory); a0/a1 are the two guest stack parameters received as host
// parameters. The guest ABI cleanup is Callee/ret_imm 8, but it is function
// table metadata only: the host signature receives both guest arguments and no
// guest stack cleanup operation is generated (there is no 05 stack). The
// generated code reads guest memory only through age::engine::mem::rd32 and
// writes it only through age::engine::mem::wr32 (src/core/mem_helper.h); it
// never loads a global base and never uses a host pointer in the guest value
// domain. Guest GPRs are function-local u32s and the generated code has no
// guest stack. Flags written by xor are facts only and are not materialized.
// The probe links age_engine_core for the Arena; it does not link
// age_engine_gen or Zydis. The helpers are the unchecked minimal 04 S5
// increment: no page-state/protection check and no module 07 fault bridge. Only
// normal (mapped) paths are exercised. Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v2_stdcall_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;
using age::engine::u8;

// The generated host signature is base-first with a mutable base and returns
// the guest EAX value as host u32; both guest stack params are host args.
using LiftFn = u32 (*)(std::uint8_t* base, u32 a0, u32 a1);
static_assert(std::is_same_v<
                  decltype(&age::engine::generated::lift_fn_1_004d1820),
                  LiftFn>,
              "generated V2 stdcall lift function must be "
              "u32(std::uint8_t*, u32, u32)");

int g_failures = 0;

u32 read_u32(mem::Arena* arena, u32 ea) {
    u32 value = 0;
    std::memcpy(&value, arena->host(ea), sizeof(value));
    return value;
}

void write_u32(mem::Arena* arena, u32 ea, u32 value) {
    std::memcpy(arena->host(ea), &value, sizeof(value));
}

u8 read_u8(mem::Arena* arena, u32 ea) {
    u8 value = 0;
    std::memcpy(&value, arena->host(ea), sizeof(value));
    return value;
}

void expect_return_zero(const char* label, u32 actual) {
    if (actual != 0u) {
        std::fprintf(stderr,
                     "FAIL v2_real_stdcall_probe: %s returned 0x%08x, expected "
                     "0x00000000\n",
                     label, static_cast<unsigned>(actual));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_stdcall_probe: %s returned 0x%08x (expected 0x00000000)\n",
            label, static_cast<unsigned>(actual));
    }
}

void expect_u32_equal(const char* label, mem::Arena* arena, u32 ea,
                      u32 expected) {
    const u32 actual = read_u32(arena, ea);
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_stdcall_probe: %s u32 at 0x%08x is "
                     "0x%08x, expected 0x%08x\n",
                     label, static_cast<unsigned>(ea),
                     static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_stdcall_probe: %s u32 at 0x%08x is 0x%08x (expected)\n",
            label, static_cast<unsigned>(ea), static_cast<unsigned>(actual));
    }
}

void expect_byte_equal(const char* label, mem::Arena* arena, u32 ea,
                       u8 expected) {
    const u8 actual = read_u8(arena, ea);
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_stdcall_probe: %s byte at 0x%08x is "
                     "0x%02x, expected 0x%02x\n",
                     label, static_cast<unsigned>(ea),
                     static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    }
}

}  // namespace

int main() {
    mem::Arena arena;
    std::string error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr,
                     "v2_real_stdcall_probe: Arena::init failed: %s\n",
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
                     "v2_real_stdcall_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v2_real_stdcall_probe: commit(0x%x) failed (err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(commit.error));
        return 1;
    }

    // Cache the 04 Arena mutable base locally and pass it as the first host
    // argument of the generated function (not a guest parameter; not reloaded
    // per call).
    std::uint8_t* base =
        reinterpret_cast<std::uint8_t*>(arena.base());

    // Group 1: a0 points at a source record whose +0x0C u32 is 0x11223344;
    // a1 points at a destination pre-filled with a different value. Assert the
    // return is 0, the destination u32 becomes 0x11223344, the bytes before and
    // after the destination are untouched, and the source field is unchanged.
    std::memset(arena.host(kGuestPage), 0xA5,
                static_cast<std::size_t>(mem::kGuestPageSize));
    const u32 a0 = kGuestPage + 0x100u;
    const u32 a1 = kGuestPage + 0x200u;
    write_u32(&arena, a0 + 0x0Cu, 0x11223344u);
    write_u32(&arena, a1, 0xDEADBEEFu);
    const u32 group1 = age::engine::generated::lift_fn_1_004d1820(base, a0, a1);
    expect_return_zero("group1", group1);
    expect_u32_equal("group1 destination", &arena, a1, 0x11223344u);
    expect_u32_equal("group1 source unchanged", &arena, a0 + 0x0Cu,
                     0x11223344u);
    expect_byte_equal("group1 source-before", &arena, a0 + 0x0Bu, 0xA5u);
    expect_byte_equal("group1 source-after", &arena, a0 + 0x10u, 0xA5u);
    expect_byte_equal("group1 destination-before", &arena, a1 - 1u, 0xA5u);
    expect_byte_equal("group1 destination-after", &arena, a1 + 4u, 0xA5u);

    // Group 2: boundary/large value. Place a0 so that a0+0x0C is the last u32
    // inside the committed guest page (value 0xFFFFFFFF), with an interior
    // destination pre-filled with 0xA5A5A5A5. Assert the full 32-bit value is
    // copied and the destination neighbours/source are untouched.
    std::memset(arena.host(kGuestPage), 0x5A,
                static_cast<std::size_t>(mem::kGuestPageSize));
    const u32 a0_boundary =
        kGuestPage + static_cast<u32>(mem::kGuestPageSize) - 0x10u;
    const u32 a1_boundary = kGuestPage + 0x400u;
    write_u32(&arena, a0_boundary + 0x0Cu, 0xFFFFFFFFu);
    write_u32(&arena, a1_boundary, 0xA5A5A5A5u);
    const u32 group2 = age::engine::generated::lift_fn_1_004d1820(
        base, a0_boundary, a1_boundary);
    expect_return_zero("group2-boundary", group2);
    expect_u32_equal("group2-boundary destination", &arena, a1_boundary,
                     0xFFFFFFFFu);
    expect_u32_equal("group2-boundary source unchanged", &arena,
                     a0_boundary + 0x0Cu, 0xFFFFFFFFu);
    // The boundary source field is the last u32 of the committed page, so
    // only its before-neighbour guard is inside the mapped page; the
    // source-after guard is checked in group 1.
    expect_byte_equal("group2-boundary source-before", &arena,
                      a0_boundary + 0x0Bu, 0x5Au);
    expect_byte_equal("group2-boundary destination-before", &arena,
                      a1_boundary - 1u, 0x5Au);
    expect_byte_equal("group2-boundary destination-after", &arena,
                      a1_boundary + 4u, 0x5Au);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_stdcall_probe: OK (real AGE bytes at EA 0x004d1820; probe-only "
        "V2 write-read stdcall copy straight-line leaf/root seed; EAX -> host "
        "u32; a1 written from a0+0xC via mem::rd32/mem::wr32 with a mutable "
        "base; checked with a real 04 Arena; Callee/ret 8 metadata only, no "
        "guest stack; not product function discovery; Windows not_run)\n");
    return 0;
}
