// L0 runtime guard: executes three real emitted_auto leaf functions from the
// generated partitions through the real age::runtime state (no mocks), plus
// direct FrameScope nesting/readback/restore and udiv32/sdiv32 boundary checks.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <vector>

#include "functions.hpp"
#include "runtime/address_layout.h"
#include "runtime/age_engine_generated_runtime.hpp"
#include "runtime/arena_stack.h"
#include "runtime/boot_loader.h"
#include "runtime/dynamic_dispatch.h"
#include "runtime/frame_scope.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "win32_dynamic_exports.hpp"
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
    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t page_a = 0x60000000u;
    const std::uint32_t page_b = 0x60001000u;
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
    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t page_a = 0x60020000u;
    const std::uint32_t page_b = 0x60021000u;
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
    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);

    const std::uint32_t base = 0x60030000u;
    const std::uint32_t key = 0x60031000u;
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
        process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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
    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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
    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check_arena_base(process);
    const std::uint32_t page = 0x60040000u;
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
    // The emitter stamps this body with 16 stack args (ret_imm=64); its body
    // only reads ecx (destination) and arg0 (source pointer), so the remaining
    // arguments are passed as zeros.
    check(age::generated::guest_fn_0048E260(
              ctx->target_page, 0xA1B2C3D4u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
              0u, 0u, 0u, 0u, 0u, 0u) == 0u,
          "arena stack: real emitted_auto addr32(&arg0) copy returns");
    check(read32_is(*ctx->process, ctx->target_page + 0x10u, 0xA1B2C3D4u),
          "arena stack: real emitted_auto copied the host arg through addr32");
}

void guard_arena_stack() {
    ProcessState process;
    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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
        0x60000000u, 4096u,
        age::runtime::MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    check(target_page == 0x60000000u, "arena stack: map target page");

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

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    check_arena_base(process);

    // Shared-layout relations: the AGERC slot sits between the PE image region
    // and the dynamic window, and the GuestHeap is a carve-out inside that
    // window, disjoint from the AGERC slot.
    check(layout::kImageRegionEnd <= layout::kAgercBase,
          "layout: AGERC slot starts at or above the PE image region end");
    check(layout::kAgercBase < layout::kAgercEnd,
          "layout: AGERC slot is non-empty");
    check(layout::kAgercEnd <= layout::kDynamicBase,
          "layout: AGERC slot ends at or below the dynamic window");
    check(layout::kDynamicBase <= layout::kGuestHeapBase,
          "layout: GuestHeap starts inside the dynamic window");
    check(static_cast<std::uint64_t>(layout::kGuestHeapBase) +
                  layout::kGuestHeapSize <= layout::kDynamicEnd,
          "layout: GuestHeap ends inside the dynamic window");
    check(!layout::ranges_overlap(layout::kImageBase, layout::kImageRegionEnd,
                                  layout::kAgercBase, layout::kAgercEnd),
          "layout: AGERC slot does not overlap the PE image region");
    check(!layout::ranges_overlap(layout::kAgercBase, layout::kAgercEnd,
                                  layout::kDynamicBase, layout::kDynamicEnd),
          "layout: AGERC slot does not overlap the dynamic window");
    check(!layout::ranges_overlap(layout::kAgercBase, layout::kAgercEnd,
                                  layout::kGuestHeapBase,
                                  layout::kGuestHeapBase +
                                      layout::kGuestHeapSize),
          "layout: AGERC slot does not overlap the GuestHeap");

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
        check(!layout::ranges_overlap(page, page + 4096u,
                                      layout::kGuestHeapBase,
                                      layout::kGuestHeapBase +
                                          layout::kGuestHeapSize),
              "layout: automatic allocation avoids the GuestHeap");
    }

    stack->release(process.memory());
}

void guard_advapi32_registry() {
    using namespace age::runtime;

    ProcessState process;

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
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

std::uint32_t dynamic_export_handle(const char* export_name) {
    const std::uint32_t index =
        age::runtime::dynamic_dispatch::find_dynamic_export("kernel32",
                                                            export_name);
    if (index == age::runtime::dynamic_dispatch::kNoDynamicExport) return 0u;
    return age::runtime::layout::kDynamicShimBase +
           index * age::runtime::layout::kDynamicShimStride;
}

void guard_get_proc_address_and_pointer_codec() {
    using namespace age::runtime;
    namespace layout = age::runtime::layout;
    namespace k32 = age::runtime::win32::kernel32;
    namespace dd = age::runtime::dynamic_dispatch;

    ProcessState process;

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    const std::uint32_t page = map_zero_page(process, 0x60080000u);
    check(page == 0x60080000u, "GetProcAddress: map scratch page");
    if (page == 0u) return;

    write_text(process, page, "KERNEL32.DLL");
    const std::uint32_t kernel32 = k32::GetModuleHandleA(*thread, page);
    check(kernel32 != 0u, "GetProcAddress: Kernel32 handle resolves");
    write_text(process, page + 0x100u, "FlsAlloc");
    thread->last_error = 0x12345678u;
    const std::uint32_t fls_alloc =
        k32::GetProcAddress(*thread, kernel32, page + 0x100u);
    const std::uint32_t fls_alloc_index =
        dd::find_dynamic_export("kernel32", "FlsAlloc");
    check(fls_alloc_index != dd::kNoDynamicExport,
          "GetProcAddress: FlsAlloc is registered");
    check(fls_alloc == layout::kDynamicShimBase +
                           fls_alloc_index * layout::kDynamicShimStride,
          "GetProcAddress: FlsAlloc handle maps to its table index");
    check(fls_alloc >= layout::kDynamicShimBase &&
              fls_alloc < layout::kDynamicShimEnd &&
              ((fls_alloc - layout::kDynamicShimBase) %
                   layout::kDynamicShimStride ==
               0u),
          "GetProcAddress: handle is in range and stride-aligned");
    check(thread->last_error == 0x12345678u,
          "GetProcAddress: success preserves last_error");
    check(k32::GetProcAddress(*thread, kernel32, page + 0x100u) == fls_alloc,
          "GetProcAddress: repeated lookup returns the same handle");
    check(age::generated::rt::shim_GetProcAddress(kernel32, page + 0x100u) ==
              fls_alloc,
          "GetProcAddress: machine shim returns the same handle");
    check(!process.memory().rd32(fls_alloc).has_value(),
          "GetProcAddress: handle is opaque, not mapped guest memory");

    const char* const registered[] = {
        "FlsAlloc",      "FlsGetValue",    "FlsSetValue",  "FlsFree",
        "EncodePointer", "DecodePointer",  "GetProcAddress"};
    std::vector<std::uint32_t> handles;
    for (const char* name : registered) {
        const std::uint32_t handle = dynamic_export_handle(name);
        check(handle != 0u,
              (std::string("dynamic table: ") + name + " registered")
                  .c_str());
        handles.push_back(handle);
    }
    for (std::size_t i = 0; i < handles.size(); ++i) {
        for (std::size_t j = i + 1; j < handles.size(); ++j) {
            if (i < j && handles[i] == handles[j]) {
                check(false, "dynamic table: handles are distinct");
            }
        }
    }
    // 7 kernel32 exports (FlsAlloc/FlsGetValue/FlsSetValue/FlsFree,
    // EncodePointer/DecodePointer, GetProcAddress) plus the 4 AGERC exports,
    // DirectSoundCreate, SHGetFolderPathA and DirectDrawCreate (ddraw).
    const struct {
        const char* module;
        const char* name;
    } other_registered[] = {
        {"dsound", "DirectSoundCreate"},
        {"shell32", "SHGetFolderPathA"},
        {"ddraw", "DirectDrawCreate"},
        {"agerc", "_GetInstance@0"},
        {"agerc", "_ShowDialog@12"},
        {"agerc", "_OperateMenu@16"},
        {"agerc", "_SetNameLenMax@20"},
    };
    for (const auto& entry : other_registered) {
        check(dd::find_dynamic_export(entry.module, entry.name) !=
                  dd::kNoDynamicExport,
              (std::string("dynamic table: ") + entry.module + "!" +
               entry.name + " registered")
                  .c_str());
    }
    check(dd::kDynamicShimEntryCount == 14u,
          "dynamic table: exactly the fourteen registered exports");
    check(dd::find_dynamic_export("kernel32", "flsalloc") ==
              dd::kNoDynamicExport,
          "dynamic table: export names are case-sensitive");
    check(dd::find_dynamic_export("user32", "FlsAlloc") ==
              dd::kNoDynamicExport,
          "dynamic table: module key must match");

    write_text(process, page + 0x120u, "NoSuchExport");
    thread->last_error = 0u;
    check(k32::GetProcAddress(*thread, kernel32, page + 0x120u) == 0u &&
              thread->last_error == 127u,
          "GetProcAddress: unknown export -> 0 + 127");
    write_text(process, page + 0x140u, "flsalloc");
    thread->last_error = 0u;
    check(k32::GetProcAddress(*thread, kernel32, page + 0x140u) == 0u &&
              thread->last_error == 127u,
          "GetProcAddress: wrong-case export -> 0 + 127");
    thread->last_error = 0u;
    check(k32::GetProcAddress(*thread, 0x12345678u, page + 0x100u) == 0u &&
              thread->last_error == 127u,
          "GetProcAddress: unknown module handle -> 0 + 127");
    thread->last_error = 0u;
    check(k32::GetProcAddress(*thread, layout::kImageBase, page + 0x100u) ==
                  0u &&
              thread->last_error == 127u,
          "GetProcAddress: main image has no exports -> 0 + 127");
    thread->last_error = 0u;
    check(k32::GetProcAddress(*thread, kernel32, 0u) == 0u &&
              thread->last_error == 127u,
          "GetProcAddress: NULL name -> 0 + 127");
    thread->last_error = 0u;
    check(k32::GetProcAddress(*thread, kernel32, 0x0000BEEFu) == 0u &&
              thread->last_error == 127u,
          "GetProcAddress: MAKEINTRESOURCE ordinal -> 0 + 127");
    thread->last_error = 0u;
    check(k32::GetProcAddress(*thread, kernel32, 0x0BADF000u) == 0u &&
              thread->last_error == 127u,
          "GetProcAddress: unreadable name pointer -> 0 + 127");

    for (const std::uint32_t value :
         {0u, 1u, 0x12345678u, 0xFFFFFFFFu, fls_alloc}) {
        const std::uint32_t encoded = k32::EncodePointer(*thread, value);
        check(k32::DecodePointer(*thread, encoded) == value,
              "EncodePointer/DecodePointer: XOR roundtrip is bit-exact");
        check(age::generated::rt::shim_DecodePointer(
                  age::generated::rt::shim_EncodePointer(value)) == value,
              "EncodePointer/DecodePointer: shim roundtrip is bit-exact");
    }
    check(k32::EncodePointer(*thread, 0u) != 0u,
          "EncodePointer: encoded null is non-zero");
    check(k32::EncodePointer(*thread, fls_alloc) != fls_alloc,
          "EncodePointer: dynamic shim handle is encoded");
    const std::uint32_t decoded_handle = age::generated::rt::shim_DecodePointer(
        age::generated::rt::shim_EncodePointer(fls_alloc));
    auto resolved = age::generated::rt::resolve_fn<
        std::uint32_t(std::uint32_t)>(decoded_handle);
    check(resolved == &age::generated::rt::dyn_shim_FlsAlloc,
          "DecodePointer: encoded dynamic handle resolves to the boundary wrapper");
}

void guard_fls_tls_semantics() {
    using namespace age::runtime;
    namespace k32 = age::runtime::win32::kernel32;

    ProcessState process;

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    check(thread->fls_values.empty() && thread->tls_values.empty(),
          "FLS/TLS: per-thread tables start empty before lazy growth");

    const std::uint32_t index = k32::FlsAlloc(*thread, 0x004F0B48u);
    check(index == 0u, "FLS: fresh process allocates index 0");
    check(k32::FlsSetValue(*thread, index, 0xDEADBEEFu) == 1u,
          "FLS: FlsSetValue succeeds on a live slot");
    check(thread->fls_values.size() == 1u,
          "FLS: FlsSetValue lazily grows the per-thread table");
    thread->last_error = 99u;
    check(k32::FlsGetValue(*thread, index) == 0xDEADBEEFu &&
              thread->last_error == 0u,
          "FLS: FlsGetValue returns the stored value and clears last_error");
    check(k32::FlsSetValue(*thread, 7u, 1u) == 0u &&
              thread->last_error == 87u,
          "FLS: FlsSetValue invalid index -> 0 + 87");
    check(k32::FlsGetValue(*thread, 7u) == 0u && thread->last_error == 87u,
          "FLS: FlsGetValue invalid index -> 0 + 87");
    check(k32::FlsFree(*thread, 7u) == 0u && thread->last_error == 87u,
          "FLS: FlsFree invalid index -> 0 + 87");
    check(k32::FlsFree(*thread, index) == 1u,
          "FLS: FlsFree frees a live slot");
    check(k32::FlsGetValue(*thread, index) == 0u &&
              thread->last_error == 87u,
          "FLS: freed slot read -> 0 + 87");
    check(k32::FlsFree(*thread, index) == 0u && thread->last_error == 87u,
          "FLS: double free -> 0 + 87");
    check(k32::FlsAlloc(*thread, 0u) == 0u,
          "FLS: freed slot index is recycled");
    check(k32::FlsAlloc(*thread, 0u) == 1u,
          "FLS: second live slot gets index 1");

    const std::uint32_t tls = k32::TlsAlloc(*thread);
    check(tls == 0u, "TLS: fresh process allocates index 0");
    check(k32::TlsSetValue(*thread, tls, 0x12345678u) == 1u,
          "TLS: TlsSetValue succeeds on a live slot");
    check(thread->tls_values.size() == 1u,
          "TLS: TlsSetValue lazily grows the per-thread table");
    thread->last_error = 55u;
    check(k32::TlsGetValue(*thread, tls) == 0x12345678u &&
              thread->last_error == 0u,
          "TLS: TlsGetValue returns the stored value and clears last_error");
    check(k32::TlsSetValue(*thread, 9u, 1u) == 0u &&
              thread->last_error == 87u,
          "TLS: TlsSetValue invalid index -> 0 + 87");
    check(k32::TlsGetValue(*thread, 9u) == 0u && thread->last_error == 87u,
          "TLS: TlsGetValue invalid index -> 0 + 87");
    check(k32::TlsFree(*thread, tls) == 1u,
          "TLS: TlsFree frees a live slot");
    check(k32::TlsFree(*thread, tls) == 0u && thread->last_error == 87u,
          "TLS: double free -> 0 + 87");
    check(k32::TlsAlloc(*thread) == 0u,
          "TLS: freed slot index is recycled");
}

void guard_resolve_fn_dispatch() {
    using namespace age::runtime;
    namespace k32 = age::runtime::win32::kernel32;
    namespace rt = age::generated::rt;

    ProcessState process;

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);

    const std::uint32_t fls_alloc = dynamic_export_handle("FlsAlloc");
    const std::uint32_t fls_get = dynamic_export_handle("FlsGetValue");
    const std::uint32_t fls_set = dynamic_export_handle("FlsSetValue");
    const std::uint32_t fls_free = dynamic_export_handle("FlsFree");
    auto call_alloc = rt::resolve_fn<std::uint32_t(std::uint32_t)>(fls_alloc);
    auto call_get =
        rt::resolve_fn<std::uint32_t(std::uint32_t)>(fls_get);
    auto call_set =
        rt::resolve_fn<std::uint32_t(std::uint32_t, std::uint32_t)>(fls_set);
    auto call_free = rt::resolve_fn<std::uint32_t(std::uint32_t)>(fls_free);
    check(call_alloc == &rt::dyn_shim_FlsAlloc &&
              call_get == &rt::dyn_shim_FlsGetValue &&
              call_set == &rt::dyn_shim_FlsSetValue &&
              call_free == &rt::dyn_shim_FlsFree,
          "resolve_fn: typed pointer is the generated flat boundary wrapper");
    const std::uint32_t index = call_alloc(0x004F0B48u);
    check(index == 0u, "resolve_fn: FlsAlloc via dynamic handle works");
    check(call_set(index, 0xCAFEBABEu) == 1u,
          "resolve_fn: FlsSetValue via dynamic handle works");
    check(call_get(index) == 0xCAFEBABEu,
          "resolve_fn: FlsGetValue via dynamic handle works");
    check(call_free(index) == 1u,
          "resolve_fn: FlsFree via dynamic handle works");

    auto call_gpa =
        rt::resolve_fn<std::uint32_t(std::uint32_t, std::uint32_t)>(
            dynamic_export_handle("GetProcAddress"));
    check(call_gpa == &rt::dyn_shim_GetProcAddress,
          "resolve_fn: GetProcAddress itself is dispatched dynamically");
    auto call_enc = rt::resolve_fn<std::uint32_t(std::uint32_t)>(
        dynamic_export_handle("EncodePointer"));
    auto call_dec = rt::resolve_fn<std::uint32_t(std::uint32_t)>(
        dynamic_export_handle("DecodePointer"));
    check(call_dec(call_enc(index)) == index,
          "resolve_fn: Encode/Decode dynamic wrappers roundtrip");
    (void)k32::DecodePointer;
}

void guard_resolve_fn_guest_table() {
    using namespace age::runtime;

    ProcessState process;

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);

    const auto* entry =
        age::generated::dispatch::lookup_guest_fn(0x004015E0u);
    check(entry != nullptr && entry->ea == 0x004015E0u,
          "guest dispatch table: lookup finds 0x004015E0");
    check(age::generated::dispatch::lookup_guest_fn(0x00400000u) == nullptr,
          "guest dispatch table: non-entry image EA is rejected");
    check(age::generated::dispatch::lookup_guest_fn(0x004015E1u) == nullptr,
          "guest dispatch table: mid-function EA is rejected");

    const std::uint32_t page = map_zero_page(process, 0x60080000u);
    check(page == 0x60080000u, "guest dispatch: map page for u32 function");
    if (page != 0u) {
        auto fn = age::generated::rt::resolve_fn<std::uint32_t(std::uint32_t)>(
            0x004015E0u);
        check(fn == &age::generated::guest_fn_004015E0,
              "resolve_fn: u32(ecx) guest target returns its host pointer");
        check(fn(page) == age::generated::guest_fn_004015E0(page),
              "resolve_fn: u32(ecx) result matches the direct guest call");
    }

    const std::uint32_t fpage = map_zero_page(process, 0x60081000u);
    check(fpage == 0x60081000u, "guest dispatch: map page for double function");
    if (fpage != 0u) {
        put32(process, fpage + 0x488u, 0u);
        put32(process, fpage + 0x4E0u, 0x3F800000u);  // float 1.0f
        auto fn = age::generated::rt::resolve_fn<double(std::uint32_t)>(
            0x00418290u);
        check(fn == &age::generated::guest_fn_00418290,
              "resolve_fn: double(u32) guest target returns its host pointer");
        const double via_resolve = fn(fpage);
        const double direct = age::generated::guest_fn_00418290(fpage);
        check(via_resolve == direct && via_resolve == 1.0,
              "resolve_fn: double(u32) result matches the direct guest call");
    }

    auto fn_double_arg = age::generated::rt::resolve_fn<double(double)>(
        0x004E7F70u);
    check(fn_double_arg == &age::generated::guest_fn_004E7F70,
          "resolve_fn: double(double) guest target matches its prototype tag");
    auto fn_u64_ret = age::generated::rt::resolve_fn<
        std::uint64_t(std::uint32_t, std::uint32_t, std::uint32_t,
                      std::uint32_t)>(0x004EE9D0u);
    check(fn_u64_ret == &age::generated::guest_fn_004EE9D0,
          "resolve_fn: u64(u32,u32,u32,u32) guest target matches its prototype tag");
    auto fn_u64_arg = age::generated::rt::resolve_fn<
        std::uint32_t(std::uint64_t)>(0x004C01B0u);
    check(fn_u64_arg == &age::generated::guest_fn_004C01B0,
          "resolve_fn: u32(u64) guest target matches its prototype tag");
}

int run_death_case(const std::string& name) {
    using namespace age::runtime;
    namespace dd = age::runtime::dynamic_dispatch;
    namespace layout = age::runtime::layout;

    ProcessState process;

    process.set_guest_fn_lookup(&age::generated::dispatch::resolve_guest_call);
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    if (name == "sig_mismatch") {
        const std::uint32_t handle = dynamic_export_handle("FlsSetValue");
        auto fn = dd::resolve_fn<std::uint32_t(std::uint32_t)>(handle);
        (void)fn;
        return 0;
    }
    if (name == "bad_target_zero") {
        auto fn = dd::resolve_fn<std::uint32_t()>(0u);
        (void)fn;
        return 0;
    }
    if (name == "unaligned_handle") {
        auto fn = dd::resolve_fn<std::uint32_t()>(
            layout::kDynamicShimBase + 1u);
        (void)fn;
        return 0;
    }
    if (name == "non_entry_image") {
        auto fn = dd::resolve_fn<std::uint32_t()>(0x00400000u);
        (void)fn;
        return 0;
    }
    return 2;
}

void check_death_case(const char* exe_path, const char* case_name,
                      std::initializer_list<const char*> needles) {
    const std::filesystem::path log =
        std::filesystem::temp_directory_path() /
        (std::string("age_engine_l0_death_") + case_name + ".log");
    std::error_code ec;
    std::filesystem::remove(log, ec);
    const std::string inner = "\"" + std::string(exe_path) + "\" --death " +
                              case_name + " 2> \"" + log.string() + "\"";
#ifdef _WIN32
    // cmd /c strips the outermost quote pair; wrap the whole command once more.
    const std::string command = "\"" + inner + "\"";
#else
    const std::string command = inner;
#endif
    const int rc = std::system(command.c_str());
    check(rc != 0,
          (std::string("resolve_fn fail-closed ") + case_name +
           ": child aborts with non-zero exit")
              .c_str());
    std::ifstream in(log, std::ios::binary);
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();
    for (const char* needle : needles) {
        check(text.find(needle) != std::string::npos,
              (std::string("resolve_fn fail-closed ") + case_name +
               ": diagnostic contains " + needle)
                  .c_str());
    }
    std::filesystem::remove(log, ec);
}

void guard_resolve_fn_fail_closed(const char* exe_path) {
    check_death_case(exe_path, "sig_mismatch",
                     {"expected_sig=", "got_sig=", "module=kernel32",
                      "name=FlsSetValue"});
    check_death_case(exe_path, "bad_target_zero",
                     {"target=0x00000000", "expected_sig=",
                      "target outside dynamic shim, COM thunk and PE image ranges"});
    check_death_case(exe_path, "unaligned_handle",
                     {"unaligned/out-of-range dynamic shim handle"});
    check_death_case(exe_path, "non_entry_image",
                     {"PE image target is not a generated guest_fn entry"});
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--death") {
        return run_death_case(argv[2]);
    }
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
    guard_get_proc_address_and_pointer_codec();
    guard_fls_tls_semantics();
    guard_resolve_fn_dispatch();
    guard_resolve_fn_guest_table();
    guard_resolve_fn_fail_closed(argc > 0 ? argv[0] : "");
    if (g_failures != 0) {
        std::printf("%d guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine runtime L0 guard: all checks passed\n");
    return 0;
}
