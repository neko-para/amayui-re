// Module 04 S5 minimal mem helper probe: the probe-only unchecked
// age::engine::mem::rd8/rd32/wr32 helpers with the base passed as the first
// argument (no global base binding).
//
// This checks only the minimal 04 S5 increment used by V2 memory/write codegen:
// Arena::init -> fixed reserve/commit of guest pages -> cache the mutable
// arena base in a local pointer -> mem::rd8(base, ea)/rd32(base, ea)/
// wr32(base, ea, value). Expected values are hand-written (x86 little-endian
// 8/32-bit loads and 32-bit stores) and come from the Intel SDM and
// src/core/mem_helper.h, never from the old emulator/AOT or a .lst. Read
// helpers keep accepting a const base; the mutable base from Arena converts
// implicitly. The helpers are intentionally unchecked: this probe does not
// test fault/page-state behavior (module 07 is later).

#include "core/mem_helper.h"
#include "memory/arena.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

namespace mem = age::engine::mem;
using age::engine::u32;
using age::engine::u64;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

bool reserve_and_commit(mem::Arena* arena, u32 base, u64 size) {
    mem::ReserveRequest request;
    request.size = size;
    request.align = mem::kGuestPageSize;
    request.kind = mem::RegionKind::Heap;
    request.fixed = true;
    request.fixedBase = base;
    u32 reserved = 0;
    const mem::Result reserve = arena->reserveRegion(request, &reserved);
    if (!reserve.ok || reserved != base) {
        std::fprintf(stderr, "reserveRegion(0x%x, 0x%llx) failed: ok=%d err=0x%x\n",
                     static_cast<unsigned>(base),
                     static_cast<unsigned long long>(size),
                     reserve.ok ? 1 : 0,
                     static_cast<unsigned>(reserve.error));
        return false;
    }
    const mem::Result committed =
        arena->commit(base, size, mem::Prot::ReadWrite);
    if (!committed.ok) {
        std::fprintf(stderr, "commit(0x%x, 0x%llx) failed: ok=%d err=0x%x\n",
                     static_cast<unsigned>(base),
                     static_cast<unsigned long long>(size),
                     committed.ok ? 1 : 0,
                     static_cast<unsigned>(committed.error));
        return false;
    }
    return true;
}

void write_u32(mem::Arena* arena, u32 ea, u32 value) {
    std::memcpy(arena->host(ea), &value, sizeof(value));
}

void write_bytes(mem::Arena* arena, u32 ea, const unsigned char* bytes,
                 std::size_t count) {
    std::memcpy(arena->host(ea), bytes, count);
}

const unsigned char kZeroBytes[1] = {0x00};
const unsigned char kAlignedByte[1] = {0xAB};
const unsigned char kHighBitByte[1] = {0x80};
const unsigned char kLastByte[1] = {0xFF};
const unsigned char kAdjacentBytes[4] = {0x01, 0x02, 0x80, 0x04};

}  // namespace

int main() {
    mem::Arena arena;
    std::string error;
    const mem::Result init = arena.init(mem::ArenaConfig{}, &error);
    if (!init.ok) {
        std::fprintf(stderr, "Arena::init failed: ok=%d err=0x%x %s\n",
                     init.ok ? 1 : 0, static_cast<unsigned>(init.error),
                     error.c_str());
        return 1;
    }
    CHECK(arena.base() != 0);

    // Two committed guest regions: a low 8 KiB region for boundary/alignment
    // checks and a high page ending at the user limit 0x80000000.
    const u32 kLowBase = 0x00100000u;
    const u64 kLowSize = 0x2000u;
    const u32 kHighBase = 0x7FFFF000u;
    const u64 kHighSize = 0x1000u;
    if (!reserve_and_commit(&arena, kLowBase, kLowSize) ||
        !reserve_and_commit(&arena, kHighBase, kHighSize)) {
        return 1;
    }

    // Cache the arena base locally (host pointer, not a guest value) and pass
    // it as the first argument to every helper.
    std::uint8_t* base =
        reinterpret_cast<std::uint8_t*>(arena.base());

    // Guest address zero value.
    write_u32(&arena, kLowBase, 0u);
    CHECK(mem::rd32(base, kLowBase) == 0u);

    // Aligned load.
    write_u32(&arena, kLowBase + 0x10u, 0x11223344u);
    CHECK(mem::rd32(base, kLowBase + 0x10u) == 0x11223344u);

    // Large (high-bit-set) value.
    write_u32(&arena, kLowBase + 0x20u, 0x89ABCDEFu);
    CHECK(mem::rd32(base, kLowBase + 0x20u) == 0x89ABCDEFu);

    // Unaligned guest load: the 32-bit little-endian value from bytes
    // 01 02 03 04 is 0x04030201 (memcpy avoids host alignment UB).
    const unsigned char kUnalignedBytes[4] = {0x01, 0x02, 0x03, 0x04};
    write_bytes(&arena, kLowBase + 0x23u, kUnalignedBytes,
                sizeof(kUnalignedBytes));
    CHECK(mem::rd32(base, kLowBase + 0x23u) == 0x04030201u);

    // Page/region boundary: the last 4 bytes of the low region.
    write_u32(&arena, kLowBase + static_cast<u32>(kLowSize) - 4u,
              0xDEADBEEFu);
    CHECK(mem::rd32(base, kLowBase + static_cast<u32>(kLowSize) - 4u) ==
          0xDEADBEEFu);

    // Large guest EA boundary: the last 4 bytes below the user limit
    // 0x80000000 (base + zero-extended EA must not truncate/wrap).
    write_u32(&arena, kHighBase + static_cast<u32>(kHighSize) - 4u,
              0xCAFEBABEu);
    CHECK(mem::rd32(base, kHighBase + static_cast<u32>(kHighSize) - 4u) ==
          0xCAFEBABEu);

    // rd8: zero byte, aligned byte, high-bit byte and adjacent bytes. The
    // high-bit byte 0x80 must come back as the u8 0x80 (zero-extended, not
    // sign-extended to 0xFFFFFF80).
    write_bytes(&arena, kLowBase + 0x30u, kZeroBytes, sizeof(kZeroBytes));
    CHECK(mem::rd8(base, kLowBase + 0x30u) == 0u);
    write_bytes(&arena, kLowBase + 0x31u, kAlignedByte, sizeof(kAlignedByte));
    CHECK(mem::rd8(base, kLowBase + 0x31u) == 0xABu);
    write_bytes(&arena, kLowBase + 0x32u, kHighBitByte, sizeof(kHighBitByte));
    CHECK(mem::rd8(base, kLowBase + 0x32u) == 0x80u);
    write_bytes(&arena, kLowBase + 0x40u, kAdjacentBytes,
                sizeof(kAdjacentBytes));
    CHECK(mem::rd8(base, kLowBase + 0x40u) == 0x01u);
    CHECK(mem::rd8(base, kLowBase + 0x41u) == 0x02u);
    CHECK(mem::rd8(base, kLowBase + 0x42u) == 0x80u);
    CHECK(mem::rd8(base, kLowBase + 0x43u) == 0x04u);

    // rd8 boundary: the last byte of the low region and the last byte below
    // the user limit 0x80000000.
    write_bytes(&arena, kLowBase + static_cast<u32>(kLowSize) - 1u,
                kLastByte, sizeof(kLastByte));
    CHECK(mem::rd8(base, kLowBase + static_cast<u32>(kLowSize) - 1u) == 0xFFu);
    write_bytes(&arena, kHighBase + static_cast<u32>(kHighSize) - 1u,
                kLastByte, sizeof(kLastByte));
    CHECK(mem::rd8(base, kHighBase + static_cast<u32>(kHighSize) - 1u) == 0xFFu);

    // wr32: aligned/zero/large values, unaligned bytes (memcpy, no host
    // alignment UB) and page/user-limit boundaries. A surrounding guard byte
    // pattern verifies the store writes exactly 4 guest bytes and no more.
    write_u32(&arena, kLowBase + 0x50u, 0xFFFFFFFFu);
    mem::wr32(base, kLowBase + 0x50u, 0u);
    CHECK(mem::rd32(base, kLowBase + 0x50u) == 0u);
    write_u32(&arena, kLowBase + 0x54u, 0x11111111u);
    mem::wr32(base, kLowBase + 0x54u, 0x89ABCDEFu);
    CHECK(mem::rd32(base, kLowBase + 0x54u) == 0x89ABCDEFu);
    // Unaligned store at +0x61 with zero guards on both sides: bytes become
    // 00 | 44 33 22 11 | 00; the guards stay untouched.
    const unsigned char kGuardBytes[8] = {0x00, 0x00, 0x00, 0x00,
                                          0x00, 0x00, 0x00, 0x00};
    write_bytes(&arena, kLowBase + 0x60u, kGuardBytes, sizeof(kGuardBytes));
    mem::wr32(base, kLowBase + 0x61u, 0x11223344u);
    CHECK(mem::rd8(base, kLowBase + 0x60u) == 0x00u);
    CHECK(mem::rd8(base, kLowBase + 0x61u) == 0x44u);
    CHECK(mem::rd8(base, kLowBase + 0x62u) == 0x33u);
    CHECK(mem::rd8(base, kLowBase + 0x63u) == 0x22u);
    CHECK(mem::rd8(base, kLowBase + 0x64u) == 0x11u);
    CHECK(mem::rd8(base, kLowBase + 0x65u) == 0x00u);
    // Page/region boundary: last 4 bytes of the low region and last 4 bytes
    // below the user limit 0x80000000; no write past either end.
    mem::wr32(base, kLowBase + static_cast<u32>(kLowSize) - 4u, 0xDEADBEEFu);
    CHECK(mem::rd32(base, kLowBase + static_cast<u32>(kLowSize) - 4u) ==
          0xDEADBEEFu);
    mem::wr32(base, kHighBase + static_cast<u32>(kHighSize) - 4u,
              0xCAFEBABEu);
    CHECK(mem::rd32(base, kHighBase + static_cast<u32>(kHighSize) - 4u) ==
          0xCAFEBABEu);

    // The helper's host mapping is base + zero-extended guest EA, matching
    // Arena::host for the same EA.
    CHECK(mem::host(base, kLowBase + 0x10u) == arena.host(kLowBase + 0x10u));
    CHECK(mem::host(base, kHighBase + static_cast<u32>(kHighSize) - 4u) ==
          arena.host(kHighBase + static_cast<u32>(kHighSize) - 4u));

    std::printf(
        "mem helper probe: %d checks, %d failures (rd8 zero/aligned/high-bit/"
        "adjacent/page+user-limit boundary; rd32 zero/aligned/unaligned/large/"
        "page+user-limit boundary; wr32 zero/aligned/unaligned/large/page+"
        "user-limit boundary with guard bytes; base-first helper; base=0x%llx)\n",
        g_checks, g_failures,
        static_cast<unsigned long long>(arena.base()));
    return g_failures == 0 ? 0 : 1;
}
