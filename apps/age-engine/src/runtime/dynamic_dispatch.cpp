// Age-engine dynamic call dispatch: table lookup and fail-closed diagnostics.
// Never compiled out by NDEBUG: every failure prints one line to stderr, flushes
// and calls std::abort().

#include "dynamic_dispatch.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace age::runtime::dynamic_dispatch {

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
                 "module=%s name=%s reason=signature mismatch\n",
                 static_cast<unsigned>(target),
                 static_cast<unsigned long long>(expected[1]),
                 static_cast<unsigned long long>(expected[0]),
                 static_cast<unsigned long long>(got[1]),
                 static_cast<unsigned long long>(got[0]),
                 module_key != nullptr ? module_key : "?",
                 export_name != nullptr && export_name[0] != '\0'
                     ? export_name
                     : "-");
    std::fflush(stderr);
    std::abort();
}

}  // namespace age::runtime::dynamic_dispatch
