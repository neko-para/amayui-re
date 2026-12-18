// Module 04 S5 minimal mem helper probe: the probe-only unchecked
// age::engine::mem::rd32 helper and the global arena-base binding.
//
// This checks only the minimal 04 S5 increment used by V2 memory codegen:
// Arena::init -> fixed reserve/commit of guest pages -> set_base ->
// mem::rd32. Expected values are hand-written (x86 little-endian 32-bit
// loads) and come from the Intel SDM and src/core/mem_helper.h, never from
// the old emulator/AOT or a .lst. The helper is intentionally unchecked: this
// probe does not test fault/page-state behavior (module 07 is later).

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

    mem::set_base(reinterpret_cast<std::uint8_t*>(arena.base()));

    // Guest address zero value.
    write_u32(&arena, kLowBase, 0u);
    CHECK(mem::rd32(kLowBase) == 0u);

    // Aligned load.
    write_u32(&arena, kLowBase + 0x10u, 0x11223344u);
    CHECK(mem::rd32(kLowBase + 0x10u) == 0x11223344u);

    // Large (high-bit-set) value.
    write_u32(&arena, kLowBase + 0x20u, 0x89ABCDEFu);
    CHECK(mem::rd32(kLowBase + 0x20u) == 0x89ABCDEFu);

    // Unaligned guest load: the 32-bit little-endian value from bytes
    // 01 02 03 04 is 0x04030201 (memcpy avoids host alignment UB).
    const unsigned char kUnalignedBytes[4] = {0x01, 0x02, 0x03, 0x04};
    write_bytes(&arena, kLowBase + 0x23u, kUnalignedBytes,
                sizeof(kUnalignedBytes));
    CHECK(mem::rd32(kLowBase + 0x23u) == 0x04030201u);

    // Page/region boundary: the last 4 bytes of the low region.
    write_u32(&arena, kLowBase + static_cast<u32>(kLowSize) - 4u,
              0xDEADBEEFu);
    CHECK(mem::rd32(kLowBase + static_cast<u32>(kLowSize) - 4u) ==
          0xDEADBEEFu);

    // Large guest EA boundary: the last 4 bytes below the user limit
    // 0x80000000 (base + zero-extended EA must not truncate/wrap).
    write_u32(&arena, kHighBase + static_cast<u32>(kHighSize) - 4u,
              0xCAFEBABEu);
    CHECK(mem::rd32(kHighBase + static_cast<u32>(kHighSize) - 4u) ==
          0xCAFEBABEu);

    // The helper's host mapping is base + zero-extended guest EA, matching
    // Arena::host for the same EA.
    CHECK(mem::host(kLowBase + 0x10u) == arena.host(kLowBase + 0x10u));
    CHECK(mem::host(kHighBase + static_cast<u32>(kHighSize) - 4u) ==
          arena.host(kHighBase + static_cast<u32>(kHighSize) - 4u));

    std::printf(
        "mem helper probe: %d checks, %d failures (rd32 zero/aligned/unaligned/"
        "large/page+user-limit boundary; base=0x%llx)\n",
        g_checks, g_failures,
        static_cast<unsigned long long>(arena.base()));
    return g_failures == 0 ? 0 : 1;
}
