#pragma once

// age-engine D3DX9 sprite state / batch / composite layer.  A Draw call records
// all inputs and the transformed corners; Flush/End hand the batch to the same
// SDL_GPU raster backend used by fixed-function D3D9 draws.

#include <cstdint>
#include <string>

#include "runtime/win32/d3d9_internal.h"

namespace age::runtime::win32::d3dx9 {

constexpr std::uint32_t kSpriteDoNotSaveState = 0x00000001u;
constexpr std::uint32_t kSpriteDoNotModifyRenderState = 0x00000002u;
constexpr std::uint32_t kSpriteObjectSpace = 0x00000004u;
constexpr std::uint32_t kSpriteBillboard = 0x00000008u;
constexpr std::uint32_t kSpriteAlphaBlend = 0x00000010u;
constexpr std::uint32_t kSpriteSortTexture = 0x00000020u;
constexpr std::uint32_t kSpriteSortDepthFrontToBack = 0x00000040u;
constexpr std::uint32_t kSpriteSortDepthBackToFront = 0x00000080u;
constexpr std::uint32_t kSpriteDoNotAddRefTexture = 0x00000100u;
constexpr std::uint32_t kSpriteKnownFlags = 0x000001FFu;

constexpr std::uint32_t kBatchEntryBytes = 72u;
constexpr std::uint32_t kBatchCapacityInitial = 16u;
constexpr std::uint32_t kBatchCapacityMax = 1u << 20;

enum BatchOff : std::uint32_t {
    kBeTexture = 0,
    kBeFlags = 4,
    kBeSrc = 8,
    kBeQuad = 24,
    kBeColor = 56,
    kBeReserved = 60,
    kBeTextureSerial = 64,
};
constexpr std::uint32_t kBeHasSrcRect = 0x1u;
constexpr std::uint32_t kBeHasCenter = 0x2u;
constexpr std::uint32_t kBeHasPosition = 0x4u;

bool createSpriteState(ThreadCtx& thread, std::uint32_t device_object,
                       std::uint32_t* out_state);
void destroySpriteState(ThreadCtx& thread, std::uint32_t state_ea);

std::uint32_t begin(ThreadCtx& thread, std::uint32_t state, std::uint32_t flags);
std::uint32_t draw(ThreadCtx& thread, std::uint32_t state, std::uint32_t texture,
                   std::uint32_t rect_ea, std::uint32_t center_ea,
                   std::uint32_t position_ea, std::uint32_t color);
std::uint32_t flush(ThreadCtx& thread, std::uint32_t state);
std::uint32_t end(ThreadCtx& thread, std::uint32_t state);
std::uint32_t setTransform(ThreadCtx& thread, std::uint32_t state,
                           std::uint32_t matrix_ea);
std::uint32_t getTransform(ThreadCtx& thread, std::uint32_t state,
                           std::uint32_t matrix_ea);
std::uint32_t onLostDevice(ThreadCtx& thread, std::uint32_t state);
std::uint32_t onResetDevice(ThreadCtx& thread, std::uint32_t state);

}  // namespace age::runtime::win32::d3dx9
