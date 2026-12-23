// Host-implemented CRT functions guard: executes the real host_override
// guest_fn_* definitions for _memset (0x004E7400), _memcpy (0x004E74B0),
// _memcpy_0 (0x004E78E0) and _itoa_s (0x004E8D8C) through the real
// MemoryArena. Covers n == 0 (returns dst without touching memory),
// overlapping copies in both directions (memmove semantics), a copy/fill
// across a page boundary, memset's low-byte conversion, return dst, and
// MSVC _itoa_s digits/sign/radix/ERANGE/EINVAL contracts.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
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

std::uint32_t lo_word(double value) {
    return static_cast<std::uint32_t>(std::bit_cast<std::uint64_t>(value));
}

std::uint32_t hi_word(double value) {
    return static_cast<std::uint32_t>(
        std::bit_cast<std::uint64_t>(value) >> 32);
}

bool near(double a, double b, double eps = 1e-12) {
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    if (a == b) return true;
    const double scale =
        std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
    return std::fabs(a - b) <= eps * scale;
}

double read_guest_double(ProcessState& process, std::uint32_t address) {
    const auto lo = process.memory().rd32(address);
    const auto hi = process.memory().rd32(address + 4u);
    if (!lo.has_value() || !hi.has_value()) {
        check(false, "read_guest_double: committed address");
        return 0.0;
    }
    const std::uint64_t bits =
        static_cast<std::uint64_t>(*lo) |
        (static_cast<std::uint64_t>(*hi) << 32);
    return std::bit_cast<double>(bits);
}

std::int32_t read_guest_int(ProcessState& process, std::uint32_t address) {
    const auto value = process.memory().rd32(address);
    check(value.has_value(), "read_guest_int: committed address");
    return static_cast<std::int32_t>(value.value_or(0u));
}

void guard_crt_math(ProcessState& process, std::uint32_t base) {
    using namespace age::generated;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    const double pi = 3.14159265358979323846264338327950288;
    const double e = 2.71828182845904523536028747135266250;

    const auto one = [&](const char* label,
                         double (*fn)(std::uint32_t, std::uint32_t),
                         double input, double expected) {
        const double got = fn(lo_word(input), hi_word(input));
        const bool ok = near(got, expected);
        if (!ok) {
            std::printf("FAIL %s: got %.17g expected %.17g\n", label, got,
                        expected);
        }
        check(ok, label);
    };
    const auto two = [&](const char* label,
                         double (*fn)(std::uint32_t, std::uint32_t,
                                      std::uint32_t, std::uint32_t),
                         double a, double b, double expected) {
        const double got =
            fn(lo_word(a), hi_word(a), lo_word(b), hi_word(b));
        const bool ok = near(got, expected);
        if (!ok) {
            std::printf("FAIL %s: got %.17g expected %.17g\n", label, got,
                        expected);
        }
        check(ok, label);
    };
    const auto ci1 = [&](const char* label, double (*fn)(double),
                         double input, double expected) {
        const double got = fn(input);
        const bool ok = near(got, expected);
        if (!ok) {
            std::printf("FAIL %s: got %.17g expected %.17g\n", label, got,
                        expected);
        }
        check(ok, label);
    };
    const auto ci2 = [&](const char* label, double (*fn)(double, double),
                         double first, double second, double expected) {
        const double got = fn(first, second);
        const bool ok = near(got, expected);
        if (!ok) {
            std::printf("FAIL %s: got %.17g expected %.17g\n", label, got,
                        expected);
        }
        check(ok, label);
    };

    // floor / ceil and their x87-less default fallbacks.
    one("floor: 3.7 -> 3", &guest_fn_004ED080, 3.7, 3.0);
    one("floor: -3.2 -> -4", &guest_fn_004ED080, -3.2, -4.0);
    one("floor: exact 2.0", &guest_fn_004ED080, 2.0, 2.0);
    one("floor: inf", &guest_fn_004ED080, inf, inf);
    one("floor: nan", &guest_fn_004ED080, nan, nan);
    one("floor_default: 3.7 -> 3", &guest_fn_00502D60, 3.7, 3.0);
    one("floor_default: -3.2 -> -4", &guest_fn_00502D60, -3.2, -4.0);
    one("ceil: 3.2 -> 4", &guest_fn_004EA1E0, 3.2, 4.0);
    one("ceil: -3.7 -> -3", &guest_fn_004EA1E0, -3.7, -3.0);
    one("ceil: exact 2.0", &guest_fn_004EA1E0, 2.0, 2.0);
    one("ceil: nan", &guest_fn_004EA1E0, nan, nan);
    one("ceil_default: 3.2 -> 4", &guest_fn_004FA0B2, 3.2, 4.0);
    one("ceil_default: -3.7 -> -3", &guest_fn_004FA0B2, -3.7, -3.0);

    // sqrt / fabs / basic transcendental wrappers and intrinsic entries.
    one("sqrt: 4 -> 2", &guest_fn_004E7F84, 4.0, 2.0);
    one("sqrt: 2", &guest_fn_004E7F84, 2.0, std::sqrt(2.0));
    one("sqrt: -1 -> nan", &guest_fn_004E7F84, -1.0, nan);
    ci1("CIsqrt: 9 -> 3", &guest_fn_004E7F70, 9.0, 3.0);
    ci1("CIsqrt: -4 -> nan", &guest_fn_004E7F70, -4.0, nan);
    one("fabs: -3.5 -> 3.5", &guest_fn_00511116, -3.5, 3.5);
    one("fabs: -inf -> inf", &guest_fn_00511116, -inf, inf);
    one("fabs: nan -> nan", &guest_fn_00511116, nan, nan);
    one("cos: 0 -> 1", &guest_fn_004E9C30, 0.0, 1.0);
    one("cos: pi -> -1", &guest_fn_004E9C30, pi, -1.0);
    one("sin: 0 -> 0", &guest_fn_004E9D60, 0.0, 0.0);
    one("sin: pi/2 -> 1", &guest_fn_004E9D60, pi / 2.0, 1.0);
    one("sin: -pi/2 -> -1", &guest_fn_004E9D60, -pi / 2.0, -1.0);
    one("log: 1 -> 0", &guest_fn_004ECDE0, 1.0, 0.0);
    one("log: e -> 1", &guest_fn_004ECDE0, e, 1.0);
    one("log: 0 -> -inf", &guest_fn_004ECDE0, 0.0, -inf);
    one("atan: 0 -> 0", &guest_fn_004ED410, 0.0, 0.0);
    one("atan: 1 -> pi/4", &guest_fn_004ED410, 1.0, pi / 4.0);
    one("atan: -1 -> -pi/4", &guest_fn_004ED410, -1.0, -pi / 4.0);
    one("exp: 0 -> 1", &guest_fn_004EED00, 0.0, 1.0);
    one("exp: 1 -> e", &guest_fn_004EED00, 1.0, e);
    one("exp: -inf -> 0", &guest_fn_004EED00, -inf, 0.0);
    one("acos: 1 -> 0", &guest_fn_004EEE60, 1.0, 0.0);
    one("acos: 0 -> pi/2", &guest_fn_004EEE60, 0.0, pi / 2.0);
    one("acos: -1 -> pi", &guest_fn_004EEE60, -1.0, pi);
    one("acos: 2 -> nan", &guest_fn_004EEE60, 2.0, nan);

    ci1("CIcos: 0 -> 1", &guest_fn_004E9C70, 0.0, 1.0);
    ci1("CIcos: pi -> -1", &guest_fn_004E9C70, pi, -1.0);
    ci1("CIsin: pi/2 -> 1", &guest_fn_004E9DA0, pi / 2.0, 1.0);
    ci1("CIsin: -pi/2 -> -1", &guest_fn_004E9DA0, -pi / 2.0, -1.0);
    ci1("CIlog: e -> 1", &guest_fn_004ECE20, e, 1.0);
    ci1("CIlog: 1 -> 0", &guest_fn_004ECE20, 1.0, 0.0);
    ci1("CIatan: 1 -> pi/4", &guest_fn_004ED450, 1.0, pi / 4.0);
    ci1("CIatan: -1 -> -pi/4", &guest_fn_004ED450, -1.0, -pi / 4.0);
    ci1("CIexp: 0 -> 1", &guest_fn_004EED3C, 0.0, 1.0);
    ci1("CIexp: 1 -> e", &guest_fn_004EED3C, 1.0, e);

    ci1("CIcos_pentium4: pi -> -1", &guest_fn_004F9AF0, pi, -1.0);
    ci1("CIsin_pentium4: pi/2 -> 1", &guest_fn_004F9CA0, pi / 2.0, 1.0);
    ci1("CIlog_pentium4: e -> 1", &guest_fn_00502AF0, e, 1.0);
    ci1("CIatan_pentium4: 1 -> pi/4", &guest_fn_00503AD0, 1.0, pi / 4.0);
    ci1("CIexp_pentium4: 1 -> e", &guest_fn_005060A0, 1.0, e);
    ci1("CIacos_pentium4: 0 -> pi/2", &guest_fn_00506360, 0.0, pi / 2.0);

    // Two-argument public wrappers / intrinsic entries.
    two("pow: 2^3 -> 8", &guest_fn_004E8030, 2.0, 3.0, 8.0);
    two("pow: 9^0.5 -> 3", &guest_fn_004E8030, 9.0, 0.5, 3.0);
    two("pow: (-2)^3 -> -8", &guest_fn_004E8030, -2.0, 3.0, -8.0);
    two("pow: 2^-1 -> 0.5", &guest_fn_004E8030, 2.0, -1.0, 0.5);
    two("pow: 0^0 -> 1", &guest_fn_004E8030, 0.0, 0.0, 1.0);
    two("fmod: 5.5,2 -> 1.5", &guest_fn_004E8CB0, 5.5, 2.0, 1.5);
    two("fmod: -5.5,2 -> -1.5", &guest_fn_004E8CB0, -5.5, 2.0, -1.5);
    two("fmod: 5.5,-2 -> 1.5", &guest_fn_004E8CB0, 5.5, -2.0, 1.5);
    two("fmod: 1,0 -> nan", &guest_fn_004E8CB0, 1.0, 0.0, nan);
    two("pow_pentium4: 2^10 -> 1024", &guest_fn_004F2929, 2.0, 10.0,
        1024.0);
    ci2("CIpow: 2^3 -> 8 (st1=base, st0=exponent)", &guest_fn_004E8070, 2.0,
        3.0, 8.0);
    ci2("CIpow: 3^2 -> 9 (argument order)", &guest_fn_004E8070, 3.0, 2.0,
        9.0);
    ci2("CIfmod: fmod(5.5,2) -> 1.5", &guest_fn_004E8CBA, 5.5, 2.0, 1.5);
    ci2("CIfmod: fmod(-5.5,2) -> -1.5", &guest_fn_004E8CBA, -5.5, 2.0,
        -1.5);
    ci2("CIpow_pentium4: 2^3 -> 8", &guest_fn_004F2910, 2.0, 3.0, 8.0);

    // _modf / __modf_default write the integer part to guest memory.
    const std::uint32_t dbl_out = base + 0x1400u;
    for (std::uint32_t i = 0; i < 16u; ++i) {
        write_byte(process, dbl_out + i, 0xCCu);
    }
    {
        const double frac =
            guest_fn_004E7D90(lo_word(3.75), hi_word(3.75), dbl_out);
        check(near(frac, 0.75), "modf: 3.75 fractional part 0.75");
        check(near(read_guest_double(process, dbl_out), 3.0),
              "modf: 3.75 writes integer part 3.0 to guest memory");
        check(read_byte(process, dbl_out + 8u) == 0xCCu,
              "modf: does not write past the 8-byte output");
        const double neg_frac =
            guest_fn_004E7D90(lo_word(-3.75), hi_word(-3.75), dbl_out);
        check(near(neg_frac, -0.75), "modf: -3.75 fractional part -0.75");
        check(near(read_guest_double(process, dbl_out), -3.0),
              "modf: -3.75 writes integer part -3.0");
        const double inf_frac =
            guest_fn_004E7D90(lo_word(inf), hi_word(inf), dbl_out);
        check(near(inf_frac, 0.0) && !std::signbit(inf_frac),
              "modf: +inf fractional part +0.0");
        check(near(read_guest_double(process, dbl_out), inf),
              "modf: +inf writes +inf integer part");
        const double nan_frac =
            guest_fn_004E7D90(lo_word(nan), hi_word(nan), dbl_out);
        check(std::isnan(nan_frac) &&
                  std::isnan(read_guest_double(process, dbl_out)),
              "modf: nan propagates to fraction and integer part");
    }
    {
        const double frac =
            guest_fn_004F1654(lo_word(7.125), hi_word(7.125), dbl_out);
        check(near(frac, 0.125), "modf_default: 7.125 fractional part 0.125");
        check(near(read_guest_double(process, dbl_out), 7.0),
              "modf_default: writes integer part 7.0 to guest memory");
    }

    // _frexp writes the exponent to guest memory; null exponent returns 0.0.
    const std::uint32_t int_out = base + 0x1420u;
    for (std::uint32_t i = 0; i < 8u; ++i) {
        write_byte(process, int_out + i, 0xCCu);
    }
    {
        const double frac =
            guest_fn_004EED8B(lo_word(8.0), hi_word(8.0), int_out);
        check(near(frac, 0.5), "frexp: 8 -> mantissa 0.5");
        check(read_guest_int(process, int_out) == 4,
              "frexp: 8 -> exponent 4 written to guest memory");
        check(read_byte(process, int_out + 4u) == 0xCCu,
              "frexp: does not write past the 4-byte output");
        const double neg =
            guest_fn_004EED8B(lo_word(-0.5), hi_word(-0.5), int_out);
        check(near(neg, -0.5) && read_guest_int(process, int_out) == 0,
              "frexp: -0.5 -> mantissa -0.5 exponent 0");
        const double zero =
            guest_fn_004EED8B(lo_word(0.0), hi_word(0.0), int_out);
        check(near(zero, 0.0) && read_guest_int(process, int_out) == 0,
              "frexp: 0 -> mantissa 0 exponent 0");
        check(guest_fn_004EED8B(lo_word(8.0), hi_word(8.0), 0u) == 0.0,
              "frexp: null exponent pointer returns 0.0");
    }

    // _ldexp.
    check(near(guest_fn_004EEB4C(lo_word(0.5), hi_word(0.5), 4u), 8.0),
          "ldexp: 0.5 * 2^4 -> 8");
    check(near(guest_fn_004EEB4C(lo_word(-0.75), hi_word(-0.75),
                                 2u),
               -3.0),
          "ldexp: -0.75 * 2^2 -> -3");
    check(near(guest_fn_004EEB4C(lo_word(1.0), hi_word(1.0), 1024u),
               inf),
          "ldexp: overflow -> inf");

    // __ftol2_sse / __ftol2_sse_excpt: trunc toward zero, 32-bit sentinel.
    const auto check_ftol32 = [&](const char* label, double input,
                                  std::uint32_t expected) {
        check(guest_fn_004E82C0(input) == expected, label);
        check(guest_fn_004E82DC(input) == expected, label);
    };
    check_ftol32("ftol2_sse: 3.9 -> 3", 3.9, 3u);
    check_ftol32("ftol2_sse: -3.9 -> -3", -3.9,
                 static_cast<std::uint32_t>(-3));
    check_ftol32("ftol2_sse: 2.5 -> 2", 2.5, 2u);
    check_ftol32("ftol2_sse: -2.5 -> -2", -2.5,
                 static_cast<std::uint32_t>(-2));
    check_ftol32("ftol2_sse: 2147483647.0", 2147483647.0, 0x7FFFFFFFu);
    check_ftol32("ftol2_sse: -2147483648.0", -2147483648.0, 0x80000000u);
    check_ftol32("ftol2_sse: 2147483648.0 out of range", 2147483648.0,
                 0x80000000u);
    check_ftol32("ftol2_sse: -2147483649.0 out of range", -2147483649.0,
                 0x80000000u);
    check_ftol32("ftol2_sse: +inf sentinel", inf, 0x80000000u);
    check_ftol32("ftol2_sse: -inf sentinel", -inf, 0x80000000u);
    check_ftol32("ftol2_sse: nan sentinel", nan, 0x80000000u);

    // __ftol2: 64-bit EDX:EAX result with INT64_MIN sentinel.
    const auto check_ftol64 = [&](const char* label, double input,
                                  std::uint64_t expected) {
        check(guest_fn_004E82F6(input) == expected, label);
    };
    check_ftol64("ftol2: 3.9 -> 3", 3.9, 3ull);
    check_ftol64("ftol2: -3.9 -> -3", -3.9,
                 static_cast<std::uint64_t>(static_cast<std::int64_t>(-3)));
    check_ftol64("ftol2: 9223372036854774784.0",
                 9223372036854774784.0, 9223372036854774784ull);
    check_ftol64("ftol2: -9223372036854774784.0", -9223372036854774784.0,
                 static_cast<std::uint64_t>(
                     static_cast<std::int64_t>(-9223372036854774784ll)));
    check_ftol64("ftol2: 9223372036854775808.0 out of range",
                 9223372036854775808.0, 0x8000000000000000ull);
    check_ftol64("ftol2: -9223372036854775808.0 min value",
                 -9223372036854775808.0, 0x8000000000000000ull);
    check_ftol64("ftol2: +inf sentinel", inf, 0x8000000000000000ull);
    check_ftol64("ftol2: -inf sentinel", -inf, 0x8000000000000000ull);
    check_ftol64("ftol2: nan sentinel", nan, 0x8000000000000000ull);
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
    guard_crt_math(process, base);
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
