// age-engine · SDL_GPU fixed-function raster backend
//
// CPU 侧（d3d9_pipeline.cpp / d3dx9_sprite.cpp）已经完成顶点处理与屏幕映射；
// 本文件把屏幕空间三角形画进 guest 后缓冲的镜像纹理，并在 Present /
// LockRect / Clear 等屏障点把镜像与 guest 像素同步。

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3dcompiler.h>
#endif

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "host/gpu_raster.h"

namespace age::runtime {
namespace {

#if defined(_WIN32)
constexpr SDL_GPUShaderFormat kShaderFormat = SDL_GPU_SHADERFORMAT_DXBC;
constexpr const char* kShaderFormatName = "DXBC";
const char* kShaderSource = R"(
struct VSIn { float3 pos : TEXCOORD0; float4 color : TEXCOORD1; float2 uv : TEXCOORD2; float invw : TEXCOORD3; };
struct VSOut { float4 pos : SV_Position; float4 color : TEXCOORD0; float2 uv : TEXCOORD1; float invw : TEXCOORD2; };
VSOut VSMain(VSIn i) { VSOut o; o.pos = float4(i.pos, 1.0); o.color = i.color; o.uv = i.uv; o.invw = i.invw; return o; }
float4 PSMain(VSOut i) : SV_Target { return i.color / i.invw; }
Texture2D g_tex : register(t0, space2);
SamplerState g_samp : register(s0, space2);
float4 PSMainTex(VSOut i) : SV_Target { return g_tex.Sample(g_samp, i.uv / i.invw) * (i.color / i.invw); }
float4 PSMainTexSelect(VSOut i) : SV_Target { return g_tex.Sample(g_samp, i.uv / i.invw); }
float4 PSMainTexModAlphaTex(VSOut i) : SV_Target {
    float4 t = g_tex.Sample(g_samp, i.uv / i.invw); float4 c = t * (i.color / i.invw); c.a = t.a; return c;
}
float4 PSMainTexSelAlphaMod(VSOut i) : SV_Target {
    float4 t = g_tex.Sample(g_samp, i.uv / i.invw); float4 c = t; c.a = t.a * (i.color.a / i.invw); return c;
}
float4 PSMainTexModAlphaDiff(VSOut i) : SV_Target {
    float4 t = g_tex.Sample(g_samp, i.uv / i.invw); float4 c = t * (i.color / i.invw); c.a = i.color.a / i.invw; return c;
}
float4 PSMainTexSelAlphaDiff(VSOut i) : SV_Target {
    float4 t = g_tex.Sample(g_samp, i.uv / i.invw); float4 c = t; c.a = i.color.a / i.invw; return c;
}
)";
#elif defined(__APPLE__)
constexpr SDL_GPUShaderFormat kShaderFormat = SDL_GPU_SHADERFORMAT_MSL;
constexpr const char* kShaderFormatName = "MSL";
const char* kShaderSource = R"MSL(
#include <metal_stdlib>
using namespace metal;

struct VSIn {
    float3 pos [[attribute(0)]];
    float4 color [[attribute(1)]];
    float2 uv [[attribute(2)]];
    float invw [[attribute(3)]];
};
struct VSOut {
    float4 pos [[position]];
    float4 color [[user(locn0)]];
    float2 uv [[user(locn1)]];
    float invw [[user(locn2)]];
};
vertex VSOut VSMain(VSIn in [[stage_in]]) {
    VSOut out;
    out.pos = float4(in.pos, 1.0);
    out.color = in.color;
    out.uv = in.uv;
    out.invw = in.invw;
    return out;
}
struct FSIn {
    float4 color [[user(locn0)]];
    float2 uv [[user(locn1)]];
    float invw [[user(locn2)]];
};
fragment float4 PSMain(FSIn in [[stage_in]]) {
    return in.color / in.invw;
}
fragment float4 PSMainTex(FSIn in [[stage_in]],
                          texture2d<float> tex [[texture(0)]],
                          sampler samp [[sampler(0)]]) {
    return tex.sample(samp, in.uv / in.invw) * (in.color / in.invw);
}
fragment float4 PSMainTexSelect(FSIn in [[stage_in]],
                                texture2d<float> tex [[texture(0)]],
                                sampler samp [[sampler(0)]]) {
    return tex.sample(samp, in.uv / in.invw);
}
fragment float4 PSMainTexModAlphaTex(FSIn in [[stage_in]],
                                     texture2d<float> tex [[texture(0)]],
                                     sampler samp [[sampler(0)]]) {
    float4 t = tex.sample(samp, in.uv / in.invw);
    float4 c = t * (in.color / in.invw);
    c.a = t.a;
    return c;
}
fragment float4 PSMainTexSelAlphaMod(FSIn in [[stage_in]],
                                     texture2d<float> tex [[texture(0)]],
                                     sampler samp [[sampler(0)]]) {
    float4 t = tex.sample(samp, in.uv / in.invw);
    float4 c = t;
    c.a = t.a * (in.color.a / in.invw);
    return c;
}
fragment float4 PSMainTexModAlphaDiff(FSIn in [[stage_in]],
                                      texture2d<float> tex [[texture(0)]],
                                      sampler samp [[sampler(0)]]) {
    float4 t = tex.sample(samp, in.uv / in.invw);
    float4 c = t * (in.color / in.invw);
    c.a = in.color.a / in.invw;
    return c;
}
fragment float4 PSMainTexSelAlphaDiff(FSIn in [[stage_in]],
                                      texture2d<float> tex [[texture(0)]],
                                      sampler samp [[sampler(0)]]) {
    float4 t = tex.sample(samp, in.uv / in.invw);
    float4 c = t;
    c.a = in.color.a / in.invw;
    return c;
}
)MSL";
#else
constexpr SDL_GPUShaderFormat kShaderFormat = 0;
constexpr const char* kShaderFormatName = "none";
const char* kShaderSource = "";
#endif

struct Vertex {
    float x, y, z;
    float r, g, b, a;
    float u, v;
    float invw;
};
static_assert(sizeof(Vertex) == 40u, "Vertex layout must stay 40 bytes");

struct TexEntry {
    const char* entry;
    GpuTexMode mode;
};
constexpr TexEntry kTexEntries[] = {
    {"PSMainTex", GpuTexMode::ModulateBoth},
    {"PSMainTexSelect", GpuTexMode::SelectTextureBoth},
    {"PSMainTexModAlphaTex", GpuTexMode::ModulateColorSelectAlpha},
    {"PSMainTexSelAlphaMod", GpuTexMode::SelectColorModulateAlpha},
    {"PSMainTexModAlphaDiff", GpuTexMode::ModulateColorDiffuseAlpha},
    {"PSMainTexSelAlphaDiff", GpuTexMode::SelectColorDiffuseAlpha},
};
constexpr std::size_t kTexEntryCount = sizeof(kTexEntries) / sizeof(kTexEntries[0]);

constexpr float kD3d9PixelCenterBias = 0.5f;
inline float screenToNdcX(float x, float vp_x, float vp_w) {
    return ((x + kD3d9PixelCenterBias) - vp_x) / vp_w * 2.0f - 1.0f;
}
inline float screenToNdcY(float y, float vp_y, float vp_h) {
    return 1.0f - ((y + kD3d9PixelCenterBias) - vp_y) / vp_h * 2.0f;
}

bool bgraLayout(const SurfaceFormat& f) {
    return f.bpp == 32 && f.rmask == 0x00FF0000u && f.gmask == 0x0000FF00u &&
           f.bmask == 0x000000FFu &&
           (f.amask == 0u || f.amask == 0xFF000000u);
}

bool sameFormat(const SurfaceFormat& a, const SurfaceFormat& b) {
    return a.bpp == b.bpp && a.rmask == b.rmask && a.gmask == b.gmask &&
           a.bmask == b.bmask && a.amask == b.amask;
}

bool sdlBlendFactor(GpuBlendFactor f, SDL_GPUBlendFactor* out) {
    switch (f) {
        case GpuBlendFactor::Zero: *out = SDL_GPU_BLENDFACTOR_ZERO; return true;
        case GpuBlendFactor::One: *out = SDL_GPU_BLENDFACTOR_ONE; return true;
        case GpuBlendFactor::SrcColor: *out = SDL_GPU_BLENDFACTOR_SRC_COLOR; return true;
        case GpuBlendFactor::InvSrcColor: *out = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR; return true;
        case GpuBlendFactor::DstColor: *out = SDL_GPU_BLENDFACTOR_DST_COLOR; return true;
        case GpuBlendFactor::InvDstColor: *out = SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR; return true;
        case GpuBlendFactor::SrcAlpha: *out = SDL_GPU_BLENDFACTOR_SRC_ALPHA; return true;
        case GpuBlendFactor::InvSrcAlpha: *out = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA; return true;
        case GpuBlendFactor::DstAlpha: *out = SDL_GPU_BLENDFACTOR_DST_ALPHA; return true;
        case GpuBlendFactor::InvDstAlpha: *out = SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA; return true;
        case GpuBlendFactor::SrcAlphaSaturate: *out = SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE; return true;
    }
    return false;
}

bool sdlBlendOp(GpuBlendOp op, SDL_GPUBlendOp* out) {
    switch (op) {
        case GpuBlendOp::Add: *out = SDL_GPU_BLENDOP_ADD; return true;
        case GpuBlendOp::Subtract: *out = SDL_GPU_BLENDOP_SUBTRACT; return true;
        case GpuBlendOp::ReverseSubtract: *out = SDL_GPU_BLENDOP_REVERSE_SUBTRACT; return true;
        case GpuBlendOp::Min: *out = SDL_GPU_BLENDOP_MIN; return true;
        case GpuBlendOp::Max: *out = SDL_GPU_BLENDOP_MAX; return true;
    }
    return false;
}

SDL_GPUColorComponentFlags colorMask(std::uint8_t mask) {
    SDL_GPUColorComponentFlags out = 0;
    if (mask & 0x1u) out |= SDL_GPU_COLORCOMPONENT_R;
    if (mask & 0x2u) out |= SDL_GPU_COLORCOMPONENT_G;
    if (mask & 0x4u) out |= SDL_GPU_COLORCOMPONENT_B;
    if (mask & 0x8u) out |= SDL_GPU_COLORCOMPONENT_A;
    return out;
}

SDL_GPUCompareOp compareOp(std::uint32_t func) {
    switch (func) {
        case 1: return SDL_GPU_COMPAREOP_NEVER;
        case 2: return SDL_GPU_COMPAREOP_LESS;
        case 3: return SDL_GPU_COMPAREOP_EQUAL;
        case 4: return SDL_GPU_COMPAREOP_LESS_OR_EQUAL;
        case 5: return SDL_GPU_COMPAREOP_GREATER;
        case 6: return SDL_GPU_COMPAREOP_NOT_EQUAL;
        case 7: return SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
        default: return SDL_GPU_COMPAREOP_ALWAYS;
    }
}

struct PendingTexture {
    std::uint64_t base_key = 0;
    std::uint32_t generation = 0;
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;  // tightly packed BGRA8
    GpuSampler sampler;
};

struct QueuedDraw {
    std::vector<Vertex> vertices;
    GpuRasterState state;
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
    bool textured = false;
    std::shared_ptr<PendingTexture> texture;
    SDL_GPUTexture* gpu_texture = nullptr;
    SDL_GPUSampler* gpu_sampler = nullptr;
    std::uint32_t vertex_offset = 0;
};

class SdlGpuRaster final : public GpuRaster {
public:
    ~SdlGpuRaster() override { shutdown(); }

    bool init(std::string* err) {
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
            if (err) *err = std::string("SDL_InitSubSystem(VIDEO) 失败：") + SDL_GetError();
            return false;
        }
        device_ = SDL_CreateGPUDevice(kShaderFormat, false, nullptr);
        if (device_ == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUDevice(") + kShaderFormatName +
                            ") 失败：" + SDL_GetError();
            return false;
        }
        const char* drv = SDL_GetGPUDeviceDriver(device_);
        name_ = std::string("sdl-gpu/") + (drv ? drv : "?") + "/" + kShaderFormatName;
        if (!createShaders(err)) {
            shutdown();
            return false;
        }
        return true;
    }

    bool rasterActive() const override {
        return device_ != nullptr && vertex_shader_ != nullptr &&
               pixel_shader_ != nullptr;
    }
    const char* rasterName() const override { return name_.c_str(); }

    bool rasterPrepare(const SurfaceFormat& format, int width, int height,
                       std::string* err, const std::uint8_t* color_base = nullptr) override {
        if (format.bpp != 32 || !bgraLayout(format) || width <= 0 || height <= 0) {
            if (err) *err = "SDL_GPU 只支持 BGRA 32bpp 且尺寸 > 0 的后缓冲";
            return false;
        }
        const bool alpha = format.amask != 0;
        if (target_ != nullptr && width_ == width && height_ == height &&
            alpha_ == alpha && sameFormat(target_format_, format) &&
            target_base_ == color_base) {
            return true;
        }
        if (target_ != nullptr && (dirty_ || !queue_.empty())) {
            std::string flush_err;
            if (!rasterFlush(&flush_err)) {
                if (err) *err = flush_err;
                return false;
            }
            if (dirty_ && target_base_ != nullptr && width_ > 0 && height_ > 0) {
                std::string sync_err;
                if (!downloadToGuest(const_cast<std::uint8_t*>(target_base_),
                                     static_cast<std::uint32_t>(width_) * 4u,
                                     width_, height_, &sync_err)) {
                    if (err) *err = "换 target 前读回旧镜像失败：" + sync_err;
                    return false;
                }
                dirty_ = false;
            }
        }
        if (need_color_clear_) {
            need_color_clear_ = false;
            color_clear_target_ = nullptr;
        }
        destroyColorTarget();
        width_ = width;
        height_ = height;
        alpha_ = alpha;
        target_format_ = format;
        target_base_ = color_base;
        SDL_GPUTextureCreateInfo ci{};
        ci.type = SDL_GPU_TEXTURETYPE_2D;
        ci.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        ci.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        ci.width = static_cast<Uint32>(width);
        ci.height = static_cast<Uint32>(height);
        ci.layer_count_or_depth = 1;
        ci.num_levels = 1;
        ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
        target_ = SDL_CreateGPUTexture(device_, &ci);
        if (target_ == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUTexture(color) 失败：") + SDL_GetError();
            target_base_ = nullptr;
            width_ = 0;
            height_ = 0;
            return false;
        }
        if (depth_ == nullptr || depth_w_ != width || depth_h_ != height) {
            if (depth_ != nullptr) SDL_ReleaseGPUTexture(device_, depth_);
            depth_ = nullptr;
            ci.format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
            ci.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
            depth_ = SDL_CreateGPUTexture(device_, &ci);
            if (depth_ == nullptr) {
                if (err) *err = std::string("SDL_CreateGPUTexture(depth) 失败：") + SDL_GetError();
                destroyColorTarget();
                target_base_ = nullptr;
                width_ = 0;
                height_ = 0;
                return false;
            }
            depth_w_ = width;
            depth_h_ = height;
            need_depth_clear_ = true;
            need_depth_clear_z_ = 1.0f;
        }
        dirty_ = false;
        return true;
    }

    bool rasterSyncFromGuest(const std::uint8_t* pixels, std::uint32_t pitch,
                             int width, int height, std::string* err) override {
        if (target_ == nullptr || depth_ == nullptr) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        if (!queue_.empty()) {
            if (err) *err = "SDL_GPU：队列非空时不能从 guest 覆盖镜像";
            return false;
        }
        if (width != width_ || height != height_ || pitch < static_cast<std::uint32_t>(width) * 4u) {
            if (err) *err = "SDL_GPU：从 guest 同步的尺寸/步长不匹配";
            return false;
        }
        if (pixels == nullptr) {
            if (err) *err = "SDL_GPU：从 guest 同步的像素为空";
            return false;
        }
        if (need_color_clear_) {
            need_color_clear_ = false;
            color_clear_target_ = nullptr;
        }
        const std::size_t bytes = static_cast<std::size_t>(width) * 4u * height;
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = static_cast<Uint32>(bytes);
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &ti);
        if (tb == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUTransferBuffer(upload) 失败：") + SDL_GetError();
            return false;
        }
        auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, tb, false));
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_MapGPUTransferBuffer(upload) 失败";
            return false;
        }
        for (int y = 0; y < height; ++y) {
            const std::uint8_t* src = pixels + static_cast<std::size_t>(y) * pitch;
            std::uint8_t* dst = mapped + static_cast<std::size_t>(y) * width * 4u;
            std::memcpy(dst, src, static_cast<std::size_t>(width) * 4u);
            if (!alpha_) {
                for (int x = 0; x < width; ++x) dst[x * 4 + 3] = 255;
            }
        }
        SDL_UnmapGPUTransferBuffer(device_, tb);
        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
        if (cmd == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_AcquireGPUCommandBuffer 失败";
            return false;
        }
        SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo src{};
        src.transfer_buffer = tb;
        src.offset = 0;
        src.pixels_per_row = 0;
        src.rows_per_layer = 0;
        SDL_GPUTextureRegion dst{};
        dst.texture = target_;
        dst.x = 0; dst.y = 0; dst.z = 0;
        dst.w = static_cast<Uint32>(width);
        dst.h = static_cast<Uint32>(height);
        dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, true);
        SDL_EndGPUCopyPass(copy);
        const bool ok = SDL_SubmitGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        if (!ok) {
            if (err) *err = "SDL_SubmitGPUCommandBuffer(upload) 失败";
            return false;
        }
        dirty_ = false;
        return true;
    }

    bool rasterSyncToGuest(std::uint8_t* pixels, std::uint32_t pitch,
                           int width, int height, std::string* err) override {
        std::string flush_err;
        if (!rasterFlush(&flush_err)) {
            if (err) *err = flush_err;
            return false;
        }
        return downloadToGuest(pixels, pitch, width, height, err);
    }

    bool rasterDraw(const GpuRasterVertex* vertices, std::size_t count,
                    const GpuRasterState& state, std::string* err) override {
        if (!rasterQueue(vertices, count, nullptr, state, err)) return false;
        return rasterFlush(err);
    }

    bool rasterDrawTextured(const GpuRasterVertex* vertices, std::size_t count,
                            const GpuRasterTexture& texture,
                            const GpuRasterState& state, std::string* err) override {
        if (!rasterQueue(vertices, count, &texture, state, err)) return false;
        return rasterFlush(err);
    }

    bool rasterQueue(const GpuRasterVertex* vertices, std::size_t count,
                     const GpuRasterTexture* texture, const GpuRasterState& state,
                     std::string* err) override {
        if (count == 0) return true;
        if (vertices == nullptr) {
            if (err) *err = "SDL_GPU：顶点指针为空";
            return false;
        }
        if (target_ == nullptr || depth_ == nullptr) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        QueuedDraw draw;
        draw.state = state;
        draw.textured = texture != nullptr;
        draw.vertices.resize(count);
        const float vp_x = static_cast<float>(state.viewport_x);
        const float vp_y = static_cast<float>(state.viewport_y);
        const float vp_w = state.viewport_w > 0 ? static_cast<float>(state.viewport_w)
                                                : static_cast<float>(width_);
        const float vp_h = state.viewport_h > 0 ? static_cast<float>(state.viewport_h)
                                                : static_cast<float>(height_);
        for (std::size_t i = 0; i < count; ++i) {
            const GpuRasterVertex& v = vertices[i];
            Vertex& dst = draw.vertices[i];
            dst.x = screenToNdcX(v.x, vp_x, vp_w);
            dst.y = screenToNdcY(v.y, vp_y, vp_h);
            dst.z = v.z;
            dst.r = v.r; dst.g = v.g; dst.b = v.b; dst.a = v.a;
            dst.u = v.u; dst.v = v.v;
            dst.invw = v.invw;
        }
        draw.pipeline = pipelineFor(state, draw.textured, err);
        if (draw.pipeline == nullptr) return false;
        if (texture != nullptr) {
            const bool white = texture->pixels == nullptr;
            const int tw = white ? 1 : texture->width;
            const int th = white ? 1 : texture->height;
            if (tw <= 0 || th <= 0) {
                if (err) *err = "SDL_GPU：纹理尺寸非法";
                return false;
            }
            if (!white) {
                const SurfaceFormat f = texture->format;
                if (f.bpp != 32 || !bgraLayout(f)) {
                    if (err) *err = "SDL_GPU 纹理只支持 BGRA 32bpp";
                    return false;
                }
                if (texture->pitch < static_cast<std::uint32_t>(tw) * 4u) {
                    if (err) *err = "SDL_GPU：纹理 pitch 小于宽度*4";
                    return false;
                }
            }
            const std::uint64_t base_key = gpuTextureCacheKey(*texture, tw, th);
            const std::uint32_t gen = texture->generation;
            bool reused_cached = false;
            if (gen != 0u) {
                auto tex_it = textures_.find(base_key);
                if (tex_it != textures_.end() &&
                    tex_it->second.texture != nullptr &&
                    tex_it->second.width == tw &&
                    tex_it->second.height == th &&
                    tex_it->second.uploaded_generation == gen) {
                    auto p_it = pending_textures_.lower_bound(
                        std::make_tuple(base_key, 0u, 0u));
                    const bool has_pending_upload =
                        p_it != pending_textures_.end() &&
                        std::get<0>(p_it->first) == base_key;
                    if (!has_pending_upload) {
                        draw.gpu_texture = tex_it->second.texture;
                        reused_cached = true;
                    }
                }
            }
            if (!reused_cached) {
                const auto cache_key = std::make_tuple(base_key, gen, white ? 1u : 0u);
                auto cached = pending_textures_.find(cache_key);
                if (cached != pending_textures_.end()) {
                    draw.texture = cached->second;
                } else {
                    auto pt = std::make_shared<PendingTexture>();
                    pt->base_key = base_key;
                    pt->generation = gen;
                    pt->width = tw;
                    pt->height = th;
                    pt->sampler = texture->sampler;
                    pt->pixels.resize(static_cast<std::size_t>(tw) * th * 4u);
                    if (white) {
                        std::memset(pt->pixels.data(), 0xFF, 4u);
                    } else {
                        const bool has_alpha = texture->format.amask != 0;
                        for (int y = 0; y < th; ++y) {
                            const std::uint8_t* src = texture->pixels +
                                static_cast<std::size_t>(y) * texture->pitch;
                            std::uint8_t* dst = pt->pixels.data() +
                                static_cast<std::size_t>(y) * tw * 4u;
                            std::memcpy(dst, src, static_cast<std::size_t>(tw) * 4u);
                            if (!has_alpha) {
                                for (int x = 0; x < tw; ++x) dst[x * 4 + 3] = 255;
                            }
                        }
                    }
                    pending_textures_[cache_key] = pt;
                    draw.texture = std::move(pt);
                }
            }
            draw.gpu_sampler = samplerFor(texture->sampler, err);
            if (draw.gpu_sampler == nullptr) return false;
        }
        const std::uint64_t need_bytes =
            (queued_vertices_ + count) * sizeof(Vertex);
        if (need_bytes > 0xFFFFFFFFull) {
            if (err) *err = "SDL_GPU：顶点总字节数超过 4 GiB";
            return false;
        }
        if (!ensureVertexBuffer(static_cast<Uint32>(need_bytes), err)) return false;
        draw.vertex_offset = static_cast<std::uint32_t>(queued_vertices_);
        queued_vertices_ += count;
        queue_.push_back(std::move(draw));
        return true;
    }

    bool rasterFlush(std::string* err) override {
        const bool had_draws = !queue_.empty();
        bool color_clear = need_color_clear_;
        if (color_clear && color_clear_target_ != nullptr &&
            color_clear_target_ != target_base_) {
            need_color_clear_ = false;
            color_clear_target_ = nullptr;
            color_clear = false;
        }
        if (!had_draws && !color_clear) return true;
        if (target_ == nullptr || depth_ == nullptr) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        // Resolve/create GPU textures and determine which ones need a fresh
        // upload in this command buffer.
        std::map<SDL_GPUTexture*, std::shared_ptr<PendingTexture>> to_upload;
        std::map<SDL_GPUTexture*, std::pair<std::uint64_t, std::uint32_t>> upload_meta;
        for (QueuedDraw& draw : queue_) {
            if (!draw.textured || draw.texture == nullptr) continue;
            const std::uint64_t base_key = draw.texture->base_key;
            auto& e = textures_[base_key];
            if (e.texture != nullptr &&
                (e.width != draw.texture->width || e.height != draw.texture->height)) {
                SDL_ReleaseGPUTexture(device_, e.texture);
                e = TextureCacheEntry{};
            }
            if (e.texture == nullptr) {
                SDL_GPUTextureCreateInfo ti{};
                ti.type = SDL_GPU_TEXTURETYPE_2D;
                ti.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
                ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
                ti.width = static_cast<Uint32>(draw.texture->width);
                ti.height = static_cast<Uint32>(draw.texture->height);
                ti.layer_count_or_depth = 1;
                ti.num_levels = 1;
                ti.sample_count = SDL_GPU_SAMPLECOUNT_1;
                e.texture = SDL_CreateGPUTexture(device_, &ti);
                if (e.texture == nullptr) {
                    if (err) *err = std::string("SDL_CreateGPUTexture(texture) 失败：") + SDL_GetError();
                    return false;
                }
                e.width = draw.texture->width;
                e.height = draw.texture->height;
                e.uploaded_generation = 0xFFFFFFFFu;
            }
            draw.gpu_texture = e.texture;
            if (e.uploaded_generation != draw.texture->generation) {
                to_upload[e.texture] = draw.texture;
                upload_meta[e.texture] = {base_key, draw.texture->generation};
            }
        }
        std::size_t tex_bytes = 0;
        std::map<SDL_GPUTexture*, std::size_t> upload_offsets;
        for (auto& [tex, pt] : to_upload) {
            const std::size_t off = (tex_bytes + 511u) & ~static_cast<std::size_t>(511u);
            upload_offsets[tex] = off;
            tex_bytes = off + pt->pixels.size();
        }
        const std::size_t vertex_bytes = static_cast<std::size_t>(queued_vertices_) * sizeof(Vertex);
        SDL_GPUTransferBuffer* tex_tb = nullptr;
        SDL_GPUTransferBuffer* vtx_tb = nullptr;
        auto releaseTbs = [&]() {
            if (tex_tb != nullptr) SDL_ReleaseGPUTransferBuffer(device_, tex_tb);
            if (vtx_tb != nullptr) SDL_ReleaseGPUTransferBuffer(device_, vtx_tb);
            tex_tb = nullptr;
            vtx_tb = nullptr;
        };
        if (tex_bytes > 0u) {
            SDL_GPUTransferBufferCreateInfo ti{};
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            ti.size = static_cast<Uint32>(tex_bytes);
            tex_tb = SDL_CreateGPUTransferBuffer(device_, &ti);
            if (tex_tb == nullptr) {
                if (err) *err = std::string("SDL_CreateGPUTransferBuffer(textures) 失败：") + SDL_GetError();
                return false;
            }
            auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, tex_tb, false));
            if (mapped == nullptr) {
                releaseTbs();
                if (err) *err = "SDL_MapGPUTransferBuffer(textures) 失败";
                return false;
            }
            for (auto& [tex, pt] : to_upload) {
                std::memcpy(mapped + upload_offsets[tex], pt->pixels.data(), pt->pixels.size());
            }
            SDL_UnmapGPUTransferBuffer(device_, tex_tb);
        }
        if (vertex_bytes > 0u) {
            SDL_GPUTransferBufferCreateInfo ti{};
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            ti.size = static_cast<Uint32>(vertex_bytes);
            vtx_tb = SDL_CreateGPUTransferBuffer(device_, &ti);
            if (vtx_tb == nullptr) {
                releaseTbs();
                if (err) *err = std::string("SDL_CreateGPUTransferBuffer(vertices) 失败：") + SDL_GetError();
                return false;
            }
            auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, vtx_tb, false));
            if (mapped == nullptr) {
                releaseTbs();
                if (err) *err = "SDL_MapGPUTransferBuffer(vertices) 失败";
                return false;
            }
            std::size_t cursor = 0;
            for (const QueuedDraw& d : queue_) {
                const std::size_t bytes = d.vertices.size() * sizeof(Vertex);
                std::memcpy(mapped + cursor, d.vertices.data(), bytes);
                cursor += bytes;
            }
            SDL_UnmapGPUTransferBuffer(device_, vtx_tb);
        }
        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
        if (cmd == nullptr) {
            releaseTbs();
            if (err) *err = std::string("SDL_AcquireGPUCommandBuffer 失败：") + SDL_GetError();
            return false;
        }
        if (tex_bytes > 0u || vertex_bytes > 0u) {
            SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
            for (auto& [tex, pt] : to_upload) {
                SDL_GPUTextureTransferInfo src{};
                src.transfer_buffer = tex_tb;
                src.offset = static_cast<Uint32>(upload_offsets[tex]);
                src.pixels_per_row = 0;
                src.rows_per_layer = 0;
                SDL_GPUTextureRegion dst{};
                dst.texture = tex;
                dst.x = 0; dst.y = 0; dst.z = 0;
                dst.w = static_cast<Uint32>(pt->width);
                dst.h = static_cast<Uint32>(pt->height);
                dst.d = 1;
                SDL_UploadToGPUTexture(copy, &src, &dst, true);
            }
            if (vertex_bytes > 0u) {
                SDL_GPUBufferRegion dst{};
                dst.buffer = vertex_buffer_;
                dst.offset = 0;
                dst.size = static_cast<Uint32>(vertex_bytes);
                SDL_GPUTransferBufferLocation src{};
                src.transfer_buffer = vtx_tb;
                src.offset = 0;
                SDL_UploadToGPUBuffer(copy, &src, &dst, true);
            }
            SDL_EndGPUCopyPass(copy);
        }
        bool encoded_render_pass = false;
        if (color_clear || had_draws) {
            SDL_GPUColorTargetInfo color{};
            color.texture = target_;
            color.load_op = color_clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
            color.store_op = SDL_GPU_STOREOP_STORE;
            color.clear_color = SDL_FColor{
                static_cast<float>((color_clear_bgra_ >> 16) & 0xFFu) / 255.0f,
                static_cast<float>((color_clear_bgra_ >> 8) & 0xFFu) / 255.0f,
                static_cast<float>(color_clear_bgra_ & 0xFFu) / 255.0f,
                static_cast<float>((color_clear_bgra_ >> 24) & 0xFFu) / 255.0f};
            SDL_GPUDepthStencilTargetInfo depth{};
            depth.texture = depth_;
            depth.clear_depth = need_depth_clear_z_;
            depth.load_op = need_depth_clear_ ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
            depth.store_op = SDL_GPU_STOREOP_STORE;
            depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
            depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
            SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &color, 1, &depth);
            if (had_draws) {
                for (const QueuedDraw& d : queue_) {
                    SDL_BindGPUGraphicsPipeline(pass, d.pipeline);
                    SDL_GPUViewport vp{};
                    vp.x = static_cast<float>(d.state.viewport_x);
                    vp.y = static_cast<float>(d.state.viewport_y);
                    vp.w = d.state.viewport_w > 0 ? static_cast<float>(d.state.viewport_w)
                                                  : static_cast<float>(width_);
                    vp.h = d.state.viewport_h > 0 ? static_cast<float>(d.state.viewport_h)
                                                  : static_cast<float>(height_);
                    vp.min_depth = 0.0f;
                    vp.max_depth = 1.0f;
                    SDL_SetGPUViewport(pass, &vp);
                    SDL_Rect scissor{0, 0, width_, height_};
                    if (d.state.scissor_enabled) {
                        scissor.x = d.state.scissor_x0;
                        scissor.y = d.state.scissor_y0;
                        scissor.w = d.state.scissor_x1 - d.state.scissor_x0;
                        scissor.h = d.state.scissor_y1 - d.state.scissor_y0;
                    }
                    SDL_SetGPUScissor(pass, &scissor);
                    SDL_GPUBufferBinding binding{vertex_buffer_,
                        d.vertex_offset * static_cast<Uint32>(sizeof(Vertex))};
                    SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
                    if (d.textured && d.gpu_texture != nullptr && d.gpu_sampler != nullptr) {
                        SDL_GPUTextureSamplerBinding tsb{d.gpu_texture, d.gpu_sampler};
                        SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
                    }
                    SDL_DrawGPUPrimitives(pass, static_cast<Uint32>(d.vertices.size()), 1, 0, 0);
                }
            }
            SDL_EndGPURenderPass(pass);
            encoded_render_pass = true;
        }
        const bool submitted = SDL_SubmitGPUCommandBuffer(cmd);
        releaseTbs();
        if (!submitted) {
            if (err) *err = std::string("SDL_SubmitGPUCommandBuffer 失败：") + SDL_GetError();
            return false;
        }
        for (const auto& [tex, meta] : upload_meta) {
            auto it = textures_.find(meta.first);
            if (it != textures_.end() && it->second.texture == tex) {
                it->second.uploaded_generation = meta.second;
            }
        }
        if (color_clear) {
            need_color_clear_ = false;
            color_clear_target_ = nullptr;
        }
        if (encoded_render_pass) need_depth_clear_ = false;
        if (had_draws) dirty_ = true;
        queue_.clear();
        pending_textures_.clear();
        queued_vertices_ = 0;
        return true;
    }

    const void* rasterTargetBase() const override { return target_base_; }
    std::size_t rasterQueuedDraws() const override { return queue_.size(); }

    void rasterRequestDepthClear(float z) override {
        need_depth_clear_ = true;
        need_depth_clear_z_ = z;
    }

    void rasterRequestColorClear(std::uint32_t bgra8_pixel) override {
        need_color_clear_ = true;
        color_clear_bgra_ = bgra8_pixel;
        color_clear_target_ = target_base_;
        dirty_ = true;
    }

    void rasterDiscardTarget() override {
        queue_.clear();
        pending_textures_.clear();
        queued_vertices_ = 0;
        staging_.clear();
        staging_used_ = 0;
        for (auto& kv : textures_) {
            if (kv.second.texture != nullptr) {
                SDL_ReleaseGPUTexture(device_, kv.second.texture);
            }
        }
        textures_.clear();
        for (auto& kv : samplers_) {
            if (kv.second != nullptr) SDL_ReleaseGPUSampler(device_, kv.second);
        }
        samplers_.clear();
        if (vertex_buffer_ != nullptr) SDL_ReleaseGPUBuffer(device_, vertex_buffer_);
        vertex_buffer_ = nullptr;
        vertex_capacity_ = 0;
        for (auto& [k, p] : pipelines_) {
            if (p != nullptr) SDL_ReleaseGPUGraphicsPipeline(device_, p);
        }
        pipelines_.clear();
        destroyTargets();
        width_ = 0; height_ = 0; alpha_ = false;
        target_base_ = nullptr;
        target_format_ = SurfaceFormat{};
        dirty_ = false;
        need_color_clear_ = false;
        color_clear_target_ = nullptr;
        need_depth_clear_ = true;
        need_depth_clear_z_ = 1.0f;
    }

    bool rasterDirty() const override { return dirty_ || !queue_.empty() || need_color_clear_; }

private:
    struct TextureCacheEntry {
        SDL_GPUTexture* texture = nullptr;
        int width = 0;
        int height = 0;
        std::uint32_t uploaded_generation = 0;
        bool uploaded_ok = false;
    };

    bool createShaders(std::string* err) {
#if defined(_WIN32)
        auto compile = [&](const char* entry, const char* profile,
                           SDL_GPUShaderStage stage, Uint32 samplers) -> SDL_GPUShader* {
            ID3DBlob* blob = nullptr;
            ID3DBlob* errors = nullptr;
            const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
            if (FAILED(D3DCompile(kShaderSource, std::strlen(kShaderSource),
                                  "d3d9_gpu.hlsl", nullptr, nullptr, entry, profile,
                                  flags, 0, &blob, &errors))) {
                if (err) *err = std::string("D3DCompile(") + entry + ") 失败：" +
                                (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                if (errors) errors->Release();
                return nullptr;
            }
            if (errors) errors->Release();
            SDL_GPUShaderCreateInfo ci{};
            ci.code = static_cast<const Uint8*>(blob->GetBufferPointer());
            ci.code_size = blob->GetBufferSize();
            ci.entrypoint = entry;
            ci.format = kShaderFormat;
            ci.stage = stage;
            ci.num_samplers = samplers;
            SDL_GPUShader* sh = SDL_CreateGPUShader(device_, &ci);
            blob->Release();
            return sh;
        };
        vertex_shader_ = compile("VSMain", "vs_5_1", SDL_GPU_SHADERSTAGE_VERTEX, 0);
        pixel_shader_ = compile("PSMain", "ps_5_1", SDL_GPU_SHADERSTAGE_FRAGMENT, 0);
        for (std::size_t i = 0; i < kTexEntryCount; ++i) {
            pixel_shaders_tex_[i] = compile(kTexEntries[i].entry, "ps_5_1",
                                            SDL_GPU_SHADERSTAGE_FRAGMENT, 1);
        }
#elif defined(__APPLE__)
        auto make = [&](const char* entry, SDL_GPUShaderStage stage,
                        Uint32 samplers) -> SDL_GPUShader* {
            SDL_GPUShaderCreateInfo ci{};
            ci.code = reinterpret_cast<const Uint8*>(kShaderSource);
            ci.code_size = std::strlen(kShaderSource);
            ci.entrypoint = entry;
            ci.format = kShaderFormat;
            ci.stage = stage;
            ci.num_samplers = samplers;
            return SDL_CreateGPUShader(device_, &ci);
        };
        vertex_shader_ = make("VSMain", SDL_GPU_SHADERSTAGE_VERTEX, 0);
        pixel_shader_ = make("PSMain", SDL_GPU_SHADERSTAGE_FRAGMENT, 0);
        for (std::size_t i = 0; i < kTexEntryCount; ++i) {
            pixel_shaders_tex_[i] = make(kTexEntries[i].entry,
                                         SDL_GPU_SHADERSTAGE_FRAGMENT, 1);
        }
#else
        (void)err;
        return false;
#endif
        bool ok = vertex_shader_ != nullptr && pixel_shader_ != nullptr;
        for (SDL_GPUShader* s : pixel_shaders_tex_) {
            if (s == nullptr) ok = false;
        }
        if (!ok) {
            if (err && err->empty()) {
                *err = std::string("SDL_CreateGPUShader(") + kShaderFormatName +
                       ") 失败：" + SDL_GetError();
            }
            return false;
        }
        return true;
    }

    void destroyColorTarget() {
        if (target_ != nullptr) SDL_ReleaseGPUTexture(device_, target_);
        target_ = nullptr;
    }

    void destroyTargets() {
        destroyColorTarget();
        if (depth_ != nullptr) SDL_ReleaseGPUTexture(device_, depth_);
        depth_ = nullptr;
        depth_w_ = 0;
        depth_h_ = 0;
    }

    void shutdown() {
        if (device_ == nullptr) return;
        rasterDiscardTarget();
        if (vertex_shader_ != nullptr) SDL_ReleaseGPUShader(device_, vertex_shader_);
        if (pixel_shader_ != nullptr) SDL_ReleaseGPUShader(device_, pixel_shader_);
        vertex_shader_ = nullptr;
        pixel_shader_ = nullptr;
        for (SDL_GPUShader*& ps : pixel_shaders_tex_) {
            if (ps != nullptr) SDL_ReleaseGPUShader(device_, ps);
            ps = nullptr;
        }
        SDL_DestroyGPUDevice(device_);
        device_ = nullptr;
    }

    bool ensureVertexBuffer(Uint32 bytes, std::string* err) {
        if (bytes <= vertex_capacity_) return true;
        Uint32 want = vertex_capacity_ != 0 ? vertex_capacity_ : 4096u;
        while (want < bytes) {
            if (want > 0x80000000u) { want = bytes; break; }
            want *= 2u;
        }
        if (vertex_buffer_ != nullptr) SDL_ReleaseGPUBuffer(device_, vertex_buffer_);
        SDL_GPUBufferCreateInfo bi{};
        bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
        bi.size = want;
        vertex_buffer_ = SDL_CreateGPUBuffer(device_, &bi);
        vertex_capacity_ = want;
        if (vertex_buffer_ == nullptr) {
            vertex_capacity_ = 0;
            if (err) *err = std::string("SDL_CreateGPUBuffer(vertex) 失败：") + SDL_GetError();
            return false;
        }
        return true;
    }

    SDL_GPUSampler* samplerFor(const GpuSampler& s, std::string* err) {
        const std::uint32_t key =
            static_cast<std::uint32_t>(s.address_u) |
            (static_cast<std::uint32_t>(s.address_v) << 3) |
            (static_cast<std::uint32_t>(s.mag_filter) << 6) |
            (static_cast<std::uint32_t>(s.min_filter) << 7) |
            (static_cast<std::uint32_t>(s.mipmap ? 1u : 0u) << 8);
        auto it = samplers_.find(key);
        if (it != samplers_.end()) return it->second;
        auto addr = [](GpuAddress a) {
            switch (a) {
                case GpuAddress::Wrap: return SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
                case GpuAddress::Mirror: return SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT;
                case GpuAddress::Clamp: break;
            }
            return SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        };
        auto filt = [](GpuFilter f) {
            return f == GpuFilter::Linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
        };
        SDL_GPUSamplerCreateInfo si{};
        si.min_filter = filt(s.min_filter);
        si.mag_filter = filt(s.mag_filter);
        si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        si.min_lod = 0.0f;
        si.max_lod = s.mipmap ? 1000.0f : 0.49f;
        si.address_mode_u = addr(s.address_u);
        si.address_mode_v = addr(s.address_v);
        si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        SDL_GPUSampler* samp = SDL_CreateGPUSampler(device_, &si);
        if (samp == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUSampler 失败：") + SDL_GetError();
            return nullptr;
        }
        samplers_[key] = samp;
        return samp;
    }

    static std::uint64_t pipelineKey(const GpuRasterState& s, bool textured) {
        std::uint64_t k = 0;
        int shift = 0;
        auto put = [&](std::uint64_t v, int bits) {
            k |= (v & ((1ull << bits) - 1ull)) << shift;
            shift += bits;
        };
        put(textured ? 1u : 0u, 1);
        put(static_cast<std::uint64_t>(s.tex_mode), 3);
        put(s.blend ? 1u : 0u, 1);
        put(static_cast<std::uint64_t>(s.src_blend), 4);
        put(static_cast<std::uint64_t>(s.dst_blend), 4);
        put(static_cast<std::uint64_t>(s.blend_op), 3);
        put(s.separate_alpha_blend ? 1u : 0u, 1);
        put(static_cast<std::uint64_t>(s.src_blend_alpha), 4);
        put(static_cast<std::uint64_t>(s.dst_blend_alpha), 4);
        put(static_cast<std::uint64_t>(s.blend_op_alpha), 3);
        put(s.color_write, 4);
        put(s.depth_test ? 1u : 0u, 1);
        put(s.depth_write ? 1u : 0u, 1);
        put(s.depth_func, 4);
        return k;
    }

    SDL_GPUShader* texShaderFor(GpuTexMode mode) const {
        for (std::size_t i = 0; i < kTexEntryCount; ++i) {
            if (kTexEntries[i].mode == mode) return pixel_shaders_tex_[i];
        }
        return pixel_shaders_tex_[0];
    }

    SDL_GPUGraphicsPipeline* pipelineFor(const GpuRasterState& state, bool textured,
                                         std::string* err) {
        const std::uint64_t key = pipelineKey(state, textured);
        auto it = pipelines_.find(key);
        if (it != pipelines_.end()) return it->second;
        SDL_GPUColorTargetDescription color{};
        color.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        color.blend_state.enable_blend = state.blend;
        if (state.blend) {
            SDL_GPUBlendFactor sc, dc, sa, da;
            SDL_GPUBlendOp cop, aop;
            if (!sdlBlendFactor(state.src_blend, &sc) ||
                !sdlBlendFactor(state.dst_blend, &dc) ||
                !sdlBlendFactor(state.src_blend_alpha, &sa) ||
                !sdlBlendFactor(state.dst_blend_alpha, &da) ||
                !sdlBlendOp(state.blend_op, &cop) ||
                !sdlBlendOp(state.blend_op_alpha, &aop)) {
                if (err) *err = "SDL_GPU 不支持该 blend factor/op 组合";
                return nullptr;
            }
            color.blend_state.src_color_blendfactor = sc;
            color.blend_state.dst_color_blendfactor = dc;
            color.blend_state.color_blend_op = cop;
            color.blend_state.src_alpha_blendfactor = sa;
            color.blend_state.dst_alpha_blendfactor = da;
            color.blend_state.alpha_blend_op = aop;
        }
        color.blend_state.enable_color_write_mask = state.color_write != 0xFu;
        color.blend_state.color_write_mask = colorMask(state.color_write);
        SDL_GPUVertexBufferDescription vb{};
        vb.slot = 0;
        vb.pitch = sizeof(Vertex);
        vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexAttribute attrs[4]{};
        attrs[0].location = 0;
        attrs[0].buffer_slot = 0;
        attrs[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
        attrs[0].offset = 0;
        attrs[1].location = 1;
        attrs[1].buffer_slot = 0;
        attrs[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4;
        attrs[1].offset = sizeof(float) * 3u;
        attrs[2].location = 2;
        attrs[2].buffer_slot = 0;
        attrs[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        attrs[2].offset = sizeof(float) * 7u;
        attrs[3].location = 3;
        attrs[3].buffer_slot = 0;
        attrs[3].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT;
        attrs[3].offset = sizeof(float) * 9u;
        SDL_GPUVertexInputState vin{};
        vin.vertex_buffer_descriptions = &vb;
        vin.num_vertex_buffers = 1;
        vin.vertex_attributes = attrs;
        vin.num_vertex_attributes = 4;
        SDL_GPUGraphicsPipelineCreateInfo ci{};
        ci.vertex_shader = vertex_shader_;
        ci.fragment_shader = textured ? texShaderFor(state.tex_mode) : pixel_shader_;
        ci.vertex_input_state = vin;
        ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_CLOCKWISE;
        ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        ci.depth_stencil_state.compare_op =
            state.depth_test ? compareOp(state.depth_func) : SDL_GPU_COMPAREOP_ALWAYS;
        ci.depth_stencil_state.enable_depth_test = state.depth_test;
        ci.depth_stencil_state.enable_depth_write =
            state.depth_test && state.depth_write;
        ci.target_info.color_target_descriptions = &color;
        ci.target_info.num_color_targets = 1;
        ci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        ci.target_info.has_depth_stencil_target = true;
        SDL_GPUGraphicsPipeline* p = SDL_CreateGPUGraphicsPipeline(device_, &ci);
        if (p == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUGraphicsPipeline 失败：") + SDL_GetError();
            return nullptr;
        }
        pipelines_[key] = p;
        return p;
    }

    bool uploadTexture(const PendingTexture* pt, SDL_GPUTexture* tex,
                       std::string* err) {
        (void)pt; (void)tex; (void)err;
        // Uploads are batched in rasterFlush; this hook is kept for future
        // per-texture fast paths.
        return true;
    }

    bool downloadToGuest(std::uint8_t* pixels, std::uint32_t pitch,
                         int width, int height, std::string* err) {
        if (target_ == nullptr || width != width_ || height != height_) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        if (pixels == nullptr || pitch < static_cast<std::uint32_t>(width) * 4u) {
            if (err) *err = "SDL_GPU：读回像素/步长非法";
            return false;
        }
        const std::size_t bytes = static_cast<std::size_t>(width) * 4u * height;
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        ti.size = static_cast<Uint32>(bytes);
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &ti);
        if (tb == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUTransferBuffer(download) 失败：") + SDL_GetError();
            return false;
        }
        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
        if (cmd == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_AcquireGPUCommandBuffer 失败";
            return false;
        }
        SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureRegion src{};
        src.texture = target_;
        src.w = static_cast<Uint32>(width);
        src.h = static_cast<Uint32>(height);
        src.d = 1;
        SDL_GPUTextureTransferInfo dst{};
        dst.transfer_buffer = tb;
        dst.pixels_per_row = static_cast<Uint32>(width);
        dst.rows_per_layer = static_cast<Uint32>(height);
        SDL_DownloadFromGPUTexture(copy, &src, &dst);
        SDL_EndGPUCopyPass(copy);
        SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        if (fence == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_SubmitGPUCommandBufferAndAcquireFence 失败";
            return false;
        }
        SDL_WaitForGPUFences(device_, true, &fence, 1);
        SDL_ReleaseGPUFence(device_, fence);
        const void* mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_MapGPUTransferBuffer(download) 失败";
            return false;
        }
        for (int y = 0; y < height; ++y) {
            std::uint8_t* out = pixels + static_cast<std::size_t>(y) * pitch;
            std::memcpy(out,
                        static_cast<const std::uint8_t*>(mapped) +
                            static_cast<std::size_t>(y) * width * 4u,
                        static_cast<std::size_t>(width) * 4u);
            if (!alpha_) {
                for (int x = 0; x < width; ++x) out[x * 4 + 3] = 0;
            }
        }
        SDL_UnmapGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        dirty_ = false;
        return true;
    }

    SDL_GPUDevice* device_ = nullptr;
    SDL_GPUShader* vertex_shader_ = nullptr;
    SDL_GPUShader* pixel_shader_ = nullptr;
    SDL_GPUShader* pixel_shaders_tex_[kTexEntryCount] = {};
    SDL_GPUTexture* target_ = nullptr;
    SDL_GPUTexture* depth_ = nullptr;
    SDL_GPUBuffer* vertex_buffer_ = nullptr;
    Uint32 vertex_capacity_ = 0;
    std::map<std::uint64_t, SDL_GPUGraphicsPipeline*> pipelines_;
    std::map<std::uint64_t, TextureCacheEntry> textures_;
    std::map<std::uint32_t, SDL_GPUSampler*> samplers_;
    std::vector<QueuedDraw> queue_;
    std::map<std::tuple<std::uint64_t, std::uint32_t, std::uint32_t>,
             std::shared_ptr<PendingTexture>> pending_textures_;
    std::size_t queued_vertices_ = 0;
    std::vector<std::uint8_t> staging_;
    std::size_t staging_used_ = 0;
    int width_ = 0;
    int height_ = 0;
    bool alpha_ = false;
    int depth_w_ = 0;
    int depth_h_ = 0;
    const std::uint8_t* target_base_ = nullptr;
    SurfaceFormat target_format_{};
    bool dirty_ = false;
    bool need_depth_clear_ = true;
    float need_depth_clear_z_ = 1.0f;
    bool need_color_clear_ = false;
    std::uint32_t color_clear_bgra_ = 0;
    const void* color_clear_target_ = nullptr;
    std::string name_;
};

}  // namespace

std::unique_ptr<GpuRaster> createSdlGpuRaster(std::string* err) {
    auto raster = std::make_unique<SdlGpuRaster>();
    if (!raster->init(err)) return nullptr;
    return raster;
}

}  // namespace age::runtime
