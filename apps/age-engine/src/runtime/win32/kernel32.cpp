// age-engine Win32 semantic layer: kernel32 time.
//
// GetSystemTimeAsFileTime writes the current UTC wall clock as a 64-bit
// FILETIME (100 ns units since 1601-01-01) to the guest pointer.  A NULL
// output pointer is a safe no-op (the semantic layer returns 0).  A non-NULL
// pointer that cannot be written fails loudly rather than silently dropping
// the store.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "win32_shims.hpp"

namespace age::runtime::win32::kernel32 {
namespace {

// 1601-01-01 -> 1970-01-01 in 100 ns units.
constexpr std::uint64_t kFiletimeEpochDelta = 116444736000000000ull;

std::uint64_t current_filetime() {
    const auto since_epoch =
        std::chrono::system_clock::now().time_since_epoch();
    const auto nanos =
        std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch).count();
    const std::uint64_t wall_100ns =
        nanos > 0 ? static_cast<std::uint64_t>(nanos) / 100u : 0u;
    return wall_100ns + kFiletimeEpochDelta;
}

[[noreturn]] void filetime_write_failed(std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: kernel32!GetSystemTimeAsFileTime: "
                 "cannot write FILETIME at 0x%08X\n",
                 static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

}  // namespace

std::uint32_t GetSystemTimeAsFileTime(ThreadCtx& thread,
                                      std::uint32_t lpSystemTimeAsFileTime) {
    if (lpSystemTimeAsFileTime == 0) {
        return 0u;
    }
    if (thread.process == nullptr) {
        filetime_write_failed(lpSystemTimeAsFileTime);
    }
    const std::uint64_t filetime = current_filetime();
    auto& memory = thread.process->memory();
    if (!memory.wr32(lpSystemTimeAsFileTime,
                     static_cast<std::uint32_t>(filetime & 0xFFFFFFFFull)) ||
        !memory.wr32(lpSystemTimeAsFileTime + 4u,
                     static_cast<std::uint32_t>(filetime >> 32))) {
        filetime_write_failed(lpSystemTimeAsFileTime);
    }
    return 0u;
}

}  // namespace age::runtime::win32::kernel32
