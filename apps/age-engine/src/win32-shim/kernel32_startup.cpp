#include "win32-shim/kernel32_startup.h"

#include <atomic>
#include <cstdlib>

#include "threads/guest_thread_ctx.h"
#include "threads/thread_manager.h"
#include "win32-shim/kernel32_startup_catalog.h"
#include "win32-shim/shim_runtime.h"

namespace age::engine::win32_shim::kernel32 {
namespace {

constexpr std::uint64_t kFiletimeEpochDelta = 0x019DB1DED53E8000ull;
constexpr std::uint32_t kPseudoProcessHandle = 0xFFFFFFFFu;
constexpr std::uint32_t kPseudoThreadHandle = 0xFFFFFFFEu;

[[noreturn]] void fatal_no_sink(const char* reason) {
    FatalSink* sink = current_fatal_sink();
    if (sink != nullptr) {
        // FatalSink::fatal is [[noreturn]]; the flow below is only a safety
        // net in case a faulty sink implementation returns.
        sink->fatal(reason);
    }
    std::abort();
}

ShimEnv* require_env(const char* reason) {
    ShimEnv* env = current_shim_env();
    if (env == nullptr) fatal_no_sink(reason);
    return env;
}

threads::GuestThreadCtx* require_ctx(const char* reason) {
    threads::GuestThreadCtx* ctx = threads::currentGuestThreadCtx();
    if (ctx == nullptr) fatal_no_sink(reason);
    return ctx;
}

std::uint32_t current_guest_tid() noexcept {
    const threads::GuestThreadCtx* ctx = threads::currentGuestThreadCtx();
    return ctx != nullptr ? ctx->tid : 0u;
}

[[noreturn]] void trap_guest(ShimEnv* env, const char* api,
                             std::uint32_t symbol_id,
                             const char* reason) {
    if (env == nullptr || env->trap_sink == nullptr) {
        fatal_no_sink("TrapSink missing while reporting an invalid guest access");
    }
    ShimTrapInfo info;
    info.module = "kernel32";
    info.name = api;
    info.symbol_id = symbol_id;
    info.caller_site = 0;
    info.site_id = 0;
    info.guest_thread_id = current_guest_tid();
    info.reason = reason;
    env->trap_sink->trap(info);
}

const TimeService* require_time(ShimEnv* env, const char* reason) {
    if (env == nullptr || env->time == nullptr) fatal_no_sink(reason);
    return env->time;
}

GuestMem* require_guest_mem(ShimEnv* env, const char* reason) {
    if (env == nullptr || env->guest_mem == nullptr) fatal_no_sink(reason);
    return env->guest_mem;
}

g32 rol32(g32 value, unsigned amount) noexcept {
    return (value << amount) | (value >> (32u - amount));
}

g32 ror32(g32 value, unsigned amount) noexcept {
    return (value >> amount) | (value << (32u - amount));
}

}  // namespace

std::uint32_t GetTickCount() {
    ShimEnv* env = require_env("GetTickCount: ShimEnv is not installed");
    (void)require_ctx("GetTickCount: no current guest thread context");
    const TimeService* time =
        require_time(env, "GetTickCount: ShimEnv.time is null");
    return static_cast<std::uint32_t>(time->uptime_100ns() / 10000ull);
}

void GetSystemTimeAsFileTime(g32 lpSystemTimeAsFileTime) {
    ShimEnv* env = require_env(
        "GetSystemTimeAsFileTime: ShimEnv is not installed");
    (void)require_ctx("GetSystemTimeAsFileTime: no current guest thread context");
    const TimeService* time = require_time(
        env, "GetSystemTimeAsFileTime: ShimEnv.time is null");
    GuestMem* mem = require_guest_mem(
        env, "GetSystemTimeAsFileTime: ShimEnv.guest_mem is null");
    if (lpSystemTimeAsFileTime == 0) {
        trap_guest(env, "GetSystemTimeAsFileTime",
                   kernel32_startup_ids::GetSystemTimeAsFileTime,
                   "lpSystemTimeAsFileTime is null");
    }
    const std::uint64_t value = time->wall_100ns() + kFiletimeEpochDelta;
    if (!mem->write_u64(lpSystemTimeAsFileTime, value)) {
        trap_guest(env, "GetSystemTimeAsFileTime",
                   kernel32_startup_ids::GetSystemTimeAsFileTime,
                   "lpSystemTimeAsFileTime is not writable guest memory");
    }
}

int QueryPerformanceCounter(g32 lpPerformanceCount) {
    ShimEnv* env = require_env(
        "QueryPerformanceCounter: ShimEnv is not installed");
    (void)require_ctx("QueryPerformanceCounter: no current guest thread context");
    const TimeService* time = require_time(
        env, "QueryPerformanceCounter: ShimEnv.time is null");
    GuestMem* mem = require_guest_mem(
        env, "QueryPerformanceCounter: ShimEnv.guest_mem is null");
    if (lpPerformanceCount == 0) {
        trap_guest(env, "QueryPerformanceCounter",
                   kernel32_startup_ids::QueryPerformanceCounter,
                   "lpPerformanceCount is null");
    }
    if (!mem->write_u64(lpPerformanceCount, time->qpc())) {
        trap_guest(env, "QueryPerformanceCounter",
                   kernel32_startup_ids::QueryPerformanceCounter,
                   "lpPerformanceCount is not writable guest memory");
    }
    return 1;
}

int QueryPerformanceFrequency(g32 lpFrequency) {
    ShimEnv* env = require_env(
        "QueryPerformanceFrequency: ShimEnv is not installed");
    (void)require_ctx(
        "QueryPerformanceFrequency: no current guest thread context");
    const TimeService* time = require_time(
        env, "QueryPerformanceFrequency: ShimEnv.time is null");
    GuestMem* mem = require_guest_mem(
        env, "QueryPerformanceFrequency: ShimEnv.guest_mem is null");
    if (lpFrequency == 0) {
        trap_guest(env, "QueryPerformanceFrequency",
                   kernel32_startup_ids::QueryPerformanceFrequency,
                   "lpFrequency is null");
    }
    const std::uint64_t frequency = time->qpf();
    if (frequency == 0) {
        fatal_no_sink(
            "QueryPerformanceFrequency: TimeService.qpf() returned 0");
    }
    if (!mem->write_u64(lpFrequency, frequency)) {
        trap_guest(env, "QueryPerformanceFrequency",
                   kernel32_startup_ids::QueryPerformanceFrequency,
                   "lpFrequency is not writable guest memory");
    }
    return 1;
}

std::uint32_t GetCurrentProcessId() {
    (void)require_env(
        "GetCurrentProcessId: ShimEnv is not installed");
    threads::GuestThreadCtx* ctx = require_ctx(
        "GetCurrentProcessId: no current guest thread context");
    return ctx->process_id;
}

std::uint32_t GetCurrentThreadId() {
    (void)require_env("GetCurrentThreadId: ShimEnv is not installed");
    threads::GuestThreadCtx* ctx =
        require_ctx("GetCurrentThreadId: no current guest thread context");
    return ctx->tid;
}

g32 GetCurrentProcess() {
    (void)require_env("GetCurrentProcess: ShimEnv is not installed");
    (void)require_ctx("GetCurrentProcess: no current guest thread context");
    // Documented process pseudo-handle (GetCurrentProcess).
    return kPseudoProcessHandle;
}

g32 GetCurrentThread() {
    (void)require_env("GetCurrentThread: ShimEnv is not installed");
    (void)require_ctx("GetCurrentThread: no current guest thread context");
    // Documented thread pseudo-handle (GetCurrentThread).
    return kPseudoThreadHandle;
}

std::uint32_t GetLastError() {
    (void)require_env("GetLastError: ShimEnv is not installed");
    threads::GuestThreadCtx* ctx =
        require_ctx("GetLastError: no current guest thread context");
    return ctx->last_error;
}

void SetLastError(std::uint32_t dwErrCode) {
    (void)require_env("SetLastError: ShimEnv is not installed");
    threads::GuestThreadCtx* ctx =
        require_ctx("SetLastError: no current guest thread context");
    if (!threads::setGuestLastError(ctx, dwErrCode)) {
        fatal_no_sink(
            "SetLastError: TEB+0x34 mirror is not writable (truth unchanged)");
    }
}

g32 EncodePointer(g32 p) {
    (void)require_env("EncodePointer: ShimEnv is not installed");
    (void)require_ctx("EncodePointer: no current guest thread context");
    return rol32(p, 13);
}

g32 DecodePointer(g32 p) {
    (void)require_env("DecodePointer: ShimEnv is not installed");
    (void)require_ctx("DecodePointer: no current guest thread context");
    return ror32(p, 13);
}

g32 EncodeSystemPointer(g32 p) {
    (void)require_env("EncodeSystemPointer: ShimEnv is not installed");
    (void)require_ctx(
        "EncodeSystemPointer: no current guest thread context");
    return rol32(p, 13);
}

g32 DecodeSystemPointer(g32 p) {
    (void)require_env("DecodeSystemPointer: ShimEnv is not installed");
    (void)require_ctx(
        "DecodeSystemPointer: no current guest thread context");
    return ror32(p, 13);
}

g32 SetUnhandledExceptionFilter(g32 filter) {
    ShimEnv* env = require_env(
        "SetUnhandledExceptionFilter: ShimEnv is not installed");
    (void)require_ctx(
        "SetUnhandledExceptionFilter: no current guest thread context");
    return env->uef_filter.exchange(filter, std::memory_order_acq_rel);
}

}  // namespace age::engine::win32_shim::kernel32
