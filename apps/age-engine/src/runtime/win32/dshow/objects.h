#pragma once

// Host-side DirectShow COM objects: IPin / IMemAllocator / IMediaSample (+2) /
// IReferenceClock.  Ported from apps/emulator-lift/src/win32-obj/dshow/objects.h.
//
// All mutable object state lives in committed guest-heap blocks stored in the
// ComRegistry `user` slot so multiple graphs or reused heap addresses never
// collide on a host-side map.

#include <cstdint>
#include <string>

namespace age::runtime {
struct ThreadCtx;
}

namespace age::runtime::win32::dshow {

// Allocator state block (guest heap, ComRegistry user slot).
namespace alloc {
constexpr std::uint32_t kBuffer = 0;
constexpr std::uint32_t kSize = 4;
constexpr std::uint32_t kBusy = 8;
constexpr std::uint32_t kCommitted = 12;
constexpr std::uint32_t kDropped = 16;
constexpr std::uint32_t kPropsCbBuffer = 20;
constexpr std::uint32_t kPropsCbAlign = 24;
constexpr std::uint32_t kSample = 28;
constexpr std::uint32_t kBytes = 32;
}  // namespace alloc

// Sample state block (guest heap, ComRegistry user slot).
namespace smp {
constexpr std::uint32_t kPointer = 0;
constexpr std::uint32_t kSize = 4;
constexpr std::uint32_t kActual = 8;
constexpr std::uint32_t kFlags = 12;
constexpr std::uint32_t kTimeStart = 16;
constexpr std::uint32_t kTimeEnd = 24;
constexpr std::uint32_t kMediaTimeStart = 32;
constexpr std::uint32_t kMediaTimeEnd = 40;
constexpr std::uint32_t kMediaType = 48;
constexpr std::uint32_t kBytes = 56;
constexpr std::uint32_t kFlagTime = 1u << 0;
constexpr std::uint32_t kFlagSync = 1u << 1;
constexpr std::uint32_t kFlagPreroll = 1u << 2;
constexpr std::uint32_t kFlagDiscontinuity = 1u << 3;
constexpr std::uint32_t kFlagMediaTime = 1u << 4;
}  // namespace smp

class HostObjects {
public:
    bool create(ThreadCtx& thread, std::string* err);
    void destroy(ThreadCtx& thread);

    bool ready() const {
        return output_pin_ != 0 && allocator_ != 0 && sample_ != 0;
    }

    bool prepareBuffer(ThreadCtx& thread, std::uint32_t bytes, std::string* err);

    std::uint32_t outputPin() const { return output_pin_; }
    std::uint32_t allocator() const { return allocator_; }
    std::uint32_t sample() const { return sample_; }
    std::uint32_t clock() const { return clock_; }
    std::uint32_t buffer() const { return buffer_; }
    std::uint32_t sampleStateEa() const { return sample_state_; }
    std::uint32_t bufferBytes() const { return buffer_bytes_; }

    bool acquire(ThreadCtx& thread);
    void releaseBuffer(ThreadCtx& thread);

    void setSampleTiming(ThreadCtx& thread, std::int64_t t_start,
                         std::int64_t t_end);
    void setSampleMediaTime(ThreadCtx& thread, std::int64_t t_start,
                            std::int64_t t_end);
    void setSampleLength(ThreadCtx& thread, std::uint32_t bytes);
    void setSampleMediaType(ThreadCtx& thread, std::uint32_t media_type_ea);

    std::uint32_t takeDropped(ThreadCtx& thread);

private:
    std::uint32_t output_pin_ = 0;
    std::uint32_t allocator_ = 0;
    std::uint32_t sample_ = 0;
    std::uint32_t alloc_state_ = 0;
    std::uint32_t sample_state_ = 0;
    std::uint32_t clock_ = 0;
    std::uint32_t buffer_ = 0;
    std::uint32_t buffer_bytes_ = 0;
};

}  // namespace age::runtime::win32::dshow
