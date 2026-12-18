// P5 real-AGE thiscall string-search probe.
//
// Calls the host function generated at build time from the real AGE function
// at EA 0x00476970 (body [0x476970,0x4769E5), 117 bytes; the two ret 4 sites
// are 0x4769D2 and 0x4769E2). It is a table search over this[1] entries:
// compare a2 with the NUL-terminated string at this[2] + entry->offset and
// return entry->value on a hit, otherwise -1 (0xFFFFFFFF). The target has two
// host-local dword slots [ebp-8]/[ebp-4], EBX/ESI/EDI push/pop, 8-bit DL
// reads, indexed memory [ecx+edi*8+4], CF/ZF/SF/OF branches and two normal
// returns (both ret 4). It has no call, guest memory write, FP/SSE/MMX or EH.
// Expected values below are hand-computed from the x86 integer/string
// semantics, not from an old emulator/AOT/.lst oracle.
//
// Probe-only root seed: module id 1 / owner 1, root_kind OtherAddressTaken is
// a placeholder; thunk 0x4769F0 is byte-checked only as seed evidence. This is
// NOT product function discovery or a final root classification.
//
// This probe initializes the 04 Arena, reserves/commits a real guest page,
// caches the mutable arena base in a local pointer, writes object/table/string
// test data through Arena::host (host test setup only), and calls
// lift_fn_1_00476970(base, this_ptr, a0). base is the first host argument (not
// a guest parameter); this_ptr is the guest ECX this pointer; a0 is the guest
// stack argument (a guest address of the string to compare). The generated
// code reads guest memory only through age::engine::mem::rd8/rd32(base, ea)
// (src/core/mem_helper.h); it never loads a global base. The probe links
// age_engine_core for Arena; it does not link age_engine_gen or Zydis. The
// helpers are the unchecked minimal 04 S5 increment (no page-state/protection
// check, no 07 fault bridge). Only normal (mapped) paths are exercised;
// Windows is not run here.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>

#include "core/mem_helper.h"
#include "memory/arena.h"
#include "v5_thiscall_search_leaf.h"

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;

using LiftFn = u32 (*)(std::uint8_t* base, u32 this_ptr, u32 a0);
static_assert(
    std::is_same_v<decltype(&age::engine::generated::lift_fn_1_00476970),
                   LiftFn>,
    "generated P5 thiscall search function must be "
    "u32(std::uint8_t*, u32, u32)");

int g_failures = 0;

void write_u32(mem::Arena* arena, u32 ea, u32 value) {
    std::memcpy(arena->host(ea), &value, sizeof(value));
}

void write_string(mem::Arena* arena, u32 ea, const char* text) {
    const std::size_t length = std::strlen(text) + 1;
    std::memcpy(arena->host(ea), text, length);
}

void expect_equal(const char* label, u32 actual, u32 expected) {
    if (actual != expected) {
        std::fprintf(stderr,
                     "FAIL v5_real_thiscall_search_probe: %s returned "
                     "0x%08x, expected 0x%08x\n",
                     label, static_cast<unsigned>(actual),
                     static_cast<unsigned>(expected));
        ++g_failures;
    } else {
        std::printf(
            "v5_real_thiscall_search_probe: %s = 0x%08x (expected 0x%08x)\n",
            label, static_cast<unsigned>(actual),
            static_cast<unsigned>(expected));
    }
}

}  // namespace

int main() {
    mem::Arena arena;
    std::string error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr,
                     "v5_real_thiscall_search_probe: Arena::init failed: %s\n",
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
                     "v5_real_thiscall_search_probe: reserveRegion(0x%x) "
                     "failed (err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(reserve.error));
        return 1;
    }
    const mem::Result commit =
        arena.commit(kGuestPage, mem::kGuestPageSize, mem::Prot::ReadWrite);
    if (!commit.ok) {
        std::fprintf(stderr,
                     "v5_real_thiscall_search_probe: commit(0x%x) failed "
                     "(err=0x%x)\n",
                     static_cast<unsigned>(kGuestPage),
                     static_cast<unsigned>(commit.error));
        return 1;
    }

    std::uint8_t* base = reinterpret_cast<std::uint8_t*>(arena.base());

    // Guest object: this[1] = count, this[2] = string base, this[6] = table.
    const u32 object = kGuestPage + 0x100u;
    const u32 table = kGuestPage + 0x200u;
    const u32 strings = kGuestPage + 0x400u;
    const u32 probes = kGuestPage + 0x600u;
    write_u32(&arena, object + 4u, 3u);
    write_u32(&arena, object + 8u, strings);
    write_u32(&arena, object + 0x18u, table);

    // Three 8-byte entries: {u32 offset, u32 value}. The strings live at
    // strings+0x00 ("abc"), strings+0x20 ("de") and strings+0x40 ("").
    write_u32(&arena, table + 0x00u, 0x00u);
    write_u32(&arena, table + 0x04u, 0x11111111u);
    write_u32(&arena, table + 0x08u, 0x20u);
    write_u32(&arena, table + 0x0Cu, 0x22222222u);
    write_u32(&arena, table + 0x10u, 0x40u);
    write_u32(&arena, table + 0x14u, 0x33333333u);
    write_string(&arena, strings + 0x00u, "abc");
    write_string(&arena, strings + 0x20u, "de");
    write_string(&arena, strings + 0x40u, "");

    // Strings passed as a0. Length/prefix boundaries are hand-chosen.
    write_string(&arena, probes + 0x00u, "abc");
    write_string(&arena, probes + 0x10u, "de");
    write_string(&arena, probes + 0x20u, "");
    write_string(&arena, probes + 0x30u, "ab");
    write_string(&arena, probes + 0x40u, "abcd");
    write_string(&arena, probes + 0x50u, "d");
    write_string(&arena, probes + 0x60u, "zz");
    write_string(&arena, probes + 0x70u, "abcx");

    auto call = [&](u32 a0) {
        return age::engine::generated::lift_fn_1_00476970(base, object, a0);
    };

    expect_equal("hit_abc", call(probes + 0x00u), 0x11111111u);
    expect_equal("hit_de", call(probes + 0x10u), 0x22222222u);
    expect_equal("hit_empty", call(probes + 0x20u), 0x33333333u);
    expect_equal("miss_prefix_ab", call(probes + 0x30u), 0xFFFFFFFFu);
    expect_equal("miss_longer_abcd", call(probes + 0x40u), 0xFFFFFFFFu);
    expect_equal("miss_prefix_d", call(probes + 0x50u), 0xFFFFFFFFu);
    expect_equal("miss_zz", call(probes + 0x60u), 0xFFFFFFFFu);
    expect_equal("miss_longer_abcx", call(probes + 0x70u), 0xFFFFFFFFu);

    // Count boundary: 0 and negative counts return -1 before the table walk;
    // smaller positive counts stop before later entries.
    write_u32(&arena, object + 4u, 0u);
    expect_equal("count0_abc", call(probes + 0x00u), 0xFFFFFFFFu);
    write_u32(&arena, object + 4u, 1u);
    expect_equal("count1_abc", call(probes + 0x00u), 0x11111111u);
    expect_equal("count1_de", call(probes + 0x10u), 0xFFFFFFFFu);
    write_u32(&arena, object + 4u, 2u);
    expect_equal("count2_de", call(probes + 0x10u), 0x22222222u);
    expect_equal("count2_empty", call(probes + 0x20u), 0xFFFFFFFFu);
    write_u32(&arena, object + 4u, 3u);
    expect_equal("count3_empty", call(probes + 0x20u), 0x33333333u);
    write_u32(&arena, object + 4u, 0xFFFFFFFFu);
    expect_equal("count_negative_abc", call(probes + 0x00u), 0xFFFFFFFFu);

    if (g_failures != 0) {
        std::fprintf(stderr,
                     "v5_real_thiscall_search_probe: %d failure(s)\n",
                     g_failures);
        return 1;
    }
    std::printf("v5_real_thiscall_search_probe: all checks passed\n");
    return 0;
}
