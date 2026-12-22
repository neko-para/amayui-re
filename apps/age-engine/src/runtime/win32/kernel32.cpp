// age-engine Win32 semantic layer: kernel32 CRT-basics and time.
//
// GetSystemTimeAsFileTime writes the current UTC wall clock as a 64-bit
// FILETIME (100 ns units since 1601-01-01) to the guest pointer.  A NULL
// output pointer is a safe no-op (the semantic layer returns 0).
//
// The CRT startup chain (__security_init_cookie) also needs the process/thread
// identity, last-error state and monotonic clock APIs:
//   * GetCurrentProcessId -> fixed guest PID 0x00001000 (matches TEB+0x20)
//   * GetCurrentThreadId  -> thread.thread_id, or 1 when no id was assigned
//   * GetTickCount        -> steady_clock milliseconds, truncated to DWORD
//   * QueryPerformanceCounter -> 100 ns ticks of steady_clock (10 MHz)
//     (NULL lpPerformanceCount -> 0 + ERROR_INVALID_PARAMETER 87)
//   * GetLastError / SetLastError -> per-thread last_error
//   * GetCurrentProcess / GetCurrentThread -> Win32 pseudo handles
//   * GetStartupInfoA     -> zeroed STARTUPINFOA (cb = 0x44)
//
// A non-NULL pointer that cannot be written fails loudly rather than silently
// dropping the store.

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "win32_shims.hpp"

namespace age::runtime::win32::kernel32 {
namespace {

// 1601-01-01 -> 1970-01-01 in 100 ns units.
constexpr std::uint64_t kFiletimeEpochDelta = 116444736000000000ull;

// Fixed guest process id; the same value initialize_guest_teb writes to the
// TEB ClientId.UniqueProcess slot (TEB+0x20).
constexpr std::uint32_t kGuestProcessId = 0x00001000u;
constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kCurrentProcessPseudoHandle = 0xFFFFFFFFu;
constexpr std::uint32_t kCurrentThreadPseudoHandle = 0xFFFFFFFEu;
// sizeof(STARTUPINFOA) == sizeof(STARTUPINFOW) == 0x44 on x86.
constexpr std::uint32_t kStartupInfoSize = 0x44u;

std::uint64_t current_filetime() {
    const auto since_epoch =
        std::chrono::system_clock::now().time_since_epoch();
    const auto nanos =
        std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch).count();
    const std::uint64_t wall_100ns =
        nanos > 0 ? static_cast<std::uint64_t>(nanos) / 100u : 0u;
    return wall_100ns + kFiletimeEpochDelta;
}

std::uint64_t steady_milliseconds() {
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    const auto millis =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    return millis > 0 ? static_cast<std::uint64_t>(millis) : 0u;
}

// QueryPerformanceCounter counts 100 ns ticks (QueryPerformanceFrequency would
// be 10 MHz).  steady_clock is monotonic, so the counter never goes backwards.
std::uint64_t steady_performance_counter() {
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    const auto nanos =
        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    return nanos > 0 ? static_cast<std::uint64_t>(nanos) / 100u : 0u;
}

[[noreturn]] void filetime_write_failed(std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: kernel32!GetSystemTimeAsFileTime: "
                 "cannot write FILETIME at 0x%08X\n",
                 static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

[[noreturn]] void qpc_write_failed(std::uint32_t address) {
    std::fprintf(stderr,
                 "age-engine win32 shim: kernel32!QueryPerformanceCounter: "
                 "cannot write LARGE_INTEGER at 0x%08X\n",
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

std::uint32_t GetCurrentProcessId(ThreadCtx& thread) {
    (void)thread;
    return kGuestProcessId;
}

std::uint32_t GetCurrentThreadId(ThreadCtx& thread) {
    return thread.thread_id != 0 ? thread.thread_id : 1u;
}

std::uint32_t GetTickCount(ThreadCtx& thread) {
    (void)thread;
    return static_cast<std::uint32_t>(steady_milliseconds() & 0xFFFFFFFFull);
}

std::uint32_t QueryPerformanceCounter(ThreadCtx& thread,
                                      std::uint32_t lpPerformanceCount) {
    if (lpPerformanceCount == 0) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (thread.process == nullptr) {
        qpc_write_failed(lpPerformanceCount);
    }
    const std::uint64_t counter = steady_performance_counter();
    auto& memory = thread.process->memory();
    if (!memory.wr32(lpPerformanceCount,
                     static_cast<std::uint32_t>(counter & 0xFFFFFFFFull)) ||
        !memory.wr32(lpPerformanceCount + 4u,
                     static_cast<std::uint32_t>(counter >> 32))) {
        qpc_write_failed(lpPerformanceCount);
    }
    return 1u;
}

std::uint32_t GetLastError(ThreadCtx& thread) {
    return thread.last_error;
}

std::uint32_t SetLastError(ThreadCtx& thread, std::uint32_t dwErrCode) {
    thread.last_error = dwErrCode;
    return 0u;
}

std::uint32_t GetCurrentProcess(ThreadCtx& thread) {
    (void)thread;
    return kCurrentProcessPseudoHandle;
}

std::uint32_t GetCurrentThread(ThreadCtx& thread) {
    (void)thread;
    return kCurrentThreadPseudoHandle;
}

std::uint32_t GetStartupInfoA(ThreadCtx& thread, std::uint32_t lpStartupInfo) {
    if (lpStartupInfo == 0 || thread.process == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    auto& memory = thread.process->memory();
    for (std::uint32_t offset = 0u; offset < kStartupInfoSize; ++offset) {
        if (!memory.wr8(lpStartupInfo + offset, 0u)) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    if (!memory.wr32(lpStartupInfo, kStartupInfoSize)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    return 0u;
}

}  // namespace age::runtime::win32::kernel32
