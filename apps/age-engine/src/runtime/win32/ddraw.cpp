// age-engine Win32 semantic layer: DirectDraw (DDRAW.DLL).
//
// Ported from emulator-lift src/win32-shim/ddraw.cpp + src/win32-obj/
// ddraw_surface.cpp, re-expressed against the age-engine runtime:
//   * the only dynamic entry is LoadLibraryA("DDRAW.DLL") + GetProcAddress(
//     "DirectDrawCreate") (registered in shim/contracts/dynamic_exports.tsv);
//   * IDirectDraw2 / IDirectDrawSurface3 vtables come from the generated COM
//     tables (com_interfaces.tsv + com_methods.tsv); unlisted slots stay
//     generated loud traps;
//   * device and surface state blocks live in the guest heap ('DDV1' /
//     'DDS1'); surface pixels live in a guest-heap block that Lock returns
//     directly.  The device state EA is kept in ProcessState (one virtual
//     display device per process) and surfaces are unlinked/freed by the
//     COM object's on_zero callback;
//   * pixel formats: 32bpp = BGRA8888, 16bpp = RGB565, matching lift's
//     pixel_format::formatForBpp.  24/8bpp are not supported.
//
// Unimplemented flags / structures (DDBLTFX, DESTCOLORKEY, unknown Blt/Flip
// bits) abort loudly instead of silently succeeding.  GetDC returns a real
// GDI DC handle (gdi32::create_memory_dc) bound to this surface's pixel block
// (format/dimensions/pitch/masks); GDI TextOutA rasterizes glyph coverage
// into those same pixels, and ReleaseDC unbinds/deletes the DC.  As in lift,
// destroying a surface does not reclaim an outstanding DC: the DC stays bound
// to the now-missing surface pixels, TextOutA on it aborts loudly through the
// binding's liveness check (lift's surface_missing path), and ReleaseDC on it
// fails with DDERR_INVALIDOBJECT because find_state_by_dc finds no surface.

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "runtime/com.h"
#include "runtime/guest_call.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/sdl_host.h"
#include "runtime/win32/gdi32_internal.h"
#include "win32_com_thunks.hpp"
#include "win32_shims.hpp"

namespace age::runtime::win32::ddraw {
namespace {

using ::age::generated::com::find_com_vtable;

// ---- HRESULTs (SDK ddraw.h MAKE_DDHRESULT) ----
constexpr std::uint32_t kOk = 0x00000000u;
constexpr std::uint32_t kInvalidObject = 0x88760082u;
constexpr std::uint32_t kInvalidParams = 0x80070057u;
constexpr std::uint32_t kInvalidRect = 0x88760096u;
constexpr std::uint32_t kSurfaceBusy = 0x887601AEu;
constexpr std::uint32_t kSurfaceLost = 0x887601C2u;
constexpr std::uint32_t kNotLocked = 0x88760248u;
constexpr std::uint32_t kUnsupported = 0x80004001u;
constexpr std::uint32_t kGeneric = 0x80004005u;
constexpr std::uint32_t kNoInterface = 0x80004002u;
constexpr std::uint32_t kNotFlippable = 0x88760246u;
constexpr std::uint32_t kPrimaryAlreadyExists = 0x88760234u;
constexpr std::uint32_t kNoDirectDrawHw = 0x88760233u;

// ---- IIDs (SDK ddraw.h) ----
constexpr std::uint8_t kIidDirectDraw2[16] = {
    0xE0, 0xF3, 0xA6, 0xB3, 0x43, 0x2B, 0xCF, 0x11,
    0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56};
constexpr std::uint8_t kIidDirectDrawSurface3[16] = {
    0x00, 0x4E, 0x04, 0xDA, 0xB2, 0x69, 0xD0, 0x11,
    0xA1, 0xD5, 0x00, 0xAA, 0x00, 0xB8, 0xDF, 0xBB};
constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};

// ---- DDSURFACEDESC field offsets (108-byte x86 layout) ----
constexpr std::uint32_t kDescBytes = 108u;
constexpr std::uint32_t kDescBytes2 = 124u;
enum DescOff : std::uint32_t {
    kOffSize = 0,
    kOffFlags = 4,
    kOffHeight = 8,
    kOffWidth = 12,
    kOffPitch = 16,
    kOffBackBufferCount = 20,
    kOffRefreshRate = 24,
    kOffLpSurface = 36,
    kOffCkDestBlt = 48,
    kOffCkSrcBlt = 64,
    kOffPixelFormat = 72,
    kOffCaps = 104,
};
enum PixelFormatOff : std::uint32_t {
    kPfSize = 0,
    kPfFlags = 4,
    kPfFourCC = 8,
    kPfBitCount = 12,
    kPfRMask = 16,
    kPfGMask = 20,
    kPfBMask = 24,
    kPfAMask = 28,
};
constexpr std::uint32_t kPixelFormatBytes = 32u;

// DDSD_*
constexpr std::uint32_t kDdsdCaps = 0x00000001u;
constexpr std::uint32_t kDdsdHeight = 0x00000002u;
constexpr std::uint32_t kDdsdWidth = 0x00000004u;
constexpr std::uint32_t kDdsdPitch = 0x00000008u;
constexpr std::uint32_t kDdsdBackBufferCount = 0x00000020u;
constexpr std::uint32_t kDdsdCkDestBlt = 0x00000100u;
constexpr std::uint32_t kDdsdCkSrcBlt = 0x00000080u;
constexpr std::uint32_t kDdsdLpSurface = 0x00000800u;
constexpr std::uint32_t kDdsdPixelFormat = 0x00001000u;
constexpr std::uint32_t kDdsdRefreshRate = 0x00040000u;

// DDSCAPS_*
constexpr std::uint32_t kCapsPrimarySurface = 0x00000200u;
constexpr std::uint32_t kCapsSystemMemory = 0x00000800u;
constexpr std::uint32_t kCapsVisible = 0x00008000u;

// DDPF_*
constexpr std::uint32_t kPfRgb = 0x00000040u;
constexpr std::uint32_t kPfAlphaPixels = 0x00000001u;

// DDCKEY_* / DDBLT_* / DDBLTFAST_* / DDLOCK_* / DDFLIP_*
constexpr std::uint32_t kCkDestBlt = 0x00000002u;
constexpr std::uint32_t kCkSrcBlt = 0x00000008u;
constexpr std::uint32_t kBltKeySrc = 0x00008000u;
constexpr std::uint32_t kBltWait = 0x01000000u;
constexpr std::uint32_t kBltAsync = 0x00000200u;
constexpr std::uint32_t kBltFastSrcColorKey = 0x00000001u;
constexpr std::uint32_t kBltFastDestColorKey = 0x00000002u;
constexpr std::uint32_t kBltFastWait = 0x00000010u;
constexpr std::uint32_t kLockWait = 0x00000001u;
constexpr std::uint32_t kLockReadOnly = 0x00000010u;
constexpr std::uint32_t kLockNoSysLock = 0x00000800u;
constexpr std::uint32_t kFlipWait = 0x00000001u;
constexpr std::uint32_t kFlipNoVsync = 0x00000008u;

// Display defaults (deterministic virtual display; 32bpp internally).
constexpr std::int32_t kDefaultWidth = 1280;
constexpr std::int32_t kDefaultHeight = 720;
constexpr std::uint32_t kDefaultBpp = 32u;
constexpr std::uint32_t kTotalVideoMemory = 0x10000000u;   // 256 MiB
constexpr std::uint32_t kTotalSystemMemory = 0x20000000u;  // 512 MiB
constexpr std::uint32_t kRefreshRate = 60u;

// ---- Device state block ('DDV1', guest heap) ----
constexpr std::uint32_t kDevMagic = 0x31564444u;  // 'DDV1'
constexpr std::uint32_t kDevBytes = 64u;
enum DevOff : std::uint32_t {
    kDevMagicOff = 0,
    kDevWidth = 4,
    kDevHeight = 8,
    kDevBpp = 12,
    kDevRMask = 16,
    kDevGMask = 20,
    kDevBMask = 24,
    kDevAMask = 28,
    kDevPrimary = 32,
    kDevCoopFlags = 36,
    kDevHwnd = 40,
    kDevSerial = 44,
    kDevSurfaceHead = 48,
    kDevFlips = 52,
    kDevBytesUsed = 56,
};

// ---- Surface state block ('DDS1', guest heap) ----
constexpr std::uint32_t kSfMagic = 0x31534444u;  // 'DDS1'
constexpr std::uint32_t kSfLockStack = 80u;
constexpr std::uint32_t kSfLockStackDepth = 8u;
constexpr std::uint32_t kSfLockCount = 112u;
constexpr std::uint32_t kSfBytes = 128u;
enum SurfOff : std::uint32_t {
    kSfMagicOff = 0,
    kSfArena = 4,
    kSfObject = 8,
    kSfWidth = 12,
    kSfHeight = 16,
    kSfPitch = 20,
    kSfBpp = 24,
    kSfRMask = 28,
    kSfGMask = 32,
    kSfBMask = 36,
    kSfAMask = 40,
    kSfCaps = 44,
    kSfCkFlags = 48,
    kSfCkLow = 52,
    kSfCkHigh = 56,
    kSfHdc = 60,
    kSfDcCount = 64,
    kSfLockPtr = 68,
    kSfPrimary = 72,
    kSfNext = 76,
};

struct SurfaceFormat {
    std::uint16_t bpp = 0;
    std::uint32_t rmask = 0;
    std::uint32_t gmask = 0;
    std::uint32_t bmask = 0;
    std::uint32_t amask = 0;
    std::uint32_t bytesPerPixel() const {
        return bpp == 32u ? 4u : (bpp == 16u ? 2u : 1u);
    }
};

SurfaceFormat format_for_bpp(unsigned bpp) {
    SurfaceFormat f;
    f.bpp = static_cast<std::uint16_t>(bpp);
    if (bpp == 32u) {
        f.rmask = 0x00FF0000u;
        f.gmask = 0x0000FF00u;
        f.bmask = 0x000000FFu;
        f.amask = 0xFF000000u;
    } else if (bpp == 16u) {
        f.rmask = 0xF800u;
        f.gmask = 0x07E0u;
        f.bmask = 0x001Fu;
        f.amask = 0u;
    }
    return f;
}

struct Rect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
    bool empty() const { return right <= left || bottom <= top; }
};

struct SurfaceInfo {
    std::uint32_t object = 0;
    std::uint32_t state = 0;
    std::uint32_t arena = 0;
    int width = 0;
    int height = 0;
    std::uint32_t pitch = 0;
    SurfaceFormat format;
    std::uint32_t caps = 0;
    std::uint32_t ck_flags = 0;
    std::uint32_t ck_low = 0;
    std::uint32_t ck_high = 0;
    std::uint32_t hdc = 0;
    std::uint32_t dc_count = 0;
    std::uint32_t lock_ptr = 0;
    std::uint32_t lock_count = 0;
    bool primary = false;
};

struct ModeEntry {
    int width;
    int height;
    unsigned bpp;
};
constexpr ModeEntry kModes[] = {
    {640, 480, 16},   {640, 480, 32},   {800, 600, 16},   {800, 600, 32},
    {1024, 768, 16},  {1024, 768, 32},  {1152, 864, 16},  {1152, 864, 32},
    {1280, 720, 16},  {1280, 720, 32},  {1280, 800, 16},  {1280, 800, 32},
    {1280, 960, 16},  {1280, 960, 32},  {1280, 1024, 16}, {1280, 1024, 32},
    {1366, 768, 16},  {1366, 768, 32},  {1440, 900, 16},  {1440, 900, 32},
    {1600, 900, 16},  {1600, 900, 32},  {1600, 1200, 16}, {1600, 1200, 32},
    {1680, 1050, 16}, {1680, 1050, 32}, {1920, 1080, 16}, {1920, 1080, 32},
    {1920, 1200, 16}, {1920, 1200, 32},
};
constexpr std::size_t kModeCount = sizeof(kModes) / sizeof(kModes[0]);
constexpr std::uint32_t kDdedmRefreshRates = 0x00000001u;

bool ddraw_trace_enabled() {
    static const bool enabled = std::getenv("AGE_DDRAW_TRACE") != nullptr;
    return enabled;
}

void ddraw_log(const char* method, const char* fmt, ...) {
    if (!ddraw_trace_enabled()) return;
    std::fprintf(stderr, "[ddraw] %s: ", method != nullptr ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

[[noreturn]] void ddraw_trap(const char* method, const char* fmt, ...) {
    std::fprintf(stderr, "\n=== unimplemented DirectDraw call ===\n  %s\n  reason: ",
                 method != nullptr ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "\n  (loud trap; not a silent return)\n");
    std::fflush(stderr);
    std::abort();
}

MemoryArena* memory_of(ThreadCtx& thread) {
    return thread.process == nullptr ? nullptr : &thread.process->memory();
}

bool readable(ThreadCtx& thread, std::uint32_t ea, std::size_t n) {
    MemoryArena* mem = memory_of(thread);
    return mem != nullptr && (n == 0u || mem->range_readable(ea, n));
}
bool writable(ThreadCtx& thread, std::uint32_t ea, std::size_t n) {
    MemoryArena* mem = memory_of(thread);
    return mem != nullptr && (n == 0u || mem->range_writable(ea, n));
}

std::uint32_t state_rd(ThreadCtx& thread, std::uint32_t st, std::uint32_t off) {
    MemoryArena* mem = memory_of(thread);
    if (mem == nullptr || st == 0u || !mem->range_readable(st + off, 4u)) {
        return 0u;
    }
    return mem->rd32(st + off).value_or(0u);
}
bool state_wr(ThreadCtx& thread, std::uint32_t st, std::uint32_t off,
              std::uint32_t value) {
    MemoryArena* mem = memory_of(thread);
    if (mem == nullptr || st == 0u || !mem->range_writable(st + off, 4u)) {
        return false;
    }
    return mem->wr32(st + off, value);
}

bool commit_guest(ThreadCtx& thread, std::uint32_t address,
                  std::uint32_t bytes) {
    if (thread.process == nullptr || address == 0u || bytes == 0u) return false;
    const std::uint64_t end = static_cast<std::uint64_t>(address) + bytes;
    if (end > (std::uint64_t{1} << 32)) return false;
    const std::uint32_t page_base = address & ~4095u;
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (end + 4095u) & ~static_cast<std::uint64_t>(4095u));
    return thread.process->memory().virtual_alloc(
               page_base, page_end - page_base,
               MemoryArena::AllocMode::Commit,
               MemoryProtection::ReadWrite) == page_base;
}

std::uint32_t guest_alloc(ThreadCtx& thread, std::uint32_t bytes, bool zero) {
    if (thread.process == nullptr) return 0u;
    const std::uint32_t alloc_bytes = bytes == 0u ? 1u : bytes;
    auto& heap = thread.process->heap();
    const std::uint32_t address = heap.allocate(alloc_bytes, 16u);
    if (address == 0u) return 0u;
    if (!commit_guest(thread, address, alloc_bytes)) {
        (void)heap.release(address);
        return 0u;
    }
    if (zero) std::memset(thread.process->memory().base() + address, 0, alloc_bytes);
    return address;
}

void guest_free(ThreadCtx& thread, std::uint32_t address) {
    if (thread.process != nullptr && address != 0u) {
        (void)thread.process->heap().release(address);
    }
}

bool guid_is(ThreadCtx& thread, std::uint32_t ea,
             const std::uint8_t (&want)[16]) {
    if (ea == 0u || !readable(thread, ea, 16u)) return false;
    const std::uint8_t* p = thread.process->memory().base() + ea;
    return std::memcmp(p, want, 16u) == 0;
}

std::uint32_t get_device_state(ThreadCtx& thread, std::string* why) {
    if (thread.process == nullptr) {
        if (why != nullptr) *why = "no process state";
        return 0u;
    }
    ProcessState& process = *thread.process;
    if (process.ddraw_device_state == 0u) {
        const std::uint32_t st = guest_alloc(thread, kDevBytes, true);
        if (st == 0u) {
            if (why != nullptr) *why = "allocating the DDraw device state failed";
            return 0u;
        }
        (void)state_wr(thread, st, kDevMagicOff, kDevMagic);
        (void)state_wr(thread, st, kDevWidth,
                       static_cast<std::uint32_t>(kDefaultWidth));
        (void)state_wr(thread, st, kDevHeight,
                       static_cast<std::uint32_t>(kDefaultHeight));
        const SurfaceFormat fmt = format_for_bpp(kDefaultBpp);
        (void)state_wr(thread, st, kDevBpp, kDefaultBpp);
        (void)state_wr(thread, st, kDevRMask, fmt.rmask);
        (void)state_wr(thread, st, kDevGMask, fmt.gmask);
        (void)state_wr(thread, st, kDevBMask, fmt.bmask);
        (void)state_wr(thread, st, kDevAMask, fmt.amask);
        process.ddraw_device_state = st;
        ddraw_log("device_state",
                  "initialized %dx%dx%u state block 0x%08X", kDefaultWidth,
                  kDefaultHeight, kDefaultBpp, st);
    }
    const std::uint32_t st = process.ddraw_device_state;
    if (!readable(thread, st, kDevBytes) ||
        state_rd(thread, st, kDevMagicOff) != kDevMagic) {
        if (why != nullptr) *why = "DDraw device state block is missing/corrupt";
        return 0u;
    }
    return st;
}

bool display_mode(ThreadCtx& thread, int* width, int* height, unsigned* bpp,
                  SurfaceFormat* fmt) {
    const std::uint32_t d = get_device_state(thread, nullptr);
    if (d == 0u) return false;
    if (width != nullptr) *width = static_cast<int>(state_rd(thread, d, kDevWidth));
    if (height != nullptr) *height = static_cast<int>(state_rd(thread, d, kDevHeight));
    const unsigned b = state_rd(thread, d, kDevBpp);
    if (bpp != nullptr) *bpp = b;
    if (fmt != nullptr) {
        fmt->bpp = static_cast<std::uint16_t>(b);
        fmt->rmask = state_rd(thread, d, kDevRMask);
        fmt->gmask = state_rd(thread, d, kDevGMask);
        fmt->bmask = state_rd(thread, d, kDevBMask);
        fmt->amask = state_rd(thread, d, kDevAMask);
    }
    return true;
}

bool set_display_mode(ThreadCtx& thread, int width, int height, unsigned bpp,
                      std::string* why) {
    if (bpp != 16u && bpp != 32u) {
        if (why != nullptr) *why = "only 16/32bpp display modes are supported";
        return false;
    }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        if (why != nullptr) *why = "invalid display mode dimensions";
        return false;
    }
    const std::uint32_t d = get_device_state(thread, why);
    if (d == 0u) return false;
    const SurfaceFormat fmt = format_for_bpp(bpp);
    (void)state_wr(thread, d, kDevWidth, static_cast<std::uint32_t>(width));
    (void)state_wr(thread, d, kDevHeight, static_cast<std::uint32_t>(height));
    (void)state_wr(thread, d, kDevBpp, bpp);
    (void)state_wr(thread, d, kDevRMask, fmt.rmask);
    (void)state_wr(thread, d, kDevGMask, fmt.gmask);
    (void)state_wr(thread, d, kDevBMask, fmt.bmask);
    (void)state_wr(thread, d, kDevAMask, fmt.amask);
    ddraw_log("SetDisplayMode", "%dx%dx%u", width, height, bpp);
    return true;
}

bool read_surface_state(ThreadCtx& thread, std::uint32_t st,
                        SurfaceInfo* out, std::string* why) {
    if (st == 0u || !readable(thread, st, kSfBytes)) {
        if (why != nullptr) *why = "surface state block is NULL/uncommitted";
        return false;
    }
    if (state_rd(thread, st, kSfMagicOff) != kSfMagic) {
        if (why != nullptr) *why = "surface state magic is not 'DDS1'";
        return false;
    }
    SurfaceInfo s;
    s.state = st;
    s.arena = state_rd(thread, st, kSfArena);
    s.object = state_rd(thread, st, kSfObject);
    s.width = static_cast<int>(state_rd(thread, st, kSfWidth));
    s.height = static_cast<int>(state_rd(thread, st, kSfHeight));
    s.pitch = state_rd(thread, st, kSfPitch);
    s.format.bpp = static_cast<std::uint16_t>(state_rd(thread, st, kSfBpp));
    s.format.rmask = state_rd(thread, st, kSfRMask);
    s.format.gmask = state_rd(thread, st, kSfGMask);
    s.format.bmask = state_rd(thread, st, kSfBMask);
    s.format.amask = state_rd(thread, st, kSfAMask);
    s.caps = state_rd(thread, st, kSfCaps);
    s.ck_flags = state_rd(thread, st, kSfCkFlags);
    s.ck_low = state_rd(thread, st, kSfCkLow);
    s.ck_high = state_rd(thread, st, kSfCkHigh);
    s.hdc = state_rd(thread, st, kSfHdc);
    s.dc_count = state_rd(thread, st, kSfDcCount);
    s.lock_ptr = state_rd(thread, st, kSfLockPtr);
    s.lock_count = state_rd(thread, st, kSfLockCount);
    s.primary = state_rd(thread, st, kSfPrimary) != 0u;
    if (s.format.bpp != 16u && s.format.bpp != 32u) {
        if (why != nullptr) *why = "surface bpp is not 16/32";
        return false;
    }
    *out = s;
    return true;
}

std::uint32_t state_of_object(ThreadCtx& thread, std::uint32_t object) {
    if (thread.process == nullptr || object == 0u) return 0u;
    const std::uint32_t user = thread.process->com().user_of(object);
    if (user == 0u || !readable(thread, user, kSfBytes)) return 0u;
    if (state_rd(thread, user, kSfMagicOff) != kSfMagic) return 0u;
    return user;
}

bool surface_info(ThreadCtx& thread, std::uint32_t object, SurfaceInfo* out,
                  std::string* why) {
    const std::uint32_t st = state_of_object(thread, object);
    if (st == 0u) {
        if (why != nullptr) *why = "object is not a live IDirectDrawSurface3";
        return false;
    }
    return read_surface_state(thread, st, out, why);
}

// Lift's gdiDrawText resolves dc.surface_ea (the pixel arena EA) in
// SurfaceArena and reports surface_missing when it is gone.  The age-engine
// binding uses the same surface identity (pixel block EA) and this predicate
// walks the live surface chain instead of a host arena.  It never writes.
bool surface_alive(ThreadCtx& thread, std::uint32_t pixels_ea) {
    if (thread.process == nullptr || pixels_ea == 0u) return false;
    const std::uint32_t d = thread.process->ddraw_device_state;
    if (d == 0u || !readable(thread, d, kDevBytes) ||
        state_rd(thread, d, kDevMagicOff) != kDevMagic) {
        return false;
    }
    std::uint32_t cur = state_rd(thread, d, kDevSurfaceHead);
    std::uint32_t guard = 0u;
    while (cur != 0u && guard++ < 256u) {
        if (!readable(thread, cur, kSfBytes) ||
            state_rd(thread, cur, kSfMagicOff) != kSfMagic) {
            break;
        }
        if (state_rd(thread, cur, kSfArena) == pixels_ea) return true;
        cur = state_rd(thread, cur, kSfNext);
    }
    return false;
}

std::uint32_t find_state_by_dc(ThreadCtx& thread, std::uint32_t hdc,
                               std::uint32_t* dev) {
    const std::uint32_t d = get_device_state(thread, nullptr);
    if (d == 0u) return 0u;
    std::uint32_t cur = state_rd(thread, d, kDevSurfaceHead);
    std::uint32_t guard = 0u;
    while (cur != 0u && guard++ < 256u) {
        if (!readable(thread, cur, kSfBytes) ||
            state_rd(thread, cur, kSfMagicOff) != kSfMagic) {
            break;
        }
        if (state_rd(thread, cur, kSfHdc) == hdc) {
            if (dev != nullptr) *dev = d;
            return cur;
        }
        cur = state_rd(thread, cur, kSfNext);
    }
    return 0u;
}

void write_pixel_format(ThreadCtx& thread, std::uint32_t desc_ea,
                        const SurfaceFormat& fmt) {
    const std::uint32_t pf = desc_ea + kOffPixelFormat;
    (void)state_wr(thread, pf, kPfSize, kPixelFormatBytes);
    std::uint32_t flags = kPfRgb;
    if (fmt.amask != 0u) flags |= kPfAlphaPixels;
    (void)state_wr(thread, pf, kPfFlags, flags);
    (void)state_wr(thread, pf, kPfFourCC, 0u);
    (void)state_wr(thread, pf, kPfBitCount, fmt.bpp);
    (void)state_wr(thread, pf, kPfRMask, fmt.rmask);
    (void)state_wr(thread, pf, kPfGMask, fmt.gmask);
    (void)state_wr(thread, pf, kPfBMask, fmt.bmask);
    (void)state_wr(thread, pf, kPfAMask, fmt.amask);
}

bool fill_surface_desc(ThreadCtx& thread, std::uint32_t desc_ea,
                       const SurfaceInfo& s, bool include_surface,
                       std::string* why) {
    if (!writable(thread, desc_ea, kDescBytes)) {
        if (why != nullptr) *why = "lpDDSurfaceDesc is NULL/unwritable";
        return false;
    }
    std::uint32_t flags =
        kDdsdCaps | kDdsdHeight | kDdsdWidth | kDdsdPitch | kDdsdPixelFormat;
    if (include_surface) flags |= kDdsdLpSurface;
    if ((s.ck_flags & kCkSrcBlt) != 0u) flags |= kDdsdCkSrcBlt;
    if ((s.ck_flags & kCkDestBlt) != 0u) flags |= kDdsdCkDestBlt;
    (void)state_wr(thread, desc_ea, kOffSize, kDescBytes);
    (void)state_wr(thread, desc_ea, kOffFlags, flags);
    (void)state_wr(thread, desc_ea, kOffHeight,
                   static_cast<std::uint32_t>(s.height));
    (void)state_wr(thread, desc_ea, kOffWidth,
                   static_cast<std::uint32_t>(s.width));
    (void)state_wr(thread, desc_ea, kOffPitch, s.pitch);
    write_pixel_format(thread, desc_ea, s.format);
    (void)state_wr(thread, desc_ea, kOffLpSurface,
                   include_surface ? s.lock_ptr : 0u);
    (void)state_wr(thread, desc_ea, kOffCaps, s.caps);
    if ((s.ck_flags & kCkSrcBlt) != 0u) {
        (void)state_wr(thread, desc_ea, kOffCkSrcBlt, s.ck_low);
        (void)state_wr(thread, desc_ea, kOffCkSrcBlt + 4u, s.ck_high);
    }
    if ((s.ck_flags & kCkDestBlt) != 0u) {
        (void)state_wr(thread, desc_ea, kOffCkDestBlt, s.ck_low);
        (void)state_wr(thread, desc_ea, kOffCkDestBlt + 4u, s.ck_high);
    }
    return true;
}

bool fill_mode_desc(ThreadCtx& thread, std::uint32_t desc_ea, int width,
                    int height, unsigned bpp, const SurfaceFormat& fmt,
                    std::string* why) {
    if (!writable(thread, desc_ea, kDescBytes)) {
        if (why != nullptr) *why = "lpDDSurfaceDesc is NULL/unwritable";
        return false;
    }
    const std::uint32_t pitch =
        static_cast<std::uint32_t>(width) * (bpp / 8u);
    const std::uint32_t flags = kDdsdCaps | kDdsdHeight | kDdsdWidth |
                                kDdsdPitch | kDdsdPixelFormat | kDdsdRefreshRate;
    (void)state_wr(thread, desc_ea, kOffSize, kDescBytes);
    (void)state_wr(thread, desc_ea, kOffFlags, flags);
    (void)state_wr(thread, desc_ea, kOffHeight, static_cast<std::uint32_t>(height));
    (void)state_wr(thread, desc_ea, kOffWidth, static_cast<std::uint32_t>(width));
    (void)state_wr(thread, desc_ea, kOffPitch, pitch);
    write_pixel_format(thread, desc_ea, fmt);
    (void)state_wr(thread, desc_ea, kOffRefreshRate, kRefreshRate);
    (void)state_wr(thread, desc_ea, kOffCaps, kCapsPrimarySurface | kCapsVisible);
    return true;
}

std::uint32_t load_pixel(const std::uint8_t* p, unsigned bpp) {
    if (bpp == 32u) {
        std::uint32_t v = 0;
        std::memcpy(&v, p, 4);
        return v;
    }
    std::uint16_t v = 0;
    std::memcpy(&v, p, 2);
    return v;
}
void store_pixel(std::uint8_t* p, unsigned bpp, std::uint32_t v) {
    if (bpp == 32u) {
        std::memcpy(p, &v, 4);
        return;
    }
    const std::uint16_t s = static_cast<std::uint16_t>(v & 0xFFFFu);
    std::memcpy(p, &s, 2);
}
bool color_key_hit(std::uint32_t ck_flags, std::uint32_t low,
                   std::uint32_t high, std::uint32_t pixel) {
    if ((ck_flags & kCkSrcBlt) == 0u) return false;
    return pixel >= low && pixel <= high;
}
Rect clip_rect(Rect r, int width, int height) {
    r.left = std::max(r.left, 0);
    r.top = std::max(r.top, 0);
    r.right = std::min(r.right, width);
    r.bottom = std::min(r.bottom, height);
    return r;
}

bool read_guest_rect(ThreadCtx& thread, std::uint32_t ea, Rect* out) {
    if (ea == 0u || !readable(thread, ea, 16u)) return false;
    const std::uint8_t* p = thread.process->memory().base() + ea;
    std::uint32_t v[4];
    std::memcpy(v, p, 16u);
    out->left = static_cast<int>(v[0]);
    out->top = static_cast<int>(v[1]);
    out->right = static_cast<int>(v[2]);
    out->bottom = static_cast<int>(v[3]);
    return true;
}

std::uint32_t create_surface_state(ThreadCtx& thread, int width, int height,
                                   std::uint32_t caps, bool primary,
                                   unsigned bpp_override, std::string* why) {
    if (thread.process == nullptr) {
        if (why != nullptr) *why = "no process state";
        return 0u;
    }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        if (why != nullptr) *why = "surface dimensions are invalid";
        return 0u;
    }
    const std::uint32_t d = get_device_state(thread, why);
    if (d == 0u) return 0u;
    if (primary && state_rd(thread, d, kDevPrimary) != 0u) {
        if (why != nullptr) *why = "primary surface already exists";
        return 0u;
    }
    unsigned bpp = 0u;
    SurfaceFormat fmt;
    if (!display_mode(thread, nullptr, nullptr, &bpp, &fmt)) {
        if (why != nullptr) *why = "cannot read the current display format";
        return 0u;
    }
    if (bpp_override != 0u) {
        if (bpp_override != 16u && bpp_override != 32u) {
            if (why != nullptr) *why = "only 16/32bpp surfaces are supported";
            return 0u;
        }
        bpp = bpp_override;
        fmt = format_for_bpp(bpp);
    }
    const std::uint64_t bytes_per_pixel = fmt.bytesPerPixel();
    const std::uint64_t pitch = static_cast<std::uint64_t>(width) * bytes_per_pixel;
    const std::uint64_t pixels_bytes =
        static_cast<std::uint64_t>(height) * pitch;
    if (pixels_bytes == 0u || pixels_bytes > 0xFFFFFFFFull ||
        pixels_bytes > 0x0FFFFFFFull) {
        if (why != nullptr) *why = "surface pixel block is too large";
        return 0u;
    }
    const std::uint32_t pixels =
        guest_alloc(thread, static_cast<std::uint32_t>(pixels_bytes), true);
    if (pixels == 0u) {
        if (why != nullptr) *why = "allocating surface pixels failed";
        return 0u;
    }
    const std::uint32_t st = guest_alloc(thread, kSfBytes, true);
    if (st == 0u) {
        guest_free(thread, pixels);
        if (why != nullptr) *why = "allocating surface state failed";
        return 0u;
    }
    const std::uint32_t serial = state_rd(thread, d, kDevSerial) + 1u;
    (void)state_wr(thread, d, kDevSerial, serial);
    (void)state_wr(thread, st, kSfMagicOff, kSfMagic);
    (void)state_wr(thread, st, kSfArena, pixels);
    (void)state_wr(thread, st, kSfObject, 0u);
    (void)state_wr(thread, st, kSfWidth, static_cast<std::uint32_t>(width));
    (void)state_wr(thread, st, kSfHeight, static_cast<std::uint32_t>(height));
    (void)state_wr(thread, st, kSfPitch, static_cast<std::uint32_t>(pitch));
    (void)state_wr(thread, st, kSfBpp, bpp);
    (void)state_wr(thread, st, kSfRMask, fmt.rmask);
    (void)state_wr(thread, st, kSfGMask, fmt.gmask);
    (void)state_wr(thread, st, kSfBMask, fmt.bmask);
    (void)state_wr(thread, st, kSfAMask, fmt.amask);
    (void)state_wr(thread, st, kSfCaps, caps);
    (void)state_wr(thread, st, kSfPrimary, primary ? 1u : 0u);
    const std::uint32_t head = state_rd(thread, d, kDevSurfaceHead);
    (void)state_wr(thread, st, kSfNext, head);
    (void)state_wr(thread, d, kDevSurfaceHead, st);
    if (primary) (void)state_wr(thread, d, kDevPrimary, st);
    const std::uint32_t used = state_rd(thread, d, kDevBytesUsed);
    (void)state_wr(thread, d, kDevBytesUsed,
                   used + static_cast<std::uint32_t>(pixels_bytes));
    return st;
}

void destroy_surface_state(ThreadCtx& thread, std::uint32_t st) {
    if (thread.process == nullptr || st == 0u ||
        !readable(thread, st, kSfBytes) ||
        state_rd(thread, st, kSfMagicOff) != kSfMagic) {
        return;
    }
    const std::uint32_t d = get_device_state(thread, nullptr);
    const std::uint32_t pixels = state_rd(thread, st, kSfArena);
    if (d != 0u) {
        std::uint32_t prev = 0u;
        std::uint32_t cur = state_rd(thread, d, kDevSurfaceHead);
        std::uint32_t guard = 0u;
        while (cur != 0u && guard++ < 256u) {
            if (cur == st) {
                const std::uint32_t next = state_rd(thread, cur, kSfNext);
                if (prev == 0u) {
                    (void)state_wr(thread, d, kDevSurfaceHead, next);
                } else {
                    (void)state_wr(thread, prev, kSfNext, next);
                }
                break;
            }
            prev = cur;
            cur = state_rd(thread, cur, kSfNext);
        }
        if (state_rd(thread, d, kDevPrimary) == st) {
            (void)state_wr(thread, d, kDevPrimary, 0u);
        }
        const std::uint32_t used = state_rd(thread, d, kDevBytesUsed);
        const std::uint32_t own = static_cast<std::uint32_t>(
            static_cast<std::uint64_t>(state_rd(thread, st, kSfHeight)) *
            state_rd(thread, st, kSfPitch));
        (void)state_wr(thread, d, kDevBytesUsed, used > own ? used - own : 0u);
    }
    (void)state_wr(thread, st, kSfMagicOff, 0u);
    if (pixels != 0u) guest_free(thread, pixels);
    guest_free(thread, st);
}

void surface_on_zero(ThreadCtx& thread, std::uint32_t user) {
    destroy_surface_state(thread, user);
}

bool blt(ThreadCtx& thread, const SurfaceInfo& dst, const Rect* dst_rect,
         const SurfaceInfo& src, const Rect* src_rect, std::uint32_t flags,
         std::string* why) {
    if (!readable(thread, dst.arena, 1u) || !readable(thread, src.arena, 1u)) {
        if (why != nullptr) *why = "source or destination pixels are missing";
        return false;
    }
    MemoryArena& mem = thread.process->memory();
    std::uint8_t* const base = mem.base();
    const unsigned bpp = dst.format.bpp;
    Rect dr = dst_rect != nullptr ? *dst_rect : Rect{0, 0, dst.width, dst.height};
    Rect sr = src_rect != nullptr ? *src_rect : Rect{0, 0, src.width, src.height};
    const int sw = sr.right - sr.left;
    const int sh = sr.bottom - sr.top;
    const int dw = dr.right - dr.left;
    const int dh = dr.bottom - dr.top;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) {
        ddraw_log("Blt", "empty rectangle");
        return false;
    }
    const Rect cdr = clip_rect(dr, dst.width, dst.height);
    const Rect csr = clip_rect(sr, src.width, src.height);
    if (cdr.empty() || csr.empty()) return true;
    std::uint8_t* const dp = base + dst.arena;
    const std::uint8_t* const sp = base + src.arena;
    const bool key = (flags & kBltKeySrc) != 0u;
    const std::uint32_t bytes = bpp / 8u;
    if (sw == dw && sh == dh) {
        const int off_x = cdr.left - dr.left;
        const int off_y = cdr.top - dr.top;
        for (int y = 0; y < (cdr.bottom - cdr.top); ++y) {
            const int sy = sr.top + off_y + y;
            if (sy < 0 || sy >= src.height) continue;
            const std::uint8_t* srow = sp + static_cast<std::size_t>(sy) * src.pitch;
            std::uint8_t* drow = dp + static_cast<std::size_t>(cdr.top + y) * dst.pitch;
            for (int x = 0; x < (cdr.right - cdr.left); ++x) {
                const int sx = sr.left + off_x + x;
                if (sx < 0 || sx >= src.width) continue;
                const std::uint32_t px =
                    load_pixel(srow + static_cast<std::size_t>(sx) * bytes, bpp);
                if (key && color_key_hit(src.ck_flags, src.ck_low, src.ck_high, px)) {
                    continue;
                }
                store_pixel(drow + static_cast<std::size_t>(cdr.left + x) * bytes,
                            bpp, px);
            }
        }
        return true;
    }
    for (int y = cdr.top; y < cdr.bottom; ++y) {
        const int sy = csr.top + static_cast<int>(
            static_cast<long long>(y - cdr.top) * (csr.bottom - csr.top) /
            (cdr.bottom - cdr.top));
        if (sy < 0 || sy >= src.height) continue;
        const std::uint8_t* srow = sp + static_cast<std::size_t>(sy) * src.pitch;
        std::uint8_t* drow = dp + static_cast<std::size_t>(y) * dst.pitch;
        for (int x = cdr.left; x < cdr.right; ++x) {
            const int sx = csr.left + static_cast<int>(
                static_cast<long long>(x - cdr.left) * (csr.right - csr.left) /
                (cdr.right - cdr.left));
            if (sx < 0 || sx >= src.width) continue;
            const std::uint32_t px =
                load_pixel(srow + static_cast<std::size_t>(sx) * bytes, bpp);
            if (key && color_key_hit(src.ck_flags, src.ck_low, src.ck_high, px)) {
                continue;
            }
            store_pixel(drow + static_cast<std::size_t>(x) * bytes, bpp, px);
        }
    }
    return true;
}

bool blt_fast(ThreadCtx& thread, const SurfaceInfo& dst, int x, int y,
              const SurfaceInfo& src, const Rect* src_rect,
              std::uint32_t flags, std::string* why) {
    if (!readable(thread, dst.arena, 1u) || !readable(thread, src.arena, 1u)) {
        if (why != nullptr) *why = "source or destination pixels are missing";
        return false;
    }
    MemoryArena& mem = thread.process->memory();
    std::uint8_t* const base = mem.base();
    const unsigned bpp = dst.format.bpp;
    const Rect sr = src_rect != nullptr ? *src_rect : Rect{0, 0, src.width, src.height};
    if (sr.right <= sr.left || sr.bottom <= sr.top) {
        ddraw_log("BltFast", "empty source rectangle");
        return false;
    }
    const Rect csr = clip_rect(sr, src.width, src.height);
    if (csr.empty()) return true;
    std::uint8_t* const dp = base + dst.arena;
    const std::uint8_t* const sp = base + src.arena;
    const bool key = (flags & kBltFastSrcColorKey) != 0u;
    const std::uint32_t bytes = bpp / 8u;
    for (int sy = csr.top; sy < csr.bottom; ++sy) {
        const int dy = y + (sy - sr.top);
        if (dy < 0 || dy >= dst.height) continue;
        const std::uint8_t* srow = sp + static_cast<std::size_t>(sy) * src.pitch;
        std::uint8_t* drow = dp + static_cast<std::size_t>(dy) * dst.pitch;
        for (int sx = csr.left; sx < csr.right; ++sx) {
            const int dx = x + (sx - sr.left);
            if (dx < 0 || dx >= dst.width) continue;
            const std::uint32_t px =
                load_pixel(srow + static_cast<std::size_t>(sx) * bytes, bpp);
            if (key && color_key_hit(src.ck_flags, src.ck_low, src.ck_high, px)) {
                continue;
            }
            store_pixel(drow + static_cast<std::size_t>(dx) * bytes, bpp, px);
        }
    }
    return true;
}

bool require_surface(ThreadCtx& thread, std::uint32_t self, const char* method,
                     SurfaceInfo* out) {
    std::string why;
    if (!surface_info(thread, self, out, &why)) {
        ddraw_log(method, "%s", why.c_str());
        return false;
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// IUnknown
// ---------------------------------------------------------------------------

std::uint32_t com_QueryInterface(ThreadCtx& thread, std::uint32_t self,
                                 std::uint32_t riid, std::uint32_t ppv) {
    if (thread.process == nullptr) return kInvalidParams;
    auto& com = thread.process->com();
    if (!com.find(self)) {
        ddraw_log("QueryInterface", "this=0x%08X is not a live COM object",
                  static_cast<unsigned>(self));
        return kNoInterface;
    }
    if (!writable(thread, ppv, 4u)) {
        ddraw_log("QueryInterface", "ppvObj is NULL/unwritable");
        return kInvalidParams;
    }
    (void)thread.process->memory().wr32(ppv, 0u);
    if (!readable(thread, riid, 16u)) {
        ddraw_log("QueryInterface", "riid is NULL/unreadable");
        return kInvalidParams;
    }
    const std::string iface = com.iface_of(self);
    bool wanted = false;
    if (iface == "IDirectDraw2") {
        wanted = guid_is(thread, riid, kIidDirectDraw2) ||
                 guid_is(thread, riid, kIidUnknown);
    } else if (iface == "IDirectDrawSurface3") {
        wanted = guid_is(thread, riid, kIidDirectDrawSurface3) ||
                 guid_is(thread, riid, kIidUnknown);
    }
    if (!wanted) {
        ddraw_log("QueryInterface", "riid is not this object's interface");
        return kNoInterface;
    }
    if (com.add_ref(thread, self) == 0u) {
        return kNoInterface;
    }
    if (!thread.process->memory().wr32(ppv, self)) {
        (void)com.release(thread, self);
        return kInvalidParams;
    }
    return kOk;
}

std::uint32_t com_AddRef(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) return 0u;
    auto& com = thread.process->com();
    if (!com.find(self)) return 0u;
    return com.add_ref(thread, self);
}

std::uint32_t com_Release(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) return 0u;
    auto& com = thread.process->com();
    if (!com.find(self)) return 0u;
    return com.release(thread, self);
}

// ---------------------------------------------------------------------------
// IDirectDraw2
// ---------------------------------------------------------------------------

std::uint32_t com_IDirectDraw2_CreateSurface(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t desc,
                                             std::uint32_t out,
                                             std::uint32_t outer) {
    (void)self;
    if (outer != 0u) {
        ddraw_log("CreateSurface", "pUnkOuter=0x%08X (aggregation unsupported)",
                  static_cast<unsigned>(outer));
        return kInvalidParams;
    }
    if (!readable(thread, desc, kDescBytes)) {
        ddraw_log("CreateSurface", "lpDDSurfaceDesc is NULL/unreadable");
        return kInvalidParams;
    }
    if (!writable(thread, out, 4u)) {
        ddraw_log("CreateSurface", "lplpDDSurface is NULL/unwritable");
        return kInvalidParams;
    }
    (void)thread.process->memory().wr32(out, 0u);
    const std::uint32_t size = state_rd(thread, desc, kOffSize);
    if (size != kDescBytes && size != kDescBytes2) {
        ddraw_log("CreateSurface", "dwSize=%u (expected 108/124)",
                  static_cast<unsigned>(size));
        return kInvalidParams;
    }
    const std::uint32_t flags = state_rd(thread, desc, kOffFlags);
    const std::uint32_t width = state_rd(thread, desc, kOffWidth);
    const std::uint32_t height = state_rd(thread, desc, kOffHeight);
    const std::uint32_t caps = state_rd(thread, desc, kOffCaps);
    const std::uint32_t back_buffers = state_rd(thread, desc, kOffBackBufferCount);
    if ((flags & (kDdsdCaps | kDdsdWidth | kDdsdHeight)) !=
        (kDdsdCaps | kDdsdWidth | kDdsdHeight)) {
        ddraw_log("CreateSurface", "dwFlags=0x%08X missing CAPS/WIDTH/HEIGHT",
                  static_cast<unsigned>(flags));
        return kInvalidParams;
    }
    if (width == 0u || height == 0u || width > 16384u || height > 16384u) {
        ddraw_log("CreateSurface", "invalid dimensions %ux%u",
                  static_cast<unsigned>(width), static_cast<unsigned>(height));
        return kInvalidParams;
    }
    std::uint32_t want_bpp = 0u;
    if ((flags & kDdsdPixelFormat) != 0u) {
        want_bpp = state_rd(thread, desc,
                            kOffPixelFormat + kPfBitCount);
    }
    if ((flags & kDdsdBackBufferCount) != 0u && back_buffers != 0u) {
        ddraw_log("CreateSurface",
                  "dwBackBufferCount=%u not modelled (primary only)",
                  static_cast<unsigned>(back_buffers));
    }
    const bool primary = (caps & kCapsPrimarySurface) != 0u;
    if (primary) {
        const std::uint32_t d = get_device_state(thread, nullptr);
        if (d != 0u && state_rd(thread, d, kDevPrimary) != 0u) {
            ddraw_log("CreateSurface", "primary surface already exists");
            return kPrimaryAlreadyExists;
        }
    }
    std::string why;
    const std::uint32_t st = create_surface_state(
        thread, static_cast<int>(width), static_cast<int>(height), caps,
        primary, want_bpp, &why);
    if (st == 0u) {
        ddraw_log("CreateSurface", "%s", why.c_str());
        return kGeneric;
    }
    const ComVtableSpec* spec = find_com_vtable("IDirectDrawSurface3");
    if (spec == nullptr) {
        destroy_surface_state(thread, st);
        ddraw_trap("CreateSurface",
                   "find_com_vtable(\"IDirectDrawSurface3\") returned null");
    }
    const std::uint32_t obj =
        thread.process->com().create_object(thread, spec, st, &surface_on_zero);
    if (obj == 0u) {
        destroy_surface_state(thread, st);
        ddraw_log("CreateSurface", "creating the surface COM object failed");
        return kGeneric;
    }
    (void)state_wr(thread, st, kSfObject, obj);
    if (!thread.process->memory().wr32(out, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidParams;
    }
    ddraw_log("CreateSurface", "%ux%u caps=0x%08X -> surface 0x%08X%s",
              static_cast<unsigned>(width), static_cast<unsigned>(height),
              static_cast<unsigned>(caps), static_cast<unsigned>(obj),
              primary ? " [primary]" : "");
    return kOk;
}

std::uint32_t com_IDirectDraw2_EnumDisplayModes(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t flags,
                                                std::uint32_t desc,
                                                std::uint32_t context,
                                                std::uint32_t callback) {
    (void)self;
    if ((flags & ~kDdedmRefreshRates) != 0u) {
        ddraw_trap("IDirectDraw2::EnumDisplayModes",
                   "dwFlags=0x%08X (only DDEDM_REFRESHRATES=1)",
                   static_cast<unsigned>(flags));
    }
    if (callback == 0u) {
        ddraw_log("EnumDisplayModes", "callback is NULL -> DDERR_INVALIDPARAMS");
        return kInvalidParams;
    }
    const std::uint32_t scratch = guest_alloc(thread, kDescBytes, true);
    if (scratch == 0u) {
        ddraw_log("EnumDisplayModes", "guest allocation of DDSURFACEDESC failed");
        return kGeneric;
    }
    for (std::size_t i = 0; i < kModeCount; ++i) {
        const ModeEntry& m = kModes[i];
        std::string why;
        if (!fill_mode_desc(thread, scratch, m.width, m.height, m.bpp,
                            format_for_bpp(m.bpp), &why)) {
            ddraw_log("EnumDisplayModes", "%s", why.c_str());
            guest_free(thread, scratch);
            return kGeneric;
        }
        const std::uint32_t result =
            call_guest_callback<std::uint32_t(std::uint32_t, std::uint32_t)>(
                thread, callback, scratch, context);
        if (result == 0u) break;  // DDENUMRET_CANCEL
    }
    guest_free(thread, scratch);
    return kOk;
}

std::uint32_t com_IDirectDraw2_GetDisplayMode(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t desc) {
    (void)self;
    int width = 0, height = 0;
    unsigned bpp = 0u;
    SurfaceFormat fmt;
    if (!display_mode(thread, &width, &height, &bpp, &fmt)) {
        ddraw_log("GetDisplayMode", "device state is unavailable");
        return kGeneric;
    }
    std::string why;
    if (!fill_mode_desc(thread, desc, width, height, bpp, fmt, &why)) {
        ddraw_log("GetDisplayMode", "%s", why.c_str());
        return kInvalidParams;
    }
    return kOk;
}

std::uint32_t com_IDirectDraw2_SetCooperativeLevel(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t hwnd,
                                                   std::uint32_t flags) {
    (void)self;
    const std::uint32_t d = get_device_state(thread, nullptr);
    if (d != 0u) {
        (void)state_wr(thread, d, kDevHwnd, hwnd);
        (void)state_wr(thread, d, kDevCoopFlags, flags);
    }
    ddraw_log("SetCooperativeLevel", "hwnd=0x%08X flags=0x%08X",
              static_cast<unsigned>(hwnd), static_cast<unsigned>(flags));
    return kOk;
}

std::uint32_t com_IDirectDraw2_SetDisplayMode(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t width,
                                              std::uint32_t height,
                                              std::uint32_t bpp,
                                              std::uint32_t refresh,
                                              std::uint32_t flags) {
    (void)self;
    if (bpp != 16u && bpp != 32u) {
        ddraw_log("SetDisplayMode",
                  "%ux%ux%u: only 16/32bpp supported -> DDERR_UNSUPPORTED",
                  static_cast<unsigned>(width), static_cast<unsigned>(height),
                  static_cast<unsigned>(bpp));
        return kUnsupported;
    }
    if (refresh != 0u || flags != 0u) {
        ddraw_log("SetDisplayMode",
                  "refresh=%u flags=0x%08X not modelled (virtual 60Hz)",
                  static_cast<unsigned>(refresh), static_cast<unsigned>(flags));
    }
    std::string why;
    if (!set_display_mode(thread, static_cast<int>(width),
                          static_cast<int>(height), bpp, &why)) {
        ddraw_log("SetDisplayMode", "%s", why.c_str());
        return kInvalidParams;
    }
    return kOk;
}

std::uint32_t com_IDirectDraw2_GetAvailableVidMem(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t caps,
                                                  std::uint32_t total,
                                                  std::uint32_t free_ea) {
    (void)self;
    if (!writable(thread, total, 4u) || !writable(thread, free_ea, 4u)) {
        ddraw_log("GetAvailableVidMem", "output pointers are NULL/unwritable");
        return kInvalidParams;
    }
    std::uint32_t caps_value = 0u;
    if (caps != 0u) {
        if (!readable(thread, caps, 4u)) {
            ddraw_log("GetAvailableVidMem", "lpDDSCaps is unreadable");
            return kInvalidParams;
        }
        caps_value = state_rd(thread, caps, 0u);
    }
    const bool system = (caps_value & kCapsSystemMemory) != 0u;
    const std::uint32_t total_value =
        system ? kTotalSystemMemory : kTotalVideoMemory;
    std::uint32_t used = 0u;
    const std::uint32_t d = get_device_state(thread, nullptr);
    if (d != 0u) used = state_rd(thread, d, kDevBytesUsed);
    const std::uint32_t free_value =
        used >= total_value ? 0u : total_value - used;
    (void)thread.process->memory().wr32(total, total_value);
    (void)thread.process->memory().wr32(free_ea, free_value);
    return kOk;
}

// ---------------------------------------------------------------------------
// IDirectDrawSurface3
// ---------------------------------------------------------------------------

std::uint32_t com_IDirectDrawSurface3_Blt(ThreadCtx& thread,
                                          std::uint32_t self,
                                          std::uint32_t dst_rect,
                                          std::uint32_t src_obj,
                                          std::uint32_t src_rect,
                                          std::uint32_t flags,
                                          std::uint32_t fx) {
    const char* method = "IDirectDrawSurface3::Blt";
    const std::uint32_t allowed = kBltKeySrc | kBltWait | kBltAsync;
    if ((flags & ~allowed) != 0u) {
        ddraw_trap(method,
                   "dwFlags=0x%08X contains unsupported bits (KEYSRC/WAIT/ASYNC "
                   "only)",
                   static_cast<unsigned>(flags));
    }
    if (fx != 0u) {
        ddraw_trap(method, "lpDDBltFx=0x%08X is not implemented",
                   static_cast<unsigned>(fx));
    }
    SurfaceInfo dst;
    if (!require_surface(thread, self, method, &dst)) return kInvalidObject;
    SurfaceInfo src;
    if (!require_surface(thread, src_obj, method, &src)) return kInvalidObject;
    if (dst.format.bpp != src.format.bpp) {
        ddraw_trap(method, "cross-bpp Blt is not implemented (%u vs %u)",
                   static_cast<unsigned>(src.format.bpp),
                   static_cast<unsigned>(dst.format.bpp));
    }
    Rect dr, sr;
    const Rect* drp = nullptr;
    const Rect* srp = nullptr;
    if (dst_rect != 0u) {
        if (!read_guest_rect(thread, dst_rect, &dr)) {
            ddraw_log(method, "lpDestRect is unreadable");
            return kInvalidParams;
        }
        drp = &dr;
    }
    if (src_rect != 0u) {
        if (!read_guest_rect(thread, src_rect, &sr)) {
            ddraw_log(method, "lpSrcRect is unreadable");
            return kInvalidParams;
        }
        srp = &sr;
    }
    std::string why;
    if (!blt(thread, dst, drp, src, srp, flags, &why)) {
        ddraw_log(method, "%s", why.c_str());
        return kInvalidRect;
    }
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_BltFast(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t x, std::uint32_t y,
                                              std::uint32_t src_obj,
                                              std::uint32_t src_rect,
                                              std::uint32_t flags) {
    const char* method = "IDirectDrawSurface3::BltFast";
    const std::uint32_t allowed =
        kBltFastSrcColorKey | kBltFastDestColorKey | kBltFastWait;
    if ((flags & ~allowed) != 0u) {
        ddraw_trap(method,
                   "dwFlags=0x%08X contains unsupported bits",
                   static_cast<unsigned>(flags));
    }
    if ((flags & kBltFastDestColorKey) != 0u) {
        ddraw_trap(method, "DDBLTFAST_DESTCOLORKEY is not implemented");
    }
    SurfaceInfo dst;
    if (!require_surface(thread, self, method, &dst)) return kInvalidObject;
    SurfaceInfo src;
    if (!require_surface(thread, src_obj, method, &src)) return kInvalidObject;
    if (dst.format.bpp != src.format.bpp) {
        ddraw_trap(method, "cross-bpp BltFast is not implemented (%u vs %u)",
                   static_cast<unsigned>(src.format.bpp),
                   static_cast<unsigned>(dst.format.bpp));
    }
    Rect sr;
    const Rect* srp = nullptr;
    if (src_rect != 0u) {
        if (!read_guest_rect(thread, src_rect, &sr)) {
            ddraw_log(method, "lpSrcRect is unreadable");
            return kInvalidParams;
        }
        srp = &sr;
    }
    std::string why;
    if (!blt_fast(thread, dst, static_cast<int>(x), static_cast<int>(y), src,
                  srp, flags, &why)) {
        ddraw_log(method, "%s", why.c_str());
        return kInvalidRect;
    }
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_Flip(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t back,
                                           std::uint32_t flags) {
    const char* method = "IDirectDrawSurface3::Flip";
    SurfaceInfo s;
    if (!require_surface(thread, self, method, &s)) return kInvalidObject;
    if (!s.primary) {
        ddraw_log(method, "Flip target is not the primary surface");
        return kNotFlippable;
    }
    if (back != 0u) {
        ddraw_log(method, "back buffer Flip is not implemented");
        return kUnsupported;
    }
    const std::uint32_t allowed = kFlipWait | kFlipNoVsync;
    if ((flags & ~allowed) != 0u) {
        ddraw_trap(method,
                   "dwFlags=0x%08X contains unsupported bits (WAIT/NOVSYNC "
                   "only)",
                   static_cast<unsigned>(flags));
    }
    if (!readable(thread, s.arena, 1u)) {
        ddraw_log(method, "primary pixels are missing");
        return kSurfaceLost;
    }
    MemoryArena& mem = thread.process->memory();
    const std::uint8_t* pixels = mem.base() + s.arena;
    if (s.format.bpp == 32u) {
        (void)thread.process->host().present_argb32(
            pixels, s.width, s.height, static_cast<int>(s.pitch));
    } else if (s.format.bpp == 16u) {
        std::vector<std::uint8_t> bgra(
            static_cast<std::size_t>(s.width) * s.height * 4u);
        for (int yy = 0; yy < s.height; ++yy) {
            const std::uint8_t* srow =
                pixels + static_cast<std::size_t>(yy) * s.pitch;
            std::uint8_t* drow =
                bgra.data() + static_cast<std::size_t>(yy) * s.width * 4u;
            for (int xx = 0; xx < s.width; ++xx) {
                const std::uint16_t v = static_cast<std::uint16_t>(
                    load_pixel(srow + static_cast<std::size_t>(xx) * 2u, 16u));
                const std::uint8_t r = static_cast<std::uint8_t>(((v >> 11) & 0x1Fu) * 255u / 31u);
                const std::uint8_t g = static_cast<std::uint8_t>(((v >> 5) & 0x3Fu) * 255u / 63u);
                const std::uint8_t b = static_cast<std::uint8_t>((v & 0x1Fu) * 255u / 31u);
                drow[xx * 4u + 0u] = b;
                drow[xx * 4u + 1u] = g;
                drow[xx * 4u + 2u] = r;
                drow[xx * 4u + 3u] = 0xFFu;
            }
        }
        (void)thread.process->host().present_argb32(
            bgra.data(), s.width, s.height, s.width * 4);
    }
    const std::uint32_t d = get_device_state(thread, nullptr);
    if (d != 0u) {
        const std::uint32_t flips = state_rd(thread, d, kDevFlips);
        (void)state_wr(thread, d, kDevFlips, flips + 1u);
    }
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_GetCaps(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t caps_ea) {
    SurfaceInfo s;
    if (!require_surface(thread, self, "IDirectDrawSurface3::GetCaps", &s)) {
        return kInvalidObject;
    }
    if (!writable(thread, caps_ea, 4u)) {
        ddraw_log("GetCaps", "lpDDSCaps is NULL/unwritable");
        return kInvalidParams;
    }
    std::uint32_t caps = s.caps;
    if (s.primary) caps |= kCapsPrimarySurface | kCapsVisible;
    (void)thread.process->memory().wr32(caps_ea, caps);
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_GetDC(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t out) {
    SurfaceInfo s;
    if (!require_surface(thread, self, "IDirectDrawSurface3::GetDC", &s)) {
        return kInvalidObject;
    }
    if (!writable(thread, out, 4u)) {
        ddraw_log("GetDC", "lphDC is NULL/unwritable");
        return kInvalidParams;
    }
    if (s.lock_count != 0u) {
        ddraw_log("GetDC", "surface is Locked -> DDERR_SURFACEBUSY");
        return kSurfaceBusy;
    }
    std::uint32_t hdc = s.hdc;
    if (hdc == 0u) {
        hdc = ::age::runtime::win32::gdi32::create_memory_dc(thread, "DDRAW");
        if (hdc == 0u) {
            ddraw_log("GetDC", "creating a GDI DC failed");
            return kGeneric;
        }
        ::age::runtime::win32::gdi32::GdiDcSurfaceDesc bound;
        bound.pixels_ea = s.arena;
        bound.width = s.width;
        bound.height = s.height;
        bound.pitch = s.pitch;
        bound.bpp = s.format.bpp;
        bound.rmask = s.format.rmask;
        bound.gmask = s.format.gmask;
        bound.bmask = s.format.bmask;
        bound.amask = s.format.amask;
        bound.token = s.arena;  // lift: DC surface identity is the pixel EA
        bound.alive = &surface_alive;
        if (!::age::runtime::win32::gdi32::bind_dc_surface(thread, hdc,
                                                           bound)) {
            ddraw_log("GetDC",
                      "binding DC 0x%08X to surface pixels 0x%08X "
                      "(format %ubpp) failed",
                      static_cast<unsigned>(hdc),
                      static_cast<unsigned>(s.arena),
                      static_cast<unsigned>(s.format.bpp));
            (void)::age::runtime::win32::gdi32::DeleteDC(thread, hdc);
            return kGeneric;
        }
        (void)state_wr(thread, s.state, kSfHdc, hdc);
    }
    const std::uint32_t count = s.dc_count + 1u;
    (void)state_wr(thread, s.state, kSfDcCount, count);
    (void)thread.process->memory().wr32(out, hdc);
    ddraw_log("GetDC", "surface 0x%08X -> HDC 0x%08X (%u)",
              static_cast<unsigned>(self), static_cast<unsigned>(hdc),
              static_cast<unsigned>(count));
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_ReleaseDC(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t hdc) {
    (void)self;
    if (hdc == 0u) {
        ddraw_log("ReleaseDC", "HDC is NULL");
        return kInvalidParams;
    }
    const std::uint32_t st = find_state_by_dc(thread, hdc, nullptr);
    if (st == 0u) {
        ddraw_log("ReleaseDC", "HDC 0x%08X is not a surface DC",
                  static_cast<unsigned>(hdc));
        return kInvalidObject;
    }
    SurfaceInfo s;
    std::string why;
    if (!read_surface_state(thread, st, &s, &why)) return kInvalidObject;
    if (s.dc_count == 0u) {
        ddraw_log("ReleaseDC", "unbalanced ReleaseDC");
        return kInvalidObject;
    }
    const std::uint32_t count = s.dc_count - 1u;
    (void)state_wr(thread, st, kSfDcCount, count);
    if (count == 0u) {
        (void)::age::runtime::win32::gdi32::unbind_dc_surface(thread, hdc);
        (void)::age::runtime::win32::gdi32::DeleteDC(thread, hdc);
        (void)state_wr(thread, st, kSfHdc, 0u);
    }
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_GetSurfaceDesc(ThreadCtx& thread,
                                                     std::uint32_t self,
                                                     std::uint32_t desc) {
    SurfaceInfo s;
    if (!require_surface(thread, self, "IDirectDrawSurface3::GetSurfaceDesc",
                         &s)) {
        return kInvalidObject;
    }
    std::string why;
    if (!fill_surface_desc(thread, desc, s, s.lock_count != 0u, &why)) {
        ddraw_log("GetSurfaceDesc", "%s", why.c_str());
        return kInvalidParams;
    }
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_Lock(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t rect,
                                           std::uint32_t desc,
                                           std::uint32_t flags,
                                           std::uint32_t event) {
    const char* method = "IDirectDrawSurface3::Lock";
    SurfaceInfo s;
    if (!require_surface(thread, self, method, &s)) return kInvalidObject;
    if (event != 0u) {
        ddraw_log(method, "hEvent is non-NULL (async lock unsupported)");
        return kUnsupported;
    }
    const std::uint32_t allowed = kLockWait | kLockReadOnly | kLockNoSysLock;
    if ((flags & ~allowed) != 0u) {
        ddraw_log(method, "dwFlags=0x%08X has unsupported bits",
                  static_cast<unsigned>(flags));
        return kUnsupported;
    }
    if (!writable(thread, desc, kDescBytes)) {
        ddraw_log(method, "lpDDSurfaceDesc is NULL/unwritable");
        return kInvalidParams;
    }
    if (readable(thread, desc, 4u)) {
        const std::uint32_t size = state_rd(thread, desc, kOffSize);
        if (size != kDescBytes && size != kDescBytes2) {
            ddraw_log(method, "lpDDSurfaceDesc->dwSize=%u (expected 108/124)",
                      static_cast<unsigned>(size));
            return kInvalidParams;
        }
    }
    if (s.dc_count != 0u) {
        ddraw_log(method, "surface has an unreleased DC");
        return kSurfaceBusy;
    }
    Rect r;
    if (rect != 0u) {
        if (!read_guest_rect(thread, rect, &r)) {
            ddraw_log(method, "lpDestRect is unreadable");
            return kInvalidParams;
        }
    } else {
        r = Rect{0, 0, s.width, s.height};
    }
    const Rect c = clip_rect(r, s.width, s.height);
    if (c.empty()) {
        ddraw_log(method, "Lock rectangle is entirely outside the surface");
        return kInvalidRect;
    }
    const std::uint32_t bytes = s.format.bytesPerPixel();
    const std::uint32_t ptr =
        s.arena + static_cast<std::uint32_t>(c.top) * s.pitch +
        static_cast<std::uint32_t>(c.left) * bytes;
    if (!writable(thread, ptr, 1u)) {
        ddraw_log(method, "Locked pixel address is not writable");
        return kGeneric;
    }
    const std::uint32_t depth = s.lock_count;
    SurfaceInfo copy = s;
    copy.lock_ptr = ptr;
    std::string why;
    if (!fill_surface_desc(thread, desc, copy, true, &why)) {
        ddraw_log(method, "%s", why.c_str());
        return kInvalidParams;
    }
    (void)state_wr(thread, s.state, kSfLockPtr, ptr);
    if (depth < kSfLockStackDepth) {
        (void)state_wr(thread, s.state, kSfLockStack + depth * 4u, ptr);
    }
    (void)state_wr(thread, s.state, kSfLockCount, depth + 1u);
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_Unlock(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t lp_surface) {
    SurfaceInfo s;
    if (!require_surface(thread, self, "IDirectDrawSurface3::Unlock", &s)) {
        return kInvalidObject;
    }
    if (s.lock_count == 0u) {
        ddraw_log("Unlock", "surface is not locked");
        return kNotLocked;
    }
    std::uint32_t expected = s.lock_ptr;
    if (s.lock_count <= kSfLockStackDepth) {
        expected = state_rd(thread, s.state,
                            kSfLockStack + (s.lock_count - 1u) * 4u);
    }
    if (lp_surface != 0u && lp_surface != expected) {
        ddraw_log("Unlock", "lpSurface does not match the active lock");
        return kInvalidParams;
    }
    const std::uint32_t remaining = s.lock_count - 1u;
    (void)state_wr(thread, s.state, kSfLockCount, remaining);
    if (remaining == 0u) {
        (void)state_wr(thread, s.state, kSfLockPtr, 0u);
    } else {
        const std::uint32_t next =
            remaining <= kSfLockStackDepth
                ? state_rd(thread, s.state, kSfLockStack + (remaining - 1u) * 4u)
                : 0u;
        (void)state_wr(thread, s.state, kSfLockPtr, next);
    }
    return kOk;
}

std::uint32_t com_IDirectDrawSurface3_SetColorKey(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t flags,
                                                  std::uint32_t key_ea) {
    SurfaceInfo s;
    if (!require_surface(thread, self, "IDirectDrawSurface3::SetColorKey",
                         &s)) {
        return kInvalidObject;
    }
    if ((flags & ~(kCkSrcBlt | kCkDestBlt)) != 0u) {
        ddraw_trap("SetColorKey", "dwFlags=0x%08X is unsupported",
                   static_cast<unsigned>(flags));
        return kUnsupported;
    }
    std::uint32_t low = 0u, high = 0u;
    if (key_ea != 0u) {
        if (!readable(thread, key_ea, 8u)) {
            ddraw_log("SetColorKey", "lpDDColorKey is unreadable");
            return kInvalidParams;
        }
        low = state_rd(thread, key_ea, 0u);
        high = state_rd(thread, key_ea, 4u);
        if (low > high) {
            ddraw_log("SetColorKey", "invalid color key range low>high");
            return kInvalidParams;
        }
    }
    (void)state_wr(thread, s.state, kSfCkFlags, flags);
    (void)state_wr(thread, s.state, kSfCkLow, low);
    (void)state_wr(thread, s.state, kSfCkHigh, high);
    return kOk;
}

// ---------------------------------------------------------------------------
// Dynamic export: DirectDrawCreate
// ---------------------------------------------------------------------------

std::uint32_t DirectDrawCreate(ThreadCtx& thread, std::uint32_t guid,
                               std::uint32_t out, std::uint32_t outer) {
    if (thread.process == nullptr) return kInvalidParams;
    if (outer != 0u) {
        ddraw_log("DirectDrawCreate", "pUnkOuter=0x%08X (aggregation unsupported)",
                  static_cast<unsigned>(outer));
        return kInvalidParams;
    }
    if (!writable(thread, out, 4u)) {
        ddraw_log("DirectDrawCreate", "lplpDD is NULL/unwritable");
        return kInvalidParams;
    }
    (void)thread.process->memory().wr32(out, 0u);
    // lpGUID == 0 / 1 / 2 are the two special DDCREATE_* pseudo-pointers; any
    // other non-NULL value must be a readable device GUID.
    if (guid != 0u && guid != 1u && guid != 2u) {
        if (!readable(thread, guid, 16u)) {
            ddraw_log("DirectDrawCreate",
                      "lpGUID=0x%08X is neither 0/1/2 nor a readable GUID",
                      static_cast<unsigned>(guid));
            return kNoDirectDrawHw;
        }
        ddraw_log("DirectDrawCreate",
                  "lpGUID=0x%08X selects the single virtual device",
                  static_cast<unsigned>(guid));
    }
    std::string why;
    const std::uint32_t dev = get_device_state(thread, &why);
    if (dev == 0u) {
        ddraw_log("DirectDrawCreate", "%s", why.c_str());
        return kGeneric;
    }
    const ComVtableSpec* spec = find_com_vtable("IDirectDraw2");
    if (spec == nullptr) {
        ddraw_trap("DirectDrawCreate",
                   "find_com_vtable(\"IDirectDraw2\") returned null");
    }
    const std::uint32_t obj =
        thread.process->com().create_object(thread, spec, dev);
    if (obj == 0u) {
        ddraw_log("DirectDrawCreate", "creating the IDirectDraw2 object failed");
        return kGeneric;
    }
    if (!thread.process->memory().wr32(out, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidParams;
    }
    ddraw_log("DirectDrawCreate",
              "lpGUID=0x%08X -> IDirectDraw2 0x%08X (device state 0x%08X)",
              static_cast<unsigned>(guid), static_cast<unsigned>(obj),
              static_cast<unsigned>(dev));
    return kOk;
}

}  // namespace age::runtime::win32::ddraw
