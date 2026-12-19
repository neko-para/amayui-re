#pragma once

// Module 10 (win32-shim), slice 10-S1a: typed host wrappers for the
// self-contained kernel32 startup family (design 10 §2.3 group A).
//
// These are ordinary C++ functions: no hidden shim parameters, no guest stack
// or register reads, no return-address/ret-n handling. Guest arguments are
// expected to have been lowered by 02/03 into these typed parameters. Each
// wrapper reads the process shim environment through current_shim_env() and
// the per-thread context through the 05 currentGuestThreadCtx(); a missing env
// or context is a host invariant failure (FatalSink, exit-4 side), not a guest
// return value. Invalid guest pointers for APIs with no error channel are
// routed to the TrapSink (exit-3 side; explicit deviation, never a fabricated
// success). Pointers are validated through the checked 04 Arena adapter.
//
// Boolean return values are 32-bit I32-like values (nonzero on success). The
// pointer encode/decode family is a reversible non-identity 32-bit permutation
// (zero maps to zero); no host pointer is ever exposed.

#include <cstdint>

#include "win32-shim/shim_model.h"

namespace age::engine::win32_shim::kernel32 {

std::uint32_t GetTickCount();
void GetSystemTimeAsFileTime(g32 lpSystemTimeAsFileTime);
int QueryPerformanceCounter(g32 lpPerformanceCount);
int QueryPerformanceFrequency(g32 lpFrequency);
std::uint32_t GetCurrentProcessId();
std::uint32_t GetCurrentThreadId();
g32 GetCurrentProcess();
g32 GetCurrentThread();
std::uint32_t GetLastError();
void SetLastError(std::uint32_t dwErrCode);
g32 EncodePointer(g32 p);
g32 DecodePointer(g32 p);
g32 EncodeSystemPointer(g32 p);
g32 DecodeSystemPointer(g32 p);
g32 SetUnhandledExceptionFilter(g32 filter);

}  // namespace age::engine::win32_shim::kernel32
