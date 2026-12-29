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
//   * GetStartupInfoA/W   -> zeroed STARTUPINFOA/W (cb = 0x44)
//   * HeapSetInformation -> HeapCompatibilityInformation(0) / HeapEnableTerminationOnCorruption(1)
//
// A non-NULL pointer that cannot be written fails loudly rather than silently
// dropping the store.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "runtime/address_layout.h"
#include "runtime/dynamic_dispatch.h"
#include "win32_shims.hpp"

namespace age::runtime::win32::kernel32 {
namespace {

// 1601-01-01 -> 1970-01-01 in 100 ns units.
constexpr std::uint64_t kFiletimeEpochDelta = 116444736000000000ull;

// Fixed guest process id; the same value initialize_guest_teb writes to the
// TEB ClientId.UniqueProcess slot (TEB+0x20).
constexpr std::uint32_t kGuestProcessId = 0x00001000u;
constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kErrorNotEnoughMemory = 8u;
constexpr std::uint32_t kErrorInvalidHandle = 6u;
// The age-engine runtime has one guest heap (the ProcessState::heap()
// region reserved at boot).  HeapCreate/GetProcessHeap expose this one
// handle; HeapAlloc/HeapFree/HeapSize/HeapReAlloc all allocate from the same
// GuestHeap and commit backing pages in the shared MemoryArena.
constexpr std::uint32_t kProcessHeapHandle = layout::kGuestHeapBase;
constexpr std::uint32_t kHeapZeroMemory = 0x00000008u;
constexpr std::uint32_t kHeapNoSerialize = 0x00000001u;
constexpr std::uint32_t kHeapGenerateExceptions = 0x00000004u;
constexpr std::uint32_t kHeapCreateAllowedFlags =
    kHeapNoSerialize | kHeapGenerateExceptions | 0x00040000u;
constexpr std::uint32_t kGuestPageSize = 4096u;
constexpr std::uint32_t kErrorModNotFound = 126u;
constexpr std::uint32_t kFakeModuleBase = 0x7F000000u;
constexpr std::uint32_t kFakeModuleStride = 0x00010000u;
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

namespace {

std::uint32_t get_startup_info(ThreadCtx& thread, std::uint32_t lpStartupInfo) {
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

}  // namespace

std::uint32_t GetStartupInfoA(ThreadCtx& thread, std::uint32_t lpStartupInfo) {
    return get_startup_info(thread, lpStartupInfo);
}

std::uint32_t GetStartupInfoW(ThreadCtx& thread, std::uint32_t lpStartupInfo) {
    return get_startup_info(thread, lpStartupInfo);
}



namespace {

bool heap_handle_valid(std::uint32_t handle) {
    return handle == kProcessHeapHandle;
}

std::uint32_t heap_alloc_impl(ThreadCtx& thread, std::uint32_t flags,
                              std::uint32_t bytes) {
    if (thread.process == nullptr ||
        (flags & ~(kHeapZeroMemory | kHeapNoSerialize |
                   kHeapGenerateExceptions)) != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::uint32_t allocation_bytes = bytes == 0u ? 1u : bytes;
    auto& heap = thread.process->heap();
    const std::uint32_t ptr = heap.allocate(allocation_bytes, 16u);
    if (ptr == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    auto& memory = thread.process->memory();
    const std::uint32_t page_base = ptr & ~(kGuestPageSize - 1u);
    const std::uint64_t block_end =
        static_cast<std::uint64_t>(ptr) + allocation_bytes;
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (block_end + (kGuestPageSize - 1u)) & ~static_cast<std::uint64_t>(kGuestPageSize - 1u));
    if (memory.virtual_alloc(page_base, page_end - page_base,
                             MemoryArena::AllocMode::Commit,
                             MemoryProtection::ReadWrite) != page_base) {
        heap.release(ptr);
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    if ((flags & kHeapZeroMemory) != 0u) {
        std::memset(memory.base() + ptr, 0, allocation_bytes);
    }
    return ptr;
}

bool heap_free_impl(ThreadCtx& thread, std::uint32_t ptr) {
    if (thread.process == nullptr) {
        return false;
    }
    if (ptr == 0u) {
        return true;
    }
    auto& heap = thread.process->heap();
    if (!heap.owns(ptr) || heap.block_size(ptr) == 0u) {
        return false;
    }
    return heap.release(ptr);
}

}  // namespace

std::uint32_t HeapCreate(ThreadCtx& thread, std::uint32_t flOptions,
                         std::uint32_t dwInitialSize,
                         std::uint32_t dwMaximumSize) {
    (void)dwInitialSize;
    (void)dwMaximumSize;
    if (thread.process == nullptr ||
        (flOptions & ~kHeapCreateAllowedFlags) != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (thread.process->heap().stats().region_bytes == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    return kProcessHeapHandle;
}

std::uint32_t HeapAlloc(ThreadCtx& thread, std::uint32_t hHeap,
                        std::uint32_t dwFlags, std::uint32_t dwBytes) {
    if (!heap_handle_valid(hHeap)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    return heap_alloc_impl(thread, dwFlags, dwBytes);
}

std::uint32_t HeapFree(ThreadCtx& thread, std::uint32_t hHeap,
                       std::uint32_t dwFlags, std::uint32_t lpMem) {
    if (!heap_handle_valid(hHeap)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if ((dwFlags & ~kHeapNoSerialize) != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!heap_free_impl(thread, lpMem)) {
        std::fprintf(stderr,
                     "age-engine win32 shim: kernel32!HeapFree: invalid or "
                     "already freed block 0x%08X\n",
                     static_cast<unsigned>(lpMem));
        std::fflush(stderr);
        std::abort();
    }
    return 1u;
}

std::uint32_t HeapSize(ThreadCtx& thread, std::uint32_t hHeap,
                       std::uint32_t dwFlags, std::uint32_t lpMem) {
    if (!heap_handle_valid(hHeap)) {
        thread.last_error = kErrorInvalidHandle;
        return 0xFFFFFFFFu;
    }
    if ((dwFlags & ~kHeapNoSerialize) != 0u || thread.process == nullptr ||
        lpMem == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0xFFFFFFFFu;
    }
    const auto& heap = thread.process->heap();
    if (!heap.owns(lpMem)) {
        thread.last_error = kErrorInvalidParameter;
        return 0xFFFFFFFFu;
    }
    const std::uint32_t size = heap.block_size(lpMem);
    if (size == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0xFFFFFFFFu;
    }
    return size;
}

std::uint32_t HeapReAlloc(ThreadCtx& thread, std::uint32_t hHeap,
                          std::uint32_t dwFlags, std::uint32_t lpMem,
                          std::uint32_t dwBytes) {
    if (!heap_handle_valid(hHeap)) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (lpMem == 0u) {
        return heap_alloc_impl(thread, dwFlags, dwBytes);
    }
    if (thread.process == nullptr ||
        (dwFlags & ~(kHeapZeroMemory | kHeapNoSerialize |
                     kHeapGenerateExceptions)) != 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::uint32_t old_size = thread.process->heap().block_size(lpMem);
    if (old_size == 0u) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::uint32_t fresh =
        heap_alloc_impl(thread, dwFlags & ~kHeapZeroMemory, dwBytes);
    if (fresh == 0u) {
        return 0u;
    }
    const std::uint32_t new_size = dwBytes == 0u ? 1u : dwBytes;
    auto& memory = thread.process->memory();
    const std::uint32_t copy_size = std::min(old_size, new_size);
    std::memcpy(memory.base() + fresh, memory.base() + lpMem, copy_size);
    if ((dwFlags & kHeapZeroMemory) != 0u && new_size > copy_size) {
        std::memset(memory.base() + fresh + copy_size, 0, new_size - copy_size);
    }
    if (!thread.process->heap().release(lpMem)) {
        thread.process->heap().release(fresh);
        std::fprintf(stderr,
                     "age-engine win32 shim: kernel32!HeapReAlloc: old block "
                     "0x%08X could not be released\n",
                     static_cast<unsigned>(lpMem));
        std::fflush(stderr);
        std::abort();
    }
    return fresh;
}

// HeapSetInformation: the guest has one implicit process heap backed by
// ProcessState::heap().  HeapCompatibilityInformation (class 0) takes a ULONG
// compatibility flag (0 default, 1 disable LFH, 2 enable LFH); we have no LFH
// so all three documented values are accepted.  HeapEnableTerminationOnCorruption
// (class 1) requires a NULL buffer of length 0 and is accepted (the engine
// cannot byte-patch its own heap, so the option is recorded as a no-op policy).
constexpr std::uint32_t kHeapCompatibilityInformation = 0u;
constexpr std::uint32_t kHeapEnableTerminationOnCorruption = 1u;

std::uint32_t HeapSetInformation(ThreadCtx& thread, std::uint32_t HeapHandle,
                                 std::uint32_t HeapInformationClass,
                                 std::uint32_t HeapInformation,
                                 std::uint32_t HeapInformationLength) {
    // NULL selects the process heap (the CRT startup passes NULL for
    // HeapEnableTerminationOnCorruption); a non-NULL handle must be ours.
    if (HeapHandle != 0u && HeapHandle != kProcessHeapHandle) {
        thread.last_error = kErrorInvalidHandle;
        return 0u;
    }
    if (HeapInformationClass == kHeapCompatibilityInformation) {
        if (HeapInformation == 0 || HeapInformationLength != 4u ||
            thread.process == nullptr) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        const auto flags = thread.process->memory().rd32(HeapInformation);
        if (!flags.has_value() || *flags > 2u) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        return 1u;
    }
    if (HeapInformationClass == kHeapEnableTerminationOnCorruption) {
        if (HeapInformation != 0 || HeapInformationLength != 0) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        return 1u;
    }
    thread.last_error = kErrorInvalidParameter;
    return 0u;
}


namespace {

// Names of modules the loader has mapped before the PE entry point.  The main
// image is always at layout::kImageBase; ntdll/kernel32 are always present in
// a Win32 process; every DLL in the import contracts is mapped by the loader.
// Names are case-insensitive and may omit the trailing ".dll" (Win32 loader
// semantics); a path prefix is stripped to its basename.
const char* const kLoadedModules[] = {
    "ntdll",     "kernel32",  "advapi32", "evr",      "gdi32",
    "imm32",     "mf",        "mfplat",   "oleaut32", "shell32",
    "shlwapi",   "user32",    "version",  "winmm",    "d3d9",
    "d3dx9_43",  "dxva2",     "imagehlp", "ole32",    "dsound",
    "ddraw",
};

std::string module_key(const std::string& raw) {
    std::string name = raw;
    const std::size_t slash = name.find_last_of("\\/");
    if (slash != std::string::npos) {
        name = name.substr(slash + 1u);
    }
    for (char& ch : name) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    constexpr const char kDllSuffix[] = ".dll";
    if (name.size() > 4u && name.compare(name.size() - 4u, 4u, kDllSuffix) == 0) {
        name.resize(name.size() - 4u);
    }
    return name;
}

std::uint32_t module_handle_for(const std::string& raw_name) {
    const std::string key = module_key(raw_name);
    if (key.empty()) {
        return 0u;
    }
    if (key == "age" || key == "age.exe" || key == "age_exe") {
        return layout::kImageBase;
    }
    for (std::size_t index = 0; index < std::size(kLoadedModules); ++index) {
        if (key == kLoadedModules[index]) {
            return kFakeModuleBase +
                   static_cast<std::uint32_t>(index) * kFakeModuleStride;
        }
    }
    return 0u;
}

bool read_guest_ansi_string(ThreadCtx& thread, std::uint32_t ea,
                            std::string* out) {
    out->clear();
    if (thread.process == nullptr || ea == 0u) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::uint32_t offset = 0u; offset < 4096u; ++offset) {
        const auto ch = memory.rd8(ea + offset);
        if (!ch.has_value()) {
            return false;
        }
        if (*ch == 0u) {
            return true;
        }
        out->push_back(static_cast<char>(*ch));
    }
    return false;
}

bool read_guest_wide_string(ThreadCtx& thread, std::uint32_t ea,
                            std::string* out) {
    out->clear();
    if (thread.process == nullptr || ea == 0u) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::uint32_t offset = 0u; offset < 4096u; offset += 2u) {
        const auto ch = memory.rd16(ea + offset);
        if (!ch.has_value()) {
            return false;
        }
        if (*ch == 0u) {
            return true;
        }
        if (*ch < 0x80u) {
            out->push_back(static_cast<char>(*ch));
        } else {
            out->push_back('?');
        }
    }
    return false;
}

std::uint32_t get_module_handle_impl(ThreadCtx& thread,
                                     std::uint32_t module_name, bool wide) {
    if (module_name == 0u) {
        return layout::kImageBase;
    }
    std::string name;
    const bool ok = wide ? read_guest_wide_string(thread, module_name, &name)
                         : read_guest_ansi_string(thread, module_name, &name);
    if (!ok) {
        thread.last_error = kErrorModNotFound;
        return 0u;
    }
    // AGERC.DLL is a real guest module that only exists in the handle table
    // after the guest has loaded it: GetModuleHandle is not allowed to report
    // it early (it is not in AGE.EXE's import table).
    if (module_key(name) == "agerc") {
        if (thread.process != nullptr && thread.process->agerc_loaded) {
            return thread.process->agerc_base;
        }
        thread.last_error = kErrorModNotFound;
        return 0u;
    }
    const std::uint32_t handle = module_handle_for(name);
    if (handle == 0u) {
        thread.last_error = kErrorModNotFound;
    }
    return handle;
}

}  // namespace

std::uint32_t GetModuleHandleW(ThreadCtx& thread, std::uint32_t lpModuleName) {
    return get_module_handle_impl(thread, lpModuleName, true);
}

std::uint32_t GetModuleHandleA(ThreadCtx& thread, std::uint32_t lpModuleName) {
    return get_module_handle_impl(thread, lpModuleName, false);
}

namespace {

constexpr std::uint32_t kPointerCookie = 0x5A17C0DEu;
constexpr std::uint32_t kErrorProcNotFound = 127u;
constexpr std::uint32_t kTlsOutOfIndexes = 0xFFFFFFFFu;

std::string module_key_for_handle(const ThreadCtx& thread,
                                  std::uint32_t handle) {
    if (thread.process != nullptr && handle != 0u &&
        handle == thread.process->agerc_base) {
        return "agerc";
    }
    if (handle == layout::kImageBase) return "age";
    if (handle >= kFakeModuleBase) {
        const std::uint32_t off = handle - kFakeModuleBase;
        if (off % kFakeModuleStride == 0u) {
            const std::size_t index = off / kFakeModuleStride;
            if (index < std::size(kLoadedModules)) return kLoadedModules[index];
        }
    }
    return {};
}

std::uint32_t* tls_value_slot(ThreadCtx& thread, std::uint32_t index) {
    if (thread.process == nullptr || !thread.process->tls_in_use(index)) {
        return nullptr;
    }
    const std::uint32_t count = thread.process->tls_slot_count();
    if (index >= count) return nullptr;
    if (thread.tls_values.size() <= index) {
        thread.tls_values.resize(count, 0u);
    }
    return &thread.tls_values[index];
}

std::uint32_t* fls_value_slot(ThreadCtx& thread, std::uint32_t index) {
    if (thread.process == nullptr || !thread.process->fls_in_use(index)) {
        return nullptr;
    }
    const std::uint32_t count = thread.process->fls_slot_count();
    if (index >= count) return nullptr;
    if (thread.fls_values.size() <= index) {
        thread.fls_values.resize(count, 0u);
    }
    return &thread.fls_values[index];
}

}  // namespace

std::uint32_t GetProcAddress(ThreadCtx& thread, std::uint32_t hModule,
                             std::uint32_t lpProcName) {
    const std::string key = module_key_for_handle(thread, hModule);
    if (key.empty()) {
        thread.last_error = kErrorModNotFound;
        return 0u;
    }
    // AGERC.DLL is only addressable after the guest has loaded it (and not
    // after FreeLibrary cleared agerc_loaded).  The handle itself is a fixed
    // base, so enforce the loaded bit here instead of trusting the value.
    if (key == "agerc" &&
        (thread.process == nullptr || !thread.process->agerc_loaded)) {
        thread.last_error = kErrorModNotFound;
        return 0u;
    }
    std::string name;
    if (lpProcName < 0x10000u) {
        // MAKEINTRESOURCE ordinal: the dynamic table only registers names.
        name = "#" + std::to_string(lpProcName);
    } else {
        if (lpProcName == 0u ||
            !read_guest_ansi_string(thread, lpProcName, &name)) {
            thread.last_error = kErrorProcNotFound;
            return 0u;
        }
    }
    const std::uint32_t index =
        ::age::runtime::dynamic_dispatch::find_dynamic_export(key.c_str(),
                                                              name.c_str());
    if (index == ::age::runtime::dynamic_dispatch::kNoDynamicExport) {
        thread.last_error = kErrorProcNotFound;
        return 0u;
    }
    return layout::kDynamicShimBase + index * layout::kDynamicShimStride;
}

std::uint32_t EncodePointer(ThreadCtx& thread, std::uint32_t pointer) {
    (void)thread;
    return pointer ^ kPointerCookie;
}

std::uint32_t DecodePointer(ThreadCtx& thread, std::uint32_t pointer) {
    (void)thread;
    return pointer ^ kPointerCookie;
}

std::uint32_t TlsAlloc(ThreadCtx& thread) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorNotEnoughMemory;
        return kTlsOutOfIndexes;
    }
    const std::uint32_t index = thread.process->tls_alloc();
    if (index == kTlsOutOfIndexes) {
        thread.last_error = kErrorNotEnoughMemory;
        return kTlsOutOfIndexes;
    }
    if (index < thread.tls_values.size()) {
        thread.tls_values[index] = 0u;
    }
    return index;
}

std::uint32_t TlsSetValue(ThreadCtx& thread, std::uint32_t dwTlsIndex,
                          std::uint32_t lpTlsValue) {
    std::uint32_t* slot = tls_value_slot(thread, dwTlsIndex);
    if (slot == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    *slot = lpTlsValue;
    return 1u;
}

std::uint32_t TlsGetValue(ThreadCtx& thread, std::uint32_t dwTlsIndex) {
    const std::uint32_t* slot = tls_value_slot(thread, dwTlsIndex);
    if (slot == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::uint32_t value = *slot;
    thread.last_error = 0u;
    return value;
}

std::uint32_t TlsFree(ThreadCtx& thread, std::uint32_t dwTlsIndex) {
    if (thread.process == nullptr || !thread.process->tls_in_use(dwTlsIndex)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!thread.process->tls_free(dwTlsIndex)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (dwTlsIndex < thread.tls_values.size()) {
        thread.tls_values[dwTlsIndex] = 0u;
    }
    return 1u;
}

std::uint32_t FlsAlloc(ThreadCtx& thread, std::uint32_t callback) {
    (void)callback;
    if (thread.process == nullptr) {
        thread.last_error = kErrorNotEnoughMemory;
        return kTlsOutOfIndexes;
    }
    const std::uint32_t index = thread.process->fls_alloc();
    if (index == kTlsOutOfIndexes) {
        thread.last_error = kErrorNotEnoughMemory;
        return kTlsOutOfIndexes;
    }
    if (index < thread.fls_values.size()) {
        thread.fls_values[index] = 0u;
    }
    return index;
}

std::uint32_t FlsSetValue(ThreadCtx& thread, std::uint32_t dwFlsIndex,
                          std::uint32_t lpFlsData) {
    std::uint32_t* slot = fls_value_slot(thread, dwFlsIndex);
    if (slot == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    *slot = lpFlsData;
    return 1u;
}

std::uint32_t FlsGetValue(ThreadCtx& thread, std::uint32_t dwFlsIndex) {
    const std::uint32_t* slot = fls_value_slot(thread, dwFlsIndex);
    if (slot == nullptr) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    const std::uint32_t value = *slot;
    thread.last_error = 0u;
    return value;
}

std::uint32_t FlsFree(ThreadCtx& thread, std::uint32_t dwFlsIndex) {
    if (thread.process == nullptr || !thread.process->fls_in_use(dwFlsIndex)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (!thread.process->fls_free(dwFlsIndex)) {
        thread.last_error = kErrorInvalidParameter;
        return 0u;
    }
    if (dwFlsIndex < thread.fls_values.size()) {
        thread.fls_values[dwFlsIndex] = 0u;
    }
    return 1u;
}

}  // namespace age::runtime::win32::kernel32
