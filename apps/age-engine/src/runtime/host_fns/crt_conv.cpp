// Hand-written host ("host_override") bodies for the CRT integer conversion
// helpers:
//   _itoa_s  0x004E8D8C  (value, buffer, buffer_count, radix) -> errno_t/u32
//   xtoa_s   0x004E8CD2  (private helper)               -> loud trap
//
// _itoa_s follows the MSVC semantics: EINVAL (22) for a null/zero-length
// buffer or an out-of-range radix, ERANGE (34) when the output (sign + digits
// + NUL) does not fit, and 0 on success. The sign is applied only for radix 10
// on a negative 32-bit value; other radices format the unsigned 32-bit value.
// xtoa_s was the private conversion helper that the original _itoa_s wrapper
// called. It is superseded by the host _itoa_s body and must never run: its
// definition aborts loudly if a stale generated caller reaches it.

#include "functions.hpp"
#include "runtime/age_engine_generated_runtime.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace age::generated {
namespace {

constexpr std::uint32_t kEINVAL = 22u;
constexpr std::uint32_t kERANGE = 34u;

[[noreturn]] void fail_guest_range(const char* name, const char* which,
                                   std::uint32_t address, std::uint32_t size) {
    std::fprintf(stderr,
                 "age-engine host_fn %s: invalid guest %s range "
                 "[0x%08X, +0x%08X)\n",
                 name, which, static_cast<unsigned>(address),
                 static_cast<unsigned>(size));
    std::fflush(stderr);
    std::abort();
}

// Buffer is already known to be a writable non-empty guest range.
void store_guest_byte(std::uint32_t address, char value) {
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    memory.base()[address] = static_cast<unsigned char>(value);
}

}  // namespace

std::uint32_t guest_fn_004E8D8C(std::uint32_t value, std::uint32_t buffer,
                                std::uint32_t buffer_count,
                                std::uint32_t radix) {
    // _itoa_s(buffer, size, radix) validation order: null buffer or a zero
    // size is EINVAL before any memory access, then the guest range must be
    // writable, then the radix is checked (and Buffer[0] zeroed on failure).
    if (buffer == 0u || buffer_count == 0u) return kEINVAL;
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    if (!memory.range_writable(buffer, buffer_count)) {
        fail_guest_range("_itoa_s", "buffer", buffer, buffer_count);
    }
    if (radix < 2u || radix > 36u) {
        store_guest_byte(buffer, '\0');
        return kEINVAL;
    }

    const bool negative =
        radix == 10u && static_cast<std::int32_t>(value) < 0;
    // Unsigned magnitude: 0u - value is well-defined for INT32_MIN too.
    std::uint32_t magnitude = negative ? (0u - value) : value;

    char digits[33];
    std::size_t count = 0;
    do {
        const std::uint32_t digit = magnitude % radix;
        magnitude /= radix;
        digits[count++] =
            static_cast<char>(digit < 10u ? ('0' + digit)
                                          : ('a' + (digit - 10u)));
    } while (magnitude != 0u);

    const std::size_t total =
        count + (negative ? std::size_t{1} : std::size_t{0}) + 1u;
    if (total > buffer_count) {
        store_guest_byte(buffer, '\0');
        return kERANGE;
    }

    std::size_t out = 0;
    if (negative) store_guest_byte(buffer + static_cast<std::uint32_t>(out++), '-');
    for (std::size_t i = count; i > 0; --i) {
        store_guest_byte(buffer + static_cast<std::uint32_t>(out++),
                         digits[i - 1u]);
    }
    store_guest_byte(buffer + static_cast<std::uint32_t>(out), '\0');
    return 0u;
}

std::uint32_t guest_fn_004E8CD2(std::uint32_t ecx, std::uint32_t arg0,
                                std::uint32_t arg1, std::uint32_t arg2) {
    // xtoa_s is a private helper superseded by the host _itoa_s body. It was
    // intentionally stopped from being generated; reaching this definition
    // means a caller still jumps into the dead helper. Trap loudly instead of
    // silently producing a wrong string.
    std::fprintf(stderr,
                 "age-engine host_fn 0x004E8CD2 xtoa_s is a dead helper and "
                 "must not be called (ecx=0x%08X arg0=0x%08X arg1=0x%08X "
                 "arg2=0x%08X)\n",
                 static_cast<unsigned>(ecx), static_cast<unsigned>(arg0),
                 static_cast<unsigned>(arg1), static_cast<unsigned>(arg2));
    std::fflush(stderr);
    std::abort();
    return 0u;
}

double guest_fn_004E8E61(std::uint32_t s) {
    if (s == 0u) fail_guest_range("_atof", "string", 0u, 1u);
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    std::string text;
    std::uint32_t addr = s;
    for (;;) {
        if (!memory.range_readable(addr, 1u)) {
            fail_guest_range("_atof", "string", s, (addr - s) + 1u);
        }
        const char ch = static_cast<char>(memory.base()[addr]);
        if (ch == '\0') break;
        text.push_back(ch);
        ++addr;
        if (addr == 0u) {
            fail_guest_range("_atof", "string", s, 0u);
        }
    }
    return std::strtod(text.c_str(), nullptr);
}

}  // namespace age::generated
