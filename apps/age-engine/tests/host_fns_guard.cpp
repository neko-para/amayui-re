// Host-implemented CRT functions guard: executes the real host_override
// guest_fn_* definitions for _memset (0x004E7400), _memcpy (0x004E74B0),
// _memcpy_0 (0x004E78E0) and _itoa_s (0x004E8D8C) through the real
// MemoryArena. Covers n == 0 (returns dst without touching memory),
// overlapping copies in both directions (memmove semantics), a copy/fill
// across a page boundary, memset's low-byte conversion, return dst, and
// MSVC _itoa_s digits/sign/radix/ERANGE/EINVAL contracts.

#include <cstdint>
#include <cstdio>
#include <string>

#include "functions.hpp"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"

namespace {

using age::runtime::MemoryArena;
using age::runtime::ProcessState;
using age::runtime::ThreadActivation;

int g_failures = 0;

void check(bool condition, const char* label) {
    if (condition) return;
    ++g_failures;
    std::printf("FAIL %s\n", label);
}

std::uint8_t read_byte(ProcessState& process, std::uint32_t address) {
    const auto value = process.memory().rd8(address);
    check(value.has_value(), "read_byte: committed address");
    return value.has_value() ? *value : 0u;
}

void write_byte(ProcessState& process, std::uint32_t address,
                std::uint8_t value) {
    check(process.memory().wr8(address, value), "write_byte: write succeeds");
}

void write_bytes(ProcessState& process, std::uint32_t address,
                 const char* text, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        write_byte(process, static_cast<std::uint32_t>(address + i),
                   static_cast<std::uint8_t>(text[i]));
    }
}

bool bytes_are(ProcessState& process, std::uint32_t address, const char* text,
               std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        if (read_byte(process, static_cast<std::uint32_t>(address + i)) !=
            static_cast<std::uint8_t>(text[i])) {
            return false;
        }
    }
    return true;
}

bool bytes_filled(ProcessState& process, std::uint32_t address,
                  std::uint8_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        if (read_byte(process, static_cast<std::uint32_t>(address + i)) !=
            value) {
            return false;
        }
    }
    return true;
}

void guard_memcpy_impl(const char* name, std::uint32_t (*fn)(std::uint32_t,
                                                             std::uint32_t,
                                                             std::uint32_t),
                       ProcessState& process, std::uint32_t base) {
    const std::uint32_t src = base + 0x200u;
    const std::uint32_t dst = base + 0x300u;
    for (std::uint32_t i = 0; i < 0x40u; ++i) {
        write_byte(process, src + i, static_cast<std::uint8_t>(i * 3u + 1u));
        write_byte(process, dst + i, 0xEEu);
    }
    write_byte(process, dst - 1u, 0xEEu);
    write_byte(process, dst + 0x40u, 0xEEu);
    const std::uint32_t result = fn(dst, src, 0x40u);
    check(result == dst, name);
    bool copied = true;
    for (std::uint32_t i = 0; i < 0x40u; ++i) {
        if (read_byte(process, dst + i) !=
            static_cast<std::uint8_t>(i * 3u + 1u)) {
            copied = false;
            break;
        }
    }
    check(copied, "copy: exact bytes");
    check(read_byte(process, dst - 1u) == 0xEEu &&
              read_byte(process, dst + 0x40u) == 0xEEu,
          "copy: sentinels outside [dst, dst + n) untouched");
    check(read_byte(process, src) == 1u &&
              read_byte(process, src + 0x3Fu) ==
                  static_cast<std::uint8_t>(0x3Fu * 3u + 1u),
          "copy: source unchanged");

    // n == 0 returns dst even when the pointer values name no guest memory.
    const std::string n0_label =
        std::string(name) + ": n == 0 returns dst (invalid pointers untouched)";
    check(fn(0xFFFFFFFFu, 0u, 0u) == 0xFFFFFFFFu, n0_label.c_str());
    write_byte(process, dst, 0x77u);
    check(fn(dst, src, 0u) == dst && read_byte(process, dst) == 0x77u,
          "copy: n == 0 leaves the destination byte unchanged");

    // Overlapping copy, destination above source (memmove forward case).
    const std::uint32_t buf = base + 0x400u;
    write_bytes(process, buf, "0123456789", 10u);
    check(fn(buf + 2u, buf, 6u) == buf + 2u,
          "copy: overlapping forward returns dst");
    check(bytes_are(process, buf, "0101234589", 10u),
          "copy: overlapping forward is memmove-correct");

    // Overlapping copy, destination below source (memmove backward case).
    write_bytes(process, buf, "0123456789", 10u);
    check(fn(buf, buf + 2u, 6u) == buf,
          "copy: overlapping backward returns dst");
    check(bytes_are(process, buf, "2345676789", 10u),
          "copy: overlapping backward is memmove-correct");

    // Copy across the boundary between two committed guest pages.
    const std::uint32_t page_edge = base + 0x1000u - 4u;
    for (std::uint32_t i = 0; i < 8u; ++i) {
        write_byte(process, src + i, static_cast<std::uint8_t>(0xA0u + i));
    }
    check(fn(page_edge, src, 8u) == page_edge,
          "copy: page-boundary copy returns dst");
    bool crossing = true;
    for (std::uint32_t i = 0; i < 8u; ++i) {
        if (read_byte(process, page_edge + i) !=
            static_cast<std::uint8_t>(0xA0u + i)) {
            crossing = false;
            break;
        }
    }
    check(crossing, "copy: page-boundary copy crosses into the next page");
}

void guard_memset(ProcessState& process, std::uint32_t base) {
    const std::uint32_t buf = base + 0x600u;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        write_byte(process, buf + i, 0xAAu);
    }
    check(age::generated::guest_fn_004E7400(buf + 2u, 0x5Au, 5u) == buf + 2u,
          "memset: returns dst");
    bool exact = read_byte(process, buf) == 0xAAu &&
                 read_byte(process, buf + 1u) == 0xAAu;
    for (std::uint32_t i = 2u; i < 7u; ++i) {
        exact = exact && read_byte(process, buf + i) == 0x5Au;
    }
    exact = exact && bytes_filled(process, buf + 7u, 0xAAu, 9u);
    check(exact, "memset: only [dst, dst + n) changed");
    check(read_byte(process, buf - 1u) == 0x00u,
          "memset: byte before dst untouched");

    // memset takes int c and converts it to unsigned char.
    for (std::uint32_t i = 0; i < 8u; ++i) {
        write_byte(process, buf + i, 0x00u);
    }
    check(age::generated::guest_fn_004E7400(buf, 0x1234u, 4u) == buf,
          "memset: c above 0xFF returns dst");
    check(bytes_filled(process, buf, 0x34u, 4u) &&
              read_byte(process, buf + 4u) == 0x00u,
          "memset: c is truncated to its low byte");

    // n == 0 returns dst even for an unmapped/invalid destination.
    check(age::generated::guest_fn_004E7400(0xDEADBEEFu, 0x5Au, 0u) ==
              0xDEADBEEFu,
          "memset: n == 0 returns dst without touching memory");
    write_byte(process, buf, 0x77u);
    check(age::generated::guest_fn_004E7400(buf, 0x5Au, 0u) == buf &&
              read_byte(process, buf) == 0x77u,
          "memset: n == 0 leaves the destination byte unchanged");

    // Fill across the page boundary.
    const std::uint32_t page_edge = base + 0x1000u - 3u;
    for (std::uint32_t i = 0; i < 6u; ++i) {
        write_byte(process, page_edge + i, 0x00u);
    }
    check(age::generated::guest_fn_004E7400(page_edge, 0x6Bu, 6u) == page_edge,
          "memset: page-boundary fill returns dst");
    check(bytes_filled(process, page_edge, 0x6Bu, 6u),
          "memset: page-boundary fill crosses into the next page");
}

std::string read_c_string(ProcessState& process, std::uint32_t address) {
    std::string out;
    for (std::uint32_t i = 0; i < 64u; ++i) {
        const auto value = process.memory().rd8(address + i);
        if (!value.has_value() || *value == 0u) break;
        out.push_back(static_cast<char>(*value));
    }
    return out;
}

void guard_itoa_s(ProcessState& process, std::uint32_t base) {
    using age::generated::guest_fn_004E8D8C;
    const std::uint32_t buf = base + 0x800u;
    auto fill = [&](std::uint32_t address, std::uint32_t n,
                    std::uint8_t value) {
        for (std::uint32_t i = 0; i < n; ++i) {
            write_byte(process, address + i, value);
        }
    };
    auto expect_ok = [&](std::uint32_t value, std::uint32_t radix,
                         const char* expected, const char* label) {
        fill(buf, 48u, 0xCCu);
        const std::uint32_t result = guest_fn_004E8D8C(value, buf, 40u, radix);
        check(result == 0u, label);
        const std::string text = read_c_string(process, buf);
        const bool equal = text == expected;
        if (!equal) {
            std::printf("FAIL %s: got '%s' expected '%s'\n", label,
                        text.c_str(), expected);
        }
        check(equal, "itoa_s: exact digits");
        check(read_byte(process, buf + static_cast<std::uint32_t>(text.size())) ==
                  0u,
              "itoa_s: NUL terminated");
        check(read_byte(process, buf + 40u) == 0xCCu,
              "itoa_s: does not write past the reported size");
    };

    expect_ok(0u, 10u, "0", "itoa_s decimal zero");
    expect_ok(12345u, 10u, "12345", "itoa_s decimal positive");
    expect_ok(static_cast<std::uint32_t>(-123), 10u, "-123",
              "itoa_s decimal negative");
    expect_ok(0x80000000u, 10u, "-2147483648",
              "itoa_s decimal INT32_MIN");
    expect_ok(0xDEADBEEFu, 16u, "deadbeef", "itoa_s hex lowercase");
    expect_ok(255u, 16u, "ff", "itoa_s hex ff");
    expect_ok(5u, 2u, "101", "itoa_s binary");
    expect_ok(42u, 2u, "101010", "itoa_s binary 42");
    expect_ok(1295u, 36u, "zz", "itoa_s radix 36");
    expect_ok(71u, 36u, "1z", "itoa_s radix 36 mixed");
    expect_ok(0xFFFFFFFFu, 16u, "ffffffff",
              "itoa_s non-decimal is unsigned");

    // Exact fit: "12345" + NUL is 6 bytes.
    fill(buf, 16u, 0xCCu);
    check(guest_fn_004E8D8C(12345u, buf, 6u, 10u) == 0u,
          "itoa_s exact buffer size succeeds");
    check(read_c_string(process, buf) == "12345",
          "itoa_s exact buffer size writes the string");

    // Too small: ERANGE (34) and Buffer[0] = '\0'.
    fill(buf, 16u, 0xCCu);
    check(guest_fn_004E8D8C(12345u, buf, 5u, 10u) == 34u,
          "itoa_s too-small buffer returns ERANGE");
    check(read_byte(process, buf) == 0u,
          "itoa_s too-small buffer zeroes Buffer[0]");
    fill(buf, 16u, 0xCCu);
    check(guest_fn_004E8D8C(0x80000000u, buf, 11u, 10u) == 34u,
          "itoa_s INT32_MIN one byte short returns ERANGE");
    check(read_byte(process, buf) == 0u,
          "itoa_s INT32_MIN one byte short zeroes Buffer[0]");

    // Invalid radix: EINVAL (22) and Buffer[0] = '\0'.
    for (const std::uint32_t radix : {0u, 1u, 37u, 100u}) {
        fill(buf, 8u, 0xCCu);
        check(guest_fn_004E8D8C(123u, buf, 8u, radix) == 22u,
              "itoa_s invalid radix returns EINVAL");
        check(read_byte(process, buf) == 0u,
              "itoa_s invalid radix zeroes Buffer[0]");
    }

    // NULL buffer / zero size: EINVAL (22), without touching memory.
    check(guest_fn_004E8D8C(123u, 0u, 16u, 10u) == 22u,
          "itoa_s NULL buffer returns EINVAL");
    check(guest_fn_004E8D8C(123u, 0u, 0u, 10u) == 22u,
          "itoa_s NULL buffer zero size returns EINVAL");
    fill(buf, 8u, 0xCCu);
    check(guest_fn_004E8D8C(123u, buf, 0u, 10u) == 22u,
          "itoa_s zero size returns EINVAL");
    check(read_byte(process, buf) == 0xCCu,
          "itoa_s zero size leaves the buffer untouched");
}

void guard_arena_ranges(ProcessState& process, std::uint32_t base) {
    MemoryArena& memory = process.memory();
    check(memory.range_readable(base, 0x2000u),
          "arena range: committed region is readable");
    check(memory.range_writable(base, 0x2000u),
          "arena range: committed region is writable");
    check(memory.range_readable(base, 0u) && memory.range_writable(base, 0u),
          "arena range: size 0 is accepted");
    check(!memory.range_readable(0xFFFFFFF0u, 0x20u),
          "arena range: 32-bit wrap is rejected");
    check(!memory.range_writable(base, 0x2001u),
          "arena range: range beyond the mapped region is rejected");
    check(!memory.range_readable(base + 0x2000u, 1u),
          "arena range: uncommitted address is rejected");
}

}  // namespace

int main() {
    ProcessState process;
    auto thread = process.create_thread();
    ThreadActivation active(*thread);
    const std::uint32_t base = process.memory().virtual_alloc(0x2000u);
    check(base != 0u, "arena: two-page allocation succeeds");

    guard_arena_ranges(process, base);
    guard_itoa_s(process, base);
    guard_memset(process, base);
    guard_memcpy_impl("_memcpy: returns dst", &age::generated::guest_fn_004E74B0,
                      process, base);
    guard_memcpy_impl("_memcpy_0: returns dst",
                      &age::generated::guest_fn_004E78E0, process, base);

    if (g_failures != 0) {
        std::printf("%d host-fns guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine-host-fns guard: all checks passed\n");
    return 0;
}
