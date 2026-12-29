#include "arena_stack.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "address_layout.h"
#include "memory_arena.h"
#include "os_state.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

namespace age::runtime {
namespace {

[[noreturn]] void arena_stack_abort(const char* what, std::uint64_t detail = 0) {
    std::fprintf(stderr,
                 "age-engine arena stack: %s (detail=0x%llX)\n", what,
                 static_cast<unsigned long long>(detail));
    std::fflush(stderr);
    std::abort();
}

std::uint32_t host_page_size() {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    if (info.dwPageSize == 0) {
        arena_stack_abort("GetSystemInfo page size is zero");
    }
    return static_cast<std::uint32_t>(info.dwPageSize);
#else
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) {
        arena_stack_abort("sysconf(_SC_PAGESIZE)");
    }
    return static_cast<std::uint32_t>(page);
#endif
}

#if !defined(_WIN32)

struct PosixStart {
    ThreadCtx* thread = nullptr;
    HostStackEntry entry = nullptr;
    void* context = nullptr;
};

void* posix_thread_main(void* raw) {
    PosixStart* start = static_cast<PosixStart*>(raw);
    {
        ThreadActivation active(*start->thread);
        start->entry(start->context);
    }
    return nullptr;
}

#if defined(__aarch64__) && defined(__APPLE__)
extern "C" void age_engine_arm64_stack_call(void* new_sp_top,
                                            void (*fn)(void*),
                                            void* arg);
__asm__(
    ".text\n"
    ".align 2\n"
    ".globl _age_engine_arm64_stack_call\n"
    "_age_engine_arm64_stack_call:\n"
    "  stp x29, x30, [sp, #-32]!\n"
    "  str x19, [sp, #16]\n"
    "  mov x29, sp\n"
    "  mov x19, sp\n"
    "  and x0, x0, #-16\n"
    "  mov sp, x0\n"
    "  mov x0, x2\n"
    "  blr x1\n"
    "  mov sp, x19\n"
    "  ldr x19, [sp, #16]\n"
    "  ldp x29, x30, [sp], #32\n"
    "  ret\n");

void arm64_stack_entry(void* raw) {
    (void)posix_thread_main(raw);
}
#endif

#else  // _WIN32

// Windows x64 host TEB stack-bound offsets (host OS TEB through NtCurrentTeb,
// not the guest x86 TEB in the arena).
constexpr std::size_t kWin64TebStackBase = 0x08;
constexpr std::size_t kWin64TebStackLimit = 0x10;
constexpr std::size_t kWin64TebDeallocationStack = 0x1478;
constexpr std::size_t kWin64TebGuaranteedStackBytes = 0x1748;

struct Win64TebStack {
    std::uintptr_t stack_base = 0;
    std::uintptr_t stack_limit = 0;
    std::uintptr_t deallocation_stack = 0;
    std::uint32_t guaranteed_stack_bytes = 0;
};

Win64TebStack read_win64_teb_stack() {
    auto* teb = reinterpret_cast<std::uint8_t*>(NtCurrentTeb());
    Win64TebStack out;
    std::memcpy(&out.stack_base, teb + kWin64TebStackBase,
                sizeof(out.stack_base));
    std::memcpy(&out.stack_limit, teb + kWin64TebStackLimit,
                sizeof(out.stack_limit));
    std::memcpy(&out.deallocation_stack, teb + kWin64TebDeallocationStack,
                sizeof(out.deallocation_stack));
    std::memcpy(&out.guaranteed_stack_bytes,
                teb + kWin64TebGuaranteedStackBytes,
                sizeof(out.guaranteed_stack_bytes));
    return out;
}

void write_win64_teb_stack(const Win64TebStack& value) {
    auto* teb = reinterpret_cast<std::uint8_t*>(NtCurrentTeb());
    std::memcpy(teb + kWin64TebStackBase, &value.stack_base,
                sizeof(value.stack_base));
    std::memcpy(teb + kWin64TebStackLimit, &value.stack_limit,
                sizeof(value.stack_limit));
    std::memcpy(teb + kWin64TebDeallocationStack, &value.deallocation_stack,
                sizeof(value.deallocation_stack));
    std::memcpy(teb + kWin64TebGuaranteedStackBytes,
                &value.guaranteed_stack_bytes,
                sizeof(value.guaranteed_stack_bytes));
}

using RtlCaptureContextFn = void (*)(CONTEXT*);
using RtlRestoreContextFn = void (*)(CONTEXT*, void*);

struct Win64Rtl {
    RtlCaptureContextFn capture = nullptr;
    RtlRestoreContextFn restore = nullptr;
};

// Resolved through ntdll once, before any stack switch (a static-local guard
// must not run while the host TEB bounds are being rewritten).
Win64Rtl win64_rtl() {
    static const Win64Rtl rtl = [] {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll == nullptr) {
            arena_stack_abort("GetModuleHandleW(ntdll.dll)");
        }
        Win64Rtl out;
        out.capture = reinterpret_cast<RtlCaptureContextFn>(
            GetProcAddress(ntdll, "RtlCaptureContext"));
        out.restore = reinterpret_cast<RtlRestoreContextFn>(
            GetProcAddress(ntdll, "RtlRestoreContext"));
        if (out.capture == nullptr || out.restore == nullptr) {
            arena_stack_abort("GetProcAddress(RtlCaptureContext/RtlRestoreContext)");
        }
        return out;
    }();
    return rtl;
}

struct Win64Switch {
    CONTEXT saved{};
    ThreadCtx* thread = nullptr;
    HostStackEntry entry = nullptr;
    void* context = nullptr;
    Win64TebStack old_teb{};
    Win64TebStack new_teb{};
    RtlRestoreContextFn restore = nullptr;
    std::uintptr_t new_stack_top = 0;
    volatile bool resumed = false;
};

thread_local Win64Switch* g_win64_switch = nullptr;

// Entered through RtlRestoreContext with RSP = new_stack_top - 8 (so the
// Win64 entry alignment RSP % 16 == 8 holds) and a zero sentinel return
// address at [RSP].  The trampoline never returns: after the entry returns it
// restores the old host TEB bounds while still on the arena stack and restores
// the saved CONTEXT back into HostStack::run.
extern "C" void age_engine_arena_stack_win64_entry() {
    Win64Switch* state = g_win64_switch;
    if (state == nullptr) {
        arena_stack_abort("win64 stack trampoline without switch state");
    }
    write_win64_teb_stack(state->new_teb);
    {
        ThreadActivation active(*state->thread);
        state->entry(state->context);
    }
    write_win64_teb_stack(state->old_teb);
    state->resumed = true;
    state->restore(&state->saved, nullptr);
    arena_stack_abort("RtlRestoreContext returned to the stack trampoline");
}

#endif  // _WIN32

}  // namespace

std::optional<HostStack> HostStack::create(MemoryArena& arena,
                                           std::uint32_t hint,
                                           std::uint32_t usable_bytes) {
    const std::uint32_t os_page = host_page_size();
    if (hint == 0 || usable_bytes == 0) {
        return std::nullopt;
    }
    if ((hint % os_page) != 0 || (usable_bytes % os_page) != 0) {
        return std::nullopt;
    }
    const std::uint64_t total =
        static_cast<std::uint64_t>(os_page) + static_cast<std::uint64_t>(usable_bytes);
    if (total > 0xFFFFFFFFull ||
        static_cast<std::uint64_t>(hint) + total > (std::uint64_t{1} << 32)) {
        return std::nullopt;
    }
    // The fixed-hint stack must stay outside the PE image region, the dynamic
    // allocation window and the TEB/PEB system pages of the shared layout.
    const std::uint64_t hint_end = static_cast<std::uint64_t>(hint) + total;
    if (static_cast<std::uint64_t>(hint) < layout::kImageRegionEnd &&
        layout::kImageBase < hint_end) {
        return std::nullopt;
    }
    if (static_cast<std::uint64_t>(hint) < layout::kDynamicEnd &&
        layout::kDynamicBase < hint_end) {
        return std::nullopt;
    }
    if (static_cast<std::uint64_t>(hint) < layout::kSystemRegionEnd &&
        layout::kSystemRegionBase < hint_end) {
        return std::nullopt;
    }
    const std::uint32_t base = arena.virtual_alloc(
        hint, static_cast<std::uint32_t>(total),
        MemoryArena::AllocMode::Reserve, MemoryProtection::ReadWrite);
    if (base != hint) {
        if (base != MemoryArena::kNoAddress) {
            (void)arena.virtual_free(base, 0, MemoryArena::FreeMode::Release);
        }
        return std::nullopt;
    }
    const std::uint32_t lo = base + os_page;
    const std::uint32_t committed = arena.virtual_alloc(
        lo, usable_bytes, MemoryArena::AllocMode::Commit,
        MemoryProtection::ReadWrite);
    if (committed != lo) {
        (void)arena.virtual_free(base, 0, MemoryArena::FreeMode::Release);
        return std::nullopt;
    }
    HostStack stack;
    stack.arena_ = &arena;
    stack.spec_.guard_ea = base;
    stack.spec_.lo_ea = lo;
    stack.spec_.hi_ea = lo + usable_bytes;
    stack.spec_.guard_bytes = os_page;
    stack.spec_.usable_bytes = usable_bytes;
    return stack;
}

void HostStack::release(MemoryArena& arena) noexcept {
    if (spec_.guard_ea != 0) {
        (void)arena.virtual_free(spec_.guard_ea, 0,
                                 MemoryArena::FreeMode::Release);
    }
    spec_ = HostStackSpec{};
    arena_ = nullptr;
}

void HostStack::run(ThreadCtx& thread, HostStackEntry entry, void* context) {
    if (!valid() || arena_ == nullptr || entry == nullptr) {
        arena_stack_abort("HostStack::run called with invalid stack or entry");
    }

#if defined(_WIN32)
    Win64Switch state;
    state.thread = &thread;
    state.entry = entry;
    state.context = context;
    state.new_stack_top = reinterpret_cast<std::uintptr_t>(
        arena_->base() + spec_.hi_ea);
    state.old_teb = read_win64_teb_stack();
    state.new_teb.stack_base = state.new_stack_top;
    state.new_teb.stack_limit = reinterpret_cast<std::uintptr_t>(
        arena_->base() + spec_.lo_ea);
    state.new_teb.deallocation_stack = reinterpret_cast<std::uintptr_t>(
        arena_->base() + spec_.guard_ea);
    state.new_teb.guaranteed_stack_bytes = 0;

    const Win64Rtl rtl = win64_rtl();
    state.restore = rtl.restore;

    Win64Switch* previous = g_win64_switch;
    g_win64_switch = &state;
    state.resumed = false;
    rtl.capture(&state.saved);
    if (!state.resumed) {
        CONTEXT target = state.saved;
        const std::uintptr_t sp = state.new_stack_top - sizeof(std::uintptr_t);
        *reinterpret_cast<std::uintptr_t*>(sp) = 0;
        target.Rsp = sp;
        target.Rip = reinterpret_cast<DWORD64>(
            &age_engine_arena_stack_win64_entry);
        rtl.restore(&target, nullptr);
        arena_stack_abort("RtlRestoreContext returned without switching stacks");
    }
    g_win64_switch = previous;
#else
    PosixStart start;
    start.thread = &thread;
    start.entry = entry;
    start.context = context;

#if defined(__aarch64__) && defined(__APPLE__)
    // Switch the calling (main) thread's own SP onto the arena stack so
    // macOS Cocoa / SDL3 / Metal remain on the main thread.
    void* const stack_top = arena_->base() + spec_.hi_ea;
    age_engine_arm64_stack_call(stack_top, &arm64_stack_entry, &start);
#else
    pthread_attr_t attr;
    int rc = pthread_attr_init(&attr);
    if (rc != 0) {
        arena_stack_abort("pthread_attr_init", static_cast<std::uint64_t>(rc));
    }
    void* const stack_base = arena_->base() + spec_.lo_ea;
    rc = pthread_attr_setstack(&attr, stack_base, spec_.usable_bytes);
    if (rc == 0) {
        rc = pthread_attr_setguardsize(&attr, 0);
    }
    if (rc != 0) {
        pthread_attr_destroy(&attr);
        arena_stack_abort("pthread_attr_setstack/setguardsize",
                          static_cast<std::uint64_t>(rc));
    }
    pthread_t worker;
    rc = pthread_create(&worker, &attr, &posix_thread_main, &start);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        arena_stack_abort("pthread_create", static_cast<std::uint64_t>(rc));
    }
    void* thread_result = nullptr;
    rc = pthread_join(worker, &thread_result);
    if (rc != 0) {
        arena_stack_abort("pthread_join", static_cast<std::uint64_t>(rc));
    }
#endif
#endif
}

}  // namespace age::runtime
