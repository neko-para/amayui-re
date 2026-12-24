#pragma once

// age-engine D3D9 fixed-function pipeline, state blocks and vertex declarations.
// The consumer-layer state lives in the device state block; CPU-side vertex
// processing produces screen-space triangles for the SDL_GPU backend.

#include <cstdint>
#include <string>

#include "runtime/win32/d3d9_internal.h"
#include "host/gpu_raster.h"

namespace age::runtime {
class GpuRaster;
struct SurfaceFormat;
struct GpuRasterState;
struct GpuRasterTexture;
}

namespace age::runtime::win32::d3d9 {

struct DeviceState;
struct SurfaceState;

bool buildGpuRasterState(const DeviceState& state, int target_w, int target_h,
                         bool blend_override, GpuRasterState* out,
                         std::string* why);
bool buildGpuSampler(const DeviceState& state, GpuSampler* out,
                     std::string* why);

std::uint32_t drawPrimitive(ThreadCtx& thread, std::uint32_t dev,
                            std::uint32_t prim, std::uint32_t start_vertex,
                            std::uint32_t prim_count, std::string* why);
std::uint32_t drawIndexedPrimitive(ThreadCtx& thread, std::uint32_t dev,
                                   std::uint32_t prim, std::int32_t base_vertex,
                                   std::uint32_t min_index,
                                   std::uint32_t num_vertices,
                                   std::uint32_t start_index,
                                   std::uint32_t prim_count,
                                   std::string* why);
std::uint32_t drawPrimitiveUP(ThreadCtx& thread, std::uint32_t dev,
                              std::uint32_t prim, std::uint32_t prim_count,
                              std::uint32_t data_ea, std::uint32_t stride,
                              std::string* why);
std::uint32_t drawIndexedPrimitiveUP(ThreadCtx& thread, std::uint32_t dev,
                                     std::uint32_t prim,
                                     std::uint32_t min_index,
                                     std::uint32_t num_vertices,
                                     std::uint32_t prim_count,
                                     std::uint32_t index_ea,
                                     std::uint32_t index_format,
                                     std::uint32_t data_ea,
                                     std::uint32_t stride,
                                     std::string* why);

// GPU barrier helpers used by Clear / Present / LockRect / SetRenderTarget /
// device destruction in d3d9_com.cpp.
void gpuFlushAndSyncCurrentTarget(ThreadCtx& thread, const DeviceState& state);
void gpuSyncGuestToPreparedTarget(ThreadCtx& thread, const DeviceState& state);
void gpuDiscardForDevice(ThreadCtx& thread, const DeviceState& state);

// Shared vertex-declaration / state-block destruction callbacks.
void destroyVertexDeclarationState(ThreadCtx& thread, std::uint32_t state_ea);
void destroyStateBlockHandle(ThreadCtx& thread, std::uint32_t handle_ea);

// IDirect3DDevice9 slots added by the D3D9 consumer layer.
std::uint32_t com_IDirect3DDevice9_CreateStateBlock(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t type,
    std::uint32_t out_ea);
std::uint32_t com_IDirect3DDevice9_DrawPrimitive(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t prim,
    std::uint32_t start_vertex, std::uint32_t prim_count);
std::uint32_t com_IDirect3DDevice9_DrawIndexedPrimitive(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t prim,
    std::uint32_t base_vertex, std::uint32_t min_index,
    std::uint32_t num_vertices, std::uint32_t start_index,
    std::uint32_t prim_count);
std::uint32_t com_IDirect3DDevice9_DrawPrimitiveUP(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t prim,
    std::uint32_t prim_count, std::uint32_t data_ea, std::uint32_t stride);
std::uint32_t com_IDirect3DDevice9_DrawIndexedPrimitiveUP(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t prim,
    std::uint32_t min_index, std::uint32_t num_vertices,
    std::uint32_t prim_count, std::uint32_t index_ea,
    std::uint32_t index_format, std::uint32_t data_ea, std::uint32_t stride);
std::uint32_t com_IDirect3DDevice9_CreateVertexDeclaration(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t elements_ea,
    std::uint32_t out_ea);
std::uint32_t com_IDirect3DDevice9_SetVertexDeclaration(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t decl);
std::uint32_t com_IDirect3DDevice9_GetVertexDeclaration(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea);

// IDirect3DStateBlock9 methods.
std::uint32_t com_IDirect3DStateBlock9_QueryInterface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t riid,
    std::uint32_t ppv);
std::uint32_t com_IDirect3DStateBlock9_GetDevice(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t out_ea);
std::uint32_t com_IDirect3DStateBlock9_Capture(ThreadCtx& thread,
                                               std::uint32_t self);
std::uint32_t com_IDirect3DStateBlock9_Apply(ThreadCtx& thread,
                                             std::uint32_t self);

// IDirect3DVertexDeclaration9 methods.
std::uint32_t com_IDirect3DVertexDeclaration9_QueryInterface(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t riid,
    std::uint32_t ppv);
std::uint32_t com_IDirect3DVertexDeclaration9_GetDevice(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea);
std::uint32_t com_IDirect3DVertexDeclaration9_GetDeclaration(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t out_ea);

}  // namespace age::runtime::win32::d3d9
