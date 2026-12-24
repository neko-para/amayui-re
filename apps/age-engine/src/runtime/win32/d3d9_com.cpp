// age-engine Win32 semantic layer: Direct3D9 Batch 1b core COM objects.
//
// Implements the guest-visible state machines behind:
//   IDirect3DDevice9 (119-slot spec; core state + resource creation),
//   IDirect3DTexture9 / IDirect3DSurface9 (guest pixel buffers),
//   IDirect3DVertexBuffer9 / IDirect3DIndexBuffer9 (guest data buffers),
//   IDirect3DSwapChain9 (device-owned implicit swap chain), and
//   ID3DXSprite (headless transform + batch accounting).
//
// Everything lives in committed guest-heap blocks.  Object headers/vtables
// come from ComRegistry; each object's user slot points at a private state
// block whose magic guards every method.  Pixels / vertex data are separate
// guest-heap blocks owned by that state block and released from on_zero.
// on_zero runs outside the ComRegistry lock, so releasing a parent texture
// (sub-surface -> parent texture) or device-owned child reference is safe.
//
// No GPU / rasterizer / present backend exists on this line: Draw* slots stay
// unlisted (auto-generated loud traps); Present records a frame counter and
// returns D3D_OK; Sprite::Draw only records a batch entry without blending
// pixels.  This is the documented Batch 1 headless boundary.

#include "d3d9_com.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "runtime/com.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "win32_com_thunks.hpp"

namespace age::runtime::win32::d3d9 {
namespace {

using ::age::generated::com::find_com_vtable;

constexpr std::uint32_t kSOk = 0x00000000u;
constexpr std::uint32_t kNoInterface = 0x80004002u;
constexpr std::uint32_t kInvalidArg = 0x80070057u;
constexpr std::uint32_t kFail = 0x80004005u;
constexpr std::uint32_t kOutOfMemory = 0x8007000Eu;
constexpr std::uint32_t kNotAvailable = 0x8876086Au;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;
constexpr std::uint32_t kInvalidDevice = 0x88760868u;

constexpr std::uint32_t kDevTypeHal = 1u;
constexpr std::uint32_t kDevTypeRef = 2u;

constexpr std::uint32_t kFmtA8R8G8B8 = 21u;
constexpr std::uint32_t kFmtX8R8G8B8 = 22u;
constexpr std::uint32_t kFmtR5G6B5 = 23u;
constexpr std::uint32_t kFmtX1R5G5B5 = 24u;
constexpr std::uint32_t kFmtA1R5G5B5 = 25u;
constexpr std::uint32_t kFmtA4R4G4B4 = 26u;
constexpr std::uint32_t kFmtD24S8 = 75u;

constexpr std::uint32_t kUsageRenderTarget = 0x00000001u;
constexpr std::uint32_t kUsageDepthStencil = 0x00000002u;

constexpr std::uint32_t kRTypeSurface = 1u;
constexpr std::uint32_t kRTypeTexture = 3u;
constexpr std::uint32_t kRTypeVertexBuffer = 6u;
constexpr std::uint32_t kRTypeIndexBuffer = 7u;

constexpr std::uint32_t kFmtVertexData = 100u;
constexpr std::uint32_t kFmtIndex16 = 101u;
constexpr std::uint32_t kFmtIndex32 = 102u;

constexpr std::uint32_t kDisplayWidth = 1280u;
constexpr std::uint32_t kDisplayHeight = 720u;
constexpr std::uint32_t kDisplayRefreshRate = 60u;
constexpr std::uint32_t kMaxTextureDimension = 4096u;
constexpr std::uint32_t kCapsBytes = 0x130u;
constexpr std::uint32_t kPresentParamsBytes = 56u;
constexpr std::uint32_t kDisplayModeBytes = 16u;
constexpr std::uint32_t kSurfaceDescBytes = 32u;

constexpr std::uint32_t kMaxRenderTargets = 4u;
constexpr std::uint32_t kMaxTextures = 8u;
constexpr std::uint32_t kMaxStreams = 16u;
constexpr std::uint32_t kMaxLights = 8u;
constexpr std::uint32_t kMaxTransformStates = 260u;
constexpr std::uint32_t kRenderStateCount = 256u;
constexpr std::uint32_t kTextureStageStateCount = 33u;
constexpr std::uint32_t kSamplerStateCount = 16u;

constexpr std::uint32_t kDevMagic = 0x31443944u;    // 'D9D1'
constexpr std::uint32_t kSurfaceMagic = 0x31584554u;  // 'TEX1'
constexpr std::uint32_t kBufferMagic = 0x31465542u;  // 'BUF1'
constexpr std::uint32_t kSpriteMagic = 0x31525053u;  // 'SPR1'
constexpr std::uint32_t kSwapMagic = 0x31505753u;    // 'SWP1'

constexpr std::uint32_t kPresentIntervalImmediate = 0x80000000u;

constexpr std::uint8_t kIidUnknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
constexpr std::uint8_t kIidDirect3DDevice9[16] = {
    0x96, 0x3B, 0x22, 0xD0, 0x7A, 0xBF, 0xFD, 0x43,
    0x92, 0xBD, 0xA4, 0x3B, 0x0D, 0x82, 0xB9, 0xEB};
constexpr std::uint8_t kIidDirect3DTexture9[16] = {
    0x27, 0x12, 0xC3, 0x85, 0xE5, 0x3D, 0x00, 0x4F,
    0x9B, 0x3A, 0xF1, 0x1A, 0xC3, 0x8C, 0x18, 0xB5};
constexpr std::uint8_t kIidDirect3DSurface9[16] = {
    0x3A, 0xAF, 0xFB, 0x0C, 0xF6, 0x9F, 0x9A, 0x42,
    0x99, 0xB3, 0xA2, 0x79, 0x6A, 0xF8, 0xB8, 0x9B};
constexpr std::uint8_t kIidDirect3DVertexBuffer9[16] = {
    0xB5, 0xB1, 0x4B, 0xB6, 0x70, 0xFD, 0xF6, 0x4D,
    0xBF, 0x91, 0x19, 0xD0, 0xA1, 0x24, 0x55, 0xE3};
constexpr std::uint8_t kIidDirect3DIndexBuffer9[16] = {
    0x5E, 0xD6, 0x9D, 0x7C, 0xF7, 0xD3, 0x29, 0x45,
    0xAC, 0xEE, 0x78, 0x58, 0x30, 0xAC, 0xDE, 0x35};
constexpr std::uint8_t kIidDirect3DSwapChain9[16] = {
    0xF2, 0x50, 0x49, 0x79, 0xFC, 0xAD, 0x8A, 0x45,
    0x90, 0x5E, 0x10, 0xA1, 0x0B, 0x0B, 0x50, 0x3B};
constexpr std::uint8_t kIidID3DXSprite[16] = {
    0x2D, 0x76, 0x0B, 0xBA, 0x28, 0x7D, 0xEC, 0x43,
    0xB9, 0xDC, 0x2F, 0x84, 0x44, 0x3B, 0x06, 0x14};

struct DeviceState {
    std::uint32_t magic;
    std::uint32_t object;
    std::uint32_t d3d_object;
    std::uint32_t adapter;
    std::uint32_t device_type;
    std::uint32_t hwnd;
    std::uint32_t behavior;
    std::uint32_t windowed;
    std::uint32_t auto_depth_enable;
    std::uint32_t auto_depth_format;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t format;
    std::uint32_t bpp;
    std::uint32_t pitch;
    std::uint32_t backbuffer_obj;
    std::uint32_t depth_obj;
    std::uint32_t swapchain_obj;
    std::uint32_t presents;
    std::uint32_t clears;
    std::uint32_t begins;
    std::uint32_t ends;
    std::uint32_t resets;
    std::uint32_t scene_active;
    std::uint32_t software_vp;
    std::uint32_t fvf;
    std::uint32_t dialog_box_mode;
    std::uint32_t present_params[14];
    std::uint32_t viewport[6];
    std::uint32_t scissor[4];
    std::uint32_t material[17];
    std::uint32_t lights[kMaxLights][26];
    std::uint32_t light_enable[kMaxLights];
    std::uint32_t render_state[kRenderStateCount];
    std::uint32_t transform[kMaxTransformStates][16];
    std::uint32_t stage_state[kMaxTextures][kTextureStageStateCount];
    std::uint32_t sampler_state[kMaxTextures][kSamplerStateCount];
    std::uint32_t bound_textures[kMaxTextures];
    std::uint32_t streams[kMaxStreams][3];
    std::uint32_t indices;
    std::uint32_t render_targets[kMaxRenderTargets];
    std::uint32_t depth_stencil;
};

struct SurfaceState {
    std::uint32_t magic;
    std::uint32_t object;
    std::uint32_t device;
    std::uint32_t parent_texture;
    std::uint32_t pixels;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t format;
    std::uint32_t bpp;
    std::uint32_t pitch;
    std::uint32_t levels;
    std::uint32_t usage;
    std::uint32_t pool;
    std::uint32_t locked;
    std::uint32_t lock_flags;
    std::uint32_t lock_rect[4];
    std::uint32_t own_pixels;
    std::uint32_t standalone;
    std::uint32_t is_depth;
    std::uint32_t is_backbuffer;
    std::uint32_t is_texture;
    std::uint32_t content_version;
};

struct BufferState {
    std::uint32_t magic;
    std::uint32_t object;
    std::uint32_t device;
    std::uint32_t data;
    std::uint32_t length;
    std::uint32_t usage;
    std::uint32_t fvf_or_format;
    std::uint32_t pool;
    std::uint32_t locked;
    std::uint32_t lock_offset;
    std::uint32_t lock_size;
    std::uint32_t is_index;
};

struct SpriteState {
    std::uint32_t magic;
    std::uint32_t object;
    std::uint32_t device;
    std::uint32_t flags;
    std::uint32_t drawing;
    std::uint32_t matrix[16];
    std::uint32_t batch_count;
    std::uint32_t begins;
    std::uint32_t draws;
    std::uint32_t flushes;
    std::uint32_t ends;
    std::uint32_t lost;
    std::uint32_t resets;
};

struct SwapState {
    std::uint32_t magic;
    std::uint32_t object;
    std::uint32_t device;
};

[[noreturn]] void com_abort(const char* method, const char* what,
                            std::uint32_t address) {
    std::fprintf(stderr, "age-engine win32 shim: d3d9!%s: %s (0x%08X)\n",
                 method, what, static_cast<unsigned>(address));
    std::fflush(stderr);
    std::abort();
}

bool readable_guest(ThreadCtx& thread, std::uint32_t ea, std::uint32_t size) {
    if (thread.process == nullptr || ea == 0u) return false;
    if (static_cast<std::uint64_t>(ea) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    const auto& memory = thread.process->memory();
    for (std::uint32_t i = 0; i < size; ++i) {
        if (!memory.rd8(ea + i).has_value()) return false;
    }
    return true;
}

bool read_guest(ThreadCtx& thread, std::uint32_t ea, void* out,
                std::uint32_t size) {
    if (out == nullptr) return false;
    if (!readable_guest(thread, ea, size)) return false;
    auto* dst = static_cast<std::uint8_t*>(out);
    const auto& memory = thread.process->memory();
    for (std::uint32_t i = 0; i < size; ++i) {
        dst[i] = *memory.rd8(ea + i);
    }
    return true;
}

bool write_guest(ThreadCtx& thread, std::uint32_t ea, const void* in,
                 std::uint32_t size) {
    if (in == nullptr) return false;
    if (thread.process == nullptr || ea == 0u) return false;
    if (static_cast<std::uint64_t>(ea) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    const auto* src = static_cast<const std::uint8_t*>(in);
    auto& memory = thread.process->memory();
    for (std::uint32_t i = 0; i < size; ++i) {
        if (!memory.wr8(ea + i, src[i])) return false;
    }
    return true;
}

bool commit_guest(ThreadCtx& thread, std::uint32_t ea, std::uint32_t bytes) {
    if (thread.process == nullptr || ea == 0u || bytes == 0u) return false;
    const std::uint64_t end = static_cast<std::uint64_t>(ea) + bytes;
    if (end > (std::uint64_t{1} << 32)) return false;
    const std::uint32_t page_base = ea & ~4095u;
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (end + 4095u) & ~static_cast<std::uint64_t>(4095u));
    return thread.process->memory().virtual_alloc(
               page_base, page_end - page_base,
               MemoryArena::AllocMode::Commit,
               MemoryProtection::ReadWrite) == page_base;
}

std::uint32_t alloc_guest_block(ThreadCtx& thread, std::uint32_t bytes) {
    if (thread.process == nullptr || bytes == 0u) return 0u;
    auto& heap = thread.process->heap();
    const std::uint32_t ea = heap.allocate(bytes, 16u);
    if (ea == 0u) return 0u;
    if (!commit_guest(thread, ea, bytes)) {
        (void)heap.release(ea);
        return 0u;
    }
    std::memset(thread.process->memory().base() + ea, 0, bytes);
    return ea;
}

void release_guest_block(ThreadCtx& thread, std::uint32_t ea) {
    if (thread.process == nullptr || ea == 0u) return;
    (void)thread.process->heap().release(ea);
}

template <typename T>
bool load_state(ThreadCtx& thread, std::uint32_t ea, std::uint32_t magic,
                T* out) {
    if (thread.process == nullptr || ea == 0u) return false;
    std::memcpy(out, thread.process->memory().base() + ea, sizeof(T));
    return out->magic == magic;
}

template <typename T>
void store_state(ThreadCtx& thread, std::uint32_t ea, const T& state) {
    std::memcpy(thread.process->memory().base() + ea, &state, sizeof(T));
}

bool is_device_object(ThreadCtx& thread, std::uint32_t obj) {
    return thread.process != nullptr &&
           thread.process->com().is_interface(obj, "IDirect3DDevice9");
}

std::uint32_t bytes_per_pixel(std::uint32_t format) {
    switch (format) {
        case kFmtA8R8G8B8:
        case kFmtX8R8G8B8:
        case kFmtD24S8:
            return 4u;
        case kFmtR5G6B5:
        case kFmtX1R5G5B5:
        case kFmtA1R5G5B5:
        case kFmtA4R4G4B4:
            return 2u;
        default:
            return 0u;
    }
}

bool supported_texture_format(std::uint32_t format) {
    return format >= kFmtA8R8G8B8 && format <= kFmtA4R4G4B4;
}

std::uint32_t align4(std::uint32_t value) {
    return (value + 3u) & ~3u;
}

std::uint32_t make_pixel(std::uint32_t format, std::uint32_t color) {
    const std::uint32_t a = (color >> 24) & 0xFFu;
    const std::uint32_t r = (color >> 16) & 0xFFu;
    const std::uint32_t g = (color >> 8) & 0xFFu;
    const std::uint32_t b = color & 0xFFu;
    switch (format) {
        case kFmtA8R8G8B8:
        case kFmtX8R8G8B8:
        case kFmtD24S8:
            return color;
        case kFmtR5G6B5:
            return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
        case kFmtX1R5G5B5:
        case kFmtA1R5G5B5:
            return ((a ? 0x8000u : 0u) | ((r >> 3) << 10) |
                    ((g >> 3) << 5) | (b >> 3));
        case kFmtA4R4G4B4:
            return (((a >> 4) & 0xFu) << 12) | (((r >> 4) & 0xFu) << 8) |
                   (((g >> 4) & 0xFu) << 4) | ((b >> 4) & 0xFu);
        default:
            return color;
    }
}

// Present the device's backbuffer to the SDL host.  Pure in-memory callers
// (no SDL window) and invalid/unsupported surfaces are silently skipped: the
// guest-visible Present result must not change.  A8R8G8B8 bytes are already
// SDL_PIXELFORMAT_ARGB8888 memory order; X8R8G8B8 forces an opaque alpha and
// the 16-bit formats are expanded to ARGB8888 on the CPU.
void present_backbuffer(ThreadCtx& thread, const DeviceState& device) {
    if (thread.process == nullptr || device.backbuffer_obj == 0u) return;
    age::runtime::SdlHost& host = thread.process->host();
    if (!host.has_window()) return;
    const std::uint32_t state_ea =
        thread.process->com().user_of(device.backbuffer_obj);
    if (state_ea == 0u) return;
    SurfaceState surface{};
    if (!load_state(thread, state_ea, kSurfaceMagic, &surface)) return;
    if (surface.pixels == 0u || surface.width == 0u || surface.height == 0u) {
        return;
    }
    const std::uint32_t width = surface.width;
    const std::uint32_t height = surface.height;
    const std::uint32_t bpp = bytes_per_pixel(surface.format);
    if (bpp == 0u || (bpp != 2u && bpp != 4u)) return;
    if (surface.pitch < width * bpp) return;
    const std::uint64_t total =
        static_cast<std::uint64_t>(surface.pitch) * height;
    if (total == 0u || total > 0xFFFFFFFFull) return;
    const MemoryArena& memory = thread.process->memory();
    if (!memory.range_readable(surface.pixels,
                               static_cast<std::size_t>(total))) {
        return;
    }
    const std::uint8_t* src = memory.base() + surface.pixels;
    const std::uint8_t* upload = src;
    int upload_pitch = static_cast<int>(surface.pitch);
    std::vector<std::uint8_t> converted;
    switch (surface.format) {
        case kFmtA8R8G8B8:
            // Guest bytes B,G,R,A == SDL_PIXELFORMAT_ARGB8888 (little endian).
            break;
        case kFmtX8R8G8B8: {
            converted.resize(static_cast<std::size_t>(width) * height * 4u);
            for (std::uint32_t y = 0; y < height; ++y) {
                const std::uint8_t* row = src + static_cast<std::size_t>(y) * surface.pitch;
                std::uint8_t* dst = converted.data() + static_cast<std::size_t>(y) * width * 4u;
                for (std::uint32_t x = 0; x < width; ++x) {
                    dst[x * 4u + 0u] = row[x * 4u + 0u];
                    dst[x * 4u + 1u] = row[x * 4u + 1u];
                    dst[x * 4u + 2u] = row[x * 4u + 2u];
                    dst[x * 4u + 3u] = 0xFFu;
                }
            }
            upload = converted.data();
            upload_pitch = static_cast<int>(width * 4u);
            break;
        }
        case kFmtR5G6B5:
        case kFmtX1R5G5B5:
        case kFmtA1R5G5B5:
        case kFmtA4R4G4B4: {
            converted.resize(static_cast<std::size_t>(width) * height * 4u);
            for (std::uint32_t y = 0; y < height; ++y) {
                const std::uint8_t* row = src + static_cast<std::size_t>(y) * surface.pitch;
                std::uint8_t* dst = converted.data() + static_cast<std::size_t>(y) * width * 4u;
                for (std::uint32_t x = 0; x < width; ++x) {
                    const std::uint16_t v = static_cast<std::uint16_t>(
                        static_cast<std::uint16_t>(row[x * 2u]) |
                        (static_cast<std::uint16_t>(row[x * 2u + 1u]) << 8));
                    std::uint32_t r = 0u, g = 0u, b = 0u, a = 0xFFu;
                    if (surface.format == kFmtR5G6B5) {
                        const std::uint32_t r5 = (v >> 11) & 0x1Fu;
                        const std::uint32_t g6 = (v >> 5) & 0x3Fu;
                        const std::uint32_t b5 = v & 0x1Fu;
                        r = (r5 << 3) | (r5 >> 2);
                        g = (g6 << 2) | (g6 >> 4);
                        b = (b5 << 3) | (b5 >> 2);
                    } else if (surface.format == kFmtA4R4G4B4) {
                        a = ((v >> 12) & 0xFu) * 17u;
                        r = ((v >> 8) & 0xFu) * 17u;
                        g = ((v >> 4) & 0xFu) * 17u;
                        b = (v & 0xFu) * 17u;
                    } else {
                        const std::uint32_t r5 = (v >> 10) & 0x1Fu;
                        const std::uint32_t g5 = (v >> 5) & 0x1Fu;
                        const std::uint32_t b5 = v & 0x1Fu;
                        r = (r5 << 3) | (r5 >> 2);
                        g = (g5 << 3) | (g5 >> 2);
                        b = (b5 << 3) | (b5 >> 2);
                        if (surface.format == kFmtA1R5G5B5) {
                            a = (v & 0x8000u) != 0u ? 0xFFu : 0u;
                        }
                    }
                    dst[x * 4u + 0u] = static_cast<std::uint8_t>(b);
                    dst[x * 4u + 1u] = static_cast<std::uint8_t>(g);
                    dst[x * 4u + 2u] = static_cast<std::uint8_t>(r);
                    dst[x * 4u + 3u] = static_cast<std::uint8_t>(a);
                }
            }
            upload = converted.data();
            upload_pitch = static_cast<int>(width * 4u);
            break;
        }
        default:
            return;
    }
    (void)host.present_argb32(upload, static_cast<int>(width),
                              static_cast<int>(height), upload_pitch);
}

void fill_surface_rect(ThreadCtx& thread, const SurfaceState& surface,
                       std::int32_t x0, std::int32_t y0, std::int32_t x1,
                       std::int32_t y1, std::uint32_t pixel) {
    if (surface.pixels == 0u || surface.width == 0u || surface.height == 0u) {
        return;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > static_cast<std::int32_t>(surface.width)) {
        x1 = static_cast<std::int32_t>(surface.width);
    }
    if (y1 > static_cast<std::int32_t>(surface.height)) {
        y1 = static_cast<std::int32_t>(surface.height);
    }
    if (x1 <= x0 || y1 <= y0) return;
    const std::uint32_t bpp = surface.bpp / 8u;
    if (bpp != 2u && bpp != 4u) return;
    std::uint8_t* base =
        thread.process->memory().base() + surface.pixels;
    for (std::int32_t y = y0; y < y1; ++y) {
        std::uint8_t* row =
            base + static_cast<std::uint32_t>(y) * surface.pitch +
            static_cast<std::uint32_t>(x0) * bpp;
        if (bpp == 4u) {
            for (std::int32_t x = x0; x < x1; ++x) {
                row[0] = static_cast<std::uint8_t>(pixel & 0xFFu);
                row[1] = static_cast<std::uint8_t>((pixel >> 8) & 0xFFu);
                row[2] = static_cast<std::uint8_t>((pixel >> 16) & 0xFFu);
                row[3] = static_cast<std::uint8_t>((pixel >> 24) & 0xFFu);
                row += 4;
            }
        } else {
            const std::uint16_t v = static_cast<std::uint16_t>(pixel & 0xFFFFu);
            for (std::int32_t x = x0; x < x1; ++x) {
                row[0] = static_cast<std::uint8_t>(v & 0xFFu);
                row[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
                row += 2;
            }
        }
    }
}

bool formats_layout_compatible(std::uint32_t src, std::uint32_t dst) {
    if (src == dst) return true;
    // Only the alpha-dropping direction is legal: A8R8G8B8 -> X8R8G8B8.
    // X8R8G8B8 -> A8R8G8B8 would copy an undefined top byte into the
    // destination alpha channel and is rejected.
    return src == kFmtA8R8G8B8 && dst == kFmtX8R8G8B8;
}

bool copy_surface_rect_impl(ThreadCtx& thread, const SurfaceState& src,
                            std::int32_t sx, std::int32_t sy,
                            std::int32_t sw, std::int32_t sh,
                            const SurfaceState& dst, std::int32_t dx,
                            std::int32_t dy) {
    if (src.pixels == 0u || dst.pixels == 0u) return false;
    if (sw <= 0 || sh <= 0) return false;
    if (sx < 0 || sy < 0 || dx < 0 || dy < 0) return false;
    if (static_cast<std::uint64_t>(sx) + static_cast<std::uint32_t>(sw) >
            src.width ||
        static_cast<std::uint64_t>(sy) + static_cast<std::uint32_t>(sh) >
            src.height) {
        return false;
    }
    if (static_cast<std::uint64_t>(dx) + static_cast<std::uint32_t>(sw) >
            dst.width ||
        static_cast<std::uint64_t>(dy) + static_cast<std::uint32_t>(sh) >
            dst.height) {
        return false;
    }
    if (!formats_layout_compatible(src.format, dst.format)) return false;
    if (src.bpp != dst.bpp) return false;
    const std::uint32_t bpp = src.bpp / 8u;
    if (bpp != 2u && bpp != 4u) return false;
    const std::uint32_t row_bytes = static_cast<std::uint32_t>(sw) * bpp;
    std::uint8_t* base = thread.process->memory().base();
    for (std::int32_t row = 0; row < sh; ++row) {
        std::uint8_t* s = base + src.pixels +
                          static_cast<std::uint32_t>(sy + row) * src.pitch +
                          static_cast<std::uint32_t>(sx) * bpp;
        std::uint8_t* d = base + dst.pixels +
                          static_cast<std::uint32_t>(dy + row) * dst.pitch +
                          static_cast<std::uint32_t>(dx) * bpp;
        std::memcpy(d, s, row_bytes);
    }
    return true;
}

bool read_rect(ThreadCtx& thread, std::uint32_t ea, std::int32_t* l,
               std::int32_t* t, std::int32_t* r, std::int32_t* b) {
    if (ea == 0u) return false;
    std::uint32_t raw[4] = {};
    if (!read_guest(thread, ea, raw, sizeof(raw))) return false;
    *l = static_cast<std::int32_t>(raw[0]);
    *t = static_cast<std::int32_t>(raw[1]);
    *r = static_cast<std::int32_t>(raw[2]);
    *b = static_cast<std::int32_t>(raw[3]);
    return true;
}

bool valid_rect(std::int32_t l, std::int32_t t, std::int32_t r,
                std::int32_t b, std::uint32_t width, std::uint32_t height) {
    if (l < 0 || t < 0) return false;
    if (r <= l || b <= t) return false;
    if (static_cast<std::uint32_t>(r) > width ||
        static_cast<std::uint32_t>(b) > height) {
        return false;
    }
    return true;
}

void write_display_mode(ThreadCtx& thread, std::uint32_t ea) {
    std::uint32_t mode[4] = {kDisplayWidth, kDisplayHeight,
                             kDisplayRefreshRate, kFmtX8R8G8B8};
    (void)write_guest(thread, ea, mode, sizeof(mode));
}

void write_surface_desc(ThreadCtx& thread, std::uint32_t ea,
                        const SurfaceState& state, std::uint32_t type) {
    std::uint32_t desc[8] = {};
    desc[0] = state.format;
    desc[1] = type;
    desc[2] = state.usage;
    desc[3] = state.pool;
    desc[4] = 0u;
    desc[5] = 0u;
    desc[6] = state.width;
    desc[7] = state.height;
    (void)write_guest(thread, ea, desc, kSurfaceDescBytes);
}

// ---------------------------------------------------------------------------
// Interface/type checks and generic QueryInterface
// ---------------------------------------------------------------------------

std::uint32_t require_iface(ThreadCtx& thread, std::uint32_t self,
                            const char* iface, const char* method) {
    if (thread.process == nullptr ||
        !thread.process->com().is_interface(self, iface)) {
        com_abort(method, "this is not a live object of the required interface",
                  self);
    }
    return thread.process->com().user_of(self);
}

std::uint32_t device_state_ea(ThreadCtx& thread, std::uint32_t self,
                              const char* method) {
    const std::uint32_t ea = require_iface(thread, self, "IDirect3DDevice9",
                                           method);
    DeviceState state{};
    if (ea == 0u || !load_state(thread, ea, kDevMagic, &state)) {
        com_abort(method, "device state block is missing/invalid", ea);
    }
    return ea;
}

std::uint32_t surface_state_ea(ThreadCtx& thread, std::uint32_t self,
                               const char* iface, const char* method) {
    const std::uint32_t ea = require_iface(thread, self, iface, method);
    SurfaceState state{};
    if (ea == 0u || !load_state(thread, ea, kSurfaceMagic, &state)) {
        com_abort(method, "surface/texture state block is missing/invalid", ea);
    }
    return ea;
}

std::uint32_t buffer_state_ea(ThreadCtx& thread, std::uint32_t self,
                              const char* iface, const char* method) {
    const std::uint32_t ea = require_iface(thread, self, iface, method);
    BufferState state{};
    if (ea == 0u || !load_state(thread, ea, kBufferMagic, &state)) {
        com_abort(method, "buffer state block is missing/invalid", ea);
    }
    return ea;
}

bool iid_equals(const std::uint8_t got[16],
                const std::uint8_t want[16]) {
    return std::memcmp(got, want, 16u) == 0;
}

std::uint32_t common_query_interface(ThreadCtx& thread, std::uint32_t self,
                                     std::uint32_t riid, std::uint32_t ppv,
                                     const std::uint8_t iface_iid[16],
                                     const char* method) {
    if (thread.process == nullptr) return kInvalidArg;
    auto& memory = thread.process->memory();
    if (ppv == 0u || !memory.wr32(ppv, 0u)) return kInvalidArg;
    if (riid == 0u) return kInvalidArg;
    std::uint8_t got[16] = {};
    if (!read_guest(thread, riid, got, 16u)) return kInvalidArg;
    if (!iid_equals(got, kIidUnknown) && !iid_equals(got, iface_iid)) {
        return kNoInterface;
    }
    auto& com = thread.process->com();
    if (com.add_ref(thread, self) == 0u) {
        com_abort(method, "invalid this during QueryInterface", self);
    }
    if (!memory.wr32(ppv, self)) {
        (void)com.release(thread, self);
        return kInvalidArg;
    }
    return kSOk;
}

bool add_object_ref_to_out(ThreadCtx& thread, std::uint32_t out_ea,
                           std::uint32_t obj) {
    auto& memory = thread.process->memory();
    if (out_ea == 0u || !memory.wr32(out_ea, 0u)) return false;
    if (obj == 0u) return true;
    auto& com = thread.process->com();
    if (!com.find(obj)) return false;
    if (com.add_ref(thread, obj) == 0u) return false;
    if (!memory.wr32(out_ea, obj)) {
        (void)com.release(thread, obj);
        return false;
    }
    return true;
}

std::uint32_t write_u32_out(ThreadCtx& thread, std::uint32_t ea,
                            std::uint32_t value) {
    if (thread.process == nullptr || ea == 0u ||
        !thread.process->memory().wr32(ea, value)) {
        return kInvalidCall;
    }
    return kSOk;
}

// ---------------------------------------------------------------------------
// State ownership / on_zero callbacks
// ---------------------------------------------------------------------------

void destroy_surface_state(ThreadCtx& thread, std::uint32_t state_ea) {
    if (thread.process == nullptr || state_ea == 0u) return;
    SurfaceState state{};
    if (!load_state(thread, state_ea, kSurfaceMagic, &state)) return;
    state.magic = 0u;
    store_state(thread, state_ea, state);
    if (state.own_pixels != 0u && state.pixels != 0u) {
        release_guest_block(thread, state.pixels);
    }
    release_guest_block(thread, state_ea);
    if (state.parent_texture != 0u) {
        (void)thread.process->com().release(thread, state.parent_texture);
    }
}

void destroy_buffer_state(ThreadCtx& thread, std::uint32_t state_ea) {
    if (thread.process == nullptr || state_ea == 0u) return;
    BufferState state{};
    if (!load_state(thread, state_ea, kBufferMagic, &state)) return;
    state.magic = 0u;
    store_state(thread, state_ea, state);
    if (state.data != 0u) release_guest_block(thread, state.data);
    release_guest_block(thread, state_ea);
}

void destroy_sprite_state(ThreadCtx& thread, std::uint32_t state_ea) {
    if (thread.process == nullptr || state_ea == 0u) return;
    SpriteState state{};
    if (!load_state(thread, state_ea, kSpriteMagic, &state)) return;
    state.magic = 0u;
    store_state(thread, state_ea, state);
    release_guest_block(thread, state_ea);
}

void destroy_swap_state(ThreadCtx& thread, std::uint32_t state_ea) {
    if (thread.process == nullptr || state_ea == 0u) return;
    SwapState state{};
    if (!load_state(thread, state_ea, kSwapMagic, &state)) return;
    state.magic = 0u;
    store_state(thread, state_ea, state);
    release_guest_block(thread, state_ea);
}

void destroy_device_state(ThreadCtx& thread, std::uint32_t state_ea) {
    if (thread.process == nullptr || state_ea == 0u) return;
    DeviceState state{};
    if (!load_state(thread, state_ea, kDevMagic, &state)) return;
    state.magic = 0u;
    store_state(thread, state_ea, state);
    auto& com = thread.process->com();
    // Release resources first, then the default objects and parent IDirect3D9.
    if (state.indices != 0u) (void)com.release(thread, state.indices);
    for (std::uint32_t i = 0; i < kMaxStreams; ++i) {
        if (state.streams[i][0] != 0u) {
            (void)com.release(thread, state.streams[i][0]);
        }
    }
    for (std::uint32_t i = 0; i < kMaxTextures; ++i) {
        if (state.bound_textures[i] != 0u) {
            (void)com.release(thread, state.bound_textures[i]);
        }
    }
    for (std::uint32_t i = 0; i < kMaxRenderTargets; ++i) {
        if (state.render_targets[i] != 0u) {
            (void)com.release(thread, state.render_targets[i]);
        }
    }
    if (state.depth_stencil != 0u) {
        (void)com.release(thread, state.depth_stencil);
    }
    if (state.depth_obj != 0u) (void)com.release(thread, state.depth_obj);
    if (state.backbuffer_obj != 0u) {
        (void)com.release(thread, state.backbuffer_obj);
    }
    if (state.swapchain_obj != 0u) {
        (void)com.release(thread, state.swapchain_obj);
    }
    if (state.d3d_object != 0u) (void)com.release(thread, state.d3d_object);
    release_guest_block(thread, state_ea);
}

// ---------------------------------------------------------------------------
// Object factories
// ---------------------------------------------------------------------------

std::uint32_t create_surface_state_block(
    ThreadCtx& thread, std::uint32_t device_obj, std::uint32_t width,
    std::uint32_t height, std::uint32_t format, std::uint32_t usage,
    std::uint32_t pool, bool own_pixels, bool standalone, bool is_depth,
    bool is_backbuffer, bool is_texture, std::uint32_t parent_texture,
    std::uint32_t shared_pixels) {
    if (width == 0u || height == 0u || width > 16384u || height > 16384u) {
        return 0u;
    }
    const std::uint32_t bpp_bytes = bytes_per_pixel(format);
    if (bpp_bytes == 0u) return 0u;
    const std::uint32_t pitch = align4(width * bpp_bytes);
    const std::uint64_t bytes64 = static_cast<std::uint64_t>(pitch) * height;
    if (bytes64 == 0u || bytes64 > 0x08000000ull) return 0u;
    const std::uint32_t state_ea = alloc_guest_block(thread, sizeof(SurfaceState));
    if (state_ea == 0u) return 0u;
    std::uint32_t pixels = shared_pixels;
    if (own_pixels) {
        pixels = alloc_guest_block(thread, static_cast<std::uint32_t>(bytes64));
        if (pixels == 0u) {
            release_guest_block(thread, state_ea);
            return 0u;
        }
    } else if (pixels == 0u) {
        release_guest_block(thread, state_ea);
        return 0u;
    }
    SurfaceState state{};
    state.magic = kSurfaceMagic;
    state.device = device_obj;
    state.parent_texture = parent_texture;
    state.pixels = pixels;
    state.width = width;
    state.height = height;
    state.format = format;
    state.bpp = bpp_bytes * 8u;
    state.pitch = pitch;
    state.levels = 1u;
    state.usage = usage;
    state.pool = pool;
    state.own_pixels = own_pixels ? 1u : 0u;
    state.standalone = standalone ? 1u : 0u;
    state.is_depth = is_depth ? 1u : 0u;
    state.is_backbuffer = is_backbuffer ? 1u : 0u;
    state.is_texture = is_texture ? 1u : 0u;
    state.content_version = 1u;
    store_state(thread, state_ea, state);
    return state_ea;
}

std::uint32_t create_surface_object(
    ThreadCtx& thread, std::uint32_t device_obj, std::uint32_t width,
    std::uint32_t height, std::uint32_t format, std::uint32_t usage,
    std::uint32_t pool, bool standalone, bool is_depth, bool is_backbuffer,
    std::uint32_t* out_object) {
    if (out_object != nullptr) *out_object = 0u;
    const std::uint32_t state_ea = create_surface_state_block(
        thread, device_obj, width, height, format, usage, pool, /*own_pixels=*/true,
        standalone, is_depth, is_backbuffer, /*is_texture=*/false, 0u, 0u);
    if (state_ea == 0u) return kOutOfMemory;
    const ComVtableSpec* spec = find_com_vtable("IDirect3DSurface9");
    if (spec == nullptr) {
        destroy_surface_state(thread, state_ea);
        return kFail;
    }
    const std::uint32_t obj = thread.process->com().create_object(
        thread, spec, state_ea, &destroy_surface_state);
    if (obj == 0u) {
        destroy_surface_state(thread, state_ea);
        return kFail;
    }
    SurfaceState state{};
    if (load_state(thread, state_ea, kSurfaceMagic, &state)) {
        state.object = obj;
        store_state(thread, state_ea, state);
    }
    if (out_object != nullptr) *out_object = obj;
    return kSOk;
}

std::uint32_t create_buffer_object(ThreadCtx& thread,
                                   std::uint32_t device_obj, bool is_index,
                                   std::uint32_t length, std::uint32_t usage,
                                   std::uint32_t fvf_or_format,
                                   std::uint32_t pool,
                                   std::uint32_t* out_object) {
    if (out_object != nullptr) *out_object = 0u;
    if (length == 0u || length > 0x04000000u) return kInvalidCall;
    if (is_index && fvf_or_format != kFmtIndex16 &&
        fvf_or_format != kFmtIndex32) {
        return kInvalidCall;
    }
    const std::uint32_t state_ea = alloc_guest_block(thread, sizeof(BufferState));
    if (state_ea == 0u) return kOutOfMemory;
    const std::uint32_t data = alloc_guest_block(thread, length);
    if (data == 0u) {
        release_guest_block(thread, state_ea);
        return kOutOfMemory;
    }
    BufferState state{};
    state.magic = kBufferMagic;
    state.device = device_obj;
    state.data = data;
    state.length = length;
    state.usage = usage;
    state.fvf_or_format = fvf_or_format;
    state.pool = pool;
    state.is_index = is_index ? 1u : 0u;
    store_state(thread, state_ea, state);
    const ComVtableSpec* spec = find_com_vtable(
        is_index ? "IDirect3DIndexBuffer9" : "IDirect3DVertexBuffer9");
    if (spec == nullptr) {
        destroy_buffer_state(thread, state_ea);
        return kFail;
    }
    const std::uint32_t obj = thread.process->com().create_object(
        thread, spec, state_ea, &destroy_buffer_state);
    if (obj == 0u) {
        destroy_buffer_state(thread, state_ea);
        return kFail;
    }
    state.object = obj;
    store_state(thread, state_ea, state);
    if (out_object != nullptr) *out_object = obj;
    return kSOk;
}

std::uint32_t create_swapchain_object(ThreadCtx& thread,
                                      std::uint32_t device_obj) {
    const std::uint32_t state_ea = alloc_guest_block(thread, sizeof(SwapState));
    if (state_ea == 0u) return 0u;
    SwapState state{};
    state.magic = kSwapMagic;
    state.device = device_obj;
    store_state(thread, state_ea, state);
    const ComVtableSpec* spec = find_com_vtable("IDirect3DSwapChain9");
    if (spec == nullptr) {
        release_guest_block(thread, state_ea);
        return 0u;
    }
    const std::uint32_t obj = thread.process->com().create_object(
        thread, spec, state_ea, &destroy_swap_state);
    if (obj == 0u) {
        destroy_swap_state(thread, state_ea);
        return 0u;
    }
    state.object = obj;
    store_state(thread, state_ea, state);
    return obj;
}

// ---------------------------------------------------------------------------
// Present parameter parsing (shared by CreateDevice / Reset)
// ---------------------------------------------------------------------------

struct PresentInfo {
    std::uint32_t pp[14] = {};
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t format = 0;
    bool auto_depth = false;
    std::uint32_t depth_format = 0;
    std::uint32_t windowed = 0;
    std::uint32_t hwnd = 0;
};

std::uint32_t parse_present_params(ThreadCtx& thread, std::uint32_t ea,
                                   PresentInfo* out) {
    if (ea == 0u) return kInvalidCall;
    std::uint32_t raw[14] = {};
    if (!read_guest(thread, ea, raw, kPresentParamsBytes)) return kInvalidCall;
    PresentInfo info{};
    info.width = raw[0];
    info.height = raw[1];
    info.format = raw[2];
    const std::uint32_t count = raw[3];
    const std::uint32_t multisample = raw[4];
    const std::uint32_t swap_effect = raw[6];
    info.hwnd = raw[7];
    info.windowed = raw[8] ? 1u : 0u;
    info.auto_depth = raw[9] != 0u;
    info.depth_format = raw[10];
    const std::uint32_t interval = raw[13];
    if (info.width == 0u) info.width = kDisplayWidth;
    if (info.height == 0u) info.height = kDisplayHeight;
    if (info.format == 0u) info.format = kFmtX8R8G8B8;
    if (info.width == 0u || info.height == 0u ||
        info.width > kMaxTextureDimension ||
        info.height > kMaxTextureDimension) {
        return kInvalidCall;
    }
    if (bytes_per_pixel(info.format) == 0u) return kInvalidCall;
    if (multisample != 0u) return kInvalidCall;
    if (swap_effect != 1u && swap_effect != 3u) return kInvalidCall;
    if (count > 1u) return kInvalidCall;
    if (interval != kPresentIntervalImmediate) return kInvalidCall;
    if (info.auto_depth && info.depth_format != kFmtD24S8) {
        return kInvalidCall;
    }
    for (std::uint32_t i = 0; i < 14u; ++i) info.pp[i] = raw[i];
    info.pp[0] = info.width;
    info.pp[1] = info.height;
    info.pp[2] = info.format;
    info.pp[3] = 1u;
    info.pp[4] = 0u;
    info.pp[5] = 0u;
    info.pp[8] = info.windowed;
    info.pp[9] = info.auto_depth ? 1u : 0u;
    info.pp[10] = info.auto_depth ? info.depth_format : 0u;
    info.pp[13] = kPresentIntervalImmediate;
    *out = info;
    return kSOk;
}

void write_present_params(ThreadCtx& thread, std::uint32_t ea,
                          const PresentInfo& info) {
    (void)write_guest(thread, ea, info.pp, kPresentParamsBytes);
}

// ---------------------------------------------------------------------------
// Device state defaults
// ---------------------------------------------------------------------------

void init_device_state(DeviceState& state, std::uint32_t d3d_object,
                       std::uint32_t adapter, std::uint32_t device_type,
                       std::uint32_t hwnd, std::uint32_t behavior,
                       const PresentInfo& info) {
    state.magic = kDevMagic;
    state.d3d_object = d3d_object;
    state.adapter = adapter;
    state.device_type = device_type;
    state.hwnd = info.hwnd != 0u ? info.hwnd : hwnd;
    state.behavior = behavior;
    state.windowed = info.windowed;
    state.auto_depth_enable = info.auto_depth ? 1u : 0u;
    state.auto_depth_format = info.depth_format;
    state.width = info.width;
    state.height = info.height;
    state.format = info.format;
    const std::uint32_t bpp_bytes = bytes_per_pixel(info.format);
    state.bpp = bpp_bytes * 8u;
    state.pitch = align4(info.width * bpp_bytes);
    state.software_vp =
        (behavior & 0x00000020u) != 0u ? 1u : 0u;  // D3DCREATE_SOFTWARE_VERTEXPROCESSING
    for (std::uint32_t i = 0; i < 14u; ++i) state.present_params[i] = info.pp[i];
    state.viewport[0] = 0u;
    state.viewport[1] = 0u;
    state.viewport[2] = info.width;
    state.viewport[3] = info.height;
    state.viewport[4] = 0u;            // float 0.0f bits
    state.viewport[5] = 0x3F800000u;   // float 1.0f bits
    state.scissor[0] = 0u;
    state.scissor[1] = 0u;
    state.scissor[2] = info.width;
    state.scissor[3] = info.height;
    for (std::uint32_t i = 0; i < kMaxTransformStates; ++i) {
        state.transform[i][0] = 0x3F800000u;
        state.transform[i][5] = 0x3F800000u;
        state.transform[i][10] = 0x3F800000u;
        state.transform[i][15] = 0x3F800000u;
    }
    state.render_state[7] = 1u;      // D3DRS_ZENABLE = D3DZB_TRUE
    state.render_state[8] = 1u;      // D3DRS_FILLMODE = SOLID
    state.render_state[9] = 2u;      // D3DRS_SHADEMODE = GOURAUD
    state.render_state[14] = 1u;     // D3DRS_ZWRITEENABLE
    state.render_state[19] = 2u;     // D3DRS_SRCBLEND = BLEND_ONE
    state.render_state[20] = 1u;     // D3DRS_DESTBLEND = BLEND_ZERO
    state.render_state[22] = 3u;     // D3DRS_CULLMODE = CCW
    state.render_state[23] = 4u;     // D3DRS_ZFUNC = LESSEQUAL
    state.render_state[138] = 1u;    // D3DRS_LIGHTING
    state.render_state[168] = 0xFFFFFFFFu;  // D3DRS_COLORWRITEENABLE
    for (std::uint32_t s = 0; s < kMaxTextures; ++s) {
        state.stage_state[s][1] = (s == 0u) ? 4u : 1u;  // COLOROP MODULATE/DISABLE
        state.stage_state[s][2] = 4u;                   // ALPHAOP MODULATE
        state.stage_state[s][4] = 2u;                   // COLORARG1 TEXTURE
        state.stage_state[s][5] = 3u;                   // COLORARG2 CURRENT
        state.stage_state[s][7] = 2u;                   // ALPHAARG1 TEXTURE
        state.stage_state[s][8] = 3u;                   // ALPHAARG2 CURRENT
        state.sampler_state[s][1] = 1u;                 // ADDRESSU WRAP
        state.sampler_state[s][2] = 1u;                 // ADDRESSV WRAP
        state.sampler_state[s][3] = 1u;                 // ADDRESSW WRAP
        state.sampler_state[s][5] = 1u;                 // MAGFILTER POINT
        state.sampler_state[s][6] = 1u;                 // MINFILTER POINT
        state.sampler_state[s][7] = 1u;                 // MIPFILTER POINT
    }
}

// ---------------------------------------------------------------------------
// Matrix helpers (row-vector convention: result = a * b)
// ---------------------------------------------------------------------------

void matrix_identity(std::uint32_t* m) {
    std::memset(m, 0, 16u * sizeof(std::uint32_t));
    m[0] = 0x3F800000u;
    m[5] = 0x3F800000u;
    m[10] = 0x3F800000u;
    m[15] = 0x3F800000u;
}

float bits_to_float(std::uint32_t bits) {
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

std::uint32_t float_to_bits(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

void multiply_matrices(const std::uint32_t* a, const std::uint32_t* b,
                       std::uint32_t* out) {
    float am[16];
    float bm[16];
    for (int i = 0; i < 16; ++i) {
        am[i] = bits_to_float(a[i]);
        bm[i] = bits_to_float(b[i]);
    }
    float rm[16];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += am[row * 4 + k] * bm[k * 4 + col];
            }
            rm[row * 4 + col] = sum;
        }
    }
    for (int i = 0; i < 16; ++i) out[i] = float_to_bits(rm[i]);
}

bool read_surface_locked_rect(ThreadCtx& thread, const char* method,
                              std::uint32_t self, const char* iface,
                              std::uint32_t locked_rect_ea,
                              std::uint32_t rect_ea, std::uint32_t flags,
                              SurfaceState* out_state) {
    const std::uint32_t state_ea =
        surface_state_ea(thread, self, iface, method);
    SurfaceState state{};
    if (!load_state(thread, state_ea, kSurfaceMagic, &state)) {
        com_abort(method, "surface state vanished", state_ea);
    }
    if (state.locked != 0u) return false;
    if (locked_rect_ea == 0u) return false;
    auto& memory = thread.process->memory();
    if (!readable_guest(thread, locked_rect_ea, 8u)) return false;
    // Validate the whole 8-byte D3DLOCKED_RECT destination by writing after
    // all geometry checks succeed.
    std::int32_t l = 0, t = 0, r = static_cast<std::int32_t>(state.width),
                 b = static_cast<std::int32_t>(state.height);
    if (rect_ea != 0u) {
        if (!read_rect(thread, rect_ea, &l, &t, &r, &b)) return false;
        if (!valid_rect(l, t, r, b, state.width, state.height)) return false;
    }
    const std::uint32_t bpp = state.bpp / 8u;
    if (bpp != 2u && bpp != 4u) return false;
    const std::uint64_t offset =
        static_cast<std::uint64_t>(t) * state.pitch +
        static_cast<std::uint64_t>(l) * bpp;
    const std::uint64_t end_offset =
        offset + static_cast<std::uint64_t>(b - t - 1) * state.pitch +
        static_cast<std::uint64_t>(r - l) * bpp;
    if (end_offset >
        static_cast<std::uint64_t>(state.pitch) * state.height) {
        return false;
    }
    const std::uint32_t pbits = state.pixels + static_cast<std::uint32_t>(offset);
    if (!memory.wr32(locked_rect_ea, state.pitch)) return false;
    if (!memory.wr32(locked_rect_ea + 4u, pbits)) return false;
    state.locked = 1u;
    state.lock_flags = flags;
    state.lock_rect[0] = static_cast<std::uint32_t>(l);
    state.lock_rect[1] = static_cast<std::uint32_t>(t);
    state.lock_rect[2] = static_cast<std::uint32_t>(r);
    state.lock_rect[3] = static_cast<std::uint32_t>(b);
    store_state(thread, state_ea, state);
    if (out_state != nullptr) *out_state = state;
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Device creation (called from IDirect3D9::CreateDevice in d3d9.cpp)
// ---------------------------------------------------------------------------

std::uint32_t create_texture_object(ThreadCtx& thread,
                                    std::uint32_t device_object,
                                    std::uint32_t width, std::uint32_t height,
                                    std::uint32_t levels, std::uint32_t usage,
                                    std::uint32_t format, std::uint32_t pool,
                                    std::uint32_t* out_object) {
    if (out_object != nullptr) *out_object = 0u;
    if (!is_device_object(thread, device_object)) return kInvalidCall;
    if (levels != 1u) return kInvalidCall;  // only level 0 is supported
    if (width == 0u || height == 0u || width > kMaxTextureDimension ||
        height > kMaxTextureDimension) {
        return kInvalidCall;
    }
    if (!supported_texture_format(format)) return kInvalidCall;
    if (usage != 0u && usage != kUsageRenderTarget) return kInvalidCall;
    if (usage == kUsageRenderTarget && bytes_per_pixel(format) != 4u) {
        return kInvalidCall;
    }
    if (pool > 3u) return kInvalidCall;
    const std::uint32_t state_ea = create_surface_state_block(
        thread, device_object, width, height, format, usage, pool,
        /*own_pixels=*/true, /*standalone=*/false, /*is_depth=*/false,
        /*is_backbuffer=*/false, /*is_texture=*/true, 0u, 0u);
    if (state_ea == 0u) return kOutOfMemory;
    const ComVtableSpec* spec = find_com_vtable("IDirect3DTexture9");
    if (spec == nullptr) {
        destroy_surface_state(thread, state_ea);
        return kFail;
    }
    const std::uint32_t obj = thread.process->com().create_object(
        thread, spec, state_ea, &destroy_surface_state);
    if (obj == 0u) {
        destroy_surface_state(thread, state_ea);
        return kFail;
    }
    SurfaceState state{};
    if (load_state(thread, state_ea, kSurfaceMagic, &state)) {
        state.object = obj;
        store_state(thread, state_ea, state);
    }
    if (out_object != nullptr) *out_object = obj;
    return kSOk;
}

std::uint32_t write_texture_pixels(ThreadCtx& thread,
                                   std::uint32_t texture_object,
                                   const std::uint8_t* pixels,
                                   std::uint32_t bytes) {
    if (thread.process == nullptr || pixels == nullptr) return kInvalidCall;
    if (!thread.process->com().is_interface(texture_object,
                                            "IDirect3DTexture9")) {
        return kInvalidCall;
    }
    const std::uint32_t state_ea = thread.process->com().user_of(texture_object);
    SurfaceState state{};
    if (state_ea == 0u ||
        !load_state(thread, state_ea, kSurfaceMagic, &state) ||
        state.is_texture == 0u || state.locked != 0u) {
        return kInvalidCall;
    }
    const std::uint64_t expected =
        static_cast<std::uint64_t>(state.pitch) * state.height;
    if (expected == 0u || expected != bytes) return kInvalidCall;
    std::memcpy(thread.process->memory().base() + state.pixels, pixels, bytes);
    state.content_version += 1u;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t create_vertex_buffer_object(ThreadCtx& thread,
                                          std::uint32_t device_object,
                                          std::uint32_t length,
                                          std::uint32_t usage,
                                          std::uint32_t fvf,
                                          std::uint32_t pool,
                                          std::uint32_t* out_object) {
    if (!is_device_object(thread, device_object)) return kInvalidCall;
    return create_buffer_object(thread, device_object, /*is_index=*/false,
                                length, usage, fvf, pool, out_object);
}

std::uint32_t create_index_buffer_object(ThreadCtx& thread,
                                         std::uint32_t device_object,
                                         std::uint32_t length,
                                         std::uint32_t usage,
                                         std::uint32_t format,
                                         std::uint32_t pool,
                                         std::uint32_t* out_object) {
    if (!is_device_object(thread, device_object)) return kInvalidCall;
    return create_buffer_object(thread, device_object, /*is_index=*/true,
                                length, usage, format, pool, out_object);
}

bool buffer_info(ThreadCtx& thread, std::uint32_t object, BufferInfo* out) {
    if (out == nullptr || thread.process == nullptr || object == 0u) return false;
    auto& com = thread.process->com();
    const bool is_index = com.is_interface(object, "IDirect3DIndexBuffer9");
    const bool is_vertex = com.is_interface(object, "IDirect3DVertexBuffer9");
    if (!is_index && !is_vertex) return false;
    BufferState state{};
    const std::uint32_t state_ea = com.user_of(object);
    if (state_ea == 0u || !load_state(thread, state_ea, kBufferMagic, &state)) {
        return false;
    }
    if ((state.is_index != 0u) != is_index) return false;
    out->is_index = is_index;
    out->device = state.device;
    out->data = state.data;
    out->length = state.length;
    out->usage = state.usage;
    out->fvf_or_format = state.fvf_or_format;
    out->pool = state.pool;
    return true;
}

std::uint32_t create_sprite_object(ThreadCtx& thread,
                                   std::uint32_t device_object) {
    if (!is_device_object(thread, device_object)) return 0u;
    const std::uint32_t state_ea = alloc_guest_block(thread, sizeof(SpriteState));
    if (state_ea == 0u) return 0u;
    SpriteState state{};
    state.magic = kSpriteMagic;
    state.device = device_object;
    matrix_identity(state.matrix);
    store_state(thread, state_ea, state);
    const ComVtableSpec* spec = find_com_vtable("ID3DXSprite");
    if (spec == nullptr) {
        release_guest_block(thread, state_ea);
        return 0u;
    }
    const std::uint32_t obj = thread.process->com().create_object(
        thread, spec, state_ea, &destroy_sprite_state);
    if (obj == 0u) {
        destroy_sprite_state(thread, state_ea);
        return 0u;
    }
    state.object = obj;
    store_state(thread, state_ea, state);
    return obj;
}

bool device_counters(ThreadCtx& thread, std::uint32_t device_object,
                     std::uint32_t* presents, std::uint32_t* clears,
                     std::uint32_t* begins, std::uint32_t* ends,
                     std::uint32_t* resets) {
    if (!is_device_object(thread, device_object)) return false;
    const std::uint32_t ea = thread.process->com().user_of(device_object);
    DeviceState state{};
    if (ea == 0u || !load_state(thread, ea, kDevMagic, &state)) return false;
    if (presents != nullptr) *presents = state.presents;
    if (clears != nullptr) *clears = state.clears;
    if (begins != nullptr) *begins = state.begins;
    if (ends != nullptr) *ends = state.ends;
    if (resets != nullptr) *resets = state.resets;
    return true;
}

namespace {
bool load_surface_object(ThreadCtx& thread, std::uint32_t self,
                         const char* iface, const char* method,
                         SurfaceState* out, std::uint32_t* out_state_ea);
}  // namespace

std::uint32_t load_surface_from_surface(ThreadCtx& thread,
                                        std::uint32_t dest_surface,
                                        std::uint32_t dest_rect_ea,
                                        std::uint32_t src_surface,
                                        std::uint32_t src_rect_ea,
                                        std::uint32_t filter,
                                        std::uint32_t color_key) {
    // Only nearest-neighbour sampling exists on this headless line; the
    // filter argument does not change the sampled pixel.
    (void)filter;
    if (thread.process == nullptr) return kInvalidCall;
    if (color_key != 0u) {
        com_abort("D3DXLoadSurfaceFromSurface",
                  "ColorKey != 0 is unsupported (no colour-key path)", color_key);
    }
    SurfaceState src{}, dst{};
    std::uint32_t dst_state_ea = 0u;
    if (!load_surface_object(thread, src_surface, "IDirect3DSurface9",
                             "D3DXLoadSurfaceFromSurface(src)", &src,
                             nullptr) ||
        !load_surface_object(thread, dest_surface, "IDirect3DSurface9",
                             "D3DXLoadSurfaceFromSurface(dst)", &dst,
                             &dst_state_ea)) {
        return kInvalidCall;
    }
    if (src_surface == dest_surface) return kInvalidCall;
    if (src.pixels == 0u || dst.pixels == 0u) return kInvalidCall;
    std::int32_t sl = 0, st = 0, sr = static_cast<std::int32_t>(src.width),
                 sb = static_cast<std::int32_t>(src.height);
    std::int32_t dl = 0, dt = 0, dr = static_cast<std::int32_t>(dst.width),
                 db = static_cast<std::int32_t>(dst.height);
    if (src_rect_ea != 0u &&
        !read_rect(thread, src_rect_ea, &sl, &st, &sr, &sb)) {
        return kInvalidCall;
    }
    if (dest_rect_ea != 0u &&
        !read_rect(thread, dest_rect_ea, &dl, &dt, &dr, &db)) {
        return kInvalidCall;
    }
    if (!valid_rect(sl, st, sr, sb, src.width, src.height) ||
        !valid_rect(dl, dt, dr, db, dst.width, dst.height)) {
        return kInvalidCall;
    }
    if (!formats_layout_compatible(src.format, dst.format)) {
        return kInvalidCall;
    }
    if (src.bpp != dst.bpp) return kInvalidCall;
    const std::uint32_t bpp = src.bpp / 8u;
    if (bpp != 2u && bpp != 4u) return kInvalidCall;
    const std::uint32_t sw = static_cast<std::uint32_t>(sr - sl);
    const std::uint32_t sh = static_cast<std::uint32_t>(sb - st);
    const std::uint32_t dw = static_cast<std::uint32_t>(dr - dl);
    const std::uint32_t dh = static_cast<std::uint32_t>(db - dt);
    if (sw == 0u || sh == 0u || dw == 0u || dh == 0u) return kInvalidCall;
    const std::uint64_t src_bytes =
        static_cast<std::uint64_t>(src.pitch) * src.height;
    const std::uint64_t dst_bytes =
        static_cast<std::uint64_t>(dst.pitch) * dst.height;
    std::uint8_t* base = thread.process->memory().base();
    for (std::uint32_t y = 0; y < dh; ++y) {
        const std::uint32_t sy = static_cast<std::uint32_t>(
            static_cast<std::uint64_t>(y) * sh / dh);
        const std::uint32_t dy = static_cast<std::uint32_t>(dt) + y;
        const std::uint64_t srow_off =
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(st) + sy) *
            src.pitch;
        const std::uint64_t drow_off =
            static_cast<std::uint64_t>(dy) * dst.pitch;
        if (srow_off + static_cast<std::uint64_t>(sr) * bpp > src_bytes ||
            drow_off + static_cast<std::uint64_t>(dr) * bpp > dst_bytes) {
            return kInvalidCall;
        }
        const std::uint8_t* srow = base + src.pixels + srow_off;
        std::uint8_t* drow = base + dst.pixels + drow_off;
        if (sw == dw) {
            std::memcpy(drow + static_cast<std::uint32_t>(dl) * bpp,
                        srow + static_cast<std::uint32_t>(sl) * bpp,
                        static_cast<std::size_t>(sw) * bpp);
            continue;
        }
        for (std::uint32_t x = 0; x < dw; ++x) {
            const std::uint32_t sx = static_cast<std::uint32_t>(
                static_cast<std::uint64_t>(x) * sw / dw);
            const std::uint8_t* sp =
                srow + (static_cast<std::uint32_t>(sl) + sx) * bpp;
            std::uint8_t* dp =
                drow + (static_cast<std::uint32_t>(dl) + x) * bpp;
            for (std::uint32_t b = 0; b < bpp; ++b) dp[b] = sp[b];
        }
    }
    SurfaceState fresh{};
    if (load_state(thread, dst_state_ea, kSurfaceMagic, &fresh)) {
        fresh.content_version += 1u;
        store_state(thread, dst_state_ea, fresh);
    }
    return kSOk;
}

std::uint32_t create_device_object(ThreadCtx& thread,
                                   std::uint32_t d3d_object,
                                   std::uint32_t adapter,
                                   std::uint32_t device_type,
                                   std::uint32_t hwnd,
                                   std::uint32_t behavior,
                                   std::uint32_t present_params_ea,
                                   std::uint32_t out_device_ea) {
    if (thread.process == nullptr) return kInvalidCall;
    if (out_device_ea == 0u ||
        !thread.process->memory().wr32(out_device_ea, 0u)) {
        return kInvalidCall;
    }
    if (adapter != 0u) return kInvalidCall;
    if (device_type != kDevTypeHal && device_type != kDevTypeRef) {
        return kInvalidDevice;
    }
    PresentInfo info{};
    const std::uint32_t parse_hr =
        parse_present_params(thread, present_params_ea, &info);
    if (parse_hr != kSOk) return parse_hr;

    const std::uint32_t state_ea = alloc_guest_block(thread, sizeof(DeviceState));
    if (state_ea == 0u) return kOutOfMemory;
    DeviceState state{};
    init_device_state(state, d3d_object, adapter, device_type, hwnd, behavior,
                      info);
    store_state(thread, state_ea, state);

    const ComVtableSpec* device_spec = find_com_vtable("IDirect3DDevice9");
    if (device_spec == nullptr) {
        release_guest_block(thread, state_ea);
        return kFail;
    }
    if (thread.process->com().add_ref(thread, d3d_object) == 0u) {
        release_guest_block(thread, state_ea);
        return kInvalidCall;
    }
    const std::uint32_t device_obj = thread.process->com().create_object(
        thread, device_spec, state_ea, &destroy_device_state);
    if (device_obj == 0u) {
        (void)thread.process->com().release(thread, d3d_object);
        release_guest_block(thread, state_ea);
        return kFail;
    }
    state.object = device_obj;
    store_state(thread, state_ea, state);

    std::uint32_t backbuffer_obj = 0u;
    std::uint32_t hr = create_surface_object(
        thread, device_obj, state.width, state.height, state.format, 0u, 0u,
        /*standalone=*/true, /*is_depth=*/false, /*is_backbuffer=*/true,
        &backbuffer_obj);
    if (hr != kSOk) {
        (void)thread.process->com().release(thread, device_obj);
        return hr;
    }
    if (thread.process->com().add_ref(thread, backbuffer_obj) == 0u) {
        (void)thread.process->com().release(thread, backbuffer_obj);
        (void)thread.process->com().release(thread, device_obj);
        return kFail;
    }
    state.backbuffer_obj = backbuffer_obj;
    state.render_targets[0] = backbuffer_obj;
    store_state(thread, state_ea, state);

    if (state.auto_depth_enable != 0u) {
        std::uint32_t depth_obj = 0u;
        hr = create_surface_object(
            thread, device_obj, state.width, state.height, state.auto_depth_format,
            kUsageDepthStencil, 0u, /*standalone=*/true, /*is_depth=*/true,
            /*is_backbuffer=*/false, &depth_obj);
        if (hr != kSOk) {
            (void)thread.process->com().release(thread, device_obj);
            return hr;
        }
        if (thread.process->com().add_ref(thread, depth_obj) == 0u) {
            (void)thread.process->com().release(thread, depth_obj);
            (void)thread.process->com().release(thread, device_obj);
            return kFail;
        }
        state.depth_obj = depth_obj;
        state.depth_stencil = depth_obj;
        store_state(thread, state_ea, state);
    }

    const std::uint32_t swapchain_obj = create_swapchain_object(thread, device_obj);
    if (swapchain_obj == 0u) {
        (void)thread.process->com().release(thread, device_obj);
        return kFail;
    }
    state.swapchain_obj = swapchain_obj;
    store_state(thread, state_ea, state);

    if (!thread.process->memory().wr32(out_device_ea, device_obj)) {
        (void)thread.process->com().release(thread, device_obj);
        return kInvalidCall;
    }
    return kSOk;
}

// ---------------------------------------------------------------------------
// IDirect3DDevice9
// ---------------------------------------------------------------------------

std::uint32_t com_IDirect3DDevice9_QueryInterface(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t riid,
                                                  std::uint32_t ppv) {
    (void)require_iface(thread, self, "IDirect3DDevice9",
                        "IDirect3DDevice9::QueryInterface");
    return common_query_interface(thread, self, riid, ppv,
                                  kIidDirect3DDevice9,
                                  "IDirect3DDevice9::QueryInterface");
}

std::uint32_t com_IDirect3DDevice9_TestCooperativeLevel(ThreadCtx& thread,
                                                        std::uint32_t self) {
    (void)device_state_ea(thread, self, "IDirect3DDevice9::TestCooperativeLevel");
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetAvailableTextureMem(
    ThreadCtx& thread, std::uint32_t self) {
    (void)device_state_ea(thread, self,
                          "IDirect3DDevice9::GetAvailableTextureMem");
    return 0x04000000u;  // 64 MiB deterministic budget
}

std::uint32_t com_IDirect3DDevice9_GetDirect3D(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetDirect3D");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!add_object_ref_to_out(thread, out_ea, state.d3d_object)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetDeviceCaps(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t caps_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetDeviceCaps");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!fill_device_caps_shared(thread, caps_ea, state.device_type)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetDisplayMode(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t swap_chain,
                                                  std::uint32_t out_ea) {
    (void)device_state_ea(thread, self, "IDirect3DDevice9::GetDisplayMode");
    if (swap_chain != 0u || !readable_guest(thread, out_ea, kDisplayModeBytes)) {
        return kInvalidCall;
    }
    write_display_mode(thread, out_ea);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetCreationParameters(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetCreationParameters");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    std::uint32_t params[4] = {state.adapter, state.device_type, state.hwnd,
                               state.behavior};
    if (!write_guest(thread, out_ea, params, sizeof(params))) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_Reset(ThreadCtx& thread,
                                         std::uint32_t self,
                                         std::uint32_t present_params_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::Reset");
    DeviceState old_state{};
    load_state(thread, state_ea, kDevMagic, &old_state);
    PresentInfo info{};
    if (parse_present_params(thread, present_params_ea, &info) != kSOk) {
        return kInvalidCall;
    }
    std::uint32_t new_bb = 0u;
    std::uint32_t hr = create_surface_object(
        thread, self, info.width, info.height, info.format, 0u, 0u,
        /*standalone=*/true, /*is_depth=*/false, /*is_backbuffer=*/true,
        &new_bb);
    if (hr != kSOk) return hr;
    if (thread.process->com().add_ref(thread, new_bb) == 0u) {
        (void)thread.process->com().release(thread, new_bb);
        return kFail;
    }
    std::uint32_t new_depth = 0u;
    if (info.auto_depth) {
        hr = create_surface_object(
            thread, self, info.width, info.height, info.depth_format,
            kUsageDepthStencil, 0u, /*standalone=*/true, /*is_depth=*/true,
            /*is_backbuffer=*/false, &new_depth);
        if (hr != kSOk) {
            (void)thread.process->com().release(thread, new_bb);
            (void)thread.process->com().release(thread, new_bb);
            return hr;
        }
        if (thread.process->com().add_ref(thread, new_depth) == 0u) {
            (void)thread.process->com().release(thread, new_depth);
            (void)thread.process->com().release(thread, new_bb);
            (void)thread.process->com().release(thread, new_bb);
            return kFail;
        }
    }
    DeviceState state = old_state;
    state.width = info.width;
    state.height = info.height;
    state.format = info.format;
    const std::uint32_t bpp_bytes = bytes_per_pixel(info.format);
    state.bpp = bpp_bytes * 8u;
    state.pitch = align4(info.width * bpp_bytes);
    state.auto_depth_enable = info.auto_depth ? 1u : 0u;
    state.auto_depth_format = info.depth_format;
    state.backbuffer_obj = new_bb;
    state.depth_obj = new_depth;
    for (std::uint32_t i = 0; i < kMaxRenderTargets; ++i) {
        state.render_targets[i] = 0u;
    }
    state.render_targets[0] = new_bb;
    state.depth_stencil = new_depth;
    for (std::uint32_t i = 0; i < 14u; ++i) state.present_params[i] = info.pp[i];
    state.viewport[2] = info.width;
    state.viewport[3] = info.height;
    state.scissor[2] = info.width;
    state.scissor[3] = info.height;
    state.scene_active = 0u;
    state.resets = old_state.resets + 1u;
    store_state(thread, state_ea, state);

    auto& com = thread.process->com();
    for (std::uint32_t i = 0; i < kMaxRenderTargets; ++i) {
        if (old_state.render_targets[i] != 0u) {
            (void)com.release(thread, old_state.render_targets[i]);
        }
    }
    if (old_state.depth_stencil != 0u) {
        (void)com.release(thread, old_state.depth_stencil);
    }
    if (old_state.depth_obj != 0u) {
        (void)com.release(thread, old_state.depth_obj);
    }
    if (old_state.backbuffer_obj != 0u) {
        (void)com.release(thread, old_state.backbuffer_obj);
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_Present(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t src_rect,
                                           std::uint32_t dst_rect,
                                           std::uint32_t window_override,
                                           std::uint32_t dirty_region) {
    (void)src_rect;
    (void)dst_rect;
    (void)window_override;
    (void)dirty_region;
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::Present");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    state.presents += 1u;
    store_state(thread, state_ea, state);
    present_backbuffer(thread, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetBackBuffer(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t swap_chain,
                                                 std::uint32_t back_buffer,
                                                 std::uint32_t type,
                                                 std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetBackBuffer");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (swap_chain != 0u || back_buffer != 0u || type != 0u) {
        return kInvalidCall;
    }
    if (out_ea == 0u) return kInvalidCall;
    if (!add_object_ref_to_out(thread, out_ea, state.backbuffer_obj)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetSwapChain(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t swap_chain,
                                                std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetSwapChain");
    if (swap_chain != 0u) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!add_object_ref_to_out(thread, out_ea, state.swapchain_obj)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetDialogBoxMode(ThreadCtx& thread,
                                                    std::uint32_t self,
                                                    std::uint32_t enable) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetDialogBoxMode");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    state.dialog_box_mode = enable != 0u ? 1u : 0u;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_CreateTexture(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t width,
    std::uint32_t height, std::uint32_t levels, std::uint32_t usage,
    std::uint32_t format, std::uint32_t pool, std::uint32_t out_ea,
    std::uint32_t shared_handle) {
    (void)device_state_ea(thread, self, "IDirect3DDevice9::CreateTexture");
    if (out_ea == 0u || !thread.process->memory().wr32(out_ea, 0u)) {
        return kInvalidCall;
    }
    if (shared_handle != 0u) return kInvalidCall;
    std::uint32_t obj = 0u;
    const std::uint32_t hr = create_texture_object(
        thread, self, width, height, levels, usage, format, pool, &obj);
    if (hr != kSOk) return hr;
    if (!thread.process->memory().wr32(out_ea, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_CreateVertexBuffer(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t length,
    std::uint32_t usage, std::uint32_t fvf, std::uint32_t pool,
    std::uint32_t out_ea, std::uint32_t shared_handle) {
    (void)device_state_ea(thread, self,
                          "IDirect3DDevice9::CreateVertexBuffer");
    if (out_ea == 0u || !thread.process->memory().wr32(out_ea, 0u)) {
        return kInvalidCall;
    }
    if (shared_handle != 0u) return kInvalidCall;
    std::uint32_t obj = 0u;
    const std::uint32_t hr = create_buffer_object(thread, self, false, length,
                                                  usage, fvf, pool, &obj);
    if (hr != kSOk) return hr;
    if (!thread.process->memory().wr32(out_ea, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_CreateIndexBuffer(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t length,
    std::uint32_t usage, std::uint32_t format, std::uint32_t pool,
    std::uint32_t out_ea, std::uint32_t shared_handle) {
    (void)device_state_ea(thread, self, "IDirect3DDevice9::CreateIndexBuffer");
    if (out_ea == 0u || !thread.process->memory().wr32(out_ea, 0u)) {
        return kInvalidCall;
    }
    if (shared_handle != 0u) return kInvalidCall;
    std::uint32_t obj = 0u;
    const std::uint32_t hr = create_buffer_object(thread, self, true, length,
                                                  usage, format, pool, &obj);
    if (hr != kSOk) return hr;
    if (!thread.process->memory().wr32(out_ea, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_CreateRenderTarget(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t width,
    std::uint32_t height, std::uint32_t format, std::uint32_t multisample,
    std::uint32_t quality, std::uint32_t lockable, std::uint32_t out_ea,
    std::uint32_t shared_handle) {
    (void)device_state_ea(thread, self,
                          "IDirect3DDevice9::CreateRenderTarget");
    if (out_ea == 0u || !thread.process->memory().wr32(out_ea, 0u)) {
        return kInvalidCall;
    }
    (void)quality;
    (void)lockable;
    if (shared_handle != 0u) return kInvalidCall;
    if (multisample != 0u) return kInvalidCall;
    if (format != kFmtA8R8G8B8 && format != kFmtX8R8G8B8) {
        return kInvalidCall;
    }
    std::uint32_t obj = 0u;
    const std::uint32_t hr = create_surface_object(
        thread, self, width, height, format, kUsageRenderTarget, 0u,
        /*standalone=*/true, /*is_depth=*/false, /*is_backbuffer=*/false,
        &obj);
    if (hr != kSOk) return hr;
    if (!thread.process->memory().wr32(out_ea, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_CreateDepthStencilSurface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t width,
    std::uint32_t height, std::uint32_t format, std::uint32_t multisample,
    std::uint32_t quality, std::uint32_t discard, std::uint32_t out_ea,
    std::uint32_t shared_handle) {
    (void)device_state_ea(thread, self,
                          "IDirect3DDevice9::CreateDepthStencilSurface");
    if (out_ea == 0u || !thread.process->memory().wr32(out_ea, 0u)) {
        return kInvalidCall;
    }
    (void)quality;
    (void)discard;
    if (shared_handle != 0u) return kInvalidCall;
    if (multisample != 0u) return kInvalidCall;
    if (format != kFmtD24S8) return kInvalidCall;
    std::uint32_t obj = 0u;
    const std::uint32_t hr = create_surface_object(
        thread, self, width, height, format, kUsageDepthStencil, 0u,
        /*standalone=*/true, /*is_depth=*/true, /*is_backbuffer=*/false, &obj);
    if (hr != kSOk) return hr;
    if (!thread.process->memory().wr32(out_ea, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_CreateOffscreenPlainSurface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t width,
    std::uint32_t height, std::uint32_t format, std::uint32_t pool,
    std::uint32_t out_ea, std::uint32_t shared_handle) {
    (void)device_state_ea(thread, self,
                          "IDirect3DDevice9::CreateOffscreenPlainSurface");
    if (out_ea == 0u || !thread.process->memory().wr32(out_ea, 0u)) {
        return kInvalidCall;
    }
    if (shared_handle != 0u) return kInvalidCall;
    if (pool > 3u) return kInvalidCall;
    if (bytes_per_pixel(format) == 0u) return kInvalidCall;
    std::uint32_t obj = 0u;
    const std::uint32_t hr = create_surface_object(
        thread, self, width, height, format, 0u, pool, /*standalone=*/true,
        /*is_depth=*/format == kFmtD24S8, /*is_backbuffer=*/false, &obj);
    if (hr != kSOk) return hr;
    if (!thread.process->memory().wr32(out_ea, obj)) {
        (void)thread.process->com().release(thread, obj);
        return kInvalidCall;
    }
    return kSOk;
}

namespace {
bool load_surface_object(ThreadCtx& thread, std::uint32_t self,
                         const char* iface, const char* method,
                         SurfaceState* out, std::uint32_t* out_state_ea) {
    if (thread.process == nullptr) return false;
    if (!thread.process->com().is_interface(self, iface)) return false;
    const std::uint32_t ea = thread.process->com().user_of(self);
    if (ea == 0u || !load_state(thread, ea, kSurfaceMagic, out)) return false;
    if (out_state_ea != nullptr) *out_state_ea = ea;
    return true;
}
}  // namespace

std::uint32_t com_IDirect3DDevice9_UpdateSurface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t src_surface,
    std::uint32_t src_rect_ea, std::uint32_t dst_surface,
    std::uint32_t dst_point_ea) {
    (void)device_state_ea(thread, self, "IDirect3DDevice9::UpdateSurface");
    SurfaceState src{}, dst{};
    if (!load_surface_object(thread, src_surface, "IDirect3DSurface9",
                             "UpdateSurface(src)", &src, nullptr) ||
        !load_surface_object(thread, dst_surface, "IDirect3DSurface9",
                             "UpdateSurface(dst)", &dst, nullptr)) {
        return kInvalidCall;
    }
    std::int32_t l = 0, t = 0, r = static_cast<std::int32_t>(src.width),
                 b = static_cast<std::int32_t>(src.height);
    if (src_rect_ea != 0u &&
        !read_rect(thread, src_rect_ea, &l, &t, &r, &b)) {
        return kInvalidCall;
    }
    if (!valid_rect(l, t, r, b, src.width, src.height)) return kInvalidCall;
    std::int32_t dx = 0, dy = 0;
    if (dst_point_ea != 0u) {
        std::uint32_t pt[2] = {};
        if (!read_guest(thread, dst_point_ea, pt, sizeof(pt))) {
            return kInvalidCall;
        }
        dx = static_cast<std::int32_t>(pt[0]);
        dy = static_cast<std::int32_t>(pt[1]);
    }
    if (!copy_surface_rect_impl(thread, src, l, t, r - l, b - t, dst, dx,
                                dy)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_UpdateTexture(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t src_texture,
    std::uint32_t dst_texture) {
    (void)device_state_ea(thread, self, "IDirect3DDevice9::UpdateTexture");
    SurfaceState src{}, dst{};
    if (!load_surface_object(thread, src_texture, "IDirect3DTexture9",
                             "UpdateTexture(src)", &src, nullptr) ||
        !load_surface_object(thread, dst_texture, "IDirect3DTexture9",
                             "UpdateTexture(dst)", &dst, nullptr)) {
        return kInvalidCall;
    }
    if (src.width != dst.width || src.height != dst.height) {
        return kInvalidCall;
    }
    if (!copy_surface_rect_impl(thread, src, 0, 0,
                                static_cast<std::int32_t>(src.width),
                                static_cast<std::int32_t>(src.height), dst, 0,
                                0)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetRenderTargetData(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t render_target,
    std::uint32_t dst_surface) {
    (void)device_state_ea(thread, self,
                          "IDirect3DDevice9::GetRenderTargetData");
    SurfaceState src{}, dst{};
    if (!load_surface_object(thread, render_target, "IDirect3DSurface9",
                             "GetRenderTargetData(src)", &src, nullptr) ||
        !load_surface_object(thread, dst_surface, "IDirect3DSurface9",
                             "GetRenderTargetData(dst)", &dst, nullptr)) {
        return kInvalidCall;
    }
    if (src.width != dst.width || src.height != dst.height) {
        return kInvalidCall;
    }
    if (!copy_surface_rect_impl(thread, src, 0, 0,
                                static_cast<std::int32_t>(src.width),
                                static_cast<std::int32_t>(src.height), dst, 0,
                                0)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_StretchRect(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t src_surface,
    std::uint32_t src_rect_ea, std::uint32_t dst_surface,
    std::uint32_t dst_rect_ea, std::uint32_t filter) {
    (void)device_state_ea(thread, self, "IDirect3DDevice9::StretchRect");
    (void)filter;
    SurfaceState src{}, dst{};
    if (!load_surface_object(thread, src_surface, "IDirect3DSurface9",
                             "StretchRect(src)", &src, nullptr) ||
        !load_surface_object(thread, dst_surface, "IDirect3DSurface9",
                             "StretchRect(dst)", &dst, nullptr)) {
        return kInvalidCall;
    }
    std::int32_t sl = 0, st = 0, sr = static_cast<std::int32_t>(src.width),
                 sb = static_cast<std::int32_t>(src.height);
    if (src_rect_ea != 0u &&
        !read_rect(thread, src_rect_ea, &sl, &st, &sr, &sb)) {
        return kInvalidCall;
    }
    if (!valid_rect(sl, st, sr, sb, src.width, src.height)) {
        return kInvalidCall;
    }
    std::int32_t dl = 0, dt = 0, dr = static_cast<std::int32_t>(dst.width),
                 db = static_cast<std::int32_t>(dst.height);
    if (dst_rect_ea != 0u &&
        !read_rect(thread, dst_rect_ea, &dl, &dt, &dr, &db)) {
        return kInvalidCall;
    }
    if (!valid_rect(dl, dt, dr, db, dst.width, dst.height)) {
        return kInvalidCall;
    }
    if (sr - sl != dr - dl || sb - st != db - dt) {
        return kInvalidCall;  // 1:1 only on this headless line
    }
    if (!copy_surface_rect_impl(thread, src, sl, st, sr - sl, sb - st, dst, dl,
                                dt)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_ColorFill(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t surface,
                                             std::uint32_t rect_ea,
                                             std::uint32_t color) {
    (void)device_state_ea(thread, self, "IDirect3DDevice9::ColorFill");
    SurfaceState state{};
    if (!load_surface_object(thread, surface, "IDirect3DSurface9",
                             "ColorFill", &state, nullptr)) {
        return kInvalidCall;
    }
    std::int32_t l = 0, t = 0, r = static_cast<std::int32_t>(state.width),
                 b = static_cast<std::int32_t>(state.height);
    if (rect_ea != 0u) {
        if (!read_rect(thread, rect_ea, &l, &t, &r, &b)) {
            return kInvalidCall;
        }
        if (!valid_rect(l, t, r, b, state.width, state.height)) {
            return kInvalidCall;
        }
    }
    fill_surface_rect(thread, state, l, t, r, b,
                      make_pixel(state.format, color));
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetRenderTarget(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t index,
                                                   std::uint32_t surface) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetRenderTarget");
    if (index >= kMaxRenderTargets) return kInvalidCall;
    if (surface != 0u) {
        if (thread.process == nullptr ||
            !thread.process->com().is_interface(surface, "IDirect3DSurface9")) {
            return kInvalidCall;
        }
        if (thread.process->com().add_ref(thread, surface) == 0u) {
            return kInvalidCall;
        }
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    const std::uint32_t old = state.render_targets[index];
    state.render_targets[index] = surface;
    store_state(thread, state_ea, state);
    if (old != 0u) (void)thread.process->com().release(thread, old);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetRenderTarget(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t index,
                                                   std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetRenderTarget");
    if (index >= kMaxRenderTargets) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!add_object_ref_to_out(thread, out_ea, state.render_targets[index])) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetDepthStencilSurface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t surface) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self,
                        "IDirect3DDevice9::SetDepthStencilSurface");
    if (surface != 0u) {
        if (!thread.process->com().is_interface(surface, "IDirect3DSurface9")) {
            return kInvalidCall;
        }
        if (thread.process->com().add_ref(thread, surface) == 0u) {
            return kInvalidCall;
        }
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    const std::uint32_t old = state.depth_stencil;
    state.depth_stencil = surface;
    store_state(thread, state_ea, state);
    if (old != 0u) (void)thread.process->com().release(thread, old);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetDepthStencilSurface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self,
                        "IDirect3DDevice9::GetDepthStencilSurface");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!add_object_ref_to_out(thread, out_ea, state.depth_stencil)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_BeginScene(ThreadCtx& thread,
                                              std::uint32_t self) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::BeginScene");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (state.scene_active != 0u) return kInvalidCall;
    state.scene_active = 1u;
    state.begins += 1u;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_EndScene(ThreadCtx& thread,
                                            std::uint32_t self) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::EndScene");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (state.scene_active == 0u) return kInvalidCall;
    state.scene_active = 0u;
    state.ends += 1u;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_Clear(ThreadCtx& thread,
                                         std::uint32_t self,
                                         std::uint32_t count,
                                         std::uint32_t rects_ea,
                                         std::uint32_t flags,
                                         std::uint32_t color,
                                         std::uint32_t z_bits,
                                         std::uint32_t stencil) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::Clear");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    float z = 0.0f;
    std::memcpy(&z, &z_bits, sizeof(z));
    const std::uint32_t allowed =
        kUsageRenderTarget | kUsageDepthStencil | 4u;  // TARGET | ZBUFFER | STENCIL
    if ((flags & ~allowed) != 0u) return kInvalidCall;
    if (count > 4096u) return kInvalidCall;
    struct RectI32 { std::int32_t l, t, r, b; };
    std::vector<RectI32> rects;
    if (count != 0u) {
        if (rects_ea == 0u || !readable_guest(thread, rects_ea, count * 16u)) {
            return kInvalidCall;
        }
        rects.reserve(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            RectI32 rect{};
            if (!read_rect(thread, rects_ea + i * 16u, &rect.l, &rect.t,
                           &rect.r, &rect.b)) {
                return kInvalidCall;
            }
            rects.push_back(rect);
        }
    }
    if ((flags & kUsageRenderTarget) != 0u) {
        std::uint32_t target_obj = state.render_targets[0];
        if (target_obj == 0u) target_obj = state.backbuffer_obj;
        SurfaceState target{};
        if (target_obj == 0u ||
            !load_surface_object(thread, target_obj, "IDirect3DSurface9",
                                 "Clear(target)", &target, nullptr)) {
            return kInvalidCall;
        }
        if (target.pixels == 0u) return kInvalidCall;
        const std::uint32_t pixel = make_pixel(target.format, color);
        if (count == 0u) {
            fill_surface_rect(thread, target, 0, 0,
                              static_cast<std::int32_t>(target.width),
                              static_cast<std::int32_t>(target.height), pixel);
        } else {
            for (const auto& rect : rects) {
                if (rect.r <= rect.l || rect.b <= rect.t) continue;
                fill_surface_rect(thread, target, rect.l, rect.t, rect.r,
                                  rect.b, pixel);
            }
        }
    }
    if ((flags & (kUsageDepthStencil | 4u)) != 0u) {
        const std::uint32_t depth_obj =
            state.depth_stencil != 0u ? state.depth_stencil : state.depth_obj;
        if (depth_obj != 0u) {
            SurfaceState depth{};
            if (load_surface_object(thread, depth_obj, "IDirect3DSurface9",
                                    "Clear(depth)", &depth, nullptr) &&
                depth.pixels != 0u) {
                float clamped = z;
                if (!(clamped >= 0.0f)) clamped = 0.0f;  // catches NaN
                if (clamped > 1.0f) clamped = 1.0f;
                const std::uint32_t depth_bits =
                    static_cast<std::uint32_t>(clamped * 16777215.0f) &
                    0x00FFFFFFu;
                const std::uint32_t packed =
                    (depth_bits << 8) | (stencil & 0xFFu);
                fill_surface_rect(thread, depth, 0, 0,
                                  static_cast<std::int32_t>(depth.width),
                                  static_cast<std::int32_t>(depth.height),
                                  packed);
            }
        }
    }
    ++state.clears;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetTransform(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t state_index,
                                                std::uint32_t matrix_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetTransform");
    if (state_index >= kMaxTransformStates) return kInvalidCall;
    std::uint32_t matrix[16] = {};
    if (!read_guest(thread, matrix_ea, matrix, sizeof(matrix))) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    std::memcpy(state.transform[state_index], matrix, sizeof(matrix));
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetTransform(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t state_index,
                                                std::uint32_t matrix_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetTransform");
    if (state_index >= kMaxTransformStates) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!write_guest(thread, matrix_ea, state.transform[state_index],
                     sizeof(state.transform[0]))) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_MultiplyTransform(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t state_index,
    std::uint32_t matrix_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::MultiplyTransform");
    if (state_index >= kMaxTransformStates) return kInvalidCall;
    std::uint32_t matrix[16] = {};
    if (!read_guest(thread, matrix_ea, matrix, sizeof(matrix))) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    std::uint32_t result[16] = {};
    multiply_matrices(state.transform[state_index], matrix, result);
    std::memcpy(state.transform[state_index], result, sizeof(result));
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetViewport(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t viewport_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetViewport");
    std::uint32_t viewport[6] = {};
    if (!read_guest(thread, viewport_ea, viewport, sizeof(viewport))) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    std::memcpy(state.viewport, viewport, sizeof(viewport));
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetViewport(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t viewport_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetViewport");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!write_guest(thread, viewport_ea, state.viewport,
                     sizeof(state.viewport))) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetMaterial(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t material_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetMaterial");
    std::uint32_t material[17] = {};
    if (!read_guest(thread, material_ea, material, sizeof(material))) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    std::memcpy(state.material, material, sizeof(material));
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetMaterial(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t material_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetMaterial");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!write_guest(thread, material_ea, state.material,
                     sizeof(state.material))) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetLight(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t index,
                                            std::uint32_t light_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetLight");
    if (index >= kMaxLights) return kInvalidCall;
    std::uint32_t light[26] = {};
    if (!read_guest(thread, light_ea, light, sizeof(light))) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    std::memcpy(state.lights[index], light, sizeof(light));
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetLight(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t index,
                                            std::uint32_t light_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetLight");
    if (index >= kMaxLights) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!write_guest(thread, light_ea, state.lights[index],
                     sizeof(state.lights[0]))) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_LightEnable(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t index,
                                               std::uint32_t enable) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::LightEnable");
    if (index >= kMaxLights) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    state.light_enable[index] = enable != 0u ? 1u : 0u;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetLightEnable(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t index,
                                                  std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetLightEnable");
    if (index >= kMaxLights) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    return write_u32_out(thread, out_ea, state.light_enable[index]);
}

std::uint32_t com_IDirect3DDevice9_SetRenderState(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t state_index,
                                                  std::uint32_t value) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetRenderState");
    if (state_index >= kRenderStateCount) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    state.render_state[state_index] = value;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetRenderState(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t state_index,
                                                  std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetRenderState");
    if (state_index >= kRenderStateCount) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    return write_u32_out(thread, out_ea, state.render_state[state_index]);
}

std::uint32_t com_IDirect3DDevice9_GetTexture(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t stage,
                                              std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetTexture");
    if (stage >= kMaxTextures) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!add_object_ref_to_out(thread, out_ea, state.bound_textures[stage])) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetTexture(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t stage,
                                              std::uint32_t texture) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetTexture");
    if (stage >= kMaxTextures) return kInvalidCall;
    if (texture != 0u) {
        if (!thread.process->com().is_interface(texture,
                                                "IDirect3DTexture9")) {
            return kInvalidCall;
        }
        if (thread.process->com().add_ref(thread, texture) == 0u) {
            return kInvalidCall;
        }
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    const std::uint32_t old = state.bound_textures[stage];
    state.bound_textures[stage] = texture;
    store_state(thread, state_ea, state);
    if (old != 0u) (void)thread.process->com().release(thread, old);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetTextureStageState(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t stage,
    std::uint32_t type, std::uint32_t out_ea) {
    const std::uint32_t state_ea = device_state_ea(
        thread, self, "IDirect3DDevice9::GetTextureStageState");
    if (stage >= kMaxTextures || type >= kTextureStageStateCount) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    return write_u32_out(thread, out_ea, state.stage_state[stage][type]);
}

std::uint32_t com_IDirect3DDevice9_SetTextureStageState(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t stage,
    std::uint32_t type, std::uint32_t value) {
    const std::uint32_t state_ea = device_state_ea(
        thread, self, "IDirect3DDevice9::SetTextureStageState");
    if (stage >= kMaxTextures || type >= kTextureStageStateCount) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    state.stage_state[stage][type] = value;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetSamplerState(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t sampler,
    std::uint32_t type, std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetSamplerState");
    if (sampler >= kMaxTextures || type >= kSamplerStateCount) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    return write_u32_out(thread, out_ea, state.sampler_state[sampler][type]);
}

std::uint32_t com_IDirect3DDevice9_SetSamplerState(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t sampler,
    std::uint32_t type, std::uint32_t value) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetSamplerState");
    if (sampler >= kMaxTextures || type >= kSamplerStateCount) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    state.sampler_state[sampler][type] = value;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_ValidateDevice(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t out_ea) {
    (void)device_state_ea(thread, self,
                          "IDirect3DDevice9::ValidateDevice");
    return write_u32_out(thread, out_ea, 1u);
}

std::uint32_t com_IDirect3DDevice9_SetScissorRect(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t rect_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetScissorRect");
    std::uint32_t rect[4] = {};
    if (!read_guest(thread, rect_ea, rect, sizeof(rect))) {
        return kInvalidCall;
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    std::memcpy(state.scissor, rect, sizeof(rect));
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetScissorRect(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t rect_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetScissorRect");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!write_guest(thread, rect_ea, state.scissor, sizeof(state.scissor))) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetSoftwareVertexProcessing(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t enable) {
    const std::uint32_t state_ea = device_state_ea(
        thread, self, "IDirect3DDevice9::SetSoftwareVertexProcessing");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    state.software_vp = enable != 0u ? 1u : 0u;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetSoftwareVertexProcessing(
    ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t state_ea = device_state_ea(
        thread, self, "IDirect3DDevice9::GetSoftwareVertexProcessing");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    return state.software_vp != 0u ? 1u : 0u;
}

std::uint32_t com_IDirect3DDevice9_SetFVF(ThreadCtx& thread,
                                          std::uint32_t self,
                                          std::uint32_t fvf) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetFVF");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    state.fvf = fvf;
    store_state(thread, state_ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetFVF(ThreadCtx& thread,
                                          std::uint32_t self,
                                          std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetFVF");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    return write_u32_out(thread, out_ea, state.fvf);
}

std::uint32_t com_IDirect3DDevice9_SetStreamSource(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t stream,
    std::uint32_t vertex_buffer, std::uint32_t offset, std::uint32_t stride) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetStreamSource");
    if (stream >= kMaxStreams) return kInvalidCall;
    if (vertex_buffer != 0u) {
        if (!thread.process->com().is_interface(
                vertex_buffer, "IDirect3DVertexBuffer9")) {
            return kInvalidCall;
        }
        if (thread.process->com().add_ref(thread, vertex_buffer) == 0u) {
            return kInvalidCall;
        }
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    const std::uint32_t old = state.streams[stream][0];
    state.streams[stream][0] = vertex_buffer;
    state.streams[stream][1] = offset;
    state.streams[stream][2] = stride;
    store_state(thread, state_ea, state);
    if (old != 0u) (void)thread.process->com().release(thread, old);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetStreamSource(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t stream,
    std::uint32_t out_vb_ea, std::uint32_t out_offset_ea,
    std::uint32_t out_stride_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetStreamSource");
    if (stream >= kMaxStreams) return kInvalidCall;
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    auto& memory = thread.process->memory();
    if (out_vb_ea == 0u || out_offset_ea == 0u || out_stride_ea == 0u) {
        return kInvalidCall;
    }
    if (!memory.wr32(out_offset_ea, state.streams[stream][1]) ||
        !memory.wr32(out_stride_ea, state.streams[stream][2])) {
        return kInvalidCall;
    }
    if (!add_object_ref_to_out(thread, out_vb_ea, state.streams[stream][0])) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_SetIndices(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t index_buffer) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::SetIndices");
    if (index_buffer != 0u) {
        if (!thread.process->com().is_interface(index_buffer,
                                                "IDirect3DIndexBuffer9")) {
            return kInvalidCall;
        }
        if (thread.process->com().add_ref(thread, index_buffer) == 0u) {
            return kInvalidCall;
        }
    }
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    const std::uint32_t old = state.indices;
    state.indices = index_buffer;
    store_state(thread, state_ea, state);
    if (old != 0u) (void)thread.process->com().release(thread, old);
    return kSOk;
}

std::uint32_t com_IDirect3DDevice9_GetIndices(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t out_ea) {
    const std::uint32_t state_ea =
        device_state_ea(thread, self, "IDirect3DDevice9::GetIndices");
    DeviceState state{};
    load_state(thread, state_ea, kDevMagic, &state);
    if (!add_object_ref_to_out(thread, out_ea, state.indices)) {
        return kInvalidCall;
    }
    return kSOk;
}

// ---------------------------------------------------------------------------
// IDirect3DTexture9
// ---------------------------------------------------------------------------

std::uint32_t com_IDirect3DTexture9_QueryInterface(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t riid,
                                                   std::uint32_t ppv) {
    (void)require_iface(thread, self, "IDirect3DTexture9",
                        "IDirect3DTexture9::QueryInterface");
    return common_query_interface(thread, self, riid, ppv,
                                  kIidDirect3DTexture9,
                                  "IDirect3DTexture9::QueryInterface");
}

std::uint32_t com_IDirect3DTexture9_GetDevice(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t out_ea) {
    SurfaceState state{};
    if (!load_surface_object(thread, self, "IDirect3DTexture9",
                             "IDirect3DTexture9::GetDevice", &state, nullptr)) {
        return kInvalidCall;
    }
    if (!add_object_ref_to_out(thread, out_ea, state.device)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DTexture9_GetType(ThreadCtx& thread,
                                            std::uint32_t self) {
    (void)surface_state_ea(thread, self, "IDirect3DTexture9",
                           "IDirect3DTexture9::GetType");
    return kRTypeTexture;
}

std::uint32_t com_IDirect3DTexture9_GetLevelCount(ThreadCtx& thread,
                                                  std::uint32_t self) {
    const std::uint32_t ea = surface_state_ea(
        thread, self, "IDirect3DTexture9", "IDirect3DTexture9::GetLevelCount");
    SurfaceState state{};
    load_state(thread, ea, kSurfaceMagic, &state);
    return state.levels;
}

std::uint32_t com_IDirect3DTexture9_GetLevelDesc(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t level,
                                                 std::uint32_t desc_ea) {
    const std::uint32_t ea = surface_state_ea(
        thread, self, "IDirect3DTexture9", "IDirect3DTexture9::GetLevelDesc");
    if (level != 0u || !readable_guest(thread, desc_ea, kSurfaceDescBytes)) {
        return kInvalidCall;
    }
    SurfaceState state{};
    load_state(thread, ea, kSurfaceMagic, &state);
    write_surface_desc(thread, desc_ea, state, kRTypeTexture);
    return kSOk;
}

std::uint32_t com_IDirect3DTexture9_GetSurfaceLevel(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t level,
    std::uint32_t out_ea) {
    const std::uint32_t tex_ea = surface_state_ea(
        thread, self, "IDirect3DTexture9",
        "IDirect3DTexture9::GetSurfaceLevel");
    if (level != 0u || out_ea == 0u ||
        !thread.process->memory().wr32(out_ea, 0u)) {
        return kInvalidCall;
    }
    SurfaceState tex{};
    load_state(thread, tex_ea, kSurfaceMagic, &tex);
    if (thread.process->com().add_ref(thread, self) == 0u) {
        return kInvalidCall;
    }
    const std::uint32_t surface_state_ea = create_surface_state_block(
        thread, tex.device, tex.width, tex.height, tex.format, tex.usage,
        tex.pool, /*own_pixels=*/false, /*standalone=*/false,
        /*is_depth=*/false, /*is_backbuffer=*/false, /*is_texture=*/false,
        /*parent_texture=*/self, /*shared_pixels=*/tex.pixels);
    if (surface_state_ea == 0u) {
        (void)thread.process->com().release(thread, self);
        return kOutOfMemory;
    }
    const ComVtableSpec* spec = find_com_vtable("IDirect3DSurface9");
    if (spec == nullptr) {
        destroy_surface_state(thread, surface_state_ea);
        return kFail;
    }
    const std::uint32_t surface_obj = thread.process->com().create_object(
        thread, spec, surface_state_ea, &destroy_surface_state);
    if (surface_obj == 0u) {
        destroy_surface_state(thread, surface_state_ea);
        return kFail;
    }
    SurfaceState surface{};
    if (load_state(thread, surface_state_ea, kSurfaceMagic, &surface)) {
        surface.object = surface_obj;
        store_state(thread, surface_state_ea, surface);
    }
    if (!thread.process->memory().wr32(out_ea, surface_obj)) {
        (void)thread.process->com().release(thread, surface_obj);
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DTexture9_LockRect(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t level,
                                             std::uint32_t locked_rect_ea,
                                             std::uint32_t rect_ea,
                                             std::uint32_t flags) {
    (void)surface_state_ea(thread, self, "IDirect3DTexture9",
                           "IDirect3DTexture9::LockRect");
    if (level != 0u) return kInvalidCall;
    if (!read_surface_locked_rect(thread,
                                  "IDirect3DTexture9::LockRect", self,
                                  "IDirect3DTexture9", locked_rect_ea,
                                  rect_ea, flags, nullptr)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DTexture9_UnlockRect(ThreadCtx& thread,
                                               std::uint32_t self,
                                               std::uint32_t level) {
    const std::uint32_t ea = surface_state_ea(
        thread, self, "IDirect3DTexture9", "IDirect3DTexture9::UnlockRect");
    if (level != 0u) return kInvalidCall;
    SurfaceState state{};
    load_state(thread, ea, kSurfaceMagic, &state);
    if (state.locked == 0u) return kInvalidCall;
    state.locked = 0u;
    state.lock_flags = 0u;
    state.content_version += 1u;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DTexture9_AddDirtyRect(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t rect_ea) {
    const std::uint32_t ea = surface_state_ea(
        thread, self, "IDirect3DTexture9",
        "IDirect3DTexture9::AddDirtyRect");
    SurfaceState state{};
    load_state(thread, ea, kSurfaceMagic, &state);
    if (rect_ea != 0u) {
        std::int32_t l = 0, t = 0, r = 0, b = 0;
        if (!read_rect(thread, rect_ea, &l, &t, &r, &b)) {
            return kInvalidCall;
        }
        if (!valid_rect(l, t, r, b, state.width, state.height)) {
            return kInvalidCall;
        }
    }
    state.content_version += 1u;
    store_state(thread, ea, state);
    return kSOk;
}

// ---------------------------------------------------------------------------
// IDirect3DSurface9
// ---------------------------------------------------------------------------

std::uint32_t com_IDirect3DSurface9_QueryInterface(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t riid,
                                                   std::uint32_t ppv) {
    (void)require_iface(thread, self, "IDirect3DSurface9",
                        "IDirect3DSurface9::QueryInterface");
    return common_query_interface(thread, self, riid, ppv,
                                  kIidDirect3DSurface9,
                                  "IDirect3DSurface9::QueryInterface");
}

std::uint32_t com_IDirect3DSurface9_GetDevice(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t out_ea) {
    SurfaceState state{};
    if (!load_surface_object(thread, self, "IDirect3DSurface9",
                             "IDirect3DSurface9::GetDevice", &state, nullptr)) {
        return kInvalidCall;
    }
    if (!add_object_ref_to_out(thread, out_ea, state.device)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DSurface9_GetType(ThreadCtx& thread,
                                            std::uint32_t self) {
    (void)surface_state_ea(thread, self, "IDirect3DSurface9",
                           "IDirect3DSurface9::GetType");
    return kRTypeSurface;
}

std::uint32_t com_IDirect3DSurface9_GetDesc(ThreadCtx& thread,
                                            std::uint32_t self,
                                            std::uint32_t desc_ea) {
    const std::uint32_t ea = surface_state_ea(
        thread, self, "IDirect3DSurface9", "IDirect3DSurface9::GetDesc");
    if (!readable_guest(thread, desc_ea, kSurfaceDescBytes)) {
        return kInvalidCall;
    }
    SurfaceState state{};
    load_state(thread, ea, kSurfaceMagic, &state);
    write_surface_desc(thread, desc_ea, state, kRTypeSurface);
    return kSOk;
}

std::uint32_t com_IDirect3DSurface9_LockRect(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t locked_rect_ea,
                                             std::uint32_t rect_ea,
                                             std::uint32_t flags) {
    (void)surface_state_ea(thread, self, "IDirect3DSurface9",
                           "IDirect3DSurface9::LockRect");
    if (!read_surface_locked_rect(thread,
                                  "IDirect3DSurface9::LockRect", self,
                                  "IDirect3DSurface9", locked_rect_ea,
                                  rect_ea, flags, nullptr)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DSurface9_UnlockRect(ThreadCtx& thread,
                                               std::uint32_t self) {
    const std::uint32_t ea = surface_state_ea(
        thread, self, "IDirect3DSurface9", "IDirect3DSurface9::UnlockRect");
    SurfaceState state{};
    load_state(thread, ea, kSurfaceMagic, &state);
    if (state.locked == 0u) return kInvalidCall;
    state.locked = 0u;
    state.lock_flags = 0u;
    state.content_version += 1u;
    store_state(thread, ea, state);
    return kSOk;
}

// ---------------------------------------------------------------------------
// IDirect3DVertexBuffer9 / IDirect3DIndexBuffer9
// ---------------------------------------------------------------------------

std::uint32_t com_IDirect3DVertexBuffer9_QueryInterface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t riid,
    std::uint32_t ppv) {
    (void)require_iface(thread, self, "IDirect3DVertexBuffer9",
                        "IDirect3DVertexBuffer9::QueryInterface");
    return common_query_interface(thread, self, riid, ppv,
                                  kIidDirect3DVertexBuffer9,
                                  "IDirect3DVertexBuffer9::QueryInterface");
}

std::uint32_t com_IDirect3DVertexBuffer9_GetDevice(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t out_ea) {
    const std::uint32_t ea = buffer_state_ea(
        thread, self, "IDirect3DVertexBuffer9",
        "IDirect3DVertexBuffer9::GetDevice");
    BufferState state{};
    load_state(thread, ea, kBufferMagic, &state);
    if (!add_object_ref_to_out(thread, out_ea, state.device)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DVertexBuffer9_GetType(ThreadCtx& thread,
                                                 std::uint32_t self) {
    (void)buffer_state_ea(thread, self, "IDirect3DVertexBuffer9",
                          "IDirect3DVertexBuffer9::GetType");
    return kRTypeVertexBuffer;
}

std::uint32_t com_IDirect3DVertexBuffer9_Lock(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t offset,
                                              std::uint32_t size,
                                              std::uint32_t out_data_ea,
                                              std::uint32_t flags) {
    const std::uint32_t ea =
        buffer_state_ea(thread, self, "IDirect3DVertexBuffer9",
                        "IDirect3DVertexBuffer9::Lock");
    BufferState state{};
    load_state(thread, ea, kBufferMagic, &state);
    if (state.locked != 0u) return kInvalidCall;
    if (out_data_ea == 0u) return kInvalidCall;
    if (offset > state.length) return kInvalidCall;
    const std::uint32_t avail = state.length - offset;
    if (size > avail) return kInvalidCall;
    if (!thread.process->memory().wr32(out_data_ea, state.data + offset)) {
        return kInvalidCall;
    }
    state.locked = 1u;
    state.lock_offset = offset;
    state.lock_size = size == 0u ? avail : size;
    (void)flags;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DVertexBuffer9_Unlock(ThreadCtx& thread,
                                                std::uint32_t self) {
    const std::uint32_t ea =
        buffer_state_ea(thread, self, "IDirect3DVertexBuffer9",
                        "IDirect3DVertexBuffer9::Unlock");
    BufferState state{};
    load_state(thread, ea, kBufferMagic, &state);
    if (state.locked == 0u) return kInvalidCall;
    state.locked = 0u;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DVertexBuffer9_GetDesc(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t desc_ea) {
    const std::uint32_t ea = buffer_state_ea(
        thread, self, "IDirect3DVertexBuffer9",
        "IDirect3DVertexBuffer9::GetDesc");
    BufferState state{};
    load_state(thread, ea, kBufferMagic, &state);
    std::uint32_t desc[6] = {kFmtVertexData, kRTypeVertexBuffer, state.usage,
                             state.pool, state.length, state.fvf_or_format};
    if (!write_guest(thread, desc_ea, desc, sizeof(desc))) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DIndexBuffer9_QueryInterface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t riid,
    std::uint32_t ppv) {
    (void)require_iface(thread, self, "IDirect3DIndexBuffer9",
                        "IDirect3DIndexBuffer9::QueryInterface");
    return common_query_interface(thread, self, riid, ppv,
                                  kIidDirect3DIndexBuffer9,
                                  "IDirect3DIndexBuffer9::QueryInterface");
}

std::uint32_t com_IDirect3DIndexBuffer9_GetDevice(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t out_ea) {
    const std::uint32_t ea =
        buffer_state_ea(thread, self, "IDirect3DIndexBuffer9",
                        "IDirect3DIndexBuffer9::GetDevice");
    BufferState state{};
    load_state(thread, ea, kBufferMagic, &state);
    if (!add_object_ref_to_out(thread, out_ea, state.device)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DIndexBuffer9_GetType(ThreadCtx& thread,
                                                std::uint32_t self) {
    (void)buffer_state_ea(thread, self, "IDirect3DIndexBuffer9",
                          "IDirect3DIndexBuffer9::GetType");
    return kRTypeIndexBuffer;
}

std::uint32_t com_IDirect3DIndexBuffer9_Lock(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t offset,
                                             std::uint32_t size,
                                             std::uint32_t out_data_ea,
                                             std::uint32_t flags) {
    const std::uint32_t ea =
        buffer_state_ea(thread, self, "IDirect3DIndexBuffer9",
                        "IDirect3DIndexBuffer9::Lock");
    BufferState state{};
    load_state(thread, ea, kBufferMagic, &state);
    if (state.locked != 0u) return kInvalidCall;
    if (out_data_ea == 0u) return kInvalidCall;
    if (offset > state.length) return kInvalidCall;
    const std::uint32_t avail = state.length - offset;
    if (size > avail) return kInvalidCall;
    if (!thread.process->memory().wr32(out_data_ea, state.data + offset)) {
        return kInvalidCall;
    }
    state.locked = 1u;
    state.lock_offset = offset;
    state.lock_size = size == 0u ? avail : size;
    (void)flags;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DIndexBuffer9_Unlock(ThreadCtx& thread,
                                               std::uint32_t self) {
    const std::uint32_t ea =
        buffer_state_ea(thread, self, "IDirect3DIndexBuffer9",
                        "IDirect3DIndexBuffer9::Unlock");
    BufferState state{};
    load_state(thread, ea, kBufferMagic, &state);
    if (state.locked == 0u) return kInvalidCall;
    state.locked = 0u;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_IDirect3DIndexBuffer9_GetDesc(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t desc_ea) {
    const std::uint32_t ea = buffer_state_ea(
        thread, self, "IDirect3DIndexBuffer9",
        "IDirect3DIndexBuffer9::GetDesc");
    BufferState state{};
    load_state(thread, ea, kBufferMagic, &state);
    std::uint32_t desc[5] = {state.fvf_or_format, kRTypeIndexBuffer,
                             state.usage, state.pool, state.length};
    if (!write_guest(thread, desc_ea, desc, sizeof(desc))) {
        return kInvalidCall;
    }
    return kSOk;
}

// ---------------------------------------------------------------------------
// IDirect3DSwapChain9
// ---------------------------------------------------------------------------

namespace {
std::uint32_t swap_state_ea(ThreadCtx& thread, std::uint32_t self,
                            const char* method) {
    const std::uint32_t ea = require_iface(thread, self,
                                           "IDirect3DSwapChain9", method);
    SwapState state{};
    if (ea == 0u || !load_state(thread, ea, kSwapMagic, &state)) {
        com_abort(method, "swap chain state block is missing/invalid", ea);
    }
    return ea;
}
}  // namespace

std::uint32_t com_IDirect3DSwapChain9_QueryInterface(ThreadCtx& thread,
                                                     std::uint32_t self,
                                                     std::uint32_t riid,
                                                     std::uint32_t ppv) {
    (void)require_iface(thread, self, "IDirect3DSwapChain9",
                        "IDirect3DSwapChain9::QueryInterface");
    return common_query_interface(thread, self, riid, ppv,
                                  kIidDirect3DSwapChain9,
                                  "IDirect3DSwapChain9::QueryInterface");
}

std::uint32_t com_IDirect3DSwapChain9_Present(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t src_rect,
    std::uint32_t dst_rect, std::uint32_t window_override,
    std::uint32_t dirty_region, std::uint32_t flags) {
    const std::uint32_t ea =
        swap_state_ea(thread, self, "IDirect3DSwapChain9::Present");
    SwapState swap{};
    load_state(thread, ea, kSwapMagic, &swap);
    if (!is_device_object(thread, swap.device)) return kInvalidCall;
    const std::uint32_t dev_ea =
        thread.process->com().user_of(swap.device);
    DeviceState dev{};
    if (dev_ea == 0u || !load_state(thread, dev_ea, kDevMagic, &dev)) {
        return kInvalidCall;
    }
    (void)src_rect;
    (void)dst_rect;
    (void)window_override;
    (void)dirty_region;
    (void)flags;
    dev.presents += 1u;
    store_state(thread, dev_ea, dev);
    present_backbuffer(thread, dev);
    return kSOk;
}

std::uint32_t com_IDirect3DSwapChain9_GetBackBuffer(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t back_buffer,
    std::uint32_t type, std::uint32_t out_ea) {
    const std::uint32_t ea = swap_state_ea(
        thread, self, "IDirect3DSwapChain9::GetBackBuffer");
    SwapState swap{};
    load_state(thread, ea, kSwapMagic, &swap);
    if (back_buffer != 0u || type != 0u) return kInvalidCall;
    if (!is_device_object(thread, swap.device)) return kInvalidCall;
    const std::uint32_t dev_ea =
        thread.process->com().user_of(swap.device);
    DeviceState dev{};
    if (dev_ea == 0u || !load_state(thread, dev_ea, kDevMagic, &dev)) {
        return kInvalidCall;
    }
    if (!add_object_ref_to_out(thread, out_ea, dev.backbuffer_obj)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DSwapChain9_GetDisplayMode(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea) {
    (void)swap_state_ea(thread, self,
                        "IDirect3DSwapChain9::GetDisplayMode");
    if (!readable_guest(thread, out_ea, kDisplayModeBytes)) {
        return kInvalidCall;
    }
    write_display_mode(thread, out_ea);
    return kSOk;
}

std::uint32_t com_IDirect3DSwapChain9_GetDevice(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t out_ea) {
    const std::uint32_t ea =
        swap_state_ea(thread, self, "IDirect3DSwapChain9::GetDevice");
    SwapState swap{};
    load_state(thread, ea, kSwapMagic, &swap);
    if (!add_object_ref_to_out(thread, out_ea, swap.device)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_IDirect3DSwapChain9_GetPresentParameters(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea) {
    const std::uint32_t ea = swap_state_ea(
        thread, self, "IDirect3DSwapChain9::GetPresentParameters");
    SwapState swap{};
    load_state(thread, ea, kSwapMagic, &swap);
    if (!is_device_object(thread, swap.device)) return kInvalidCall;
    const std::uint32_t dev_ea =
        thread.process->com().user_of(swap.device);
    DeviceState dev{};
    if (dev_ea == 0u || !load_state(thread, dev_ea, kDevMagic, &dev)) {
        return kInvalidCall;
    }
    if (!write_guest(thread, out_ea, dev.present_params,
                     kPresentParamsBytes)) {
        return kInvalidCall;
    }
    return kSOk;
}

}  // namespace age::runtime::win32::d3d9

// ---------------------------------------------------------------------------
// ID3DXSprite (d3dx9_43 namespace, headless state machine)
// ---------------------------------------------------------------------------

namespace age::runtime::win32::d3dx9_43 {
namespace {

using namespace ::age::runtime::win32::d3d9;

std::uint32_t sprite_state_ea(ThreadCtx& thread, std::uint32_t self,
                              const char* method) {
    const std::uint32_t ea =
        require_iface(thread, self, "ID3DXSprite", method);
    SpriteState state{};
    if (ea == 0u || !load_state(thread, ea, kSpriteMagic, &state)) {
        com_abort(method, "sprite state block is missing/invalid", ea);
    }
    return ea;
}

std::uint32_t sprite_device_for(ThreadCtx& thread, const SpriteState& state,
                                const char* method) {
    if (!is_device_object(thread, state.device)) {
        com_abort(method, "sprite device object is no longer alive",
                  state.device);
    }
    return state.device;
}

}  // namespace

std::uint32_t com_ID3DXSprite_QueryInterface(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t riid,
                                             std::uint32_t ppv) {
    (void)require_iface(thread, self, "ID3DXSprite",
                        "ID3DXSprite::QueryInterface");
    return common_query_interface(thread, self, riid, ppv, kIidID3DXSprite,
                                  "ID3DXSprite::QueryInterface");
}

std::uint32_t com_ID3DXSprite_GetDevice(ThreadCtx& thread,
                                        std::uint32_t self,
                                        std::uint32_t out_ea) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::GetDevice");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    const std::uint32_t device =
        sprite_device_for(thread, state, "ID3DXSprite::GetDevice");
    if (!add_object_ref_to_out(thread, out_ea, device)) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_ID3DXSprite_GetTransform(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t matrix_ea) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::GetTransform");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    if (!write_guest(thread, matrix_ea, state.matrix, sizeof(state.matrix))) {
        return kInvalidCall;
    }
    return kSOk;
}

std::uint32_t com_ID3DXSprite_SetTransform(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t matrix_ea) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::SetTransform");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    if (matrix_ea == 0u) {
        matrix_identity(state.matrix);
        store_state(thread, ea, state);
        return kSOk;
    }
    std::uint32_t matrix[16] = {};
    if (!read_guest(thread, matrix_ea, matrix, sizeof(matrix))) {
        return kInvalidCall;
    }
    std::memcpy(state.matrix, matrix, sizeof(matrix));
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_ID3DXSprite_Begin(ThreadCtx& thread, std::uint32_t self,
                                    std::uint32_t flags) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::Begin");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    if (state.drawing != 0u) return kInvalidCall;
    state.drawing = 1u;
    state.flags = flags;
    state.batch_count = 0u;
    state.begins += 1u;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_ID3DXSprite_Draw(ThreadCtx& thread, std::uint32_t self,
                                   std::uint32_t texture,
                                   std::uint32_t rect_ea,
                                   std::uint32_t center_ea,
                                   std::uint32_t position_ea,
                                   std::uint32_t color) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::Draw");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    if (state.drawing == 0u) return kInvalidCall;
    if (texture != 0u) {
        SurfaceState tex{};
        if (!load_surface_object(thread, texture, "IDirect3DTexture9",
                                 "ID3DXSprite::Draw(texture)", &tex,
                                 nullptr)) {
            return kInvalidCall;
        }
        if (tex.device != state.device) return kInvalidCall;
    }
    if (rect_ea != 0u && !readable_guest(thread, rect_ea, 16u)) {
        return kInvalidCall;
    }
    if (center_ea != 0u && !readable_guest(thread, center_ea, 12u)) {
        return kInvalidCall;
    }
    if (position_ea != 0u && !readable_guest(thread, position_ea, 12u)) {
        return kInvalidCall;
    }
    (void)color;
    state.draws += 1u;
    state.batch_count += 1u;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_ID3DXSprite_Flush(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::Flush");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    if (state.drawing == 0u) return kInvalidCall;
    state.flushes += 1u;
    state.batch_count = 0u;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_ID3DXSprite_End(ThreadCtx& thread, std::uint32_t self) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::End");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    if (state.drawing == 0u) return kSOk;  // idempotent empty batch close
    state.drawing = 0u;
    state.batch_count = 0u;
    state.ends += 1u;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_ID3DXSprite_OnLostDevice(ThreadCtx& thread,
                                           std::uint32_t self) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::OnLostDevice");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    state.lost += 1u;
    state.drawing = 0u;
    state.batch_count = 0u;
    store_state(thread, ea, state);
    return kSOk;
}

std::uint32_t com_ID3DXSprite_OnResetDevice(ThreadCtx& thread,
                                            std::uint32_t self) {
    const std::uint32_t ea =
        sprite_state_ea(thread, self, "ID3DXSprite::OnResetDevice");
    SpriteState state{};
    load_state(thread, ea, kSpriteMagic, &state);
    state.resets += 1u;
    store_state(thread, ea, state);
    return kSOk;
}

}  // namespace age::runtime::win32::d3dx9_43
