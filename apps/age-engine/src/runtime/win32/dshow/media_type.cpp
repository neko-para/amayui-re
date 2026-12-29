// age-engine DirectShow AM_MEDIA_TYPE (72B) + VIDEOINFOHEADER (88B) builder.
// Ported from apps/emulator-lift/src/win32-obj/dshow/media_type.cpp.

#include "runtime/win32/dshow/dshow.h"

#include <cstring>

#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"

namespace age::runtime::win32::dshow {
namespace {

void writeGuid(MemoryArena& mem, std::uint32_t ea, const Guid& g) {
    mem.wr32(ea, g.data1);
    mem.wr16(ea + 4u, g.data2);
    mem.wr16(ea + 6u, g.data3);
    for (std::uint32_t i = 0; i < 8u; ++i) {
        mem.wr8(ea + 8u + i, g.data4[i]);
    }
}

void writeU64(MemoryArena& mem, std::uint32_t ea, std::uint64_t value) {
    mem.wr32(ea, static_cast<std::uint32_t>(value & 0xFFFFFFFFu));
    mem.wr32(ea + 4u, static_cast<std::uint32_t>(value >> 32));
}

void zeroGuestRange(MemoryArena& mem, std::uint32_t ea, std::uint32_t bytes) {
    if (bytes > 0 && mem.range_writable(ea, bytes)) {
        std::memset(mem.base() + ea, 0, bytes);
    }
}

}  // namespace

std::uint32_t strideForRgb24(std::uint32_t width) {
    return (width * 3u + 3u) & ~3u;
}

bool buildVideoMediaType(ThreadCtx& thread, std::uint32_t width,
                         std::uint32_t height, std::int64_t avg_time_100ns,
                         MediaTypeBlock* out, std::string* err) {
    if (out == nullptr) {
        if (err) *err = "buildVideoMediaType: out is null";
        return false;
    }
    if (thread.process == nullptr) {
        if (err) *err = "buildVideoMediaType: thread.process is null";
        return false;
    }
    if (width == 0 || height == 0) {
        if (err) *err = "buildVideoMediaType: width or height is zero";
        return false;
    }
    MemoryArena& mem = thread.process->memory();
    GuestHeap& heap = thread.process->heap();

    const std::uint32_t stride = strideForRgb24(width);
    const std::uint32_t size_image = stride * height;

    const std::uint32_t mt = heap.allocate(amt::kBytes, 16u);
    if (mt == 0) {
        if (err) *err = "buildVideoMediaType: failed to allocate AM_MEDIA_TYPE";
        return false;
    }
    zeroGuestRange(mem, mt, amt::kBytes);

    const std::uint32_t vi = heap.allocate(vih::kBytes, 16u);
    if (vi == 0) {
        if (err) *err = "buildVideoMediaType: failed to allocate VIDEOINFOHEADER";
        heap.release(mt);
        return false;
    }
    zeroGuestRange(mem, vi, vih::kBytes);

    // ---- AM_MEDIA_TYPE (72B) ----
    writeGuid(mem, mt + amt::kMajorType, kMajorTypeVideo);
    writeGuid(mem, mt + amt::kSubType, kSubTypeRgb24);
    mem.wr32(mt + amt::kFixedSizeSamples, 1u);
    mem.wr32(mt + amt::kTemporalCompression, 0u);
    mem.wr32(mt + amt::kSampleSize, size_image);
    writeGuid(mem, mt + amt::kFormatType, kFormatVideoInfo);
    mem.wr32(mt + amt::kUnk, 0u);
    mem.wr32(mt + amt::kCbFormat, vih::kBytes);
    mem.wr32(mt + amt::kPbFormat, vi);

    // ---- VIDEOINFOHEADER (88B) ----
    mem.wr32(vi + vih::kBitRate, 0u);
    mem.wr32(vi + vih::kBitErrorRate, 0u);
    writeU64(mem, vi + vih::kAvgTimePerFrame,
             static_cast<std::uint64_t>(avg_time_100ns < 0 ? 0 : avg_time_100ns));

    const std::uint32_t bmi_ea = vi + vih::kBmiHeader;
    mem.wr32(bmi_ea + bmi::kSize, bmi::kBytes);
    mem.wr32(bmi_ea + bmi::kWidth, width);
    mem.wr32(bmi_ea + bmi::kHeight, height);  // biHeight > 0
    mem.wr16(bmi_ea + bmi::kPlanes, 1u);
    mem.wr16(bmi_ea + bmi::kBitCount, 24u);
    mem.wr32(bmi_ea + bmi::kCompression, 0u);  // BI_RGB
    mem.wr32(bmi_ea + bmi::kSizeImage, size_image);

    out->media_type_ea = mt;
    out->video_info_ea = vi;
    out->bytes = amt::kBytes + vih::kBytes;
    return true;
}

void freeMediaType(ThreadCtx& thread, MediaTypeBlock* mt) {
    if (mt == nullptr) {
        return;
    }
    if (thread.process == nullptr) {
        mt->media_type_ea = 0;
        mt->video_info_ea = 0;
        mt->bytes = 0;
        return;
    }
    GuestHeap& heap = thread.process->heap();
    if (mt->video_info_ea != 0) {
        heap.release(mt->video_info_ea);
        mt->video_info_ea = 0;
    }
    if (mt->media_type_ea != 0) {
        heap.release(mt->media_type_ea);
        mt->media_type_ea = 0;
    }
    mt->bytes = 0;
}

}  // namespace age::runtime::win32::dshow
