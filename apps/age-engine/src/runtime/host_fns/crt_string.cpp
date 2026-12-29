// Hand-written host ("host_override") bodies for the CRT string helpers.
// Byte-by-byte checked MemoryArena::rd8() reads keep guest-memory safety
// identical to crt_memory.cpp and abort loudly on any unreadable guest byte.
//
//   _strstr   0x004E6F30  (haystack, needle) -> first match EA or 0
//   _strcspn  0x004F7C70  (str, control) -> length before first control byte
//   _strpbrk  0x004F9AB0  (ecx, str, control) -> first match EA or 0
//   _strrchr  0x00506A30  (ecx, str, ch) -> last match EA (incl. '\0') or 0
//
// Note: `ecx` in 0x004F9AB0 and 0x00506A30 is a spurious inferred register
// parameter matching the generated declarations in functions.hpp; ignore it.

#include "functions.hpp"
#include "runtime/age_engine_generated_runtime.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace age::generated {
namespace {

using ::age::runtime::MemoryArena;

[[noreturn]] void fail_guest_byte(const char* name, const char* which,
                                  std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine host_fn %s: invalid guest %s byte at 0x%08X\n",
                 name, which, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

std::uint8_t read_guest_byte(const MemoryArena& memory, const char* name,
                             const char* which, std::uint32_t address) {
    const auto byte = memory.rd8(address);
    if (!byte.has_value()) {
        fail_guest_byte(name, which, address);
    }
    return *byte;
}

}  // namespace

std::uint32_t guest_fn_004E6F30(std::uint32_t arg0, std::uint32_t arg1) {
    // _strstr(const char* haystack, const char* needle)
    constexpr const char* kName = "_strstr";
    const MemoryArena& memory = ::age::runtime::current_process().memory();

    // Read needle[0] first; an empty needle returns haystack immediately
    // without touching haystack memory (matches MSVC _strstr).
    const std::uint8_t first_needle =
        read_guest_byte(memory, kName, "needle", arg1);
    if (first_needle == 0u) {
        return arg0;
    }

    for (std::uint32_t h_off = 0;; ++h_off) {
        const std::uint32_t candidate = arg0 + h_off;
        const std::uint8_t h_ch =
            read_guest_byte(memory, kName, "haystack", candidate);
        if (h_ch == 0u) {
            return 0u;
        }
        if (h_ch != first_needle) {
            continue;
        }
        for (std::uint32_t n_off = 1u;; ++n_off) {
            const std::uint8_t n_ch =
                read_guest_byte(memory, kName, "needle", arg1 + n_off);
            if (n_ch == 0u) {
                return candidate;
            }
            const std::uint8_t cur_h =
                read_guest_byte(memory, kName, "haystack", candidate + n_off);
            if (cur_h != n_ch) {
                break;
            }
        }
    }
}

std::uint32_t guest_fn_004F7C70(std::uint32_t arg0, std::uint32_t arg1) {
    // _strcspn(const char* str, const char* control)
    constexpr const char* kName = "_strcspn";
    const MemoryArena& memory = ::age::runtime::current_process().memory();

    std::array<bool, 256> reject{};
    for (std::uint32_t i = 0;; ++i) {
        const std::uint8_t c =
            read_guest_byte(memory, kName, "control", arg1 + i);
        if (c == 0u) break;
        reject[c] = true;
    }

    for (std::uint32_t i = 0;; ++i) {
        const std::uint8_t c =
            read_guest_byte(memory, kName, "string", arg0 + i);
        if (c == 0u || reject[c]) {
            return i;
        }
    }
}

std::uint32_t guest_fn_004F9AB0(std::uint32_t ecx, std::uint32_t arg0,
                                std::uint32_t arg1) {
    // _strpbrk(const char* str, const char* control)
    (void)ecx;
    constexpr const char* kName = "_strpbrk";
    const MemoryArena& memory = ::age::runtime::current_process().memory();

    std::array<bool, 256> accept{};
    for (std::uint32_t i = 0;; ++i) {
        const std::uint8_t c =
            read_guest_byte(memory, kName, "control", arg1 + i);
        if (c == 0u) break;
        accept[c] = true;
    }

    for (std::uint32_t i = 0;; ++i) {
        const std::uint32_t cur = arg0 + i;
        const std::uint8_t c = read_guest_byte(memory, kName, "string", cur);
        if (c == 0u) {
            return 0u;
        }
        if (accept[c]) {
            return cur;
        }
    }
}

std::uint32_t guest_fn_00506A30(std::uint32_t ecx, std::uint32_t arg0,
                                std::uint32_t arg1) {
    // _strrchr(const char* str, int ch)
    (void)ecx;
    constexpr const char* kName = "_strrchr";
    const MemoryArena& memory = ::age::runtime::current_process().memory();
    const std::uint8_t target = static_cast<std::uint8_t>(arg1 & 0xFFu);

    std::uint32_t last_ea = 0u;
    for (std::uint32_t i = 0;; ++i) {
        const std::uint32_t cur = arg0 + i;
        const std::uint8_t c = read_guest_byte(memory, kName, "string", cur);
        if (c == target) {
            last_ea = cur;
        }
        if (c == 0u) {
            return last_ea;
        }
    }
}

}  // namespace age::generated
