// age-engine Win32 semantic layer: ole32 COM/OLE memory and lifecycle.
//
// Policy copied from the emulator-lift Win32 shims
// (apps/emulator-lift/src/win32-shim/kernel32_bootstrap.cpp and
// quartz_video.cpp), re-expressed against the age-engine runtime:
//   * CoInitialize / CoUninitialize / CoFreeUnusedLibraries are no-ops: no
//     host COM is ever initialized.  CoAddRefServerProcess and
//     CoReleaseServerProcess both return the constant 1 (the emulator-lift
//     module-count policy).
//   * CoTaskMemAlloc / CoTaskMemFree use the one guest heap
//     (ProcessState::heap()) and commit the backing guest pages in the
//     MemoryArena.  A zero-byte request allocates one byte (Win32 still
//     returns a usable pointer); the memory is not zeroed.  Freeing NULL is
//     a no-op; an invalid or double-freed block aborts loudly.
//   * PropVariantClear clears the 16-byte x86 PROPVARIANT and returns S_OK.
//     Complex payloads are not released (the same deliberate simplification
//     as emulator-lift).
//   * CoCreateInstance validates ppv / pUnkOuter / rclsid / riid, clears
//     *ppv, and returns CLASS_E_CLASSNOTAVAILABLE.  age-engine has no COM
//     class table or DirectShow shape-object layer yet, so it never fabricates
//     a COM object (this is emulator-lift's fallback for unknown classes).
//
// Everything here is portable C++20 without windows.h.  Guest memory is only
// touched through MemoryArena's checked rd*/wr* helpers.

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "quartz_dshow.h"
#include "win32_shims.hpp"

namespace age::runtime::win32::ole32 {
namespace {

constexpr std::uint32_t kSOk = 0x00000000u;
constexpr std::uint32_t kEPointer = 0x80004003u;
constexpr std::uint32_t kEInvalidArg = 0x80070057u;
constexpr std::uint32_t kClassENoAggregation = 0x80040110u;
constexpr std::uint32_t kClassEClassNotAvailable = 0x80040111u;
constexpr std::uint32_t kErrorNotEnoughMemory = 8u;
constexpr std::uint32_t kGuestPageSize = 4096u;
constexpr std::uint32_t kTaskAllocAlignment = 16u;
constexpr std::uint32_t kPropVariantX86Size = 16u;

bool readable_guest_range(ThreadCtx& thread, std::uint32_t address,
                          std::uint32_t size) {
    if (thread.process == nullptr) {
        return false;
    }
    if (static_cast<std::uint64_t>(address) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    const auto& memory = thread.process->memory();
    for (std::uint32_t offset = 0u; offset < size; ++offset) {
        if (!memory.rd8(address + offset).has_value()) {
            return false;
        }
    }
    return true;
}

[[noreturn]] void task_free_failed(std::uint32_t pointer) {
    std::fprintf(stderr,
                 "age-engine win32 shim: ole32!CoTaskMemFree: invalid or "
                 "already freed block 0x%08X\n",
                 static_cast<unsigned>(pointer));
    std::fflush(stderr);
    std::abort();
}

std::uint32_t task_alloc(ThreadCtx& thread, std::uint32_t bytes) {
    if (thread.process == nullptr) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    const std::uint32_t allocation_bytes = bytes == 0u ? 1u : bytes;
    auto& heap = thread.process->heap();
    const std::uint32_t ptr =
        heap.allocate(allocation_bytes, kTaskAllocAlignment);
    if (ptr == 0u) {
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    auto& memory = thread.process->memory();
    const std::uint32_t page_base = ptr & ~(kGuestPageSize - 1u);
    const std::uint64_t block_end =
        static_cast<std::uint64_t>(ptr) + allocation_bytes;
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (block_end + (kGuestPageSize - 1u)) &
        ~static_cast<std::uint64_t>(kGuestPageSize - 1u));
    if (memory.virtual_alloc(page_base, page_end - page_base,
                             MemoryArena::AllocMode::Commit,
                             MemoryProtection::ReadWrite) != page_base) {
        (void)heap.release(ptr);
        thread.last_error = kErrorNotEnoughMemory;
        return 0u;
    }
    // CoTaskMemAlloc does not guarantee zero-initialized memory, so no
    // memset is performed (same as emulator-lift's allocate(..., false)).
    return ptr;
}

}  // namespace

std::uint32_t CoAddRefServerProcess(ThreadCtx& thread) {
    (void)thread;
    return 1u;
}

std::uint32_t CoReleaseServerProcess(ThreadCtx& thread) {
    (void)thread;
    return 1u;  // emulator-lift registers the same constant handler here
}

std::uint32_t CoInitialize(ThreadCtx& thread, std::uint32_t pvReserved) {
    (void)thread;
    (void)pvReserved;
    return kSOk;  // single-threaded apartment no-op; pvReserved is ignored
}

std::uint32_t PropVariantClear(ThreadCtx& thread, std::uint32_t pvar) {
    if (pvar != 0u && thread.process != nullptr &&
        static_cast<std::uint64_t>(pvar) + kPropVariantX86Size <=
            (std::uint64_t{1} << 32)) {
        auto& memory = thread.process->memory();
        for (std::uint32_t offset = 0u; offset < kPropVariantX86Size;
             ++offset) {
            // Complex payloads are not released: only the 16-byte value is
            // cleared (same deliberate simplification as emulator-lift).
            (void)memory.wr8(pvar + offset, 0u);
        }
    }
    return kSOk;
}

std::uint32_t CoUninitialize(ThreadCtx& thread) {
    (void)thread;
    return 0u;
}

std::uint32_t CoCreateInstance(ThreadCtx& thread, std::uint32_t rclsid,
                               std::uint32_t punkOuter,
                               std::uint32_t dwClsContext,
                               std::uint32_t riid, std::uint32_t ppv) {
    (void)dwClsContext;  // no class table yet, so context never filters
    if (ppv == 0u) {
        return kEPointer;
    }
    if (thread.process == nullptr) {
        return kEInvalidArg;
    }
    auto& memory = thread.process->memory();
    if (!memory.wr32(ppv, 0u)) {
        return kEInvalidArg;
    }
    if (punkOuter != 0u) {
        return kClassENoAggregation;
    }
    if (!readable_guest_range(thread, rclsid, 16u) ||
        !readable_guest_range(thread, riid, 16u)) {
        return kEInvalidArg;
    }
    std::uint8_t clsid[16] = {};
    std::uint8_t iid[16] = {};
    for (std::uint32_t i = 0u; i < 16u; ++i) {
        clsid[i] = memory.rd8(rclsid + i).value_or(0u);
        iid[i] = memory.rd8(riid + i).value_or(0u);
    }
    std::uint32_t obj = 0u;
    std::uint32_t hr = kClassEClassNotAvailable;
    if (quartz::co_create_instance(thread, clsid, iid, &obj, &hr)) {
        if (hr == kSOk && obj != 0u) {
            (void)memory.wr32(ppv, obj);
        }
        return hr;
    }
    return kClassEClassNotAvailable;
}

std::uint32_t CoTaskMemAlloc(ThreadCtx& thread, std::uint32_t cb) {
    return task_alloc(thread, cb);
}

std::uint32_t CoFreeUnusedLibraries(ThreadCtx& thread) {
    (void)thread;
    return 0u;
}

std::uint32_t CoTaskMemFree(ThreadCtx& thread, std::uint32_t pv) {
    if (pv == 0u) {
        return 0u;
    }
    if (thread.process == nullptr) {
        task_free_failed(pv);
    }
    auto& heap = thread.process->heap();
    if (!heap.owns(pv) || heap.block_size(pv) == 0u || !heap.release(pv)) {
        task_free_failed(pv);
    }
    return 0u;
}

}  // namespace age::runtime::win32::ole32
