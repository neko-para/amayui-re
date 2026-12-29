// Age-engine dynamic call dispatch: table lookup and fail-closed diagnostics.
// Never compiled out by NDEBUG: every failure prints one line to stderr, flushes
// and calls std::abort().

#include "dynamic_dispatch.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(_WIN32)
#include <intrin.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace age::runtime::dynamic_dispatch {

namespace {

void print_caller_info(const void* /*ret_addr*/) noexcept {
#if defined(_WIN32)
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleA(nullptr));
    void* frames[6]{};
    const USHORT count = CaptureStackBackTrace(1u, 6u, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        const auto rip = reinterpret_cast<std::uintptr_t>(frames[i]);
        const std::uintptr_t rva = (rip >= base) ? (rip - base) : 0u;
        std::fprintf(stderr, " bt%u_rva=0x%llX", static_cast<unsigned>(i),
                     static_cast<unsigned long long>(rva));
    }
#else
    std::fprintf(stderr, " caller=0x%llX",
                 static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(ret_addr)));
#endif
}

}  // namespace

std::uint32_t find_dynamic_export(const char* module_key,
                                  const char* export_name) noexcept {
    if (module_key == nullptr || export_name == nullptr) {
        return kNoDynamicExport;
    }
    std::size_t lo = 0;
    std::size_t hi = kDynamicShimEntryCount;
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        const DynamicShimEntry& entry = kDynamicShimEntries[mid];
        const int module_cmp = std::strcmp(entry.module_key, module_key);
        int cmp = module_cmp;
        if (cmp == 0) {
            cmp = std::strcmp(entry.export_name, export_name);
        }
        if (cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < kDynamicShimEntryCount) {
        const DynamicShimEntry& entry = kDynamicShimEntries[lo];
        if (std::strcmp(entry.module_key, module_key) == 0 &&
            std::strcmp(entry.export_name, export_name) == 0) {
            return static_cast<std::uint32_t>(lo);
        }
    }
    return kNoDynamicExport;
}

[[noreturn]] void abort_bad_target(std::uint32_t target, SignatureTag expected,
                                   const char* reason) {
    std::fprintf(stderr,
                 "age-engine dynamic dispatch abort: "
                 "target=0x%08X expected_sig=0x%016llX%016llX "
                 "got_sig=0x%016llX%016llX "
                 "module=- name=- reason=%s\n",
                 static_cast<unsigned>(target),
                 static_cast<unsigned long long>(expected[1]),
                 static_cast<unsigned long long>(expected[0]),
                 0ull, 0ull, reason != nullptr ? reason : "?");
    std::fflush(stderr);
    std::abort();
}

[[noreturn]] void abort_signature_mismatch(std::uint32_t target,
                                           SignatureTag expected,
                                           SignatureTag got,
                                           const char* module_key,
                                           const char* export_name) {
    std::fprintf(stderr,
                 "age-engine dynamic dispatch abort: "
                 "target=0x%08X expected_sig=0x%016llX%016llX "
                 "got_sig=0x%016llX%016llX "
                 "module=%s name=%s reason=signature mismatch",
                 static_cast<unsigned>(target),
                 static_cast<unsigned long long>(expected[1]),
                 static_cast<unsigned long long>(expected[0]),
                 static_cast<unsigned long long>(got[1]),
                 static_cast<unsigned long long>(got[0]),
                 module_key != nullptr ? module_key : "?",
                 export_name != nullptr && export_name[0] != '\0'
                     ? export_name
                     : "-");
#if defined(_WIN32)
    print_caller_info(_ReturnAddress());
#else
    print_caller_info(__builtin_return_address(0));
#endif
    std::fputc('\n', stderr);
    std::fflush(stderr);
    std::abort();
}

[[noreturn]] void abort_abi_mismatch(std::uint32_t target,
                                     SignatureTag expected,
                                     SignatureTag got,
                                     std::uint8_t expected_reg_mask,
                                     std::uint8_t got_reg_mask,
                                     const char* module_key,
                                     const char* export_name) {
    std::fprintf(stderr,
                 "age-engine dynamic dispatch abort: "
                 "target=0x%08X expected_sig=0x%016llX%016llX "
                 "got_sig=0x%016llX%016llX "
                 "expected_reg_mask=0x%02X got_reg_mask=0x%02X "
                 "module=%s name=%s reason=ABI reg_mask mismatch",
                 static_cast<unsigned>(target),
                 static_cast<unsigned long long>(expected[1]),
                 static_cast<unsigned long long>(expected[0]),
                 static_cast<unsigned long long>(got[1]),
                 static_cast<unsigned long long>(got[0]),
                 static_cast<unsigned>(expected_reg_mask),
                 static_cast<unsigned>(got_reg_mask),
                 module_key != nullptr ? module_key : "?",
                 export_name != nullptr && export_name[0] != '\0'
                     ? export_name
                     : "-");
#if defined(_WIN32)
    print_caller_info(_ReturnAddress());
#else
    print_caller_info(__builtin_return_address(0));
#endif
    std::fputc('\n', stderr);
    std::fflush(stderr);
    std::abort();
}

}  // namespace age::runtime::dynamic_dispatch
