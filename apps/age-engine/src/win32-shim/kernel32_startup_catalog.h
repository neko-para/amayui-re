#pragma once

// Module 10 (win32-shim), slice 10-S1a: the static kernel32 startup-subset
// catalog accessor and its stable symbol_id constants.
//
// Scope: only the startup subset from design 10 §2.3 groups A/B (the A group
// is Implemented; the B group is PresentUnimplemented -> trap in S1a). Group C
// is not claimed here, and this is not a claim of complete static-import
// coverage. The symbol_id values are the deterministic declaration order and
// are intended to be pinned by 12 later. The table is immutable; callers get a
// const catalog reference and cannot mutate declarations.

#include <cstdint>

#include "win32-shim/shim_model.h"

namespace age::engine::win32_shim {

namespace kernel32_startup_ids {

// Implemented (group A).
inline constexpr std::uint32_t GetTickCount = 0;
inline constexpr std::uint32_t GetSystemTimeAsFileTime = 1;
inline constexpr std::uint32_t QueryPerformanceCounter = 2;
inline constexpr std::uint32_t QueryPerformanceFrequency = 3;
inline constexpr std::uint32_t GetCurrentProcessId = 4;
inline constexpr std::uint32_t GetCurrentThreadId = 5;
inline constexpr std::uint32_t GetCurrentProcess = 6;
inline constexpr std::uint32_t GetCurrentThread = 7;
inline constexpr std::uint32_t GetLastError = 8;
inline constexpr std::uint32_t SetLastError = 9;
inline constexpr std::uint32_t EncodePointer = 10;
inline constexpr std::uint32_t DecodePointer = 11;
inline constexpr std::uint32_t EncodeSystemPointer = 12;
inline constexpr std::uint32_t DecodeSystemPointer = 13;
inline constexpr std::uint32_t SetUnhandledExceptionFilter = 14;

// PresentUnimplemented -> trap (group B, S1a).
inline constexpr std::uint32_t GetCommandLineA = 15;
inline constexpr std::uint32_t GetCommandLineW = 16;
inline constexpr std::uint32_t GetEnvironmentStringsA = 17;
inline constexpr std::uint32_t GetEnvironmentStringsW = 18;
inline constexpr std::uint32_t FreeEnvironmentStringsA = 19;
inline constexpr std::uint32_t FreeEnvironmentStringsW = 20;
inline constexpr std::uint32_t GetStartupInfoA = 21;
inline constexpr std::uint32_t GetStartupInfoW = 22;
inline constexpr std::uint32_t GetModuleHandleA = 23;
inline constexpr std::uint32_t GetModuleHandleW = 24;
inline constexpr std::uint32_t GetProcAddress = 25;
inline constexpr std::uint32_t TlsAlloc = 26;
inline constexpr std::uint32_t TlsFree = 27;
inline constexpr std::uint32_t TlsGetValue = 28;
inline constexpr std::uint32_t TlsSetValue = 29;
inline constexpr std::uint32_t FlsAlloc = 30;
inline constexpr std::uint32_t FlsFree = 31;
inline constexpr std::uint32_t FlsGetValue = 32;
inline constexpr std::uint32_t FlsSetValue = 33;
inline constexpr std::uint32_t IsProcessorFeaturePresent = 34;
inline constexpr std::uint32_t HeapSetInformation = 35;
inline constexpr std::uint32_t HeapCreate = 36;
inline constexpr std::uint32_t HeapAlloc = 37;
inline constexpr std::uint32_t HeapFree = 38;
inline constexpr std::uint32_t HeapReAlloc = 39;
inline constexpr std::uint32_t HeapSize = 40;
inline constexpr std::uint32_t GetProcessHeap = 41;
inline constexpr std::uint32_t VirtualAlloc = 42;
inline constexpr std::uint32_t VirtualFree = 43;
inline constexpr std::uint32_t VirtualProtect = 44;
inline constexpr std::uint32_t GetStdHandle = 45;
inline constexpr std::uint32_t SetStdHandle = 46;
inline constexpr std::uint32_t GetFileType = 47;
inline constexpr std::uint32_t SetHandleCount = 48;
inline constexpr std::uint32_t GetConsoleMode = 49;
inline constexpr std::uint32_t GetACP = 50;
inline constexpr std::uint32_t GetOEMCP = 51;
inline constexpr std::uint32_t GetCPInfo = 52;
inline constexpr std::uint32_t IsValidCodePage = 53;
inline constexpr std::uint32_t MultiByteToWideChar = 54;
inline constexpr std::uint32_t WideCharToMultiByte = 55;
inline constexpr std::uint32_t LCMapStringA = 56;
inline constexpr std::uint32_t LCMapStringW = 57;
inline constexpr std::uint32_t GetLocaleInfoA = 58;
inline constexpr std::uint32_t GetLocaleInfoW = 59;
inline constexpr std::uint32_t GetUserDefaultLCID = 60;
inline constexpr std::uint32_t GetSystemDefaultLCID = 61;
inline constexpr std::uint32_t ExitProcess = 62;
inline constexpr std::uint32_t TerminateProcess = 63;
inline constexpr std::uint32_t GetModuleFileNameA = 64;
inline constexpr std::uint32_t GetModuleFileNameW = 65;
inline constexpr std::uint32_t LoadLibraryA = 66;
inline constexpr std::uint32_t LoadLibraryW = 67;
inline constexpr std::uint32_t FreeLibrary = 68;
inline constexpr std::uint32_t DisableThreadLibraryCalls = 69;
inline constexpr std::uint32_t UnhandledExceptionFilter = 70;
inline constexpr std::uint32_t RaiseException = 71;
inline constexpr std::uint32_t RtlUnwind = 72;
inline constexpr std::uint32_t GetThreadTimes = 73;

}  // namespace kernel32_startup_ids

// Immutable kernel32 startup-subset catalog. Not a complete import catalog.
const ShimCatalog& kernel32_startup_catalog() noexcept;

}  // namespace age::engine::win32_shim
