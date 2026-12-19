#pragma once

// Module 10 (win32-shim), slice 10-S1a: process-level shim environment,
// trap/fatal ports and the process-level UnhandledExceptionFilter storage.
//
// The ShimEnv is installed once before guest threads start and is read-only
// afterward. current_shim_env() is a single atomic acquire load on the call
// path; there is no global lock, token or per-call serialization. The fatal
// sink is installed separately from the env so missing-env/missing-context
// invariant failures can still be reported (exit-4 port). Trap and fatal sinks
// are ports: 10 does not define module 07's fault types or exit codes.

#include <atomic>
#include <cstdint>

#include "win32-shim/guest_mem.h"
#include "win32-shim/time_service.h"

namespace age::engine::win32_shim {

struct ShimTrapInfo {
    const char* module = nullptr;
    const char* name = nullptr;
    std::uint32_t symbol_id = 0;
    std::uint32_t caller_site = 0;
    std::uint32_t site_id = 0;
    std::uint32_t guest_thread_id = 0;
    const char* reason = nullptr;
};

// Guest-visible unsupported/invalid-pointer trap port (exit-3 side). The
// implementation must not return to the caller (no fabricated success value).
class TrapSink {
public:
    virtual ~TrapSink() = default;
    [[noreturn]] virtual void trap(const ShimTrapInfo& info) = 0;
};

// Host invariant failure port (exit-4 side). The implementation must not return
// to the caller and must not convert this into a guest error result.
class FatalSink {
public:
    virtual ~FatalSink() = default;
    [[noreturn]] virtual void fatal(const char* reason) = 0;
};

// Host services used by the typed wrappers. The UnhandledExceptionFilter value
// is process-level guest data kept here (only stored in S1a; 07 owns the
// unhandled flow and callback invocation). The initial value is an
// implementation detail; callers must only rely on the return-old-value
// contract of SetUnhandledExceptionFilter.
struct ShimEnv {
    TimeService* time = nullptr;
    GuestMem* guest_mem = nullptr;
    TrapSink* trap_sink = nullptr;
    std::atomic<std::uint32_t> uef_filter{0};
};

// One-time installation. Returns false for a null env or if an env is already
// installed; the previously installed env (if any) is left unchanged.
bool install_shim_env(ShimEnv* env) noexcept;
ShimEnv* current_shim_env() noexcept;

// One-time installation of the process fatal sink. Returns false for a null
// sink or if a sink is already installed.
bool install_fatal_sink(FatalSink* sink) noexcept;
FatalSink* current_fatal_sink() noexcept;

}  // namespace age::engine::win32_shim
