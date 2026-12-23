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

// Read-only device counters for the pure guard (presents/clears/scene/resets).
bool device_counters(ThreadCtx& thread, std::uint32_t device_object,
                     std::uint32_t* presents, std::uint32_t* clears,
                     std::uint32_t* begins, std::uint32_t* ends,
                     std::uint32_t* resets);

}  // namespace age::runtime::win32::d3d9
