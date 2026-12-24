#pragma once

// Shared internal D3D9 state layout used by d3d9_com.cpp, d3d9_pipeline.cpp
// and d3dx9_sprite.cpp.  All state blocks live in committed guest memory;
// the COM registry only stores their EA in the object user slot.

#include <cstdint>
#include <cstring>

#include "runtime/com.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"

namespace age::runtime::win32::d3d9 {

constexpr std::uint32_t kSOk = 0x00000000u;
constexpr std::uint32_t kNoInterface = 0x80004002u;
constexpr std::uint32_t kInvalidArg = 0x80070057u;
constexpr std::uint32_t kFail = 0x80004005u;
constexpr std::uint32_t kOutOfMemory = 0x8007000Eu;
constexpr std::uint32_t kInvalidCall = 0x8876086Cu;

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
constexpr std::uint32_t kStateBlockHandleMagic = 0x39304253u;  // 'SB09'
constexpr std::uint32_t kStateBlockHandleBytes = 16u;
constexpr std::uint32_t kStateBlockHandleDevice = 4u;
constexpr std::uint32_t kStateBlockHandleSerial = 8u;
constexpr std::uint32_t kStateBlockHandleType = 12u;
constexpr std::uint32_t kVertexDeclMagic = 0x4C434456u;  // 'VDCL'
constexpr std::uint32_t kVertexDeclHeaderBytes = 12u;
constexpr std::uint32_t kVertexDeclDevice = 4u;
constexpr std::uint32_t kVertexDeclBytes = 8u;
constexpr std::uint32_t kVertexDeclData = 12u;

constexpr std::uint32_t kFmtVertexData = 100u;
constexpr std::uint32_t kFmtIndex16 = 101u;
constexpr std::uint32_t kFmtIndex32 = 102u;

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

    // ---- D3D9 consumer-layer additions (appended; existing offsets intact) ----
    std::uint32_t pipeline_state;       // optional 'DL01' marker block EA
    std::uint32_t vertex_decl;          // bound IDirect3DVertexDeclaration9 object EA
    std::uint32_t vertex_decl_gen;
    std::uint32_t stream_gens[kMaxStreams];
    std::uint32_t indices_gen;
    std::uint32_t draw_calls;
    std::uint32_t draws;
    std::uint32_t skipped_draws;
    std::uint32_t triangles;
    std::uint32_t rasterized;
    std::uint32_t unsupported[8];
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
    std::uint32_t serial;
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
    // ---- consumer-layer additions (appended) ----
    std::uint32_t batch_ea;
    std::uint32_t batch_capacity;
    std::uint32_t ignored_flags;
    std::uint32_t composed_pixels;
    std::uint32_t saved_valid;
    std::uint32_t saved_alpha_blend_enable;
    std::uint32_t saved_src_blend;
    std::uint32_t saved_dst_blend;
    std::uint32_t saved_sampler_valid;
    std::uint32_t saved_sampler[8];
};

struct SwapState {
    std::uint32_t magic;
    std::uint32_t object;
    std::uint32_t device;
};

inline bool internal_readable(ThreadCtx& thread, std::uint32_t ea, std::uint32_t bytes) {
    if (thread.process == nullptr || ea == 0u || bytes == 0u) return false;
    if (static_cast<std::uint64_t>(ea) + bytes > (std::uint64_t{1} << 32)) return false;
    return thread.process->memory().range_readable(ea, bytes);
}

inline bool internal_read(ThreadCtx& thread, std::uint32_t ea, void* out,
                          std::uint32_t bytes) {
    if (out == nullptr || !internal_readable(thread, ea, bytes)) return false;
    std::memcpy(out, thread.process->memory().base() + ea, bytes);
    return true;
}

inline bool internal_write(ThreadCtx& thread, std::uint32_t ea, const void* in,
                           std::uint32_t bytes) {
    if (in == nullptr || thread.process == nullptr || ea == 0u) return false;
    if (static_cast<std::uint64_t>(ea) + bytes > (std::uint64_t{1} << 32)) return false;
    std::memcpy(thread.process->memory().base() + ea, in, bytes);
    return true;
}

inline std::uint32_t internal_alloc(ThreadCtx& thread, std::uint32_t bytes) {
    if (thread.process == nullptr || bytes == 0u) return 0u;
    auto& heap = thread.process->heap();
    const std::uint32_t ea = heap.allocate(bytes, 16u);
    if (ea == 0u) return 0u;
    const std::uint64_t end = static_cast<std::uint64_t>(ea) + bytes;
    const std::uint32_t page_base = ea & ~4095u;
    const std::uint32_t page_end = static_cast<std::uint32_t>((end + 4095u) & ~4095ull);
    if (thread.process->memory().virtual_alloc(
            page_base, page_end - page_base, MemoryArena::AllocMode::Commit,
            MemoryProtection::ReadWrite) != page_base) {
        (void)heap.release(ea);
        return 0u;
    }
    std::memset(thread.process->memory().base() + ea, 0, bytes);
    return ea;
}

inline void internal_free(ThreadCtx& thread, std::uint32_t ea) {
    if (thread.process == nullptr || ea == 0u) return;
    (void)thread.process->heap().release(ea);
}

template <typename T>
inline bool internal_load(ThreadCtx& thread, std::uint32_t ea, std::uint32_t magic,
                          T* out) {
    if (out == nullptr || thread.process == nullptr || ea == 0u) return false;
    std::memcpy(out, thread.process->memory().base() + ea, sizeof(T));
    return out->magic == magic;
}

template <typename T>
inline void internal_store(ThreadCtx& thread, std::uint32_t ea, const T& value) {
    std::memcpy(thread.process->memory().base() + ea, &value, sizeof(T));
}

inline float bits_float(std::uint32_t bits) {
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

inline std::uint32_t float_bits(float f) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return bits;
}

}  // namespace age::runtime::win32::d3d9
