#pragma once

// Internal helpers shared between the IDirect3D9 entry points in d3d9.cpp and
// the Batch 1b device/resource state machine in d3d9_com.cpp.  None of these
// are guest exports; they exist so Batch 2 D3DX entry points and the pure COM
// guard can create objects through the same validated factory paths.

#include <cstdint>

namespace age::runtime {
struct ThreadCtx;
}

namespace age::runtime::win32::d3d9 {

// Shared deterministic D3DCAPS9 fill (0x130 bytes), implemented in d3d9.cpp.
bool fill_device_caps_shared(ThreadCtx& thread, std::uint32_t caps_ea,
                             std::uint32_t device_type);

// IDirect3D9::CreateDevice: validates present parameters, creates the default
// back buffer / depth-stencil / swap-chain objects, and returns D3D_OK or a
// D3D error code.  When *out_device_ea is writable it is always cleared first.
std::uint32_t create_device_object(ThreadCtx& thread, std::uint32_t d3d_object,
                                   std::uint32_t adapter,
                                   std::uint32_t device_type,
                                   std::uint32_t hwnd,
                                   std::uint32_t behavior,
                                   std::uint32_t present_params_ea,
                                   std::uint32_t out_device_ea);

// CreateTexture-backed factory used by IDirect3DDevice9::CreateTexture and
// (Batch 2) D3DXCreateTexture.  `levels` must be 1 (level 0 only).
std::uint32_t create_texture_object(ThreadCtx& thread,
                                    std::uint32_t device_object,
                                    std::uint32_t width, std::uint32_t height,
                                    std::uint32_t levels, std::uint32_t usage,
                                    std::uint32_t format, std::uint32_t pool,
                                    std::uint32_t* out_object);

// ID3DXSprite factory used by (Batch 2) D3DXCreateSprite and the pure guard.
// Returns 0 on failure.
std::uint32_t create_sprite_object(ThreadCtx& thread,
                                   std::uint32_t device_object);

// Overwrites level 0 of a live IDirect3DTexture9 with a tightly packed
// top-down guest pixel block (pitch * height bytes, already in the texture
// format's byte order).  Used by D3DXCreateTextureFromFileInMemory after
// decoding an image; returns D3D_OK or D3DERR_INVALIDCALL.
std::uint32_t write_texture_pixels(ThreadCtx& thread,
                                   std::uint32_t texture_object,
                                   const std::uint8_t* pixels,
                                   std::uint32_t bytes);

// D3DXLoadSurfaceFromSurface semantic helper: copies a rectangle between two
// live IDirect3DSurface9 objects in guest memory.  NULL rects mean the whole
// surface; differing rect sizes use nearest-neighbour sampling.  Returns
// D3D_OK or D3DERR_INVALIDCALL.  ColorKey != 0 is rejected by a loud abort
// (no colour-key path on this line, matching the documented lift boundary).
std::uint32_t load_surface_from_surface(ThreadCtx& thread,
                                        std::uint32_t dest_surface,
                                        std::uint32_t dest_rect_ea,
                                        std::uint32_t src_surface,
                                        std::uint32_t src_rect_ea,
                                        std::uint32_t filter,
                                        std::uint32_t color_key);

// Read-only device counters for the pure guard (presents/clears/scene/resets).
bool device_counters(ThreadCtx& thread, std::uint32_t device_object,
                     std::uint32_t* presents, std::uint32_t* clears,
                     std::uint32_t* begins, std::uint32_t* ends,
                     std::uint32_t* resets);

// Buffer factories shared with the ID3DXMesh state machine (Batch 2d/2e).
// They wrap the internal CreateVertexBuffer/CreateIndexBuffer factory and
// validate the device/format exactly like the IDirect3DDevice9 methods.
std::uint32_t create_vertex_buffer_object(ThreadCtx& thread,
                                          std::uint32_t device_object,
                                          std::uint32_t length,
                                          std::uint32_t usage,
                                          std::uint32_t fvf,
                                          std::uint32_t pool,
                                          std::uint32_t* out_object);
std::uint32_t create_index_buffer_object(ThreadCtx& thread,
                                         std::uint32_t device_object,
                                         std::uint32_t length,
                                         std::uint32_t usage,
                                         std::uint32_t format,
                                         std::uint32_t pool,
                                         std::uint32_t* out_object);

// Snapshot of a live IDirect3DVertexBuffer9 / IDirect3DIndexBuffer9 state block
// (read-only view for ID3DXMesh and the .x loader).  Returns false when the
// object is not one of those interfaces or its state block is invalid.
struct BufferInfo {
    bool is_index = false;
    std::uint32_t device = 0;
    std::uint32_t data = 0;
    std::uint32_t length = 0;
    std::uint32_t usage = 0;
    std::uint32_t fvf_or_format = 0;
    std::uint32_t pool = 0;
};
bool buffer_info(ThreadCtx& thread, std::uint32_t object, BufferInfo* out);

}  // namespace age::runtime::win32::d3d9
