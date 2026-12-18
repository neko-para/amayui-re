// Module 12 V2 real-AGE thiscall setter probe (design 12 §3.1/§3.4.3, §5;
// design 03 §3.6/§3.8/§3.9; design 04 §3.4).
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x004D49E0. The target is a probe-only root seed (NOT product function
// discovery, NOT a final root classification): direct call evidence at
// .text:0x4D5061 and .text:0x4D518A (E8 rel32 -> 0x4D49E0) is verified only as
// seed/identity evidence, and root_kind=OtherAddressTaken is a probe-only
// placeholder. The target is not an Entry/Export. module id 1 is a probe-only
// AGE main-module assignment. The generated header/source live under
// out/gen/v2_thiscall and are not committed.
//
// Real AGE bytes (body length 25 = 0x19, range
// [0x4D49E0,0x4D49F9), retn 8 at 0x4D49F6):
//   55 8B EC 8B 45 08 8B 55 0C 89 81 50 01 00 00 89 91 54 01 00 00 5D C2 08 00
//   push ebp; mov ebp,esp; mov eax,[ebp+8]; mov edx,[ebp+0Ch];
//   mov [ecx+150h],eax; mov [ecx+154h],edx; pop ebp; retn 8
// Semantics: this[84]=a0 (offset 0x150), this[85]=a1 (offset 0x154); return
// EAX = a0 (the first stack argument). Guest this is in ECX; there are two I32
// stack parameters and a thiscall cleanup (Callee pop 8 / ret_imm 8). Expected
// values are hand-computed from these x86 integer semantics, not from the old
// emulator/AOT or an old .lst oracle.
//
// This probe initializes the 04 Arena, reserves/commits a real guest page,
// caches the mutable arena base in a local pointer, prepares a guest object
// page through Arena::host (host test setup only), and calls the generated
// function as lift_fn_1_004d49e0(base, this_ptr, a0, a1): base is the first
// host argument (not a guest parameter, and mutable because this target writes
// guest memory); this_ptr is the guest ECX this pointer (the second host
// parameter, NOT a guest stack parameter); a0/a1 are the two guest stack
// parameters received as host parameters. The guest ABI cleanup is
// Callee/ret_imm 8, but it is function table metadata only: the host signature
// receives the this pointer and both guest stack arguments, and no guest stack
// cleanup operation is generated (there is no 05 stack). The generated code
// writes guest memory only through age::engine::mem::wr32
// (src/core/mem_helper.h); it never loads a global base and never uses a host
// pointer in the guest value domain. Guest GPRs are function-local u32s (ECX
// is initialized from this_ptr) and the generated code has no guest stack and
// no guest memory reads. No flags are read or written. The probe links
// age_engine_core for the Arena; it does not link age_engine_gen or Zydis. The
// helper is the unchecked minimal 04 S5 increment: no page-state/protection
// check and no module 07 fault bridge. Only normal (mapped) paths are
// exercised. Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v2_thiscall_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;
using age::engine::u8;

// The generated host signature is base-first with a mutable base, then the
// guest this pointer (ECX), then the two guest stack parameters; it returns the
// guest EAX value as host u32.
using LiftFn = u32 (*)(std::uint8_t* base, u32 this_ptr, u32 a0, u32 a1);
static_assert(std::is_same_v<
                  decltype(&age::engine::generated::lift_fn_1_004d49e0),
                  LiftFn>,
              "generated V2 thiscall lift function must be "
              "u32(std::uint8_t*, u32, u32, u32)");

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

void expect_u32_equal(const char* label, u32 actual, u32 expected) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_thiscall_probe: %s is 0x%08x, expected "
                     "0x%08x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_thiscall_probe: %s is 0x%08x (expected)\n", label,
            static_cast<unsigned>(actual));
    }
}

void expect_field_equal(const char* label, mem::Arena* arena, u32 ea,
                        u32 expected) {
    const u32 actual = read_u32(arena, ea);
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_thiscall_probe: %s u32 at 0x%08x is "
                     "0x%08x, expected 0x%08x\n",
                     label, static_cast<unsigned>(ea),
                     static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v2_real_thiscall_probe: %s u32 at 0x%08x is 0x%08x (expected)\n",
            label, static_cast<unsigned>(ea), static_cast<unsigned>(actual));
    }
}

void expect_byte_equal(const char* label, mem::Arena* arena, u32 ea,
                       u8 expected) {
    const u8 actual = read_u8(arena, ea);
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v2_real_thiscall_probe: %s byte at 0x%08x is "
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
                     "v2_real_thiscall_probe: Arena::init failed: %s\n",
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
                     "v2_real_thiscall_probe: reserveRegion(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v2_real_thiscall_probe: commit(0x%x) failed (err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(commit.error));
        return 1;
    }

    // Cache the 04 Arena mutable base locally and pass it as the first host
    // argument of the generated function (not a guest parameter; not reloaded
    // per call).
    std::uint8_t* base =
        reinterpret_cast<std::uint8_t*>(arena.base());

    // Group 1: an interior guest object starts at this_ptr; this[84]/this[85]
    // (this+0x150/this+0x154) are pre-filled with other values and the whole
    // page is filled with 0xA5. Assert the return is a0 (0x11223344) and both
    // fields become a0/a1, with the surrounding bytes untouched.
    std::memset(arena.host(kGuestPage), 0xA5,
                static_cast<std::size_t>(mem::kGuestPageSize));
    const u32 this_ptr = kGuestPage + 0x300u;
    const u32 a0 = 0x11223344u;
    const u32 a1 = 0x55667788u;
    write_u32(&arena, this_ptr + 0x150u, 0xDEADBEEFu);
    write_u32(&arena, this_ptr + 0x154u, 0xCAFEBABEu);
    const u32 group1 =
        age::engine::generated::lift_fn_1_004d49e0(base, this_ptr, a0, a1);
    expect_u32_equal("group1 return (a0)", group1, a0);
    expect_field_equal("group1 this+0x150", &arena, this_ptr + 0x150u, a0);
    expect_field_equal("group1 this+0x154", &arena, this_ptr + 0x154u, a1);
    expect_byte_equal("group1 before this+0x150", &arena, this_ptr + 0x14Fu,
                      0xA5u);
    expect_byte_equal("group1 after this+0x154", &arena, this_ptr + 0x158u,
                      0xA5u);

    // Group 2: boundary/large values. Place this_ptr so that this+0x154 is
    // the last u32 inside the committed guest page, with a0=0xFFFFFFFF and
    // a1=0x80000000. Assert the full a0 return and both full-width stores,
    // with the before-group guard byte untouched.
    std::memset(arena.host(kGuestPage), 0x5A,
                static_cast<std::size_t>(mem::kGuestPageSize));
    const u32 this_boundary =
        kGuestPage + static_cast<u32>(mem::kGuestPageSize) - 0x158u;
    const u32 a0_boundary = 0xFFFFFFFFu;
    const u32 a1_boundary = 0x80000000u;
    write_u32(&arena, this_boundary + 0x150u, 0x12345678u);
    write_u32(&arena, this_boundary + 0x154u, 0x9ABCDEF0u);
    const u32 group2 = age::engine::generated::lift_fn_1_004d49e0(
        base, this_boundary, a0_boundary, a1_boundary);
    expect_u32_equal("group2-boundary return (a0)", group2, a0_boundary);
    expect_field_equal("group2-boundary this+0x150", &arena,
                       this_boundary + 0x150u, a0_boundary);
    expect_field_equal("group2-boundary this+0x154", &arena,
                       this_boundary + 0x154u, a1_boundary);
    expect_byte_equal("group2-boundary before this+0x150", &arena,
                      this_boundary + 0x14Fu, 0x5Au);

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v2_real_thiscall_probe: OK (real AGE bytes at EA 0x004d49e0; "
        "probe-only V2 thiscall straight-line leaf/root seed; EAX -> host u32 "
        "= a0; this_ptr is guest ECX; two stores via mem::wr32(base, "
        "this+0x150/0x154, a0/a1) with a mutable base; checked with a real 04 "
        "Arena; Callee/ret 8 metadata only, no guest stack; not product "
        "function discovery; Windows not_run)\n");
    return 0;
}
