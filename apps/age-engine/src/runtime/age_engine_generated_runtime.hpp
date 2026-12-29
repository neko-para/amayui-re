#pragma once

// Runtime bridge for code emitted by age_engine_body_emit_gen.
//
// Included by the generated support.hpp only when AGE_ENGINE_USE_RUNTIME is
// defined.  Every helper here routes through the real src/runtime state
// (current_process().memory(), current_thread()) and fails loudly (diagnostic
// + abort) on an invalid access or an unimplemented feature.  It never returns
// a silent zero placeholder.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <type_traits>
#if !defined(__clang__) && !defined(__GNUC__) && defined(_MSC_VER)
#include <intrin.h>
#endif

#include "dynamic_dispatch.h"
#include "frame_scope.h"
#include "os_state.h"
#include "../../shim/generated/win32_shims.hpp"

namespace age::generated::rt {

// FrameScope is the same RAII type emitted into generated function bodies.
using FrameScope = ::age::runtime::FrameScope;

struct div_result {
    std::uint32_t quotient;
    std::uint32_t remainder;
};

struct divmod64_result {
    std::uint32_t q_lo = 0;
    std::uint32_t q_hi = 0;
    std::uint32_t r_lo = 0;
    std::uint32_t r_hi = 0;
};

struct cmpxchg_result {
    std::uint32_t old_value;
    bool exchanged;
};

struct cpuid_result {
    std::uint32_t eax;
    std::uint32_t ebx;
    std::uint32_t ecx;
    std::uint32_t edx;
};

namespace detail {

[[noreturn]] inline void generated_runtime_abort(const char* what,
                                                 std::uint64_t detail = 0,
                                                 std::uint64_t detail2 = 0) noexcept {
    std::fprintf(stderr,
                 "age-engine generated runtime: %s (detail=0x%llX detail2=0x%llX)\n",
                 what, static_cast<unsigned long long>(detail),
                 static_cast<unsigned long long>(detail2));
    std::fflush(stderr);
    std::abort();
}

inline std::uint32_t segment_address(const char* what, std::uint32_t base,
                                     std::uint32_t offset) {
    if (base == 0) {
        generated_runtime_abort(what, offset);
    }
    return static_cast<std::uint32_t>(base + offset);
}

inline std::uint32_t fs_address(const char* what, std::uint32_t offset) {
    ::age::runtime::ThreadCtx* thread = ::age::runtime::try_current_thread();
    if (thread == nullptr) {
        generated_runtime_abort(what, offset);
    }
    return segment_address(what, thread->fs_base, offset);
}

inline std::uint32_t gs_address(const char* what, std::uint32_t offset) {
    ::age::runtime::ThreadCtx* thread = ::age::runtime::try_current_thread();
    if (thread == nullptr) {
        generated_runtime_abort(what, offset);
    }
    return segment_address(what, thread->gs_base, offset);
}

inline std::uint32_t* atomic_pointer32(std::uint32_t address,
                                       const char* what) {
    std::uint8_t* ptr =
        ::age::runtime::current_process().memory().base() + address;
    if ((reinterpret_cast<std::uintptr_t>(ptr) & (alignof(std::uint32_t) - 1u)) !=
        0u) {
        generated_runtime_abort(what, address);
    }
    return reinterpret_cast<std::uint32_t*>(ptr);
}

}  // namespace detail

inline std::uint8_t rd8(std::uint32_t address) {
    return ::age::runtime::current_process().memory().fast_rd8(address);
}

inline std::uint16_t rd16(std::uint32_t address) {
    return ::age::runtime::current_process().memory().fast_rd16(address);
}

inline std::uint32_t rd32(std::uint32_t address) {
    return ::age::runtime::current_process().memory().fast_rd32(address);
}

inline void wr8(std::uint32_t address, std::uint32_t value) {
    ::age::runtime::current_process().memory().fast_wr8(
        address, static_cast<std::uint8_t>(value));
}

inline void wr16(std::uint32_t address, std::uint32_t value) {
    ::age::runtime::current_process().memory().fast_wr16(
        address, static_cast<std::uint16_t>(value));
}

inline void wr32(std::uint32_t address, std::uint32_t value) {
    ::age::runtime::current_process().memory().fast_wr32(address, value);
}

inline std::uint32_t frame_base() {
    ::age::runtime::ThreadCtx* thread = ::age::runtime::try_current_thread();
    if (thread == nullptr || thread->frame_base == 0) {
        detail::generated_runtime_abort("frame_base() without an active FrameScope");
    }
    return thread->frame_base;
}

inline std::uint8_t* frame_buf_ptr(std::uint32_t frame_bytes) {
    ::age::runtime::ThreadCtx* thread = ::age::runtime::try_current_thread();
    if (thread == nullptr || thread->frame_base == 0) {
        detail::generated_runtime_abort("frame_buf_ptr() without an active FrameScope");
    }
    if (frame_bytes > thread->frame_base) {
        detail::generated_runtime_abort("frame_buf_ptr() underflow");
    }
    const std::uint32_t guest_addr = thread->frame_base - frame_bytes;
    if (guest_addr < thread->frame_stack_base) {
        detail::generated_runtime_abort("frame_buf_ptr() below frame_stack_base");
    }
    std::uint8_t* const base = ::age::runtime::current_process().memory().base();
    if (base == nullptr) {
        detail::generated_runtime_abort("frame_buf_ptr() without guest arena");
    }
    std::uint8_t* const ptr = base + guest_addr;
    std::memset(ptr, 0, frame_bytes);
    return ptr;
}

// Same guest-frame pointer as frame_buf_ptr(), but leaves the frame bytes
// untouched. A function whose fixed locals originally lived in a non-zeroed
// FrameScope keeps that uninitialized semantics after the frame image is
// unified onto a single storage.
inline std::uint8_t* frame_buf_ptr_uninit(std::uint32_t frame_bytes) {
    ::age::runtime::ThreadCtx* thread = ::age::runtime::try_current_thread();
    if (thread == nullptr || thread->frame_base == 0) {
        detail::generated_runtime_abort(
            "frame_buf_ptr_uninit() without an active FrameScope");
    }
    if (frame_bytes > thread->frame_base) {
        detail::generated_runtime_abort("frame_buf_ptr_uninit() underflow");
    }
    const std::uint32_t guest_addr = thread->frame_base - frame_bytes;
    if (guest_addr < thread->frame_stack_base) {
        detail::generated_runtime_abort(
            "frame_buf_ptr_uninit() below frame_stack_base");
    }
    std::uint8_t* const base = ::age::runtime::current_process().memory().base();
    if (base == nullptr) {
        detail::generated_runtime_abort(
            "frame_buf_ptr_uninit() without guest arena");
    }
    return base + guest_addr;
}

inline std::uint32_t addr32(const void* ptr) noexcept {
    // Prevent optimizing compilers (e.g. clang-cl -O2) from assuming ptr never
    // aliases memory().base() and dead-store-eliminating prior writes to *ptr
    // before a guest memory access through the truncated 32-bit address.
#if defined(__clang__) || defined(__GNUC__)
    asm volatile("" : : "r"(ptr) : "memory");
#elif defined(_MSC_VER)
    _ReadWriteBarrier();
#endif
    return static_cast<std::uint32_t>(
        reinterpret_cast<std::uintptr_t>(ptr) & 0xffffffffu);
}

// Byte-granular local frame storage helpers.  The emitter maps [ebp-d] to
// frame_buf[D-d]; typed dereferences through a T* would be unaligned/aliasing
// UB, so every access goes through these little-endian memcpy helpers instead.
inline std::uint8_t frame_rd8(const std::uint8_t* frame,
                              std::size_t off) noexcept {
    return frame[off];
}

inline std::uint16_t frame_rd16(const std::uint8_t* frame,
                                std::size_t off) noexcept {
    std::uint8_t bytes[2];
    std::memcpy(bytes, frame + off, sizeof bytes);
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[1]) << 8));
}

inline std::uint32_t frame_rd32(const std::uint8_t* frame,
                                std::size_t off) noexcept {
    std::uint8_t bytes[4];
    std::memcpy(bytes, frame + off, sizeof bytes);
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

inline std::uint64_t frame_rd64(const std::uint8_t* frame,
                                std::size_t off) noexcept {
    std::uint8_t bytes[8];
    std::memcpy(bytes, frame + off, sizeof bytes);
    std::uint64_t value = 0;
    for (int i = 7; i >= 0; --i) {
        value = (value << 8) | bytes[static_cast<std::size_t>(i)];
    }
    return value;
}

inline void frame_wr8(std::uint8_t* frame, std::size_t off,
                      std::uint8_t value) noexcept {
    frame[off] = value;
}

inline void frame_wr16(std::uint8_t* frame, std::size_t off,
                       std::uint16_t value) noexcept {
    const std::uint8_t bytes[2] = {
        static_cast<std::uint8_t>(value & 0xFFu),
        static_cast<std::uint8_t>((value >> 8) & 0xFFu)};
    std::memcpy(frame + off, bytes, sizeof bytes);
}

inline void frame_wr32(std::uint8_t* frame, std::size_t off,
                       std::uint32_t value) noexcept {
    const std::uint8_t bytes[4] = {
        static_cast<std::uint8_t>(value & 0xFFu),
        static_cast<std::uint8_t>((value >> 8) & 0xFFu),
        static_cast<std::uint8_t>((value >> 16) & 0xFFu),
        static_cast<std::uint8_t>((value >> 24) & 0xFFu)};
    std::memcpy(frame + off, bytes, sizeof bytes);
}

inline void frame_wr64(std::uint8_t* frame, std::size_t off,
                       std::uint64_t value) noexcept {
    const std::uint8_t bytes[8] = {
        static_cast<std::uint8_t>(value & 0xFFu),
        static_cast<std::uint8_t>((value >> 8) & 0xFFu),
        static_cast<std::uint8_t>((value >> 16) & 0xFFu),
        static_cast<std::uint8_t>((value >> 24) & 0xFFu),
        static_cast<std::uint8_t>((value >> 32) & 0xFFu),
        static_cast<std::uint8_t>((value >> 40) & 0xFFu),
        static_cast<std::uint8_t>((value >> 48) & 0xFFu),
        static_cast<std::uint8_t>((value >> 56) & 0xFFu)};
    std::memcpy(frame + off, bytes, sizeof bytes);
}

// Checked byte offset for a dynamic indexed frame access:
//   [ebp + index*scale + disp]  ->  frame_buf[D + eff32]
// where eff32 is the 32-bit wrapped effective-address delta.  width_bytes==0
// is a pointer-only LEA: the result only forms rt::addr32(&frame_buf[off]) and
// is never dereferenced here, so off == D is the legal C++ one-past-end
// pointer and only off > D aborts.  Other widths are real accesses and must
// fit completely in [0, D].  The check is done in uint32 because D <= 0x10000
// and the sign-extended offset and its uint32 wrap agree on the valid range.
// Always call this before the unchecked frame_rd*/frame_wr* helpers.
inline std::size_t frame_indexed_offset(std::uint32_t frame_bytes,
                                        std::uint32_t index,
                                        std::int32_t disp,
                                        std::uint32_t scale,
                                        std::uint32_t width_bytes) noexcept {
    const std::uint32_t eff = index * scale + static_cast<std::uint32_t>(disp);
    const std::uint32_t off = eff + frame_bytes;
    const bool oob = (width_bytes == 0)
        ? (off > frame_bytes)
        : (frame_bytes < width_bytes || off > frame_bytes - width_bytes);
    if (oob) [[unlikely]] {
        detail::generated_runtime_abort("frame_indexed out of bounds");
    }
    return static_cast<std::size_t>(off);
}

inline div_result udiv32(std::uint32_t hi, std::uint32_t lo,
                         std::uint32_t divisor) {
    if (divisor == 0) {
        detail::generated_runtime_abort("udiv32 divide by zero", hi, lo);
    }
    const std::uint64_t dividend =
        (static_cast<std::uint64_t>(hi) << 32) | static_cast<std::uint64_t>(lo);
    const std::uint64_t quotient = dividend / divisor;
    const std::uint64_t remainder = dividend % divisor;
    if (quotient > 0xFFFFFFFFull) {
        detail::generated_runtime_abort("udiv32 quotient overflow", hi, lo);
    }
    div_result result;
    result.quotient = static_cast<std::uint32_t>(quotient);
    result.remainder = static_cast<std::uint32_t>(remainder);
    return result;
}

inline div_result sdiv32(std::uint32_t hi, std::uint32_t lo,
                         std::uint32_t divisor) {
    const std::int64_t dividend = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(hi) << 32) | static_cast<std::uint64_t>(lo));
    const std::int32_t divisor_signed = static_cast<std::int32_t>(divisor);
    if (divisor_signed == 0) {
        detail::generated_runtime_abort("sdiv32 divide by zero", hi, lo);
    }
    if (dividend == std::numeric_limits<std::int64_t>::min() &&
        divisor_signed == -1) {
        detail::generated_runtime_abort("sdiv32 INT64_MIN / -1", hi, lo);
    }
    const std::int64_t quotient = dividend / divisor_signed;
    const std::int64_t remainder = dividend % divisor_signed;
    if (quotient < std::numeric_limits<std::int32_t>::min() ||
        quotient > std::numeric_limits<std::int32_t>::max()) {
        detail::generated_runtime_abort("sdiv32 quotient overflow", hi, lo);
    }
    div_result result;
    result.quotient = static_cast<std::uint32_t>(
        static_cast<std::int32_t>(quotient));
    result.remainder = static_cast<std::uint32_t>(remainder);
    return result;
}

inline divmod64_result udivmod64(std::uint32_t dividend_lo,
                                 std::uint32_t dividend_hi,
                                 std::uint32_t divisor_lo,
                                 std::uint32_t divisor_hi) {
    const std::uint64_t dividend =
        (static_cast<std::uint64_t>(dividend_hi) << 32) |
        static_cast<std::uint64_t>(dividend_lo);
    const std::uint64_t divisor =
        (static_cast<std::uint64_t>(divisor_hi) << 32) |
        static_cast<std::uint64_t>(divisor_lo);
    if (divisor == 0) {
        detail::generated_runtime_abort("udivmod64 divide by zero", dividend_hi,
                                        dividend_lo);
    }
    const std::uint64_t q = dividend / divisor;
    const std::uint64_t r = dividend % divisor;
    return {static_cast<std::uint32_t>(q),
            static_cast<std::uint32_t>(q >> 32),
            static_cast<std::uint32_t>(r),
            static_cast<std::uint32_t>(r >> 32)};
}

inline divmod64_result sdivmod64(std::uint32_t dividend_lo,
                                 std::uint32_t dividend_hi,
                                 std::uint32_t divisor_lo,
                                 std::uint32_t divisor_hi) {
    const std::int64_t dividend = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(dividend_hi) << 32) |
        static_cast<std::uint64_t>(dividend_lo));
    const std::int64_t divisor = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(divisor_hi) << 32) |
        static_cast<std::uint64_t>(divisor_lo));
    if (divisor == 0) {
        detail::generated_runtime_abort("sdivmod64 divide by zero", dividend_hi,
                                        dividend_lo);
    }
    // Avoid C++ signed-overflow UB; matches MSVC x86 __alldvrm.
    if (dividend == std::numeric_limits<std::int64_t>::min() &&
        divisor == -1) {
        return {0u, 0x80000000u, 0u, 0u};
    }
    const std::uint64_t q = static_cast<std::uint64_t>(dividend / divisor);
    const std::uint64_t r = static_cast<std::uint64_t>(dividend % divisor);
    return {static_cast<std::uint32_t>(q),
            static_cast<std::uint32_t>(q >> 32),
            static_cast<std::uint32_t>(r),
            static_cast<std::uint32_t>(r >> 32)};
}

inline void trap(std::uint32_t code) {
    detail::generated_runtime_abort("guest trap", code);
}

// Deterministic fake CPUID constant table matching emulator-lift
// (lift_gen_emit.cpp:8401-8416 / exec_integer.cpp:595-614).
inline cpuid_result cpuid(std::uint32_t leaf) {
    switch (leaf) {
        case 0x0u:
            return {1u, 0x756E6547u, 0x6C65746Eu, 0x49656E69u};
        case 0x1u:
            return {1778u, 2048u, 0u, 1u};
        case 0x80000000u:
            return {0x80000004u, 0u, 0u, 0u};
        default:
            return {0u, 0u, 0u, 0u};
    }
}

// Loud runtime failure for a primary manual lowering point.  Never returns;
// the emitted placeholder after the call is unreachable at runtime but keeps
// the non-runtime syntax shape identical.
[[noreturn]] inline void manual_trap(std::uint32_t func_ea,
                                     std::uint32_t spot_ea,
                                     const char* mnemonic,
                                     const char* reason) {
    std::fprintf(stderr,
                 "age-engine manual trap: func=0x%08X spot=0x%08X "
                 "mnemonic=%s reason=%s\n",
                 static_cast<unsigned>(func_ea),
                 static_cast<unsigned>(spot_ea),
                 mnemonic != nullptr ? mnemonic : "?",
                 reason != nullptr ? reason : "?");
    std::fflush(stderr);
    std::abort();
}

// Structured fail-closed abort for an SEH/EH runtime entry point that is not
// supported (`abi/eh-runtime.tsv` host_override). Never returns; the emitted
// placeholder after the call is unreachable at runtime but keeps the
// non-runtime syntax shape identical.
[[noreturn]] inline void seh_unimplemented(std::uint32_t ea,
                                           const char* name) {
    std::fprintf(stderr, "func=0x%08X name=%s reason=seh_unimplemented\n",
                 static_cast<unsigned>(ea), name != nullptr ? name : "?");
    std::fflush(stderr);
    std::abort();
}

// Fixed-ABI dynamic call dispatch: rt::resolve_fn<Fn>(target) validates the
// target against the dynamic shim / guest function tables and returns a
// strongly typed Fn*; the generated code calls it as
// rt::resolve_fn<Fn>(target)(args...).
using ::age::runtime::dynamic_dispatch::resolve_fn;

// FS/GS segment-memory helpers: offset is added to the thread's configured
// segment base (32-bit wrap), then routed through the guest memory arena.
inline std::uint8_t fs_read8(std::uint32_t offset) {
    return rd8(detail::fs_address("fs_read8", offset));
}
inline std::uint16_t fs_read16(std::uint32_t offset) {
    return rd16(detail::fs_address("fs_read16", offset));
}
inline std::uint32_t fs_read32(std::uint32_t offset) {
    ::age::runtime::ThreadCtx* thread = ::age::runtime::try_current_thread();
    if (thread == nullptr || thread->fs_base == 0) {
        detail::generated_runtime_abort("fs_read32", offset);
    }
    return ::age::runtime::current_process().memory().fast_rd32(
        static_cast<std::uint32_t>(thread->fs_base + offset));
}
inline void fs_write8(std::uint32_t offset, std::uint32_t value) {
    wr8(detail::fs_address("fs_write8", offset), value);
}
inline void fs_write16(std::uint32_t offset, std::uint32_t value) {
    wr16(detail::fs_address("fs_write16", offset), value);
}
inline void fs_write32(std::uint32_t offset, std::uint32_t value) {
    ::age::runtime::ThreadCtx* thread = ::age::runtime::try_current_thread();
    if (thread == nullptr || thread->fs_base == 0) {
        detail::generated_runtime_abort("fs_write32", offset);
    }
    ::age::runtime::current_process().memory().fast_wr32(
        static_cast<std::uint32_t>(thread->fs_base + offset), value);
}

// Locked/atomic 32-bit guest-memory helpers. The guest x86 LOCK semantics
// map to sequentially consistent std::atomic_ref operations over the guest
// arena's direct base() + address mapping.
inline std::uint32_t atomic_xadd32(std::uint32_t address,
                                   std::uint32_t value) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_xadd32"));
    return ref.fetch_add(value, std::memory_order_seq_cst);
}

inline std::uint32_t atomic_xchg32(std::uint32_t address,
                                   std::uint32_t value) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_xchg32"));
    return ref.exchange(value, std::memory_order_seq_cst);
}

inline cmpxchg_result atomic_cmpxchg32(std::uint32_t address,
                                       std::uint32_t expected,
                                       std::uint32_t desired) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_cmpxchg32"));
    std::uint32_t observed = expected;
    const bool exchanged = ref.compare_exchange_strong(
        observed, desired, std::memory_order_seq_cst);
    cmpxchg_result result;
    result.old_value = observed;
    result.exchanged = exchanged;
    return result;
}

inline std::uint32_t atomic_add32(std::uint32_t address,
                                  std::uint32_t value) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_add32"));
    return ref.fetch_add(value, std::memory_order_seq_cst);
}

inline std::uint32_t atomic_sub32(std::uint32_t address,
                                  std::uint32_t value) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_sub32"));
    return ref.fetch_sub(value, std::memory_order_seq_cst);
}

inline std::uint32_t atomic_and32(std::uint32_t address,
                                  std::uint32_t value) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_and32"));
    return ref.fetch_and(value, std::memory_order_seq_cst);
}

inline std::uint32_t atomic_or32(std::uint32_t address,
                                 std::uint32_t value) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_or32"));
    return ref.fetch_or(value, std::memory_order_seq_cst);
}

inline std::uint32_t atomic_xor32(std::uint32_t address,
                                  std::uint32_t value) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_xor32"));
    return ref.fetch_xor(value, std::memory_order_seq_cst);
}

inline std::uint32_t atomic_inc32(std::uint32_t address) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_inc32"));
    return ref.fetch_add(1u, std::memory_order_seq_cst);
}

inline std::uint32_t atomic_dec32(std::uint32_t address) {
    std::atomic_ref<std::uint32_t> ref(
        *detail::atomic_pointer32(address, "atomic_dec32"));
    return ref.fetch_sub(1u, std::memory_order_seq_cst);
}

inline std::uint8_t gs_read8(std::uint32_t offset) {
    return rd8(detail::gs_address("gs_read8", offset));
}
inline std::uint16_t gs_read16(std::uint32_t offset) {
    return rd16(detail::gs_address("gs_read16", offset));
}
inline std::uint32_t gs_read32(std::uint32_t offset) {
    return rd32(detail::gs_address("gs_read32", offset));
}
inline void gs_write8(std::uint32_t offset, std::uint32_t value) {
    wr8(detail::gs_address("gs_write8", offset), value);
}
inline void gs_write16(std::uint32_t offset, std::uint32_t value) {
    wr16(detail::gs_address("gs_write16", offset), value);
}
inline void gs_write32(std::uint32_t offset, std::uint32_t value) {
    wr32(detail::gs_address("gs_write32", offset), value);
}

}  // namespace age::generated::rt
