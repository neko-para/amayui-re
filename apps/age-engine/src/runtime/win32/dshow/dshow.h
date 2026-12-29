#pragma once

// age-engine host-side DirectShow protocol layer (COM contracts + media_type
// + HostObjects).  Ported from apps/emulator-lift/src/win32-obj/dshow/.
//
// No MovieDecoder / pl_mpeg / AudioRenderer wiring is included here yet.

#include <cstdint>
#include <string>
#include <vector>

namespace age::runtime {
struct ThreadCtx;
}

namespace age::runtime::win32::dshow {

// 16-byte GUID (little-endian Data1/Data2/Data3 + 8-byte Data4).
struct Guid {
    std::uint32_t data1 = 0;
    std::uint16_t data2 = 0;
    std::uint16_t data3 = 0;
    std::uint8_t data4[8] = {};
};

inline bool operator==(const Guid& a, const Guid& b) {
    if (a.data1 != b.data1 || a.data2 != b.data2 || a.data3 != b.data3) {
        return false;
    }
    for (int i = 0; i < 8; ++i) {
        if (a.data4[i] != b.data4[i]) {
            return false;
        }
    }
    return true;
}

inline bool operator!=(const Guid& a, const Guid& b) { return !(a == b); }

// MEDIATYPE_Video ("vids" GUID): {73646976-0000-0010-8000-00AA00389B71}
inline constexpr Guid kMajorTypeVideo{
    0x73646976u, 0x0000u, 0x0010u, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
// MEDIASUBTYPE_RGB24: {E436EB7D-524F-11CE-9F53-0020AF0BA770}
inline constexpr Guid kSubTypeRgb24{
    0xE436EB7Du, 0x524Fu, 0x11CEu, {0x9F, 0x53, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70}};
// MEDIASUBTYPE_ARGB32: {773C9AC0-3274-11D0-B724-00AA006C1A01}
inline constexpr Guid kSubTypeArgb32{
    0x773C9AC0u, 0x3274u, 0x11D0u, {0xB7, 0x24, 0x00, 0xAA, 0x00, 0x6C, 0x1A, 0x01}};
// FORMAT_VideoInfo: {05589F80-C356-11CE-BF01-00AA0055595A}
inline constexpr Guid kFormatVideoInfo{
    0x05589F80u, 0xC356u, 0x11CEu, {0xBF, 0x01, 0x00, 0xAA, 0x00, 0x55, 0x59, 0x5A}};
// IID_IMemInputPin: {56A8689D-0AD4-11CE-B03A-0020AF0BA770}
inline constexpr Guid kIidMemInputPin{
    0x56A8689Du, 0x0AD4u, 0x11CEu, {0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70}};
// IID_IAsyncReader (engine constant .data:0x52FD18)
inline constexpr Guid kIidAsyncReader{
    0x56A868AAu, 0x0AD4u, 0x11CEu, {0xB0, 0x3A, 0x00, 0x20, 0xAF, 0x0B, 0xA7, 0x70}};

// HRESULT constants used by this module.
inline constexpr std::uint32_t kSOk = 0x00000000u;
inline constexpr std::uint32_t kSFalse = 0x00000001u;
inline constexpr std::uint32_t kENotImpl = 0x80004001u;
inline constexpr std::uint32_t kENoInterface = 0x80004002u;
inline constexpr std::uint32_t kEPointer = 0x80004003u;
inline constexpr std::uint32_t kEFail = 0x80004005u;
inline constexpr std::uint32_t kEOutOfMemory = 0x8007000Eu;
inline constexpr std::uint32_t kEInvalidArg = 0x80070057u;
inline constexpr std::uint32_t kVfwEAlreadyConnected = 0x80040204u;
inline constexpr std::uint32_t kVfwENotCommitted = 0x80040209u;
inline constexpr std::uint32_t kVfwETypeNotAccepted = 0x8004022Au;

// AM_MEDIA_TYPE layout (72 bytes, x86).
namespace amt {
constexpr std::uint32_t kMajorType = 0;
constexpr std::uint32_t kSubType = 16;
constexpr std::uint32_t kFixedSizeSamples = 32;
constexpr std::uint32_t kTemporalCompression = 36;
constexpr std::uint32_t kSampleSize = 40;
constexpr std::uint32_t kFormatType = 44;
constexpr std::uint32_t kUnk = 60;
constexpr std::uint32_t kCbFormat = 64;
constexpr std::uint32_t kPbFormat = 68;
constexpr std::uint32_t kBytes = 72;
}  // namespace amt

// VIDEOINFOHEADER layout (88 bytes, x86).
namespace vih {
constexpr std::uint32_t kRcSource = 0;
constexpr std::uint32_t kRcTarget = 16;
constexpr std::uint32_t kBitRate = 32;
constexpr std::uint32_t kBitErrorRate = 36;
constexpr std::uint32_t kAvgTimePerFrame = 40;
constexpr std::uint32_t kBmiHeader = 48;
constexpr std::uint32_t kBytes = 88;
}  // namespace vih

// BITMAPINFOHEADER layout (40 bytes, x86).
namespace bmi {
constexpr std::uint32_t kSize = 0;
constexpr std::uint32_t kWidth = 4;
constexpr std::uint32_t kHeight = 8;
constexpr std::uint32_t kPlanes = 12;
constexpr std::uint32_t kBitCount = 14;
constexpr std::uint32_t kCompression = 16;
constexpr std::uint32_t kSizeImage = 20;
constexpr std::uint32_t kBytes = 40;
}  // namespace bmi

// Optional decoded audio chunk passed through FrameFeed.
struct AudioChunk {
    std::int64_t pts_100ns = 0;
    std::uint32_t samplerate = 0;
    std::uint32_t channels = 0;
    std::vector<std::int16_t> pcm;
};

// Abstract video/audio frame source interface.
struct FrameFeed {
    virtual ~FrameFeed() = default;
    virtual bool info(std::uint32_t* w, std::uint32_t* h,
                      std::int64_t* duration_100ns) = 0;
    virtual bool at(std::int64_t now_100ns, const std::uint8_t** rgb24,
                    std::uint32_t* stride, std::int64_t* pts_100ns,
                    bool* ended) = 0;
    virtual bool seek(std::int64_t t_100ns) = 0;
    virtual void rewind() = 0;
    virtual bool nextAudio(AudioChunk* out, bool* ended) {
        (void)out;
        if (ended) {
            *ended = false;
        }
        return false;
    }
};

// AM_MEDIA_TYPE + VIDEOINFOHEADER allocated in guest heap.
struct MediaTypeBlock {
    std::uint32_t media_type_ea = 0;
    std::uint32_t video_info_ea = 0;
    std::uint32_t bytes = 0;
};

std::uint32_t strideForRgb24(std::uint32_t width);
bool buildVideoMediaType(ThreadCtx& thread, std::uint32_t width,
                         std::uint32_t height, std::int64_t avg_time_100ns,
                         MediaTypeBlock* out, std::string* err);
void freeMediaType(ThreadCtx& thread, MediaTypeBlock* mt);

// COM vtable method declarations (matching shim/contracts/com_methods.tsv).
std::uint32_t com_not_impl_0(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_not_impl_1(ThreadCtx& thread, std::uint32_t self,
                             std::uint32_t a0);
std::uint32_t com_not_impl_2(ThreadCtx& thread, std::uint32_t self,
                             std::uint32_t a0, std::uint32_t a1);
std::uint32_t com_not_impl_3(ThreadCtx& thread, std::uint32_t self,
                             std::uint32_t a0, std::uint32_t a1,
                             std::uint32_t a2);

// IPin
std::uint32_t com_IPin_QueryInterface(ThreadCtx& thread, std::uint32_t self,
                                      std::uint32_t iid_ea, std::uint32_t out);
std::uint32_t com_IPin_AddRef(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IPin_Release(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IPin_ReceiveConnection(ThreadCtx& thread, std::uint32_t self,
                                         std::uint32_t p_connector,
                                         std::uint32_t p_mt);
std::uint32_t com_IPin_QueryDirection(ThreadCtx& thread, std::uint32_t self,
                                      std::uint32_t out_dir);

// IMemAllocator
std::uint32_t com_IMemAllocator_QueryInterface(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t iid_ea,
                                               std::uint32_t out);
std::uint32_t com_IMemAllocator_AddRef(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IMemAllocator_Release(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IMemAllocator_SetProperties(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t p_request,
                                              std::uint32_t p_actual);
std::uint32_t com_IMemAllocator_GetProperties(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t p_props);
std::uint32_t com_IMemAllocator_Commit(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IMemAllocator_Decommit(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IMemAllocator_GetBuffer(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t pp_buffer,
                                          std::uint32_t p_start,
                                          std::uint32_t p_end,
                                          std::uint32_t dw_flags);
std::uint32_t com_IMemAllocator_ReleaseBuffer(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t p_buffer);

// IMediaSample / IMediaSample2
std::uint32_t com_IMediaSample_QueryInterface(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t iid_ea,
                                              std::uint32_t out);
std::uint32_t com_IMediaSample_AddRef(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IMediaSample_Release(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IMediaSample_GetPointer(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t pp_buffer);
std::uint32_t com_IMediaSample_GetSize(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IMediaSample_GetTime(ThreadCtx& thread, std::uint32_t self,
                                       std::uint32_t p_start,
                                       std::uint32_t p_end);
std::uint32_t com_IMediaSample_SetTime(ThreadCtx& thread, std::uint32_t self,
                                       std::uint32_t p_start,
                                       std::uint32_t p_end);
std::uint32_t com_IMediaSample_IsSyncPoint(ThreadCtx& thread,
                                           std::uint32_t self);
std::uint32_t com_IMediaSample_SetSyncPoint(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t is_sync);
std::uint32_t com_IMediaSample_IsPreroll(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IMediaSample_SetPreroll(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t is_preroll);
std::uint32_t com_IMediaSample_GetActualDataLength(ThreadCtx& thread,
                                                   std::uint32_t self);
std::uint32_t com_IMediaSample_SetActualDataLength(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t len);
std::uint32_t com_IMediaSample_GetMediaTime(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t p_start,
                                            std::uint32_t p_end);
std::uint32_t com_IMediaSample_SetMediaTime(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t p_start,
                                            std::uint32_t p_end);
std::uint32_t com_IMediaSample_IsDiscontinuity(ThreadCtx& thread,
                                               std::uint32_t self);
std::uint32_t com_IMediaSample_SetDiscontinuity(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t is_disc);
std::uint32_t com_IMediaSample_GetMediaType(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t pp_mt);
std::uint32_t com_IMediaSample_SetMediaType(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t p_mt);
std::uint32_t com_IMediaSample_GetProperties(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t cb_props,
                                             std::uint32_t pb_props);
std::uint32_t com_IMediaSample_SetProperties(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t cb_props,
                                             std::uint32_t pb_props);

// IReferenceClock
std::uint32_t com_IReferenceClock_QueryInterface(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t iid_ea,
                                                 std::uint32_t out);
std::uint32_t com_IReferenceClock_AddRef(ThreadCtx& thread, std::uint32_t self);
std::uint32_t com_IReferenceClock_Release(ThreadCtx& thread,
                                          std::uint32_t self);
std::uint32_t com_IReferenceClock_GetTime(ThreadCtx& thread, std::uint32_t self,
                                          std::uint32_t p_time);
std::uint32_t com_IReferenceClock_AdviseTime(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t base_lo,
                                             std::uint32_t base_hi,
                                             std::uint32_t stream_lo,
                                             std::uint32_t stream_hi,
                                             std::uint32_t h_event,
                                             std::uint32_t pdw_cookie);
std::uint32_t com_IReferenceClock_AdvisePeriodic(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t start_lo,
                                                 std::uint32_t start_hi,
                                                 std::uint32_t period_lo,
                                                 std::uint32_t period_hi,
                                                 std::uint32_t h_semaphore,
                                                 std::uint32_t pdw_cookie);
std::uint32_t com_IReferenceClock_Unadvise(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t dw_cookie);

}  // namespace age::runtime::win32::dshow
