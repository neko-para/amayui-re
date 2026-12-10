// emulator-lift · GPU 光栅化后端接口（SDL-free）
//
// ★ 只做 **光栅化**：顶点已经由 CPU 做完 T&L / 裁剪 / 屏幕映射（d3d9_pipeline.cpp），
//   这里接收屏幕空间三角形 + 状态，由宿主 GPU 画到 guest 后缓冲的镜像纹理。
// ★ **GPU 是唯一的光栅实现**（`REQ-01M78BF1FNNH6K8N8GEY6GQYXX`）：没有 `--raster` 开关，
//   建不出 GPU device 就拒绝启动。
// ★ 后端实现负责：镜像纹理、绘制、把像素读回 guest（Present / 回退时）。
// ★ 另外可选地暴露 `GpuDirectPresenter`（`--present window`）：
//   把**同一份** target blit 到窗口 swapchain，呈现不再经过 `SDL_UpdateTexture`。
//   光栅化与呈现仍是两件事：`directPresenter()==nullptr` 时呈现走 SDL_Renderer / headless。
//
// ★ 合批口径（2026-11）：一次 draw 不再各自提交一次 —— `rasterQueue` 入队，`rasterFlush` 把
//   一帧的 draw 合成**一个** command buffer。★ 方案 C（先脏矩形判、再切段）：纹理内容在队列里
//   被引用期间发生变化时，**先判**写入矩形与本段已入队 draw 的采样矩形是否相交；相交才在边界处
//   切段（`[copy][render 1..k][copy][render k+1..n]`），不相交就不切。切段 ≠ 提交：整帧只在
//   "要 CPU 看见"（读回 / 换 target / Present）时 `Submit` 一次。
//   ⛔ 只合并提交，不合并 draw：每条 draw 的 pipeline/blend/ztest/viewport/scissor/sampler/纹理
//   都逐条保留、顺序不变。屏障清单见 `d3d9_gpu.cpp` 文件头。
// ★ 状态口径（`GpuRasterState`）：只表达**后端能画**的 D3D9 固定功能状态子集。
//   准入判定在 `d3d9::gpuEligible()` / `d3d9::gpuBlendStateFor()`（纯函数，夹具可测）；
//   ⛔ 这里不猜"近似等价"——映射不了的状态由调用方回退 CPU 并记账。
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/surface.h"

namespace lift {

// 屏幕空间顶点（CPU 做完 T&L / 裁剪 / 屏幕映射之后交给 GPU 光栅的东西）。
//
// ★ 颜色与 uv 是**已经乘过 1/w 的值**（`diffuse/w`、`uv/w`）：D3D9 的插值是透视校正的，而 GPU 的
//   片元属性插值在**屏幕空间线性** ⇒ 后端必须在顶点里同时拿到**逐顶点**的 `1/w`，片元里再
//   `attr = attr_over_w / invw` 把透视校正还原回来（口径 / 判据见 `docs/03-emulator/gpu-perspective.md`）。
//   · 固定功能 / XYZRHW / sprite 的批 `w == 1` ⇒ `invw == 1` ⇒ 那个除法是**恒等**（逐像素与旧实现相同）；
//   · ⛔ 不要"整批一个 invw"：`w` 是**逐顶点**的，整批近似会在大深度跨度上系统性画错（近处糊、远处抖）。
//   · `w` 不可表示（`w <= 0` / 非有限）的批在 `submitPrimitives` 就**具名拒绝**了（位 21
//     `kUnGpuVertexW`）⇒ 到这里 `invw` 一定是有限正数。
struct GpuRasterVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float r = 1.0f;    // diffuse.r / w
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
    float u = 0.0f;    // texcoord.u / w
    float v = 0.0f;    // texcoord.v / w
    float invw = 1.0f; // 1/w（逐顶点）
};

// 顶点上**真正的** uv（= `(u/w) ÷ (1/w)`；`w == 1` 时就是 `u`）。
// `invw` 非正 / 非有限 ⇒ false —— 调用方按"整幅"这类**保守**方式处理，⛔ 不猜一个 uv。
inline bool gpuVertexUv(const GpuRasterVertex& v, float* u, float* vv) {
    if (!(v.invw > 0.0f) || !std::isfinite(v.invw)) return false;
    const float iu = v.u / v.invw;
    const float iv = v.v / v.invw;
    if (!std::isfinite(iu) || !std::isfinite(iv)) return false;
    *u = iu;
    *vv = iv;
    return true;
}

// ---------------------------------------------------------------------------------------
// texel 矩形 + 方案 C（先脏矩形判、再切段）的**纯函数**判据
// ---------------------------------------------------------------------------------------
// ★ 坐标口径：texel 坐标、**右/下开区间**（`x + w` = right，`y + h` = bottom），单位 = 纹理像素。
// ★ 为什么放进这个 SDL-free 的头文件：真后端与 Mock 后端必须用**同一份**判据；夹具可以直接测它。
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

// 一条 draw 的采样区域 = 顶点 u/v 的 bbox × 纹理尺寸，**外扩 1 texel**（过滤/纯量化的保守外扩）。
// ★ uv 必须取**透视校正后的顶点 uv**（`gpuVertexUv` = `(u/w)÷(1/w)`）：`GpuRasterVertex::u/v` 是
//   `u/w`，`w != 1` 时 `u/w` 的 bbox 与真实采样范围可以差一个数量级（近处 uv/w 小、远处大）
//   ⇒ 直接拿 `u/w` 算脏区会**少传 texel**（画面缺一块而看不出来）。
// ★ 保守到底的四条（做不到就返回整幅，宁可多切一段，⛔ 不许少切）：
//   · u/v 有任何一项落在 [0,1] 之外（WRAP 寻址会把整幅都采到）、或非有限值 ⇒ 整幅；
//   · **寻址是 WRAP/MIRROR 且 bbox 贴到 0/1 边界** ⇒ 整幅（贴边采样会把对边 texel 也采进来：
//     Linear 必采、Nearest 在 u==1.0 处正好落到对边）；
//   · 顶点数为 0 / 尺寸非法 ⇒ 空矩形（这条 draw 不可能采到任何 texel）；
//   · 外扩后与纹理求交为空（完全采样不到）⇒ 空矩形。
inline GpuTexelRect gpuDrawSampleRect(const GpuRasterVertex* v, std::size_t n, int width, int height,
                                      bool wrap_u = false, bool wrap_v = false) {
    GpuTexelRect whole{0, 0, width, height};
    if (v == nullptr || n == 0) return GpuTexelRect{};
    if (width <= 0 || height <= 0) return GpuTexelRect{};
    float umin = 0.0f;
    float vmin = 0.0f;
    if (!gpuVertexUv(v[0], &umin, &vmin)) return whole;
    float umax = umin;
    float vmax = vmin;
    for (std::size_t i = 1; i < n; ++i) {
        float uu = 0.0f;
        float vv = 0.0f;
        if (!gpuVertexUv(v[i], &uu, &vv)) return whole;
        if (uu < umin) umin = uu;
        if (uu > umax) umax = uu;
        if (vv < vmin) vmin = vv;
        if (vv > vmax) vmax = vv;
    }
    if (!std::isfinite(umin) || !std::isfinite(umax) || !std::isfinite(vmin) || !std::isfinite(vmax)) return whole;
    if (umin < 0.0f || vmin < 0.0f || umax > 1.0f || vmax > 1.0f) return whole;
    if ((wrap_u && (umin <= 0.0f || umax >= 1.0f)) || (wrap_v && (vmin <= 0.0f || vmax >= 1.0f))) return whole;
    int x0 = static_cast<int>(std::floor(static_cast<double>(umin) * static_cast<double>(width))) - 1;
    int y0 = static_cast<int>(std::floor(static_cast<double>(vmin) * static_cast<double>(height))) - 1;
    int x1 = static_cast<int>(std::ceil(static_cast<double>(umax) * static_cast<double>(width))) + 1;
    int y1 = static_cast<int>(std::ceil(static_cast<double>(vmax) * static_cast<double>(height))) + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > width) x1 = width;
    if (y1 > height) y1 = height;
    if (x1 <= x0 || y1 <= y0) return GpuTexelRect{};
    return GpuTexelRect{x0, y0, x1 - x0, y1 - y0};
}

// 方案 C 的**切段判据**（纯函数）：脏区与本段已入队、采样**同一纹理**的 draw 的采样矩形相交 ⇒
// 必须在内容变更边界处切段；全不相交 ⇒ 不用切（上传并进本段开头那个 copy pass，字节不变、
// 那些 draw 也采不到新内容）。
inline bool gpuDirtyRectNeedsCut(const GpuTexelRect& dirty, const GpuTexelRect* samples, std::size_t count) {
    if (dirty.empty()) return false;
    for (std::size_t i = 0; i < count; ++i) {
        if (gpuTexelRectsIntersect(dirty, samples[i])) return true;
    }
    return false;
}

// 这次内容变更**必须上传的区域**（纯函数；真后端与 Mock 共用，⛔ 不要各写一份）。
//   · 写区未知 / 版本对不上 / 后端已录内容是"未知" ⇒ `whole = true`（整幅，必然要切段）；
//   · 后端已录内容正好是"上一次写入的那一版" ⇒ 只脏了最近一次 LockRect 的矩形。
// ★ 定义放在 `GpuRasterTexture` 之后（它要读那个结构）。

// D3DBLEND 的可表达子集（0 = 不支持；映射失败由 gpuBlendStateFor 拒绝）。
enum class GpuBlendFactor : std::uint8_t {
    Zero = 0,
    One,
    SrcColor,
    InvSrcColor,
    DstColor,
    InvDstColor,
    SrcAlpha,
    InvSrcAlpha,
    DstAlpha,
    InvDstAlpha,
    SrcAlphaSaturate,
};

// D3DBLENDOP 的可表达子集
enum class GpuBlendOp : std::uint8_t {
    Add = 0,
    Subtract,
    ReverseSubtract,
    Min,
    Max,
};

// 纹理 stage 0 的"颜色/alpha 怎么从 texture 与 diffuse 得来"（片元着色器置换）。
//   ModulateBoth            : tex * diffuse（颜色与 alpha 都是）
//   SelectTextureBoth       : tex（颜色与 alpha 都忽略 diffuse）
//   ModulateColorSelectAlpha: 颜色 tex*diffuse，alpha 取 tex.a
//   SelectColorModulateAlpha: 颜色取 tex，alpha tex.a*diffuse.a
//   ModulateColorDiffuseAlpha: 颜色 tex*diffuse，alpha 取 diffuse.a
//   SelectColorDiffuseAlpha : 颜色取 tex，alpha 取 diffuse.a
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
    // `D3DSAMP_MIPFILTER != D3DTEXF_NONE`。false ⇒ 后端用 `max_lod = 0` 的 sampler
    //   （D3D9 的 D3DTEXF_NONE = "关掉 mipmap" ⇒ 只采 level 0）。
    //   ★ `max_lod` 是 **per-sampler** 字段（不是纹理属性）⇒ 同一张纹理的两批可以各用一档。
    bool mipmap = true;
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
    std::uint32_t depth_func = 4;  // D3DCMP_LESSEQUAL
    // ---- 混合（D3D9 设备状态 → SDL_GPUColorTargetBlendState 的 color/alpha 两段）----
    bool blend = false;
    GpuBlendFactor src_blend = GpuBlendFactor::SrcAlpha;
    GpuBlendFactor dst_blend = GpuBlendFactor::InvSrcAlpha;
    GpuBlendOp blend_op = GpuBlendOp::Add;
    bool separate_alpha_blend = false;
    GpuBlendFactor src_blend_alpha = GpuBlendFactor::SrcAlpha;
    GpuBlendFactor dst_blend_alpha = GpuBlendFactor::InvSrcAlpha;
    GpuBlendOp blend_op_alpha = GpuBlendOp::Add;
    // D3DCOLORWRITEENABLE_*：R=1 G=2 B=4 A=8（⛔ 与 SDL 的 RGBA 位序一致，但语义各自有注释）
    std::uint8_t color_write = 0xFu;
    // 纹理 stage 0 的片元置换（只在 rasterDrawTextured 时使用）
    GpuTexMode tex_mode = GpuTexMode::ModulateBoth;
};

struct GpuRasterTexture {
    const std::uint8_t* pixels = nullptr;
    std::uint32_t pitch = 0;
    int width = 0;
    int height = 0;
    SurfaceFormat format;
    const void* key = nullptr;  // guest 纹理像素指针（缓存键）
    // guest 纹理内容版本（`TextureInfo::version`：0 = 未知，非 0 = 已知内容的单调序列号）。
    // 非 0 且与缓存一致 ⇒ 不重传、也不做内容哈希；0 = 未知（刚 Lock / 当过 render target）
    // ⇒ 后端退回内容哈希比较。
    std::uint32_t generation = 0;
    // guest 纹理身份（进程级单调 serial）。★ 缓存键用它：guest 指针 / 尺寸 / alpha / generation
    // 都可能撞车（arena 复用 + 新对象 generation 也从 0/1 起）。0 = 夹具/白纹理 ⇒ 退回指针键。
    std::uint32_t serial = 0;
    GpuSampler sampler;         // 缺省 Point/Clamp/无 mip；D3DXSprite 从 device stage-0 填（不靠缺省）
    // ---- 方案 C 的"内容变更边界"数据（由 guest 侧的 LockRect/UnlockRect 记录，生产者填）----
    // ★ 语义：guest 只在 `LockRect` 允许的矩形内写像素（D3D9 API 契约；矩形外的直写是未定义行为）。
    //   `content_change_version` = 最近一次 UnlockRect 发的内容版本；`content_change_prev_version`
    //   = 它之前的版本。后端据此判断"缓存里的内容是哪一版"，只上传真正脏的那块矩形。
    // ★ `content_change_known == false` ⇒ 写区未知 ⇒ 后端按**整幅**处理（也必然切段，⛔ 不猜）。
    bool content_change_known = false;
    GpuTexelRect content_change_rect;               // 最近一次内容变更的写入区域（texel，右/下开）
    std::uint32_t content_change_version = 0;       // 该变更对应的内容版本（必须 == generation 才算数）
    std::uint32_t content_change_prev_version = 0;  // 变更前的版本（0 = 没有 ⇒ 不能声称缓存越过了它）
};

// GPU 纹理缓存身份键（纯函数；夹具可直接测）。
//   · serial != 0：串行号唯一 ⇒ 键的高位标记 + serial×常量 ⊕ 尺寸 ⊕ alpha；⛔ 不复用指针/EA。
//   · serial == 0：退回 guest 像素指针键（D3DXSprite 的 1×1 白纹理、夹具纹理）。
//   · 两条路径用 bit63 区分，避免 serial 键与指针键碰撞。
inline std::uint64_t gpuTextureCacheKey(const GpuRasterTexture& t, int width, int height) {
    const std::uint64_t dims = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(width)) << 32) |
                               static_cast<std::uint64_t>(static_cast<std::uint32_t>(height));
    const std::uint64_t alpha = t.format.amask != 0 ? 1ull : 0ull;
    std::uint64_t k = 0;
    if (t.serial != 0) {
        k = static_cast<std::uint64_t>(t.serial) * 0x9E3779B97F4A7C15ull;
        k ^= dims * 0xBF58476D1CE4E5B9ull;
        k ^= alpha * 0x94D049BB133111EBull;
        return k | (1ull << 63);
    }
    const std::uint64_t ptr = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(t.key));
    k = ptr * 0x9E3779B97F4A7C15ull;
    k ^= dims * 0xBF58476D1CE4E5B9ull;
    k ^= alpha * 0x94D049BB133111EBull;
    return k & ~(1ull << 63);
}

// 这次内容变更**必须上传的区域**（纯函数；真后端与 Mock 共用，⛔ 不要各写一份）。
//   · 写区未知 / 版本对不上 / 后端已录内容是"未知" ⇒ `whole = true`（整幅，必然要切段）；
//   · 后端已录内容正好是"上一次写入的那一版" ⇒ 只脏了最近一次 LockRect 的矩形。
struct GpuDirtyRegion {
    bool whole = true;  // true = 按整幅处理；false = `rect` 就是脏区（已钳制到纹理范围、非空）
    GpuTexelRect rect;
};

inline GpuDirtyRegion gpuContentDirtyRegion(const GpuRasterTexture& t, std::uint32_t recorded_generation,
                                            int width, int height) {
    GpuDirtyRegion out;
    out.whole = true;
    out.rect = GpuTexelRect{0, 0, width, height};
    if (width <= 0 || height <= 0) return out;
    if (!t.content_change_known || t.generation == 0 || t.content_change_version != t.generation) return out;
    if (recorded_generation == 0 || recorded_generation != t.content_change_prev_version) return out;
    int x0 = t.content_change_rect.x;
    int y0 = t.content_change_rect.y;
    int x1 = t.content_change_rect.right();
    int y1 = t.content_change_rect.bottom();
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > width) x1 = width;
    if (y1 > height) y1 = height;
    if (x1 <= x0 || y1 <= y0) return out;  // 钳完是空 ⇒ 什么也证明不了 ⇒ 整幅（保守）
    out.whole = false;
    out.rect = GpuTexelRect{x0, y0, x1 - x0, y1 - y0};
    return out;
}

// ---------------------------------------------------------------------------------------
// GPU 直出（`--present window`）：把 GPU target 直接 blit 到窗口 swapchain
// ---------------------------------------------------------------------------------------
// ★ 只有真的拿到 `SDL_ClaimWindowForGPUDevice` 的后端才提供本接口；CPU 后端 / headless /
//   直出不可用而回退 SDL_Renderer 上传路径时，`GpuRaster::directPresenter()` 返回 nullptr
//   ⇒ 呈现语义与今天逐字节一致。
// ★ 为什么单列一个接口：claim / present mode / 窗口回读都**不属于光栅化**；塞进 `GpuRaster`
//   会让 CPU 后端也被迫实现一堆空函数，也会让"有没有直出"变成隐式状态。
// ★ 本头文件仍然 **SDL-free**：窗口用 `void*` 传（真类型只有 present_sdl.cpp / d3d9_gpu.cpp 知道）。
class GpuDirectPresenter {
public:
    virtual ~GpuDirectPresenter() = default;

    // 窗口创建后 claim swapchain（`SDL_ClaimWindowForGPUDevice`）+ 设 present mode。
    // 失败 ⇒ 调用方回退 SDL_Renderer 上传路径（⛔ 不假装直出）；`err` 必须带 SDL 的错误串。
    virtual bool directAttachWindow(void* sdl_window, bool vsync, std::string* err) = 0;
    // 释放 claim（**必须**在 `SDL_DestroyWindow` 之前调用）。
    virtual void directDetachWindow() = 0;
    // 已 claim 且 swapchain 格式可 blit ⇒ 呈现可以走直出。
    virtual bool directActive() const = 0;
    virtual const char* directDriverName() const = 0;   // 例 "direct3d12"
    virtual const char* directPresentMode() const = 0;  // 实际生效的 present mode（回退后也算实际值）

    // 本帧没有 GPU 绘制（guest 才是最新的）⇒ 呈现前把 guest 后缓冲上传到 target。
    // ⛔ 不会在读回之后调用（那时 guest 与 target 已经一致）。
    // 内部按需 `rasterPrepare(format, w, h)`（首帧可能还没有 target）。
    virtual bool directUploadGuest(const SurfaceFormat& format, const std::uint8_t* pixels, std::uint32_t pitch,
                                   int width, int height, std::string* err) = 0;
    // 「本帧的最新像素已经在 target 里」——由 `d3d9::Present` 在**读回之后**或**只 flush 不下载**
    // 之后置 true（两种路径都证明 target 是本帧最新；`[present-readback]` Phase A 起**不再**要求
    // target == guest）。缺省 false ⇒ 呈现前 sink 必须把 guest 上传，⛔ 不会把上一帧当这一帧
    // （DDraw Flip / 测试里直接 submitFrame 都走这条）。
    virtual void directSetTargetCurrent(bool current) = 0;
    virtual bool directTargetCurrent() const = 0;
    // target → swapchain（letterbox 缩放；窗口尺寸与 target 不同也支持）。
    // 最小化 / 零尺寸的帧返回 true 但什么都不呈现（⛔ 不当失败）。
    virtual bool directPresent(std::string* err) = 0;
    // 窗口像素回读（`--present-screenshot` / 捕获测试）：XRGB8888 字节序（B,G,R,X），含 letterbox 黑边。
    virtual bool directReadback(std::vector<std::uint8_t>* xrgb, int* width, int* height,
                               std::string* err) = 0;

    // -----------------------------------------------------------------------------------
    // 统一合成入口（M0）：把一块 **RGBA8** 叠层放到窗口 swapchain 的 (x,y)
    // -----------------------------------------------------------------------------------
    // ★ (x,y) = **画布原点**（窗口像素；由 `PresentSink::presentGeometry` + `uiCanvasOrigin` 算好，
    //   ⛔ 不是这里再算一遍 letterbox）。实现方只在 `directPresent` 的 letterbox blit **之后**再
    //   blit 一次（`load_op = SDL_GPU_LOADOP_LOAD`；叠层尺寸保持 1:1 窗口像素，超出 swapchain 裁掉）
    //   —— ⛔ 不要画进光栅化 target（那会经 `rasterSyncToGuest` 写回 guest 像素）。
    // ★ 纹理必须建在**同一 device**、格式与 `SDL_GetGPUSwapchainTextureFormat` 兼容；
    //   拿不到 / 不支持 ⇒ false + err（调用方只记账，⛔ 不假装画上去了）。
    // ★ 文本不变时调用方不必每帧重传；重复调用同尺寸只更新内容。
    // ★ `rgba == nullptr`（或 w/h <= 0）= **关掉**叠层：之后 `directPresent` 不再 blit，
    //   并且实现方应当**释放**已建的 GPU 纹理（⛔ 不许只置 visible=false 造成泄漏）。
    // ★ 默认实现 = 不支持（CPU 后端 / 非 SDL_GPU 实现方不要为了这条改签名）。
    virtual bool directOverlay(const std::uint8_t* rgba, int w, int h, int x, int y, std::string* err) {
        (void)rgba;
        (void)w;
        (void)h;
        (void)x;
        (void)y;
        if (err) *err = "directOverlay 未实现（这个 GpuDirectPresenter 不支持调试叠层）";
        return false;
    }

    // 诊断 / 夹具：上一帧直出里叠层 blit 的 **dst 原点**（窗口像素空间）。
    // ★ 语义契约：原点 = **画布原点**（画面矩形原点 + UI 居中偏移；16:9 时 == 画面原点；
    //   ⛔ 不是窗口 (0,0)，⛔ 也不是非 16:9 时的画面原点）—— B2 的回归守卫用这条取数口；
    //   `false` = 上一帧没画叠层。
    // ★ 默认实现 = 不支持（其它实现方不需要改签名）。
    virtual bool directLastOverlayOrigin(int* x, int* y) const {
        (void)x;
        (void)y;
        return false;
    }
};

class GpuRaster {
public:
    virtual ~GpuRaster() = default;

    virtual bool rasterActive() const = 0;
    virtual const char* rasterName() const = 0;
    // ★ D3DXSprite 的纹理四边形**也走这里**：没有"退回 CPU 合成"的开关
    //   （`REQ-01M78BF1FNNH6K8N8GEY6GQYXX` 删掉了那条 A/B）。

    // 目标纹理（尺寸/格式变化时重建）。
    // ★ `color_base` = 这块 GPU 镜像对应的 guest 像素基址（后缓冲 / 渲染目标 surface 的像素）。
    //   D3D9 允许「换成另一张同尺寸 surface」⇒ 只看尺寸/格式**判不出来**；基址变化必须视为
    //   换 target（先 flush + 回读旧目标，再重建镜像），见 d3d9_gpu.cpp 的 rasterPrepare。
    //   nullptr = 调用方不提供身份（夹具 / 离屏上传）⇒ 退回旧的"只看尺寸/格式"口径。
    virtual bool rasterPrepare(const SurfaceFormat& format, int width, int height, std::string* err,
                               const std::uint8_t* color_base = nullptr) = 0;
    // 用 guest 后缓冲的当前内容初始化/同步 GPU 镜像（CPU Clear / CPU 回退之后）。
    virtual bool rasterSyncFromGuest(const std::uint8_t* pixels, std::uint32_t pitch, int width, int height,
                                     std::string* err) = 0;
    // 把 GPU 镜像读回 guest（Present / CPU 回退之前）。
    virtual bool rasterSyncToGuest(std::uint8_t* pixels, std::uint32_t pitch, int width, int height,
                                   std::string* err) = 0;
    // 画一批屏幕空间三角形（triangle list）。
    virtual bool rasterDraw(const GpuRasterVertex* vertices, std::size_t count, const GpuRasterState& state,
                            std::string* err) = 0;
    // 带纹理的三角形（D3DXSprite 与 D3D9 stage 0 纹理都走这里）。
    virtual bool rasterDrawTextured(const GpuRasterVertex* vertices, std::size_t count,
                                    const GpuRasterTexture& texture, const GpuRasterState& state,
                                    std::string* err) = 0;

    // -----------------------------------------------------------------------------------
    // 合批：入队 + 一次 flush（「一次 draw = 一次提交」→「一帧的 draw 合到一次提交」）
    // -----------------------------------------------------------------------------------
    // ★ 旧接口（rasterDraw / rasterDrawTextured）语义**不变** = 入队 + **立即** flush：
    //   夹具（判据要求"画完立刻能读"）还走它。
    // ★ `rasterQueue` 的契约：
    //   · 顶点由后端**拷贝**（调用方返回后可以释放自己的数组）；
    //   · 纹理必须在**入队时**就交给后端：`GpuRasterTexture::pixels` 是 guest 指针，
    //     D3DXSprite 在 End 末尾就 Release 那条纹理（AddRef 只保到 End）⇒ ⛔ 后端不许保存
    //     这个指针、也不许拖到 flush 再读；
    //   · 状态（pipeline/blend/ztest/viewport/scissor/sampler/纹理）逐条保留，⛔ 不合并两条不同的 draw。
    // ★ 内容变更边界（方案 C）：`GpuRasterTexture` 带着"最近一次写入的矩形/版本"进来。后端据此
    //   ①按脏矩形判要不要切段（`gpuDirtyRectNeedsCut`）；②只上传脏区。切段 ≠ 提交：一个 command
    //   buffer 内可以 `copy → render → copy → render …`，只有"要 CPU 看见"（读回/换 target）才 Submit。
    // ★ 默认实现 = 旧的整批路径（入队 + 立即 flush）⇒ CPU 后端 / 测试替身不用改。
    virtual bool rasterQueue(const GpuRasterVertex* vertices, std::size_t count,
                             const GpuRasterTexture* texture,  // nullptr = 无纹理
                             const GpuRasterState& state, std::string* err) {
        if (texture != nullptr) return rasterDrawTextured(vertices, count, *texture, state, err);
        return rasterDraw(vertices, count, state, err);
    }
    // 把队列里的 draw（以及尚未上传的纹理脏区）一次提交（SDL_GPU 后端 = 一个 command buffer，
    // 内部按需 `copy → render → copy → render …` 多段，但只 `SDL_SubmitGPUCommandBuffer` 一次）。
    // ★ 队列为空且没有待上传内容 ⇒ 立刻返回 true（零成本，⛔ 不提交空 command buffer）。
    // ★ 屏障：读 target 前必须先 flush（`rasterSyncToGuest` 内部会做）；换 target / Clear /
    //   LockRect / Present / directPresent 也要先 flush（清单见 d3d9_gpu.cpp 文件头）。
    // 默认实现 true = 「没有队列的后端」。
    virtual bool rasterFlush(std::string* err) {
        (void)err;
        return true;
    }
    // 当前 GPU 镜像对应的 guest 像素基址（nullptr = 未准备 / 不参与判断）。
    // Clear / LockRect / Present 用它判「这块 guest 像素是不是镜像的目标」。
    virtual const void* rasterTargetBase() const { return nullptr; }
    // 诊断：尚未 flush 的 draw 条数（默认 0 = 没有队列）。测试用它证明合批真的生效。
    virtual std::size_t rasterQueuedDraws() const { return 0; }
    // ★ 请后端在**下一个** render pass 把深度清成 `z`（D3D9 `Clear(...,D3DCLEAR_ZBUFFER, ..., z, ...)`
    //   的语义；`z` 由 guest 逐位给，绝大概率是 1.0）。
    //   只由 `d3d9::clear` 在 ZBUFFER 位上调用；颜色定向的同步 / 整块上传**不许**顺带清深度
    //   （D3D9 里 Clear(TARGET) 不动深度，而"每帧清一次"会掩盖这个差异）。默认 no-op。
    // ★ **交付契约**（`REQ-01M73P3GXW22Y467YGYPQSM571` 定案 + 本单两处修正；实现 = `d3d9_gpu.cpp`
    //   的同名 override）：
    //   · 生效点 = **下一次真的录到 render pass 的 flush** 的**第一个** render pass
    //     （`LOADOP_CLEAR`，清值 = **调用方给的 z**，逐位不丢精度）；只录 copy pass 的 flush 不消费它；
    //   · **一次 arm 只清一次**；一帧内多次 arm 合并成一次；
    //   · ★ `z` 的接受域 = [0,1]（含端点；NaN / ±inf 越界）。越界**不由后端处理**：调用方
    //     （`d3d9::clear`）在 arm 之前就显式拒绝 + 记账（⛔ 不 clamp、⛔ 不静默丢弃），后端收到的
    //     z 一定在域内 ⇒ 它只负责**逐位**把 z 交到 `SDL_GPUDepthStencilTargetInfo::clear_depth`。
    //   · ★ **调用方必须先 flush 队列再 arm**：`d3d9::clear` 已经把 arm 放在它自己的 flush **之后**
    //     （`REQ-01M73XEB594ZY8TA76S0EX4512`：先 arm 后 flush 会让 CLEAR 落到"含更早 draw 的
    //     pass 的开头"）。样板同样见 `d3d9_gpu.cpp::rasterPrepare`（先 flush/回读旧 target 再 arm）。
    //     ⛔ 队列非空时 arm = 让一条 CLEAR 覆盖掉它之前的深度写；这条约定由
    //     `tests/gpu_batch.cpp` 的 `gpu-batch/depth-clear-order` 守着（MockRaster 断言 arm 时队列为空）。
    //   · 不绑 target 身份：换 target 由 `rasterPrepare` 自己 arm（新建 depth 时清 1.0，最坏多清一次，无害）；
    //   · ⛔ **转发壳**（`present_sdl.cpp::SdlWindow`）必须显式转发 —— 这一条曾经整条漏掉，症状是
    //     "GPU 光栅化臂整层丢 Live2D 角色而账上一切正常"（静默、不改像素、所有既有测试全绿）。
    virtual void rasterRequestDepthClear(float z) { (void)z; }
    // ★ 全幅 **color** clear 的请求（D3D9 `Clear(..., D3DCLEAR_TARGET)` 且 `Count==0` 那一路）：
    //   下一次**真的录到** render pass 的 flush 的**第一个** render pass 用 `LOADOP_CLEAR`；清值 =
    //   调用方给的 **BGRA8 4 字节**（⛔ 不是 `D3DCOLOR`；按 `ddraw::storePixel` 写进 guest 的字节序，
    //   逐位、A 字节按目标格式掩码归一化）。默认 no-op。
    //   ★ 与深度版（上面那条）的**三处不同** —— ⛔ 别照抄深度的三条契约：
    //     (a) **绑 target 身份**：arm 记下当时的 `rasterTargetBase()`，换 target 一律丢弃
    //         （颜色多清一次 = 把刚画好的 RT 清成纯色，而账上一切正常）；
    //     (b) **后者覆盖前者**（颜色不幂等）：多次 arm 只有**最后一次**的清值生效
    //         （深度可以合并成"清一次"，颜色不能）；
    //     (c) **arm 即"镜像 != guest"**：后端必须在 arm 那一刻把"guest 镜像陈旧"标上（实现 = `dirty_`），
    //         否则 clear-only 的 flush 之后 `rasterDirty()` 回 false，而 target 已经被写下清色、guest
    //         还是旧的 ⇒ 三条 `!rasterDirty()` 的路径（`d3d9_pipeline.cpp` 的 sprite 上传 /
    //         `d3dx9_sprite.cpp` 的同形判断 / `present_sdl.cpp` 的 `submitDirect`）会把**旧 guest
    //         上传回去盖掉清色**（静默），所有诊断点也会读到旧帧。
    //   ★ 队列空也必须真的提交一次（`rasterFlush` 的空队列早退要含这一项）—— "清-only"就是这一路。
    //   ★ ⛔ **转发壳**（`present_sdl.cpp::SdlWindow`）必须显式转发：漏一条 = 基类空实现 = `Clear`
    //     既不写 target 也不写 guest（静默；`rasterRequestDepthClear` 就这么漏过一次）。
    //     守卫：`tests/gpu_batch.cpp::caseColorClearForwarded`（转发壳）+ `tests/gpu_raster.cpp`（真后端语义）。
    virtual void rasterRequestColorClear(std::uint32_t /*bgra8_pixel*/) {}
    // 设备 / target 销毁前丢掉队列与镜像（⛔ 不要往即将释放的 guest 像素回读）。默认 no-op。
    virtual void rasterDiscardTarget() {}

    // GPU 镜像里是否有尚未读回 guest 的绘制。
    // ★ 语义（合批 + 分段后）= **队列非空 或 已提交但尚未读回 或 还有未提交的纹理上传** ——
    //   即「镜像/纹理缓存 != guest」。缺了最后一项，屏障会漏判（已录未提交的上传被当成已落地）。
    //   调用方的 `if (!rasterDirty()) rasterSyncFromGuest(...)` 因此不会在下一个 sprite 时
    //   把 guest 后缓冲重新上传、擦掉已入队但还没提交的上一条 draw。
    virtual bool rasterDirty() const = 0;

    // 可选：GPU 直出接口。nullptr = 没有 swapchain（CPU 后端 / 直出不适用 / 已回退 renderer）。
    virtual GpuDirectPresenter* directPresenter() { return nullptr; }
};

// ---------------------------------------------------------------------------------------
// 诊断计数（提交 / 切段 / 上传）—— 「提交次数」是"每条 draw 一次提交"那个回归的判据
// ---------------------------------------------------------------------------------------
// ★ 为什么不是 `GpuRaster` 的虚函数：`SdlWindow`（present_sdl）是 `GpuRaster` 的**转发壳**，
//   每加一个虚函数那一层就要再写一遍转发；而计数是**纯诊断**，也不该进生产者/后端的接口契约。
//   ⇒ 进程内一份（同一时刻只有一个 SDL_GPU 后端），测试与 `LIFT_GPU_SUBMITS` 都读它。
// ★ 判据口径：**同一次 flush 里切 N 段只算 1 次提交**。测试用前后差值断言（不重置）。
struct GpuRasterStats {
    std::uint64_t submits = 0;       // `SDL_SubmitGPUCommandBuffer*` 的总次数（含读回/直出）
    std::uint64_t submits_flush = 0;     // 其中：把队列画进 target 的那一次（切 N 段也只算 1 次）
    std::uint64_t submits_readback = 0;  // 其中：把 target 读回 CPU（带 fence 等待）
    std::uint64_t submits_upload = 0;    // 其中：整块 guest 像素上传（呈现/同步路径）
    std::uint64_t submits_present = 0;   // 其中：窗口 swapchain 的 blit
    std::uint64_t cuts = 0;          // 内容变更边界切段次数（切段 ≠ 提交）
    std::uint64_t uploads = 0;       // 纹理上传块数（方案 C 后 = 脏矩形块数）
    std::uint64_t full_uploads = 0;  // 其中"整幅"上传数（写区未知 ⇒ 退化）
    // ★ 目标/深度/pipeline 的**重建次数**（`REQ-01M79MSMWGFEKF8J7C7VYWS4YP`）：RTT 让"换 target"
    //   从偶发变成每帧 ≥2 次 ⇒ 尺寸不变时 depth 必须复用、`pipelines_` 不许随换 target 清。
    //   ⛔ 这三个是**诊断读数**（不是行为断言的目标值）：守卫用**前后差值**判"换 target 没有重建"，
    //   差值不依赖任何绝对数。`depths_created` 也顺手是"换 target 清没清深度"的机械判据
    //   （只有新建 depth 才置 `need_depth_clear_`）。
    std::uint64_t targets_created = 0;    // 建了几个 color target（= 换了几次 target）
    std::uint64_t depths_created = 0;     // 其中新建了几个 depth（尺寸不变 ⇒ 复用，不增）
    std::uint64_t pipelines_created = 0;  // 建了几个 graphics pipeline（换 target 不清缓存 ⇒ 只按状态建）
};
GpuRasterStats gpuRasterStats();

// ---------------------------------------------------------------------------------------
// Phase 0 计时（`LIFT_RENDER_PROF`；`REQ-01M9G4P5HTZKBNAWW5BD21F9HC` 第一刀）
// ---------------------------------------------------------------------------------------
// ★ 形状与 `GpuRasterStats` 相同（进程级一份）：同一时刻只有一个 SDL_GPU 后端；`SdlWindow` 是
//   **转发壳**，加虚函数那一层就要再写一遍转发，而计时是纯诊断、也不该进接口契约。
// ★ 门控：所有字段**只在 `LIFT_RENDER_PROF` 存在且非空时**写入（`d3d9_gpu.cpp` 的函数级 static
//   短路 + `present_sdl.cpp` 的同口径门）；缺省档**一次取时都不做**（`renderProfEnabled()` 为假
//   时连 `steady_clock::now()` 都不调）。
// ★ 口径（每一格是**墙钟累加**，不是单次、不是中位数）：
//   · prep_ns            = `rasterFlush` 里"顶点屏幕→NDC + staging 两次 memcpy"（纹理 staging→TB、
//                          顶点→TB）；
//   · tail_prep_ns       = 其中"drain 前 1 ms 内才入队"的 draw 的**估计**份额（顶点数加权；这是
//                          估计、不是逐 draw 计时，算法见 `d3d9_gpu.cpp::rasterFlush`）；
//   · record_ns          = `rasterFlush` 里 CB acquire + 录 copy/render pass + submit（**墙钟**：包含
//                          acquire / submit 两处 `GuestToken::YieldGuard` 的让出与取回等待，不是纯
//                          CPU 录制）；
//   · tb_wait_ns         = transfer buffer 的 create / map / unmap（`rasterFlush` 的两个上传 TB +
//                          `downloadInto` 的下载 TB）；
//   · swap_wait_ns       = `directPresent` 的 `SDL_WaitAndAcquireGPUSwapchainTexture`；
//   · present_submit_ns  = `directPresent` 里"呈现那一次" `SDL_SubmitGPUCommandBuffer`
//                          （成功 / acquire 失败 / 零尺寸**三个出口都计**）；
//   · readback_wait_ns   = `downloadInto` 的 `SDL_WaitForGPUFences`；
//                          ★ 与 `record_ns` 相反：`swap_wait` / `present_submit` / `readback_wait`
//                            三个 Span 都建在 `GuestToken::YieldGuard` **之后**、析构在 guard
//                            **之前** ⇒ **不含**令牌的让出 / 取回等待（只包那三句 SDL 调用本身）。
//   · readback_copy_ns   = `downloadInto` fence 之后的逐行 memcpy（含 alpha 归一化）；
//   · renderer_present_ns= renderer 回退路径的 `SDL_UpdateTexture` + `SDL_RenderPresent`；
//   · flushes            = `rasterFlush` 调用次数（**含**空队列早退）；
//   · frames             = `directPresent` 调用次数。
// ⛔ 这些是**读数**，不是行为断言的目标值：⛔ 不进任何 CTest 的期望值（AGENTS.md §12.6）。
struct GpuRasterTimings {
    std::uint64_t prep_ns = 0;             // 顶点 NDC + staging 两次 memcpy
    std::uint64_t tail_prep_ns = 0;        // 其中：drain 前 1 ms 内入队的 draw 的估计份额（顶点加权）
    std::uint64_t record_ns = 0;           // CB acquire / 录 pass / 提交（含两处 token 让出等待）
    std::uint64_t tb_wait_ns = 0;          // transfer buffer create / map / unmap
    std::uint64_t swap_wait_ns = 0;        // directPresent：SDL_WaitAndAcquireGPUSwapchainTexture
    std::uint64_t present_submit_ns = 0;   // directPresent：带 swapchain 的那次 submit（三个出口都计）
    std::uint64_t readback_wait_ns = 0;    // downloadInto：SDL_WaitForGPUFences
    std::uint64_t readback_copy_ns = 0;    // downloadInto：fence 之后的 memcpy
    std::uint64_t renderer_present_ns = 0; // present_sdl 回退：SDL_UpdateTexture + SDL_RenderPresent
    std::uint64_t flushes = 0;             // rasterFlush 次数（含空队列）
    std::uint64_t frames = 0;              // directPresent 次数
};
GpuRasterTimings& gpuRasterTimings();

// ---------------------------------------------------------------------------------------
// 覆盖账本的**批号**通道（`REQ-01M73PZN6R3AC3RCQ8WZEA0Y0M`）
// ---------------------------------------------------------------------------------------
// ★ 为什么需要这条通道：`rasterQueue` 的返回值只证明"**入队**成功"；"**真的**录进了一次
//   render pass"发生在之后的 `rasterFlush`（Present / Clear / 换 target 才提交）。
//   账本要把这两件事分开，后端就必须在**录命令的那一刻**把批号回报给账本 ——
//   ⛔ 拿 `rasterQueue` 的返回值当 recorded 就是本单要修的那个缺陷。
// ★ 形状 = 全局函数（与上面 `gpuRasterStats()` 同一个理由：同一时刻只有一个 SDL_GPU 后端；
//   `SdlWindow` 是转发壳，加虚函数那一层就要再写一遍转发）。
//   ★ 0 = 没有批号（D3DXSprite / 夹具直接调后端）⇒ 后端不回报、账本也不认。
//   ⇒ 生产者**每次 rasterQueue 前后**设/清（⛔ 不许一直挂着：sprite 的 draw 会记到别人的批上）。
void gpuRasterSetBatchTag(std::uint64_t tag);
std::uint64_t gpuRasterBatchTag();
// 后端侧：一条 draw 真的被录进 render pass、且 command buffer **提交成功之后**回报一次
// （定义在 `d3d9_pipeline.cpp` 的账本侧；tag 不属于当前这一轮 ⇒ 忽略）。
void gpuLedgerNoteRecordedDraw(std::uint64_t tag);

// ---------------------------------------------------------------------------------------
// 诊断探针的判据（`LIFT_GPU_FF_TEX=1`；`REQ-01M73P3GXW22Y467YGYPQSM571`）
// ---------------------------------------------------------------------------------------
// ★ 问题形状：FF 纹理批在 GPU 臂**零片元**，而同一帧里无纹理的 FF 批逐点吻合、顶点链闭合、
//   mip 已判死 ⇒ 要分辨的是「GPU 上 level 0 的副本与 CPU 看到的那份一样吗」。
//   探针= 对**第一条**带批号的纹理 draw，取 v0 的 uv 对应的那个 texel，把 **GPU level 0 的
//   1 个 texel** 与 **guest 同一 texel** 一起打出来（四通道）。
// ★ 纪律：⛔ 不改像素 / 不改状态；env 关闭时**零开销**（门控函数第一行就返回，且调用点外面
//   还有一个 `static` 的 env 缓存）。
// ★ 为什么判据是纯函数：探针本身跑在真后端里（要 GPU 设备），但"哪条 draw 该采 / 采哪个 texel"
//   是可以机械测的口径 —— 放在这里让 Mock 与夹具用**同一份**判据（⛔ 不要在后端里再写一份）。
inline bool gpuFfTexProbeWanted(const char* env_value, bool already_probed, std::uint64_t batch_tag,
                                bool textured) {
    // ① env 关闭 ⇒ 立刻 false（这是"诊断关掉时零开销"的唯一落地点）。
    if (env_value == nullptr || env_value[0] == '\0') return false;
    // ② 只采一次（进程内第一条满足条件的 draw；⛔ 不要每帧都加一次 fence 等待）。
    if (already_probed) return false;
    // ③ 必须是**带批号**的**纹理** draw：无批号 = D3DXSprite / 夹具（不在本单范围）。
    if (!textured || batch_tag == 0) return false;
    return true;
}

// v0 的 uv → level 0 的 texel 坐标（`floor(u*W), floor(v*H)`，再钳到 `[0,W-1] × [0,H-1]`）。
//   · u/v 非有限 / 尺寸非法 ⇒ false（探针放弃这一条，⛔ 不要猜一个坐标出来）；
//   · u/v 落在 [0,1] 之外（WRAP 寻址会绕回去）⇒ 按 floor 后钳制，与"最近 texel"同阶近似。
inline bool gpuFfTexProbeTexel(float u, float v, int width, int height, int* x, int* y) {
    if (x == nullptr || y == nullptr || width <= 0 || height <= 0) return false;
    if (!std::isfinite(u) || !std::isfinite(v)) return false;
    const double fx = std::floor(static_cast<double>(u) * static_cast<double>(width));
    const double fy = std::floor(static_cast<double>(v) * static_cast<double>(height));
    // 巨值（1e18 之类）转 int 是未定义行为 ⇒ 先拒绝。正常 uv 离这里很远。
    if (!(fx > -1.0e9 && fx < 1.0e9 && fy > -1.0e9 && fy < 1.0e9)) return false;
    int ix = static_cast<int>(fx);
    int iy = static_cast<int>(fy);
    if (ix < 0) ix = 0;
    if (iy < 0) iy = 0;
    if (ix >= width) ix = width - 1;
    if (iy >= height) iy = height - 1;
    *x = ix;
    *y = iy;
    return true;
}

// 同一 texel 的**可比较**结论（纯函数）：两条读数的四通道是否一致。
// ★ alpha 口径：`has_alpha == false`（guest X8R8G8B8）时上传会把 X 字节写成 255（CPU 采样也按
//   amask==0 取 255）⇒ 比较时 guest 的有效 alpha 也是 255，⛔ 不拿 guest 的 X 字节直接比。
inline bool gpuFfTexProbeSameTexel(const std::uint8_t* guest_bgra, const std::uint8_t* gpu_bgra,
                                   bool has_alpha) {
    if (guest_bgra == nullptr || gpu_bgra == nullptr) return false;
    if (guest_bgra[0] != gpu_bgra[0] || guest_bgra[1] != gpu_bgra[1] || guest_bgra[2] != gpu_bgra[2]) {
        return false;
    }
    const std::uint8_t guest_alpha = has_alpha ? guest_bgra[3] : static_cast<std::uint8_t>(255);
    return guest_alpha == gpu_bgra[3];
}

}  // namespace lift
