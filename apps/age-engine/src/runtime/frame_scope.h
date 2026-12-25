#pragma once

#include <cstdint>

namespace age::runtime {

struct ThreadCtx;

// RAII scope for one generated function's guest-local frame.
//
// Generated functions that use rt::frame_base() construct a FrameScope as the
// first statement of the function body.  The scope allocates frame_bytes
// (rounded up to a 16-byte multiple, at least 16) from the current thread's
// lazily allocated guest frame stack, sets thread.frame_base to the high end
// of that frame, and restores the previous frame_base/frame_cursor on
// destruction.  Failure (allocation, overflow, non-LIFO destruction) prints a
// diagnostic and aborts; it never silently wraps or returns a bogus base.
class FrameScope {
public:
    explicit FrameScope(std::uint32_t frame_bytes) noexcept;
    ~FrameScope() noexcept;

    std::uint32_t alloca_16(std::uint32_t size) noexcept;

    FrameScope(const FrameScope&) = delete;
    FrameScope& operator=(const FrameScope&) = delete;
    FrameScope(FrameScope&&) = delete;
    FrameScope& operator=(FrameScope&&) = delete;

private:
    ThreadCtx* thread_ = nullptr;
    std::uint32_t saved_frame_base_ = 0;
    std::uint32_t saved_cursor_ = 0;
    std::uint32_t pushed_cursor_ = 0;
};

}  // namespace age::runtime
