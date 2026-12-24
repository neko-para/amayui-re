// Hand-written host ("host_override") bodies for the first batch of CRT
// memory helpers. The generated declarations live in functions.hpp and match
// the guest cdecl ABI (three 32-bit stack arguments, u32 return):
//   _memset  0x004E7400  (dst, c, n) -> dst
//   _memcpy  0x004E74B0  (dst, src, n) -> dst
//   _memcpy_0 0x004E78E0 (dst, src, n) -> dst
//
// The generated guest bodies for these EAs are replaced by the emitter. These
// definitions are what the emitted callers (and the dispatch table) link to.

#include "functions.hpp"
#include "runtime/age_engine_generated_runtime.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace age::generated {
namespace {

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

std::uint32_t copy_guest_bytes(const char* name, std::uint32_t dst,
                               std::uint32_t src, std::uint32_t n) {
    // A zero length still returns dst, without requiring the (unused)
    // pointers to name committed guest memory.
    if (n == 0u) return dst;
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    if (!memory.range_readable(src, n)) {
        fail_guest_range(name, "source", src, n);
    }
    if (!memory.range_writable(dst, n)) {
        fail_guest_range(name, "destination", dst, n);
    }
    // std::memmove makes overlapping source/destination (both directions)
    // well-defined, matching the i386 rep movsb behavior.
    std::memmove(memory.base() + dst, memory.base() + src, n);
    return dst;
}

std::uint32_t strlen_guest_bytes(const char* name, std::uint32_t s) {
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    for (std::uint64_t offset = 0;; ++offset) {
        const std::uint64_t ea = static_cast<std::uint64_t>(s) + offset;
        if (ea > 0xFFFFFFFFull) {
            fail_guest_range(name, "string", s,
                             offset > 0xFFFFFFFFull
                                 ? 0xFFFFFFFFu
                                 : static_cast<std::uint32_t>(offset));
        }
        const auto byte = memory.rd8(static_cast<std::uint32_t>(ea));
        if (!byte.has_value()) {
            fail_guest_range(name, "string", s,
                             offset > 0xFFFFFFFFull
                                 ? 0xFFFFFFFFu
                                 : static_cast<std::uint32_t>(offset + 1u));
        }
        if (*byte == 0u) return static_cast<std::uint32_t>(offset);
    }
}

std::uint32_t fill_guest_bytes(const char* name, std::uint32_t dst,
                               std::uint32_t value, std::uint32_t n) {
    if (n == 0u) return dst;
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    if (!memory.range_writable(dst, n)) {
        fail_guest_range(name, "destination", dst, n);
    }
    std::memset(memory.base() + dst, static_cast<int>(value), n);
    return dst;
}

}  // namespace

std::uint32_t guest_fn_004E7400(std::uint32_t arg0, std::uint32_t arg1,
                                std::uint32_t arg2) {
    // _memset(dst, c, n)
    return fill_guest_bytes("_memset", arg0, arg1, arg2);
}

std::uint32_t guest_fn_004E74B0(std::uint32_t arg0, std::uint32_t arg1,
                                std::uint32_t arg2) {
    // _memcpy(dst, src, n)
    return copy_guest_bytes("_memcpy", arg0, arg1, arg2);
}

std::uint32_t guest_fn_004E78E0(std::uint32_t arg0, std::uint32_t arg1,
                                std::uint32_t arg2) {
    // _memcpy_0(dst, src, n)
    return copy_guest_bytes("_memcpy_0", arg0, arg1, arg2);
}

std::uint32_t guest_fn_004F4620(std::uint32_t arg0) {
    // _strlen(s)
    return strlen_guest_bytes("_strlen", arg0);
}

}  // namespace age::generated
