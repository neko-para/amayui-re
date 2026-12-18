// Module 12 V2 real-AGE write/zeroing probe (design 12 §3.1/§3.4.3, §5;
// design 03 §3.6/§3.8/§3.9; design 04 §3.4).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004D88B0. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): root_kind=OtherAddressTaken is
// only a placeholder and is NOT an address-taken fact. The target is not an
// Entry/Export. The direct calls at .text:0x0048CA3D and .text:0x0048D09A are
// seed/identity evidence only. module id 1 is a probe-only AGE main-module
// assignment. The generated header/source live under out/gen/v2_write and are
// not committed.
//
// Real AGE bytes (body length 21 = 0x15, range [0x4D88B0, 0x4D88C5), ret at
// 0x4D88C4):
//   55 8B EC 8B 4D 08 33 C0 89 01 89 41 04 89 41 08 89 41 0C 5D C3
//   push ebp; mov ebp,esp; mov ecx,[ebp+8]; xor eax,eax;
//   mov [ecx],eax; mov [ecx+4],eax; mov [ecx+8],eax; mov [ecx+0C],eax;
//   pop ebp; ret
// Semantics: zero the four u32 values (16 bytes) at guest address a0 and
// return EAX=0 (I32). This is the first real guest memory write leaf. Expected
// values are hand-computed from these x86 integer semantics, not from the old
// emulator/AOT or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits a real guest page,
// caches the mutable arena base in a local pointer, pre-fills guest memory
// with a non-zero pattern through Arena::host (host test setup only), and calls
// the generated function as lift_fn_1_004d88b0(base, a0): base is the first
// host argument (not a guest parameter, and mutable because this target writes
// guest memory) and the return type is host u32. The generated code writes
// guest memory only through age::engine::mem::wr32 (src/core/mem_helper.h); it
// never loads a global base and never uses a host pointer in the guest value
// domain. Guest GPRs are function-local u32s and the generated code has no
// guest stack. Flags written by xor are facts only and are not materialized.
// The probe links age_engine_core for the Arena; it does not link age_engine_gen
// or Zydis. The helper is the unchecked minimal 04 S5 increment: no page-state/
// protection check and no module 07 fault bridge. Only normal (mapped) writes
// are exercised. Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v2_write_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;
using age::engine::u8;

// The generated host signature is base-first with a mutable base and returns
// the guest EAX value as host u32.
using LiftFn = u32 (*)(std::uint8_t* base, u32 a0);
static_assert(std::is_same_v<
                  decltype(&age::engine::generated::lift_fn_1_004d88b0),
                  LiftFn>,
              "generated V2 write lift function must be "
              "u32(std::uint8_t*, u32)");

int g_failures = 0;

u8 read_u8(mem::Arena* arena, u32 ea) {
    u8 value = 0;
    std::memcpy(&value, arena->host(ea), sizeof(value));
    return value;
}

void expect_return_zero(const char* label, u32 actual) {
    if (actual != 0u) {
        std::fprintf(stderr,
                     "FAIL v2_real_write_probe: %s returned 0x%08x, expected "
                     "0x00000000\n",
                     label, static_cast<unsigned>(actual));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_write_probe: %s returned 0x%08x (expected 0x00000000)\n",
            label, static_cast<unsigned>(actual));
    }
}

void expect_zero_bytes(const char* label, mem::Arena* arena, u32 a0) {
    for (u32 i = 0; i < 16; ++i) {
        const u8 actual = read_u8(arena, a0 + i);
        if (actual != 0) {
            std::fprintf(stderr,
                         "FAIL v2_real_write_probe: %s byte[%u] at "
                         "0x%08x is 0x%02x, expected 0x00\n",
                         label, static_cast<unsigned>(i),
                         static_cast<unsigned>(a0 + i),
                         static_cast<unsigned>(actual));
            ++g_failures;
        }
    }
    std::printf(
        "v2_real_write_probe: %s zeroed 16 bytes at 0x%08x\n", label,
        static_cast<unsigned>(a0));
}

void expect_byte(const char* label, mem::Arena* arena, u32 ea, u8 expected) {
    const u8 actual = read_u8(arena, ea);
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_write_probe: %s guard byte at 0x%08x is "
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
                     "v2_real_write_probe: Arena::init failed: %s\n",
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
                     "v2_real_write_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v2_real_write_probe: commit(0x%x) failed (err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(commit.error));
        return 1;
    }

    // Cache the 04 Arena mutable base locally and pass it as the first host
    // argument of the generated function (not a guest parameter; not reloaded
    // per call).
    std::uint8_t* base =
        reinterpret_cast<std::uint8_t*>(arena.base());

    // Group 1: pre-fill the whole committed page with a non-zero pattern, then
    // call a0 = page + 0x10. Assert the return is 0, a0..a0+15 are all zero,
    // and the bytes immediately before/after the 16-byte target are untouched.
    std::memset(arena.host(kGuestPage), 0xA5,
                static_cast<std::size_t>(mem::kGuestPageSize));
    const u32 a0 = kGuestPage + 0x10u;
    const u32 group1 =
        age::engine::generated::lift_fn_1_004d88b0(base, a0);
    expect_return_zero("group1", group1);
    expect_zero_bytes("group1", &arena, a0);
    expect_byte("group1", &arena, a0 - 1u, 0xA5u);
    expect_byte("group1", &arena, a0 + 16u, 0xA5u);

    // Group 2: re-fill with a different non-zero pattern and place a0 at the
    // last 16 bytes of the committed guest page. The 16-byte store fits exactly
    // to the page end and must not cross it; the byte before a0 and the byte
    // at the page start stay untouched.
    std::memset(arena.host(kGuestPage), 0x5A,
                static_cast<std::size_t>(mem::kGuestPageSize));
    const u32 a0_boundary =
        kGuestPage + static_cast<u32>(mem::kGuestPageSize) - 16u;
    const u32 group2 =
        age::engine::generated::lift_fn_1_004d88b0(base, a0_boundary);
    expect_return_zero("group2-boundary", group2);
    expect_zero_bytes("group2-boundary", &arena, a0_boundary);
    expect_byte("group2-boundary", &arena, a0_boundary - 1u, 0x5Au);
    expect_byte("group2-boundary", &arena, kGuestPage, 0x5Au);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_write_probe: OK (real AGE bytes at EA 0x004d88b0; probe-only "
        "V2 write/zeroing straight-line leaf/root seed; EAX -> host u32; "
        "mov/xor r,r zeroing; guest stores via age::engine::mem::wr32(base, ea, "
        "value) with a mutable base; checked with a real 04 Arena; not product "
        "function discovery; Windows not_run)\n");
    return 0;
}
