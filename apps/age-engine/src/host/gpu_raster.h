// age-engine · GPU 光栅化后端接口（SDL-free）
//
// CPU 侧只做顶点处理（FVF / T&L / 裁剪 / 视口映射），再把屏幕空间三角形交给
// SDL_GPU 画进 guest 后缓冲的镜像纹理。GPU 是唯一光栅实现：没有 CPU 逐像素兜底。

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "runtime/win32/d3d9_surface_format.h"

namespace age::runtime {

struct GpuRasterVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
    float u = 0.0f;
    float v = 0.0f;
    float invw = 1.0f;
};

inline bool gpuVertexUv(const GpuRasterVertex& v, float* u, float* vv) {
    if (!(v.invw > 0.0f) || !std::isfinite(v.invw)) return false;
    const float iu = v.u / v.invw;
    const float iv = v.v / v.invw;
    if (!std::isfinite(iu) || !std::isfinite(iv)) return false;
    *u = iu;
    *vv = iv;
    return true;
}

struct GpuTexelRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int right() const { return x + w; }
    int bottom() const { return y + h; }
    bool empty() const { return w <= 0 || h <= 0; }
};

inline bool gpuTexelRectsIntersect(const GpuTexelRect& a, const GpuTexelRect& b) {
    if (a.empty() || b.empty()) return false;
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

enum class GpuBlendFactor : std::uint8_t {
    Zero = 0, One, SrcColor, InvSrcColor, DstColor, InvDstColor,
    SrcAlpha, InvSrcAlpha, DstAlpha, InvDstAlpha, SrcAlphaSaturate,
};

enum class GpuBlendOp : std::uint8_t { Add = 0, Subtract, ReverseSubtract, Min, Max };

enum class GpuTexMode : std::uint8_t {
    ModulateBoth = 0,
    SelectTextureBoth,
    ModulateColorSelectAlpha,
    SelectColorModulateAlpha,
    ModulateColorDiffuseAlpha,
    SelectColorDiffuseAlpha,
};

enum class GpuFilter : std::uint8_t { Point = 0, Linear };
enum class GpuAddress : std::uint8_t { Wrap = 0, Clamp, Mirror };

struct GpuSampler {
    GpuAddress address_u = GpuAddress::Clamp;
    GpuAddress address_v = GpuAddress::Clamp;
    GpuFilter mag_filter = GpuFilter::Point;
    GpuFilter min_filter = GpuFilter::Point;
    bool mipmap = false;
};

struct GpuRasterState {
    int viewport_x = 0;
    int viewport_y = 0;
    int viewport_w = 0;
    int viewport_h = 0;
    int scissor_x0 = 0;
    int scissor_y0 = 0;
    int scissor_x1 = 0;
    int scissor_y1 = 0;
    bool scissor_enabled = false;
    bool depth_test = true;
    bool depth_write = true;
    std::uint32_t depth_func = 4;
    bool blend = false;
    GpuBlendFactor src_blend = GpuBlendFactor::SrcAlpha;
    GpuBlendFactor dst_blend = GpuBlendFactor::InvSrcAlpha;
    GpuBlendOp blend_op = GpuBlendOp::Add;
    bool separate_alpha_blend = false;
    GpuBlendFactor src_blend_alpha = GpuBlendFactor::SrcAlpha;
    GpuBlendFactor dst_blend_alpha = GpuBlendFactor::InvSrcAlpha;
    GpuBlendOp blend_op_alpha = GpuBlendOp::Add;
    std::uint8_t color_write = 0xFu;
    GpuTexMode tex_mode = GpuTexMode::ModulateBoth;
};

struct GpuRasterTexture {
    const std::uint8_t* pixels = nullptr;
    std::uint32_t pitch = 0;
    int width = 0;
    int height = 0;
    SurfaceFormat format;
    const void* key = nullptr;
    std::uint32_t generation = 0;
    std::uint32_t serial = 0;
    GpuSampler sampler;
};

inline std::uint64_t gpuTextureCacheKey(const GpuRasterTexture& t, int width, int height) {
    const std::uint64_t dims =
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(width)) << 32) |
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(height));
    const std::uint64_t alpha = t.format.amask != 0 ? 1ull : 0ull;
    std::uint64_t k = 0;
    if (t.serial != 0) {
        k = static_cast<std::uint64_t>(t.serial) * 0x9E3779B97F4A7C15ull;
        k ^= dims * 0xBF58476D1CE4E5B9ull;
        k ^= alpha * 0x94D049BB133111EBull;
        return k | (1ull << 63);
    }
    const std::uint64_t ptr =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(t.key));
    k = ptr * 0x9E3779B97F4A7C15ull;
    k ^= dims * 0xBF58476D1CE4E5B9ull;
    k ^= alpha * 0x94D049BB133111EBull;
    return k & ~(1ull << 63);
}

class GpuRaster {
public:
    virtual ~GpuRaster() = default;

    virtual bool rasterActive() const = 0;
    virtual const char* rasterName() const = 0;

    virtual bool rasterPrepare(const SurfaceFormat& format, int width, int height,
                               std::string* err,
                               const std::uint8_t* color_base = nullptr) = 0;
    virtual bool rasterSyncFromGuest(const std::uint8_t* pixels, std::uint32_t pitch,
                                     int width, int height, std::string* err) = 0;
    virtual bool rasterSyncToGuest(std::uint8_t* pixels, std::uint32_t pitch,
                                   int width, int height, std::string* err) = 0;

    virtual bool rasterDraw(const GpuRasterVertex* vertices, std::size_t count,
                            const GpuRasterState& state, std::string* err) = 0;
    virtual bool rasterDrawTextured(const GpuRasterVertex* vertices, std::size_t count,
                                    const GpuRasterTexture& texture,
                                    const GpuRasterState& state, std::string* err) = 0;

    virtual bool rasterQueue(const GpuRasterVertex* vertices, std::size_t count,
                             const GpuRasterTexture* texture,
                             const GpuRasterState& state, std::string* err) {
        if (texture != nullptr) {
            return rasterDrawTextured(vertices, count, *texture, state, err);
        }
        return rasterDraw(vertices, count, state, err);
    }
    virtual bool rasterFlush(std::string* err) {
        (void)err;
        return true;
    }
    virtual const void* rasterTargetBase() const { return nullptr; }
    virtual std::size_t rasterQueuedDraws() const { return 0; }
    virtual void rasterRequestDepthClear(float z) { (void)z; }
    virtual void rasterRequestColorClear(std::uint32_t bgra8_pixel) { (void)bgra8_pixel; }
    virtual void rasterDiscardTarget() {}
    virtual bool rasterDirty() const = 0;
};

// Out-of-line factory implemented in runtime/sdl_gpu_raster.cpp.  The header
// stays SDL-free so win32 shim translation units do not see SDL types.
std::unique_ptr<GpuRaster> createSdlGpuRaster(std::string* err);

}  // namespace age::runtime
