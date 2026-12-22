// L0 runtime guard: executes three real emitted_auto leaf functions from the
// generated partitions through the real age::runtime state (no mocks), plus
// direct FrameScope nesting/readback/restore and udiv32/sdiv32 boundary checks.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "functions.hpp"
#include "runtime/address_layout.h"
#include "runtime/age_engine_generated_runtime.hpp"
#include "runtime/arena_stack.h"
#include "runtime/boot_loader.h"
#include "runtime/frame_scope.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "win32_shims.hpp"

namespace {

using age::runtime::FrameScope;
using age::runtime::MemoryProtection;
using age::runtime::ProcessState;
using age::runtime::ThreadActivation;

int g_failures = 0;

void check(bool condition, const char* label) {
    if (condition) return;
    ++g_failures;
    std::printf("FAIL %s\n", label);
}

void check_arena_base(ProcessState& process) {
    const std::uint8_t* const base = process.memory().base();
    check(base != nullptr, "arena: base is non-null");
    check((reinterpret_cast<std::uintptr_t>(base) & 0xFFFFFFFFull) == 0,
          "arena: base is 4 GiB aligned");
}

std::uint32_t map_zero_page(ProcessState& process, std::uint32_t base) {
    std::vector<std::uint8_t> zeros(4096, 0);
    return process.memory().map_image_section(
        base, zeros.data(), zeros.size(), MemoryProtection::ReadWrite);
}

void put32(ProcessState& process, std::uint32_t address, std::uint32_t value) {
    check(process.memory().wr32(address, value), "put32 write");
}

bool read32_is(ProcessState& process, std::uint32_t address,
               std::uint32_t expected) {
    const auto value = process.memory().rd32(address);
    return value.has_value() && *value == expected;
}

void write_text(ProcessState& process, std::uint32_t base, const char* text) {
    for (std::size_t i = 0; text[i] != '\0'; ++i) {
        check(process.memory().wr8(
                  static_cast<std::uint32_t>(base + i),
                  static_cast<std::uint8_t>(text[i])),
              "write_text byte");
    }
}

bool text_is(ProcessState& process, std::uint32_t base, const char* text) {
    for (std::size_t i = 0; text[i] != '\0'; ++i) {
        const auto value = process.memory().rd8(
            static_cast<std::uint32_t>(base + i));
        if (!value.has_value() ||
            *value != static_cast<std::uint8_t>(text[i])) {
            return false;
        }
    }
    return true;
}

// 0x004015E0: writes a vftable pointer at ECX and zero at ECX+0x1C.
void guard_leaf_4015e0() {
    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t page_a = 0x10000000u;
    const std::uint32_t page_b = 0x10001000u;
    check(map_zero_page(process, page_a) == page_a, "A: map page a");
    check(map_zero_page(process, page_b) == page_b, "A: map page b");
    check(thread->frame_stack_base == 0,
          "A: no frame stack allocation without frame_base");

    const std::uint32_t result_a =
        age::generated::guest_fn_004015E0(page_a);
    check(result_a == page_a, "A: returns ECX");
    check(read32_is(process, page_a, 0x0051D6ECu),
          "A: wrote vftable pointer");
    check(read32_is(process, page_a + 0x1Cu, 0u),
          "A: wrote zero at +0x1C");
    for (const std::uint32_t offset :
         {0x04u, 0x08u, 0x10u, 0x18u, 0x20u}) {
        check(read32_is(process, page_a + offset, 0u),
              "A: other bytes untouched");
    }

    const std::uint32_t result_b =
        age::generated::guest_fn_004015E0(page_b);
    check(result_b == page_b, "A: second call returns ECX");
    check(read32_is(process, page_b, 0x0051D6ECu),
          "A: second call wrote pointer to new page");
    check(read32_is(process, page_b + 0x1Cu, 0u),
          "A: second call wrote zero to new page");
    check(read32_is(process, page_a, 0x0051D6ECu),
          "A: second call left old page intact");
    check(thread->frame_stack_base == 0,
          "A: still no frame stack allocation");
}

// 0x00401000: memcmp-like leaf (rd32/rd8, 4-byte and byte loops).
void guard_leaf_401000() {
    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t page_a = 0x10020000u;
    const std::uint32_t page_b = 0x10021000u;
    check(map_zero_page(process, page_a) == page_a, "B: map page a");
    check(map_zero_page(process, page_b) == page_b, "B: map page b");

    write_text(process, page_a, "hello world");
    write_text(process, page_b, "hello world");
    check(age::generated::guest_fn_00401000(page_a, page_b, 11u) == 0u,
          "B: equal 11 bytes returns 0");
    check(text_is(process, page_a, "hello world") &&
              text_is(process, page_b, "hello world"),
          "B: equal inputs unmodified");

    write_text(process, page_a, "hello world");
    write_text(process, page_b, "hello Xorld");
    check(age::generated::guest_fn_00401000(page_a, page_b, 11u) == 1u,
          "B: positive difference returns 1");
    check(text_is(process, page_a, "hello world") &&
              text_is(process, page_b, "hello Xorld"),
          "B: positive diff inputs unmodified");

    write_text(process, page_a, "hello world");
    write_text(process, page_b, "hello zorld");
    check(age::generated::guest_fn_00401000(page_a, page_b, 11u) ==
              0xFFFFFFFFu,
          "B: negative difference returns -1");
    check(text_is(process, page_a, "hello world") &&
              text_is(process, page_b, "hello zorld"),
          "B: negative diff inputs unmodified");

    // len == 0 must not touch either pointer: pass unmapped addresses.
    check(age::generated::guest_fn_00401000(0xDEAD0000u, 0xDEAD1000u, 0u) ==
              0u,
          "B: len 0 returns 0 without reading memory");

    write_text(process, page_a, "abcX");
    write_text(process, page_b, "abdX");
    check(age::generated::guest_fn_00401000(page_a, page_b, 3u) ==
              0xFFFFFFFFu,
          "B: len 3 byte loop negative difference");
    check(text_is(process, page_a, "abcX") &&
              text_is(process, page_b, "abdX"),
          "B: len 3 inputs unmodified");
    check(thread->frame_stack_base == 0,
          "B: no frame stack allocation without frame_base");
}

// 0x0041A620: sorted 16-byte-record insertion using frame locals.
void guard_leaf_41a620() {
    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t base = 0x10030000u;
    const std::uint32_t key = 0x10031000u;
    check(map_zero_page(process, base) == base, "C: map base page");
    check(map_zero_page(process, key) == key, "C: map key page");
    check(thread->frame_base == 0, "C: frame_base starts at 0");

    const std::uint32_t rec0[4] = {0x11110000u, 0x11110001u, 0x11110002u,
                                   0x11110003u};
    const std::uint32_t rec1[4] = {0xAAAAAAAAu, 0xFFFFFFFFu, 0x11110006u,
                                   0x11110007u};
    const std::uint32_t rec2[4] = {0x11110008u, 0x11110009u, 0x1111000Au,
                                   0x1111000Bu};
    const std::uint32_t rec3[4] = {0x1111000Cu, 0x1111000Du, 0x1111000Eu,
                                   0x1111000Fu};
    const std::uint32_t key_words[4] = {0xAAAAAAAAu, 0x00000001u,
                                        0x12345678u, 0x9ABCDEF0u};
    const std::uint32_t* records[4] = {rec0, rec1, rec2, rec3};
    for (std::size_t r = 0; r < 4; ++r) {
        for (std::size_t i = 0; i < 4; ++i) {
            put32(process, base + static_cast<std::uint32_t>(r * 16 + i * 4),
                  records[r][i]);
        }
    }
    for (std::size_t i = 0; i < 4; ++i) {
        put32(process, key + static_cast<std::uint32_t>(i * 4), key_words[i]);
    }

    const std::uint32_t result =
        age::generated::guest_fn_0041A620(0u, base, 3u, 0u, key);
    check(result == 0x12345678u, "C: returns key[8]");
    // Scheme A promotes this clean function's [ebp-8] / [ebp-4] slots to C++
    // locals, so no guest frame stack is allocated for the call.
    check(thread->frame_stack_base == 0,
          "C: promoted locals need no frame stack");
    check(thread->frame_stack_size == 0,
          "C: no frame stack size without a FrameScope");
    check(thread->frame_base == 0, "C: frame_base restored after return");
    check(thread->frame_cursor == 0,
          "C: frame cursor untouched without a FrameScope");

    for (std::size_t i = 0; i < 4; ++i) {
        check(read32_is(process, base + static_cast<std::uint32_t>(i * 4),
                        rec0[i]),
              "C: rec0 unchanged");
        check(read32_is(process, base + 16u + static_cast<std::uint32_t>(i * 4),
                        key_words[i]),
              "C: rec1 replaced by key");
        check(read32_is(process, base + 32u + static_cast<std::uint32_t>(i * 4),
                        rec2[i]),
              "C: rec2 unchanged");
        check(read32_is(process, base + 48u + static_cast<std::uint32_t>(i * 4),
                        rec1[i]),
              "C: rec3 replaced by old rec1");
        check(read32_is(process, key + static_cast<std::uint32_t>(i * 4),
                        key_words[i]),
              "C: key page unchanged");
    }
    check(thread->frame_base == 0, "C: frame_base still 0");
    check(thread->frame_stack_base == 0 &&
              thread->frame_stack_size == 0 &&
              thread->frame_cursor == 0,
          "C: still no frame stack after return");
}

void guard_frame_scope_direct() {
    {
        ProcessState process;
        check_arena_base(process);
        {
            auto thread = process.create_thread();
            {
                ThreadActivation active(*thread);
                check(thread->frame_stack_base == 0,
                      "direct: frame stack is lazy");
                {
                    FrameScope outer(0x20);
                    check(thread->frame_stack_base != 0,
                          "direct: outer allocates frame stack");
                    check(thread->frame_stack_size == 1024u * 1024u,
                          "direct: default frame stack 1 MiB");
                    const std::uint32_t outer_base =
                        age::generated::rt::frame_base();
                    const std::uint32_t stack_top =
                        thread->frame_stack_base + thread->frame_stack_size;
                    check(outer_base == stack_top,
                          "direct: outer frame_base at stack top");
                    check(thread->frame_cursor == outer_base - 0x20u,
                          "direct: outer advances cursor by 0x20");
                    age::generated::rt::wr32(outer_base + 0xFFFFFFE0u,
                                             0x11111111u);
                    age::generated::rt::wr32(outer_base + 0xFFFFFFF0u,
                                             0x22222222u);
                    {
                        FrameScope inner(0x10);
                        const std::uint32_t inner_base =
                            age::generated::rt::frame_base();
                        check(inner_base == outer_base - 0x20u,
                              "direct: inner frame_base below outer");
                        check(thread->frame_cursor == inner_base - 0x10u,
                              "direct: inner advances cursor by 0x10");
                        age::generated::rt::wr32(inner_base + 0xFFFFFFF0u,
                                                 0x33333333u);
                        check(age::generated::rt::rd32(
                                  inner_base + 0xFFFFFFF0u) == 0x33333333u,
                              "direct: frame local write/readback");
                        check(age::generated::rt::rd32(
                                  outer_base + 0xFFFFFFE0u) == 0x11111111u,
                              "direct: inner write leaves outer low slot");
                        check(age::generated::rt::rd32(
                                  outer_base + 0xFFFFFFF0u) == 0x22222222u,
                              "direct: inner write leaves outer high slot");
                    }
                    check(age::generated::rt::frame_base() == outer_base,
                          "direct: inner destruction restores outer base");
                    check(thread->frame_cursor == outer_base - 0x20u,
                          "direct: inner destruction restores cursor");
                    check(age::generated::rt::rd32(
                              outer_base + 0xFFFFFFE0u) == 0x11111111u,
                          "direct: outer low slot persists after inner pop");
                }
                check(thread->frame_base == 0,
                      "direct: outer destruction restores frame_base 0");
                check(thread->frame_cursor ==
                          thread->frame_stack_base + thread->frame_stack_size,
                      "direct: outer destruction restores cursor");
                const std::uint32_t top = thread->frame_cursor;
                {
                    FrameScope aligned(0x21u);
                    check(age::generated::rt::frame_base() == top,
                          "direct: aligned frame_base at cursor");
                    check(thread->frame_cursor == top - 0x30u,
                          "direct: 0x21 rounds up to 0x30");
                }
                {
                    FrameScope tiny(0x02u);
                    check(thread->frame_cursor == top - 0x10u,
                          "direct: 0x02 rounds up to 0x10");
                }
                {
                    FrameScope zero(0x00u);
                    check(thread->frame_cursor == top - 0x10u,
                          "direct: 0 rounds up to minimum 0x10");
                }
                check(thread->frame_cursor == top,
                      "direct: alignment scopes restore cursor");
            }
            check(thread->frame_stack_base != 0,
                  "direct: ThreadCtx still owns frame stack");
        }
        check(process.memory().stats().regions == 0,
              "direct: ThreadCtx destructor releases frame stack region");
    }
}

// A decommitted 4 KiB guest page that shares a 16 KiB macOS OS page with a
// still-committed neighbor must not disable the neighbor's host protection.
void guard_os_page_granularity() {
    ProcessState process;
    check_arena_base(process);

    const std::uint32_t base = process.memory().virtual_alloc(
        0, 8192, age::runtime::MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(base != 0, "os-page: reserve two guest pages");
    check(process.memory().wr32(base, 0x11112222u),
          "os-page: write first guest page");
    check(process.memory().wr32(base + 4096, 0x33334444u),
          "os-page: write second guest page");

    check(process.memory().virtual_free(
              base, 4096, age::runtime::MemoryArena::FreeMode::Decommit),
          "os-page: decommit first guest page");
    check(!process.memory().rd32(base).has_value(),
          "os-page: decommitted guest page fails checked read");
    check(read32_is(process, base + 4096, 0x33334444u),
          "os-page: neighbor guest page survives partial decommit");

    check(process.memory().virtual_alloc(
              base, 4096, age::runtime::MemoryArena::AllocMode::Commit,
              MemoryProtection::ReadWrite) == base,
          "os-page: recommit first guest page");
    check(read32_is(process, base, 0u),
          "os-page: recommitted guest page is zeroed");
    check(read32_is(process, base + 4096, 0x33334444u),
          "os-page: neighbor still intact after recommit");

    check(process.memory().virtual_free(
              base, 0, age::runtime::MemoryArena::FreeMode::Release),
          "os-page: release reservation");
    check(process.memory().stats().committed_pages == 0,
          "os-page: no committed pages after release");
}

void guard_div32() {
    {
        const auto q = age::generated::rt::udiv32(0u, 100u, 7u);
        check(q.quotient == 14u && q.remainder == 2u,
              "udiv32: 100 / 7");
    }
    {
        const auto q = age::generated::rt::udiv32(1u, 0u, 2u);
        check(q.quotient == 0x80000000u && q.remainder == 0u,
              "udiv32: 64-bit dividend crossing bit 31");
    }
    {
        const auto q =
            age::generated::rt::udiv32(0xFFFFFFFEu, 0u, 0xFFFFFFFFu);
        check(q.quotient == 0xFFFFFFFEu && q.remainder == 0xFFFFFFFEu,
              "udiv32: maximal 64-bit division");
    }
    {
        const auto q =
            age::generated::rt::udiv32(0u, 0xFFFFFFFFu, 0xFFFFFFFFu);
        check(q.quotient == 1u && q.remainder == 0u,
              "udiv32: 0xFFFFFFFF / 0xFFFFFFFF");
    }

    {
        const auto q = age::generated::rt::sdiv32(0u, 100u, 7u);
        check(q.quotient == 14u && q.remainder == 2u,
              "sdiv32: positive / positive");
    }
    {
        const auto q =
            age::generated::rt::sdiv32(0xFFFFFFFFu, 0xFFFFFF9Cu, 7u);
        check(q.quotient == static_cast<std::uint32_t>(-14) &&
                  q.remainder == static_cast<std::uint32_t>(-2),
              "sdiv32: negative dividend keeps negative remainder");
    }
    {
        const auto q =
            age::generated::rt::sdiv32(0u, 100u, 0xFFFFFFF9u);
        check(q.quotient == static_cast<std::uint32_t>(-14) &&
                  q.remainder == 2u,
              "sdiv32: negative divisor keeps dividend sign remainder");
    }
    {
        const auto q =
            age::generated::rt::sdiv32(0xFFFFFFFFu, 0x80000000u, 2u);
        check(q.quotient == 0xC0000000u && q.remainder == 0u,
              "sdiv32: INT32_MIN / 2");
    }
    {
        const auto q =
            age::generated::rt::sdiv32(0xFFFFFFFFu, 0u, 2u);
        check(q.quotient == 0x80000000u && q.remainder == 0u,
              "sdiv32: -2^32 / 2 reaches INT32_MIN");
    }
    {
        const auto q =
            age::generated::rt::sdiv32(0u, 5u, 0xFFFFFFFFu);
        check(q.quotient == static_cast<std::uint32_t>(-5) &&
                  q.remainder == 0u,
              "sdiv32: divide by -1");
    }
    {
        const auto q =
            age::generated::rt::sdiv32(0xFFFFFFFFu, 0x80000000u, 1u);
        check(q.quotient == 0x80000000u && q.remainder == 0u,
              "sdiv32: INT32_MIN / 1");
    }
}

void guard_atomic_helpers() {
    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);
    const std::uint32_t page = 0x10040000u;
    check(map_zero_page(process, page) == page, "atomic: map page");

    put32(process, page, 5u);
    check(age::generated::rt::atomic_xadd32(page, 3u) == 5u,
          "atomic: xadd32 returns the old value");
    check(read32_is(process, page, 8u),
          "atomic: xadd32 stores old + value");

    check(age::generated::rt::atomic_xchg32(page, 0x10u) == 8u,
          "atomic: xchg32 returns the old value");
    check(read32_is(process, page, 0x10u),
          "atomic: xchg32 stores the new value");

    put32(process, page + 4u, 0x20u);
    const auto exchanged =
        age::generated::rt::atomic_cmpxchg32(page + 4u, 0x20u, 0x12345678u);
    check(exchanged.exchanged && exchanged.old_value == 0x20u,
          "atomic: cmpxchg32 success reports old value and exchange");
    check(read32_is(process, page + 4u, 0x12345678u),
          "atomic: cmpxchg32 success stores desired");

    const auto failed =
        age::generated::rt::atomic_cmpxchg32(page + 4u, 0x20u, 0xDEADBEEFu);
    check(!failed.exchanged && failed.old_value == 0x12345678u,
          "atomic: cmpxchg32 failure reports observed value");
    check(read32_is(process, page + 4u, 0x12345678u),
          "atomic: cmpxchg32 failure leaves memory unchanged");

    check(age::generated::rt::atomic_dec32(page + 4u) == 0x12345678u,
          "atomic: dec32 returns the old value");
    check(read32_is(process, page + 4u, 0x12345677u),
          "atomic: dec32 stores old - 1");
    check(age::generated::rt::atomic_and32(page + 4u, 0xFFFFFF00u) ==
              0x12345677u,
          "atomic: and32 returns the old value");
    check(read32_is(process, page + 4u, 0x12345600u),
          "atomic: and32 stores the masked value");
    check(age::generated::rt::atomic_or32(page + 4u, 0x000000ABu) ==
              0x12345600u,
          "atomic: or32 returns the old value");
    check(read32_is(process, page + 4u, 0x123456ABu),
          "atomic: or32 stores the merged value");
}


// Arena-backed host stack: rt::addr32(&local) is a valid guest EA and
// rt::rd32/wr32 round-trip the same host local.  A real emitted_auto function
// is then called with that addr32 argument (previously an out-of-arena low-32
// pointer that would fault on the fast arena read).
struct ArenaStackTest {
    ProcessState* process = nullptr;
    age::runtime::HostStackSpec spec{};
    std::uint32_t target_page = 0;
    int runs = 0;
};

void arena_stack_worker(void* raw) {
    auto* ctx = static_cast<ArenaStackTest*>(raw);
    ++ctx->runs;
    check(age::runtime::has_active_thread(),
          "arena stack: worker has an active ThreadActivation");
    age::runtime::ThreadCtx* const bound =
        age::runtime::try_current_thread();
    check(bound != nullptr && bound->process == ctx->process,
          "arena stack: worker activation binds the expected ThreadCtx");

    const std::uintptr_t arena_base = reinterpret_cast<std::uintptr_t>(
        ctx->process->memory().base());
    std::uint32_t local_var = 0x11223344u;
    const std::uintptr_t local_host =
        reinterpret_cast<std::uintptr_t>(&local_var);
    check(local_host >= arena_base + ctx->spec.lo_ea &&
              local_host < arena_base + ctx->spec.hi_ea,
          "arena stack: &local lies in the arena usable stack range");
    const std::uint32_t local_ea =
        age::generated::rt::addr32(&local_var);
    check(local_ea == static_cast<std::uint32_t>(local_host),
          "arena stack: rt::addr32(&local) is the host pointer low 32 bits");
    check(age::generated::rt::rd32(local_ea) == 0x11223344u,
          "arena stack: rt::rd32(rt::addr32(&local)) reads the local");
    age::generated::rt::wr32(local_ea, 0x55667788u);
    check(local_var == 0x55667788u,
          "arena stack: rt::wr32(rt::addr32(&local)) writes the local");

    // 0x00453860: eax = rt::rd32(ecx); return eax; (real emitted_auto).
    check(age::generated::guest_fn_00453860(local_ea) == 0x55667788u,
          "arena stack: real emitted_auto reads the local via rt::addr32 arg");

    // 0x0048E260: copies 16 dwords from rt::addr32(&arg0) to ecx+0x10.
    // The first copied dword must be the argument value itself.
    check(age::generated::guest_fn_0048E260(ctx->target_page, 0xA1B2C3D4u) ==
              0u,
          "arena stack: real emitted_auto addr32(&arg0) copy returns");
    check(read32_is(*ctx->process, ctx->target_page + 0x10u, 0xA1B2C3D4u),
          "arena stack: real emitted_auto copied the host arg through addr32");
}

void guard_arena_stack() {
    ProcessState process;
    check_arena_base(process);
    auto thread = process.create_thread();

    auto stack = age::runtime::HostStack::create(
        process.memory(), age::runtime::layout::kHostStackHint,
        age::runtime::kDefaultHostStackUsableBytes);
    check(stack.has_value(), "arena stack: create succeeds");
    if (!stack.has_value()) return;
    const age::runtime::HostStackSpec spec = stack->spec();
    check(spec.guard_ea == age::runtime::layout::kHostStackHint,
          "arena stack: guard at the hint");
    check(spec.guard_bytes >= 4096u, "arena stack: at least one guard page");
    check(spec.lo_ea == spec.guard_ea + spec.guard_bytes,
          "arena stack: usable starts after the guard");
    check(spec.usable_bytes == 4u * 1024u * 1024u,
          "arena stack: default usable is 4 MiB");
    check(spec.hi_ea == spec.lo_ea + spec.usable_bytes,
          "arena stack: hi is lo + usable");
    check((spec.lo_ea % spec.guard_bytes) == 0,
          "arena stack: usable base is OS page aligned");
    check(!process.memory().rd32(spec.guard_ea).has_value(),
          "arena stack: guard page is uncommitted");
    check(process.memory().rd32(spec.lo_ea).has_value(),
          "arena stack: first usable page is committed");

    const std::uint32_t target_page = process.memory().virtual_alloc(
        0x10000000u, 4096u,
        age::runtime::MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(target_page == 0x10000000u, "arena stack: map target page");

    ArenaStackTest ctx;
    ctx.process = &process;
    ctx.spec = spec;
    ctx.target_page = target_page;
    stack->run(*thread, &arena_stack_worker, &ctx);
    check(ctx.runs == 1, "arena stack: worker ran once");
    check(!age::runtime::has_active_thread(),
          "arena stack: main thread activation restored after run");
    check(read32_is(process, target_page + 0x10u, 0xA1B2C3D4u),
          "arena stack: generated copy result persists after join");

    stack->run(*thread, &arena_stack_worker, &ctx);
    check(ctx.runs == 2, "arena stack: repeated run succeeds");

    stack->release(process.memory());
    check(!process.memory().rd32(spec.lo_ea).has_value(),
          "arena stack: usable range released");
    check(read32_is(process, target_page, 0u),
          "arena stack: unrelated guest page survives stack release");
}

void guard_boot_layout() {
    using namespace age::runtime;
    namespace layout = age::runtime::layout;
    using age::engine::boot::GuestTebInit;
    using age::engine::boot::MappedPeImage;

    ProcessState process(layout::kGuestHeapBase, layout::kGuestHeapSize);
    check_arena_base(process);

    const std::uint32_t heap = process.memory().virtual_alloc(
        layout::kGuestHeapBase, layout::kGuestHeapSize,
        MemoryArena::AllocMode::Reserve, MemoryProtection::ReadWrite);
    check(heap == layout::kGuestHeapBase,
          "layout: guest heap reserved at kGuestHeapBase");

    auto stack = HostStack::create(process.memory(), layout::kHostStackHint,
                                   layout::kHostStackUsableBytes);
    check(stack.has_value(), "layout: main host stack created at kHostStackHint");
    if (!stack.has_value()) return;
    const HostStackSpec spec = stack->spec();
    check(spec.guard_ea == layout::kHostStackHint,
          "layout: stack guard at kHostStackHint");
    check(spec.hi_ea <= layout::kHostStackRegionEnd,
          "layout: stack fits its high-user region");
    check(!layout::ranges_overlap(spec.guard_ea, spec.hi_ea,
                                  layout::kDynamicBase, layout::kDynamicEnd),
          "layout: stack does not overlap the dynamic window");
    check(!layout::ranges_overlap(spec.guard_ea, spec.hi_ea,
                                  layout::kSystemRegionBase,
                                  layout::kSystemRegionEnd),
          "layout: stack does not overlap system pages");

    auto thread = process.create_thread();
    thread->ensure_frame_stack();
    check(thread->frame_stack_base >= layout::kDynamicBase &&
              thread->frame_stack_base + thread->frame_stack_size <=
                  layout::kDynamicEnd,
          "layout: automatic frame stack lands in the dynamic window");
    check(!layout::ranges_overlap(thread->frame_stack_base,
                                  thread->frame_stack_base +
                                      thread->frame_stack_size,
                                  spec.guard_ea, spec.hi_ea),
          "layout: automatic frame stack does not overlap the main stack");

    MappedPeImage mapped;
    mapped.image_base = layout::kImageBase;
    GuestTebInit teb;
    std::string error;
    check(age::engine::boot::initialize_guest_teb(
              process.memory(), mapped, spec.hi_ea, spec.lo_ea,
              spec.guard_ea, *thread, &teb, &error),
          "layout: initialize_guest_teb succeeds");
    check(teb.teb_ea == layout::kTebEa && teb.peb_ea == layout::kPebEa &&
              teb.tls_array_ea == layout::kTlsArrayEa &&
              teb.gs_ea == layout::kGsEa,
          "layout: TEB/PEB/TLS/GS use the shared constants");
    check(thread->fs_base == layout::kTebEa,
          "layout: fs_base is the guest TEB");
    check(thread->gs_base == layout::kGsEa,
          "layout: gs_base is the guest GS page");
    check(read32_is(process, thread->fs_base + 0x00u, 0xFFFFFFFFu),
          "layout: fs:[0] is the SEH chain end");
    check(read32_is(process, thread->fs_base + 0x18u, layout::kTebEa),
          "layout: fs:[0x18] is the TEB self pointer");
    check(read32_is(process, thread->fs_base + 0x30u, layout::kPebEa),
          "layout: fs:[0x30] is the PEB pointer");
    check(read32_is(process, layout::kPebEa + 0x08u, layout::kImageBase),
          "layout: PEB ImageBaseAddress");

    // Automatic allocations must stay inside the dynamic window and away from
    // the stack and the TEB/PEB system pages.
    for (int index = 0; index < 32; ++index) {
        const std::uint32_t page = process.memory().virtual_alloc(
            0u, 4096u, MemoryArena::AllocMode::ReserveCommit,
            MemoryProtection::ReadWrite);
        check(page != MemoryArena::kNoAddress,
              "layout: automatic allocation succeeds");
        if (page == MemoryArena::kNoAddress) break;
        check(page >= layout::kDynamicBase &&
                  page + 4096u <= layout::kDynamicEnd,
              "layout: automatic allocation stays in the dynamic window");
        check(!layout::ranges_overlap(page, page + 4096u, spec.guard_ea,
                                      spec.hi_ea),
              "layout: automatic allocation avoids the main stack");
        check(!layout::ranges_overlap(page, page + 4096u,
                                      layout::kSystemRegionBase,
                                      layout::kSystemRegionEnd),
              "layout: automatic allocation avoids TEB/PEB system pages");
    }

    stack->release(process.memory());
}

void guard_advapi32_registry() {
    using namespace age::runtime;

    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t scratch = process.memory().virtual_alloc(
        0u, 4096u, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(scratch != 0, "advapi32: map scratch page");
    if (scratch == 0) return;

    // NULL output pointer -> 87 (ERROR_INVALID_PARAMETER), no writes.
    thread->last_error = 0;
    check(age::runtime::win32::advapi32::RegOpenKeyExA(
              *thread, 0x80000001u, 0u, 0u, 0u, 0u) == 87u,
          "advapi32: RegOpenKeyExA NULL phkResult -> 87");
    check(thread->last_error == 87u,
          "advapi32: RegOpenKeyExA NULL sets last_error=87");

    // Valid open -> ERROR_SUCCESS + fake non-null handle.
    check(age::runtime::win32::advapi32::RegOpenKeyExA(
              *thread, 0x80000001u, 0u, 0u, 0u, scratch) == 0u,
          "advapi32: RegOpenKeyExA valid -> 0");
    check(read32_is(process, scratch, 0x00020001u),
          "advapi32: RegOpenKeyExA writes the fake handle");

    // RegQueryValueExA rejects lpData != NULL with lpcbData == NULL.
    thread->last_error = 0;
    check(age::runtime::win32::advapi32::RegQueryValueExA(
              *thread, 0x80000001u, 0u, 0u, 0u, scratch, 0u) == 87u,
          "advapi32: RegQueryValueExA lpData!=0 lpcbData==NULL -> 87");
    check(thread->last_error == 87u,
          "advapi32: RegQueryValueExA invalid sets last_error=87");

    // Normal query -> ERROR_FILE_NOT_FOUND(2), type/size zeroed.
    const std::uint32_t type_slot = scratch + 0x10u;
    const std::uint32_t size_slot = scratch + 0x14u;
    put32(process, type_slot, 0xDEADBEEFu);
    put32(process, size_slot, 0x12345678u);
    check(age::runtime::win32::advapi32::RegQueryValueExA(
              *thread, 0x80000001u, 0u, 0u, type_slot, scratch + 0x20u,
              size_slot) == 2u,
          "advapi32: RegQueryValueExA normal query -> 2");
    check(read32_is(process, type_slot, 0u) &&
              read32_is(process, size_slot, 0u),
          "advapi32: RegQueryValueExA clears type and size");
    check(age::runtime::win32::advapi32::RegQueryValueExA(
              *thread, 0x80000001u, 0u, 0u, 0u, 0u, 0u) == 2u,
          "advapi32: RegQueryValueExA NULL lpData/lpcbData -> 2");

    // RegEnumValueA: valid call -> ERROR_NO_MORE_ITEMS(259); NULL -> 87.
    check(age::runtime::win32::advapi32::RegEnumValueA(
              *thread, 0x80000001u, 0u, scratch + 0x40u, scratch + 0x50u,
              0u, 0u, 0u, 0u) == 259u,
          "advapi32: RegEnumValueA empty enumeration -> 259");
    check(age::runtime::win32::advapi32::RegEnumValueA(
              *thread, 0x80000001u, 0u, 0u, scratch + 0x50u, 0u, 0u, 0u,
              0u) == 87u,
          "advapi32: RegEnumValueA NULL name -> 87");

    // RegSetValueExA accepts without persisting; RegCreateKeyExA -> fake handle.
    check(age::runtime::win32::advapi32::RegSetValueExA(
              *thread, 0x80000001u, 0u, 0u, 0u, 0u, 0u) == 0u,
          "advapi32: RegSetValueExA no-op -> 0");
    thread->last_error = 0;
    check(age::runtime::win32::advapi32::RegCreateKeyExA(
              *thread, 0x80000001u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u) == 87u,
          "advapi32: RegCreateKeyExA NULL phkResult -> 87");
    check(thread->last_error == 87u,
          "advapi32: RegCreateKeyExA NULL sets last_error=87");
    put32(process, scratch + 0x60u, 0xFFFFFFFFu);
    check(age::runtime::win32::advapi32::RegCreateKeyExA(
              *thread, 0x80000001u, 0u, 0u, 0u, 0u, 0u, 0u, scratch + 0x70u,
              scratch + 0x60u) == 0u,
          "advapi32: RegCreateKeyExA valid -> 0");
    check(read32_is(process, scratch + 0x70u, 0x00020001u) &&
              read32_is(process, scratch + 0x60u, 1u),
          "advapi32: RegCreateKeyExA writes handle and disposition");
}

void guard_get_system_time_as_filetime() {
    using namespace age::runtime;

    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t page = process.memory().virtual_alloc(
        0u, 4096u, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(page != 0, "filetime: map scratch page");
    if (page == 0) return;

    check(age::runtime::win32::kernel32::GetSystemTimeAsFileTime(
              *thread, 0u) == 0u,
          "filetime: NULL pointer is a safe no-op");

    check(age::generated::rt::shim_GetSystemTimeAsFileTime(page) == 0u,
          "filetime: machine wrapper returns 0");
    const auto lo = process.memory().rd32(page);
    const auto hi = process.memory().rd32(page + 4u);
    check(lo.has_value() && hi.has_value(),
          "filetime: both FILETIME dwords are readable");
    if (!lo.has_value() || !hi.has_value()) return;
    const std::uint64_t filetime =
        (static_cast<std::uint64_t>(*hi) << 32) | *lo;
    check(filetime != 0, "filetime: 64-bit FILETIME is non-zero");

    // FILETIME is 100 ns units since 1601-01-01.  A plausible current value is
    // above the 1601->1970 delta and close to the host UTC wall clock.
    constexpr std::uint64_t kEpochDelta = 116444736000000000ull;
    check(filetime > kEpochDelta, "filetime: value is after 1970-01-01");
    if (filetime <= kEpochDelta) return;
    const std::uint64_t unix_100ns = filetime - kEpochDelta;
    const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::system_clock::now()
                                .time_since_epoch())
                            .count();
    if (now_ns > 0) {
        const std::uint64_t now_100ns =
            static_cast<std::uint64_t>(now_ns) / 100u;
        const std::uint64_t tolerance = 60ull * 10000000ull;  // 60 seconds
        check(unix_100ns + tolerance >= now_100ns &&
                  now_100ns + tolerance >= unix_100ns,
              "filetime: value is close to the current UTC time");
    }
}

void guard_kernel32_crt_basics() {
    using namespace age::runtime;

    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t page = process.memory().virtual_alloc(
        0u, 4096u, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(page != 0, "kernel32: map scratch page");
    if (page == 0) return;

    check(age::runtime::win32::kernel32::GetCurrentProcessId(*thread) != 0u,
          "kernel32: GetCurrentProcessId is non-zero");
    check(age::generated::rt::shim_GetCurrentProcessId() != 0u,
          "kernel32: shim GetCurrentProcessId is non-zero");

    thread->thread_id = 0x00002001u;
    check(age::runtime::win32::kernel32::GetCurrentThreadId(*thread) ==
              thread->thread_id,
          "kernel32: GetCurrentThreadId matches thread.thread_id");
    check(age::generated::rt::shim_GetCurrentThreadId() ==
              thread->thread_id,
          "kernel32: shim GetCurrentThreadId matches thread.thread_id");
    thread->thread_id = 0u;
    check(age::runtime::win32::kernel32::GetCurrentThreadId(*thread) == 1u,
          "kernel32: GetCurrentThreadId fallback is 1");

    check(age::runtime::win32::kernel32::GetCurrentProcess(*thread) ==
              0xFFFFFFFFu,
          "kernel32: GetCurrentProcess pseudo handle");
    check(age::runtime::win32::kernel32::GetCurrentThread(*thread) ==
              0xFFFFFFFEu,
          "kernel32: GetCurrentThread pseudo handle");

    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::SetLastError(*thread,
                                                      0x12345678u) == 0u,
          "kernel32: SetLastError returns 0");
    check(age::runtime::win32::kernel32::GetLastError(*thread) ==
              0x12345678u,
          "kernel32: GetLastError returns the stored code");
    check(age::generated::rt::shim_GetLastError() == 0x12345678u,
          "kernel32: shim GetLastError returns the stored code");
    age::generated::rt::shim_SetLastError(0x0000002Au);
    check(age::generated::rt::shim_GetLastError() == 0x0000002Au,
          "kernel32: shim SetLastError/GetLastError round-trip");

    const std::uint32_t tick_a =
        age::runtime::win32::kernel32::GetTickCount(*thread);
    const std::uint32_t tick_b =
        age::runtime::win32::kernel32::GetTickCount(*thread);
    check(tick_b >= tick_a,
          "kernel32: GetTickCount is monotonic non-decreasing");
    check(age::generated::rt::shim_GetTickCount() >= tick_b,
          "kernel32: shim GetTickCount is monotonic non-decreasing");

    check(age::runtime::win32::kernel32::QueryPerformanceCounter(*thread,
                                                                 page) == 1u,
          "kernel32: QueryPerformanceCounter returns 1");
    const auto qpc_lo = process.memory().rd32(page);
    const auto qpc_hi = process.memory().rd32(page + 4u);
    check(qpc_lo.has_value() && qpc_hi.has_value(),
          "kernel32: QueryPerformanceCounter dwords readable");
    if (!qpc_lo.has_value() || !qpc_hi.has_value()) return;
    const std::uint64_t qpc =
        (static_cast<std::uint64_t>(*qpc_hi) << 32) | *qpc_lo;
    check(qpc != 0u,
          "kernel32: QueryPerformanceCounter writes non-zero 64-bit");

    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::QueryPerformanceCounter(*thread,
                                                                0u) == 0u,
          "kernel32: QueryPerformanceCounter NULL returns 0");
    check(thread->last_error == 87u,
          "kernel32: QueryPerformanceCounter NULL sets last_error=87");

    // GetStartupInfoA fills the 0x44-byte STARTUPINFOA with zeroes and cb.
    for (std::uint32_t i = 0; i < 0x44u; ++i) {
        check(process.memory().wr8(page + i, 0xA5u),
              "kernel32: prefill STARTUPINFOA");
    }
    check(age::generated::rt::shim_GetStartupInfoA(page) == 0u,
          "kernel32: shim GetStartupInfoA returns 0");
    check(read32_is(process, page, 0x44u),
          "kernel32: GetStartupInfoA writes cb=0x44");
    bool startup_zero = true;
    for (std::uint32_t i = 4u; i < 0x44u; ++i) {
        const auto byte = process.memory().rd8(page + i);
        if (!byte.has_value() || *byte != 0u) {
            startup_zero = false;
            break;
        }
    }
    check(startup_zero, "kernel32: GetStartupInfoA zeroes the remaining bytes");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::GetStartupInfoA(*thread, 0u) == 0u,
          "kernel32: GetStartupInfoA NULL returns 0");
    check(thread->last_error == 87u,
          "kernel32: GetStartupInfoA NULL sets last_error=87");
}


void write_wide_text(ProcessState& process, std::uint32_t base, const wchar_t* text) {
    for (std::size_t i = 0; text[i] != L'\0'; ++i) {
        check(process.memory().wr16(
                  static_cast<std::uint32_t>(base + i * 2u),
                  static_cast<std::uint16_t>(text[i])),
              "write_wide_text code unit");
    }
    check(process.memory().wr16(
              static_cast<std::uint32_t>(base + std::wcslen(text) * 2u), 0u),
          "write_wide_text terminator");
}

void guard_get_startup_info_w() {
    using namespace age::runtime;

    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    const std::uint32_t page = process.memory().virtual_alloc(
        0u, 4096u, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(page != 0, "startupinfow: map scratch page");
    if (page == 0) return;
    for (std::uint32_t i = 0; i < 0x44u; ++i) {
        check(process.memory().wr8(page + i, 0xA5u),
              "startupinfow: prefill bytes");
    }
    check(age::generated::rt::shim_GetStartupInfoW(page) == 0u,
          "startupinfow: shim returns 0");
    check(read32_is(process, page, 0x44u),
          "startupinfow: writes cb=0x44");
    bool zero_rest = true;
    for (std::uint32_t i = 4u; i < 0x44u; ++i) {
        const auto byte = process.memory().rd8(page + i);
        if (!byte.has_value() || *byte != 0u) {
            zero_rest = false;
            break;
        }
    }
    check(zero_rest, "startupinfow: zeroes remaining bytes");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::GetStartupInfoW(*thread, 0u) == 0u,
          "startupinfow: NULL returns 0");
    check(thread->last_error == 87u,
          "startupinfow: NULL sets last_error=87");
}

void guard_kernel32_heap() {
    using namespace age::runtime;
    namespace layout = age::runtime::layout;

    ProcessState process(layout::kGuestHeapBase, layout::kGuestHeapSize);
    check(process.memory().virtual_alloc(
              layout::kGuestHeapBase, layout::kGuestHeapSize,
              MemoryArena::AllocMode::Reserve, MemoryProtection::ReadWrite) ==
              layout::kGuestHeapBase,
          "heap: reserve guest heap region");
    auto thread = process.create_thread();
    ThreadActivation active(*thread);

    const std::uint32_t handle = age::generated::rt::shim_HeapCreate(0u, 0u, 0u);
    check(handle == layout::kGuestHeapBase,
          "heap: shim HeapCreate returns the process heap handle");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapCreate(*thread, 0x8000u, 0u,
                                                    0u) == 0u,
          "heap: HeapCreate rejects unknown flags");
    check(thread->last_error == 87u,
          "heap: HeapCreate invalid flags sets last_error=87");

    thread->last_error = 0u;
    check(age::generated::rt::shim_HeapAlloc(0x1234u, 0u, 8u) == 0u,
          "heap: HeapAlloc rejects a foreign heap handle");
    check(thread->last_error == 6u,
          "heap: HeapAlloc invalid handle sets last_error=6");

    // HEAP_GENERATE_EXCEPTIONS is 0x4; 0x2 is HEAP_GROWABLE (HeapCreate-only)
    // and is not a valid HeapAlloc flag.
    const std::uint32_t exceptions_block =
        age::runtime::win32::kernel32::HeapAlloc(*thread, handle, 0x4u, 16u);
    check(exceptions_block != 0u,
          "heap: HeapAlloc accepts HEAP_GENERATE_EXCEPTIONS(0x4)");
    if (exceptions_block != 0u) {
        check(age::runtime::win32::kernel32::HeapFree(*thread, handle, 0u,
                                                      exceptions_block) == 1u,
              "heap: free HEAP_GENERATE_EXCEPTIONS block");
    }
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapAlloc(
              *thread, handle, 0x2u, 16u) == 0u,
          "heap: HeapAlloc rejects HEAP_GROWABLE(0x2)");
    check(thread->last_error == 87u,
          "heap: HeapAlloc rejected 0x2 sets last_error=87");

    const std::uint32_t block =
        age::generated::rt::shim_HeapAlloc(handle, 0u, 64u);
    check(block != 0u, "heap: HeapAlloc returns non-zero");
    check(process.memory().rd32(block).has_value(),
          "heap: HeapAlloc commits backing arena pages");
    check(age::runtime::win32::kernel32::HeapSize(*thread, handle, 0u, block) ==
              64u,
          "heap: HeapSize returns the allocated size");
    put32(process, block, 0xDEADBEEFu);
    check(read32_is(process, block, 0xDEADBEEFu),
          "heap: committed block is writable");
    check(age::generated::rt::shim_HeapFree(handle, 0u, block) == 1u,
          "heap: HeapFree releases a live block");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapSize(*thread, handle, 0u, block) ==
                  0xFFFFFFFFu &&
              thread->last_error == 87u,
          "heap: HeapSize on a freed block fails with 87");
    check(age::generated::rt::shim_HeapFree(handle, 0u, 0u) == 1u,
          "heap: HeapFree(NULL) succeeds");

    // HEAP_ZERO_MEMORY zeroes a recycled block.
    const std::uint32_t recycled =
        age::generated::rt::shim_HeapAlloc(handle, 0u, 64u);
    check(recycled != 0u, "heap: reallocate recycled block");
    for (std::uint32_t offset = 0u; offset < 64u; offset += 4u) {
        put32(process, recycled + offset, 0xA5A5A5A5u);
    }
    check(age::runtime::win32::kernel32::HeapFree(*thread, handle, 0u,
                                                  recycled) == 1u,
          "heap: free recycled block");
    const std::uint32_t zeroed =
        age::generated::rt::shim_HeapAlloc(handle, 0x8u, 64u);
    check(zeroed != 0u, "heap: HEAP_ZERO_MEMORY alloc succeeds");
    bool all_zero = true;
    for (std::uint32_t offset = 0u; offset < 64u; offset += 4u) {
        if (!read32_is(process, zeroed + offset, 0u)) {
            all_zero = false;
            break;
        }
    }
    check(all_zero, "heap: HEAP_ZERO_MEMORY zeroes the block");

    // Huge allocation fails with ERROR_NOT_ENOUGH_MEMORY(8).
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapAlloc(
              *thread, handle, 0u, layout::kGuestHeapSize + 16u) == 0u,
          "heap: oversized HeapAlloc returns 0");
    check(thread->last_error == 8u,
          "heap: oversized HeapAlloc sets last_error=8");

    // HeapReAlloc preserves the prefix and zeroes the new tail.
    const std::uint32_t before =
        age::generated::rt::shim_HeapAlloc(handle, 0u, 16u);
    check(before != 0u, "heap: realloc source alloc");
    for (std::uint32_t offset = 0u; offset < 16u; offset += 4u) {
        put32(process, before + offset, 0x11110000u + offset);
    }
    const std::uint32_t after =
        age::generated::rt::shim_HeapReAlloc(handle, 0x8u, before, 32u);
    check(after != 0u, "heap: HeapReAlloc succeeds");
    bool prefix_ok = true;
    for (std::uint32_t offset = 0u; offset < 16u; offset += 4u) {
        if (!read32_is(process, after + offset, 0x11110000u + offset)) {
            prefix_ok = false;
        }
    }
    check(prefix_ok, "heap: HeapReAlloc preserves the old prefix");
    check(read32_is(process, after + 16u, 0u) &&
              read32_is(process, after + 28u, 0u),
          "heap: HeapReAlloc zeroes the new tail");
    check(age::runtime::win32::kernel32::HeapSize(*thread, handle, 0u, after) ==
              32u,
          "heap: HeapReAlloc result has the requested size");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapReAlloc(
              *thread, handle, 0u, before, 8u) == 0u,
          "heap: HeapReAlloc rejects a freed source block");
    check(thread->last_error == 87u,
          "heap: HeapReAlloc invalid source sets last_error=87");

    // HeapSetInformation: compatibility classes 0..2, termination class 1.
    const std::uint32_t scratch = process.memory().virtual_alloc(
        0u, 4096u, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(scratch != 0u, "heap: map info scratch page");
    if (scratch == 0u) return;
    for (std::uint32_t value = 0u; value <= 2u; ++value) {
        put32(process, scratch, value);
        check(age::generated::rt::shim_HeapSetInformation(
                  handle, 0u, scratch, 4u) == 1u,
              "heap: HeapSetInformation accepts flags 0..2");
    }
    put32(process, scratch, 3u);
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapSetInformation(
              *thread, handle, 0u, scratch, 4u) == 0u &&
              thread->last_error == 87u,
          "heap: HeapSetInformation rejects flag 3 with 87");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapSetInformation(
              *thread, handle, 0u, scratch, 3u) == 0u &&
              thread->last_error == 87u,
          "heap: HeapSetInformation rejects short buffer with 87");
    check(age::runtime::win32::kernel32::HeapSetInformation(
              *thread, 0u, 1u, 0u, 0u) == 1u,
          "heap: HeapEnableTerminationOnCorruption NULL/0 succeeds");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapSetInformation(
              *thread, 0u, 1u, scratch, 0u) == 0u &&
              thread->last_error == 87u,
          "heap: HeapEnableTerminationOnCorruption rejects non-NULL buffer");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::HeapSetInformation(
              *thread, 0u, 99u, 0u, 0u) == 0u &&
              thread->last_error == 87u,
          "heap: HeapSetInformation rejects unknown class");
    (void)zeroed;
}

void guard_get_module_handle() {
    using namespace age::runtime;
    namespace layout = age::runtime::layout;

    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    const std::uint32_t page = process.memory().virtual_alloc(
        0u, 4096u, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(page != 0u, "module: map scratch page");
    if (page == 0u) return;

    check(age::runtime::win32::kernel32::GetModuleHandleW(*thread, 0u) ==
              layout::kImageBase,
          "module: GetModuleHandleW(NULL) is the main image base");
    check(age::generated::rt::shim_GetModuleHandleW(0u) == layout::kImageBase,
          "module: shim GetModuleHandleW(NULL) is the main image base");

    write_wide_text(process, page, L"KERNEL32.DLL");
    const std::uint32_t kernel32_w =
        age::runtime::win32::kernel32::GetModuleHandleW(*thread, page);
    check(kernel32_w != 0u && kernel32_w != layout::kImageBase,
          "module: KERNEL32.DLL returns a distinct non-zero handle");
    write_wide_text(process, page, L"C:\\Windows\\System32\\kernel32");
    check(age::runtime::win32::kernel32::GetModuleHandleW(*thread, page) ==
              kernel32_w,
          "module: path/case/suffix-insensitive matching");
    write_text(process, page + 0x100u, "kernel32.dll");
    check(age::runtime::win32::kernel32::GetModuleHandleA(*thread,
                                                           page + 0x100u) ==
              kernel32_w,
          "module: GetModuleHandleA matches GetModuleHandleW");
    check(age::generated::rt::shim_GetModuleHandleA(page + 0x100u) ==
              kernel32_w,
          "module: shim GetModuleHandleA returns the same handle");
    write_wide_text(process, page, L"USER32.dll");
    const std::uint32_t user32 =
        age::runtime::win32::kernel32::GetModuleHandleW(*thread, page);
    check(user32 != 0u && user32 != kernel32_w,
          "module: USER32.dll returns its own deterministic handle");
    write_wide_text(process, page, L"not-a-real-module.dll");
    thread->last_error = 0u;
    check(age::runtime::win32::kernel32::GetModuleHandleW(*thread, page) ==
              0u &&
              thread->last_error == 126u,
          "module: unknown module returns 0 + ERROR_MOD_NOT_FOUND(126)");
}

}  // namespace

int main() {
    guard_leaf_4015e0();
    guard_leaf_401000();
    guard_leaf_41a620();
    guard_frame_scope_direct();
    guard_os_page_granularity();
    guard_div32();
    guard_atomic_helpers();
    guard_arena_stack();
    guard_boot_layout();
    guard_advapi32_registry();
    guard_get_system_time_as_filetime();
    guard_kernel32_crt_basics();
    guard_get_startup_info_w();
    guard_kernel32_heap();
    guard_get_module_handle();
    if (g_failures != 0) {
        std::printf("%d guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine runtime L0 guard: all checks passed\n");
    return 0;
}
