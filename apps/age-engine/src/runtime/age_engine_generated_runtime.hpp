#pragma once

// Runtime bridge for code emitted by age_engine_body_emit_gen.
//
// Included by the generated support.hpp only when AGE_ENGINE_USE_RUNTIME is
// defined.  Every helper here routes through the real src/runtime state
// (current_process().memory(), current_thread()) and fails loudly (diagnostic
// + abort) on an invalid access or an unimplemented feature.  It never returns
// a silent zero placeholder.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <type_traits>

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

namespace detail {

[[noreturn]] inline void generated_runtime_abort(const char* what,
                                                 std::uint64_t detail = 0,
                                                 std::uint64_t detail2 = 0) {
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

}  // namespace detail

inline std::uint8_t rd8(std::uint32_t address) {
    const std::optional<std::uint8_t> value =
        ::age::runtime::current_process().memory().rd8(address);
    if (!value.has_value()) {
        detail::generated_runtime_abort("rd8 failed", address, 8);
    }
    return *value;
}

inline std::uint16_t rd16(std::uint32_t address) {
    const std::optional<std::uint16_t> value =
        ::age::runtime::current_process().memory().rd16(address);
    if (!value.has_value()) {
        detail::generated_runtime_abort("rd16 failed", address, 16);
    }
    return *value;
}

inline std::uint32_t rd32(std::uint32_t address) {
    const std::optional<std::uint32_t> value =
        ::age::runtime::current_process().memory().rd32(address);
    if (!value.has_value()) {
        detail::generated_runtime_abort("rd32 failed", address, 32);
    }
    return *value;
}

inline void wr8(std::uint32_t address, std::uint32_t value) {
    if (!::age::runtime::current_process().memory().wr8(
            address, static_cast<std::uint8_t>(value))) {
        detail::generated_runtime_abort("wr8 failed", address, 8);
    }
}

inline void wr16(std::uint32_t address, std::uint32_t value) {
    if (!::age::runtime::current_process().memory().wr16(
            address, static_cast<std::uint16_t>(value))) {
        detail::generated_runtime_abort("wr16 failed", address, 16);
    }
}

inline void wr32(std::uint32_t address, std::uint32_t value) {
    if (!::age::runtime::current_process().memory().wr32(address, value)) {
        detail::generated_runtime_abort("wr32 failed", address, 32);
    }
}

inline std::uint32_t frame_base() {
    ::age::runtime::ThreadCtx* thread = ::age::runtime::try_current_thread();
    if (thread == nullptr || thread->frame_base == 0) {
        detail::generated_runtime_abort("frame_base() without an active FrameScope");
    }
    return thread->frame_base;
}

inline std::uint32_t addr32(const void* ptr) noexcept {
    return static_cast<std::uint32_t>(
        reinterpret_cast<std::uintptr_t>(ptr) & 0xffffffffu);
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

inline void trap(std::uint32_t code) {
    detail::generated_runtime_abort("guest trap", code);
}

template <class Fn, class... Args>
std::invoke_result_t<Fn, Args...> call_indirect(std::uint32_t target,
                                                Args... args) {
    ((void)args, ...);
    detail::generated_runtime_abort("call_indirect is not implemented", target);
}

// FS/GS segment-memory helpers: offset is added to the thread's configured
// segment base (32-bit wrap), then routed through the guest memory arena.
inline std::uint8_t fs_read8(std::uint32_t offset) {
    return rd8(detail::fs_address("fs_read8", offset));
}
inline std::uint16_t fs_read16(std::uint32_t offset) {
    return rd16(detail::fs_address("fs_read16", offset));
}
inline std::uint32_t fs_read32(std::uint32_t offset) {
    return rd32(detail::fs_address("fs_read32", offset));
}
inline void fs_write8(std::uint32_t offset, std::uint32_t value) {
    wr8(detail::fs_address("fs_write8", offset), value);
}
inline void fs_write16(std::uint32_t offset, std::uint32_t value) {
    wr16(detail::fs_address("fs_write16", offset), value);
}
inline void fs_write32(std::uint32_t offset, std::uint32_t value) {
    wr32(detail::fs_address("fs_write32", offset), value);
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
