#include "frame_scope.h"

#include <cstdio>
#include <cstdlib>

#include "os_state.h"

namespace age::runtime {

namespace {

constexpr std::uint32_t kDefaultFrameStackBytes = 1024u * 1024u;
constexpr std::uint64_t kFrameAlignment = 16u;

[[noreturn]] void frame_scope_abort(const char* what, std::uint64_t detail = 0,
                                    std::uint64_t detail2 = 0) {
    std::fprintf(stderr,
                 "age-engine frame scope: %s (detail=0x%llX detail2=0x%llX)\n",
                 what, static_cast<unsigned long long>(detail),
                 static_cast<unsigned long long>(detail2));
    std::fflush(stderr);
    std::abort();
}

}  // namespace

void ThreadCtx::ensure_frame_stack() {
    if (frame_stack_base != 0) return;
    if (process == nullptr) {
        frame_scope_abort("ensure_frame_stack without an owning process");
    }
    const std::uint32_t base = process->memory().virtual_alloc(
        0, kDefaultFrameStackBytes, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    if (base == MemoryArena::kNoAddress) {
        frame_scope_abort("frame stack virtual_alloc failed",
                          kDefaultFrameStackBytes);
    }
    frame_stack_base = base;
    frame_stack_size = kDefaultFrameStackBytes;
    const std::uint64_t cursor_end =
        static_cast<std::uint64_t>(base) + kDefaultFrameStackBytes;
    if (cursor_end > 0xFFFFFFFFull) {
        frame_scope_abort("frame stack end exceeds the 32-bit guest space",
                          base);
    }
    frame_cursor = static_cast<std::uint32_t>(cursor_end);
}

FrameScope::FrameScope(std::uint32_t frame_bytes) noexcept {
    ThreadCtx& thread = current_thread();
    thread.ensure_frame_stack();

    const std::uint64_t rounded =
        (static_cast<std::uint64_t>(frame_bytes) + (kFrameAlignment - 1u)) &
        ~(kFrameAlignment - 1u);
    const std::uint64_t bytes = rounded == 0 ? kFrameAlignment : rounded;
    if (thread.frame_cursor < thread.frame_stack_base ||
        thread.frame_stack_base == 0) {
        frame_scope_abort("invalid frame stack cursor",
                          thread.frame_cursor, thread.frame_stack_base);
    }
    const std::uint64_t available =
        static_cast<std::uint64_t>(thread.frame_cursor) -
        static_cast<std::uint64_t>(thread.frame_stack_base);
    if (bytes > available) {
        frame_scope_abort("frame stack overflow (requested bytes > available)",
                          bytes, available);
    }

    thread_ = &thread;
    saved_frame_base_ = thread.frame_base;
    saved_cursor_ = thread.frame_cursor;
    pushed_cursor_ = static_cast<std::uint32_t>(
        static_cast<std::uint64_t>(thread.frame_cursor) - bytes);
    thread.frame_cursor = pushed_cursor_;
    thread.frame_base = saved_cursor_;
}

FrameScope::~FrameScope() noexcept {
    ThreadCtx* current = try_current_thread();
    if (current == nullptr || current != thread_) {
        frame_scope_abort("FrameScope destroyed without its bound thread",
                          current == nullptr ? 0u : 1u);
    }
    if (current->frame_base != saved_cursor_ ||
        current->frame_cursor != pushed_cursor_) {
        frame_scope_abort("FrameScope destroyed out of LIFO order",
                          current->frame_base, current->frame_cursor);
    }
    current->frame_base = saved_frame_base_;
    current->frame_cursor = saved_cursor_;
}

std::uint32_t FrameScope::alloca_16(std::uint32_t size) noexcept {
    ThreadCtx* current = try_current_thread();
    if (current == nullptr || current != thread_) {
        frame_scope_abort("FrameScope::alloca_16 without its bound thread",
                          current == nullptr ? 0u : 1u);
    }
    if (current->frame_base != saved_cursor_ ||
        current->frame_cursor != pushed_cursor_) {
        frame_scope_abort("FrameScope::alloca_16 out of LIFO order",
                          current->frame_base, current->frame_cursor);
    }
    const std::uint64_t rounded =
        (static_cast<std::uint64_t>(size) + (kFrameAlignment - 1u)) &
        ~(kFrameAlignment - 1u);
    const std::uint64_t bytes = rounded == 0 ? kFrameAlignment : rounded;
    if (current->frame_cursor < current->frame_stack_base ||
        current->frame_stack_base == 0) {
        frame_scope_abort("invalid frame stack cursor in alloca_16",
                          current->frame_cursor, current->frame_stack_base);
    }
    const std::uint64_t available =
        static_cast<std::uint64_t>(current->frame_cursor) -
        static_cast<std::uint64_t>(current->frame_stack_base);
    if (bytes > available) {
        frame_scope_abort("frame stack overflow in alloca_16 (requested bytes > available)",
                          bytes, available);
    }
    pushed_cursor_ = static_cast<std::uint32_t>(
        static_cast<std::uint64_t>(current->frame_cursor) - bytes);
    current->frame_cursor = pushed_cursor_;
    return pushed_cursor_;
}

}  // namespace age::runtime
