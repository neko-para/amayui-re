// emulator-lift · SDL_GPU 光栅化后端
//（屏幕空间三角形 + D3DXSprite 四边形 + D3D9 stage 0 纹理 + 窗口直出）
//
// ★ 与 SDL_Renderer 呈现解耦：自己的 SDL_GPUDevice + BGRA8 颜色 target + D32 深度 target。
// ★ 顶点由 CPU 做完 T&L/裁剪/屏幕映射；这里转成 NDC 后画 triangle list。
// ★ 读回只在 Present（或 CPU 回退）发生；A8R8G8B8 的 A 字节按 guest X8 语义归一化为 0。
// ★ `--present window` 时窗口被 claim 给同一台 device：呈现 = target → swapchain 的
//   `SDL_BlitGPUTexture`（letterbox 用 load_op=CLEAR 画黑边），**不再** `SDL_UpdateTexture`。
//   claim 失败（dummy 视频 / 驱动不支持）⇒ 调用方回退 SDL_Renderer 上传路径并打印实测错误。
// ★ shader 后端按 **SDL_GPU 的原生 shader 格式**分平台：
//   Windows = D3DCompile → DXBC；macOS = MSL 源码（Metal）。⛔ 不把 DXBC 带进 Metal。
//
// ★ 合批（2026-11）：`rasterQueue` 只入队（顶点 CPU 拷贝、纹理在入队时就把像素拷成 staging），
//   `rasterFlush` 一次做完：按段 `[copy 上传][render 画]` 交替 → 只 `SDL_SubmitGPUCommandBuffer`
//   一次。★ 方案 C（先脏矩形判、再切段）：纹理内容在队列里被引用期间变化时，先判"写入矩形 × 本段
//   已入队 draw 的采样矩形"是否相交；相交才在边界处切段，不相交就不切（上传并进本段开头）。
//   ⛔ 只有合并提交，不合并 draw；⛔ 不跨 target 共用一个 render pass。
// ★ 屏障清单（凡是要读/写 target 或换 target 的，先 flush；要 guest 像素的再 syncToGuest）：
//   · 读 target：`rasterSyncToGuest`（Present / CPU 回退 / dump）、SDL_GPU 的 `directReadback`；
//   · 写 target（CPU 侧）：`d3d9::clear`（TARGET 位）、`d3d9::lockRect`（锁的是当前镜像目标时）；
//   · 换 target：`rasterPrepare`（基址/尺寸/格式任一变化）、`d3d9_pipeline::setRenderTarget`；
//   · 呈现：`d3d9::present`（读回）、SDL_GPU 的 `directPresent`。
//   ★ `rasterSyncFromGuest` 反过来：调用方保证 guest 是权威 ⇒ 队列非空 / 有未提交上传是**错误**
//     （⛔ 不静默覆盖）。
//   ★ 失败口径：所有 staging 都在 CPU 侧（`PendingUpload::bytes`），命令缓冲只在 flush 里录、录完
//     立刻提交 ⇒ 失败时把队列与段**原样保留**重试即可，⛔ 不会留下"已录进 CB 却没提交"的半成品。
// ★ 能力边界（准入在 d3d9_pipeline.cpp 的 gpuEligible；这里只负责"画得出"）：
//   · 混合 = SDL_GPUColorTargetBlendState 的 **color / alpha 两段**（支持 D3D 的 separate alpha）；
//     映射不了的因子/op 明确失败（d3d9_pipeline 会先拒绝，这里再兜一层）。
//   · 纹理 = stage 0 单级 32bpp；片元置换（GpuTexMode）选择对应 entrypoint。
//   · 派生 mip（`REQ-01M73G2724479XAVS176WBZ65Q`）：`num_levels` = 整链，level 1..N 由 box filter
//     从**完整 level 0** 算好逐级整级上传；sampler 显式 `max_lod > 0`（缺省 0 会静默只用 level 0）。
//   · sampler = 缓存 (address U/V × MAG/MIN)；缺省 NEAREST+CLAMP（D3DXSprite 现状不变）。
//   · 纹理上传按 (guest 指针/尺寸/alpha) 缓存，**像素内容未变就不重传**
//     （TITLE 的 ID3DXSprite::End 曾因每次 draw 完整 upload 而 ~118–206 ms）。
// ★ `NOMINMAX` 必须在**第一条 include 之前**：本文件经 `runtime/present_sdl.h` / `<SDL3/SDL.h>` /
//   `<d3dcompiler.h>` 间接拉进 `<windows.h>`，而 `minwindef.h` 的 `min` / `max` 宏会把
//   `std::min` / `std::max` 的函数名吃掉（clang-cl：`expected unqualified-id`）。
//   本仓既有惯例同此（样例 `src/runtime/present_sdl.cpp:6`、`src/runtime/memory.cpp:19`）。
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include "win32-obj/present_sdl.h"

#if defined(_WIN32)
#include <d3dcompiler.h>
#endif

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>  // Phase 0（`LIFT_RENDER_PROF`）的 steady_clock 计时
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "host/gpu_raster.h"
#include "win32-obj/d3d9_effect_gpu.h"  // ★ P2：effect draw 的"每 draw 一个 shader + 常量 + 2 纹理"
#include "win32-obj/d3d9.h"  // 派生 mip 的尺寸 / 偏移 / box filter（唯一一份实现，见 d3d9.cpp）
#include "core/guest_token.h"  // ★ M0：GPU 的阻塞型宿主等待要放令牌（见下面那条总口径）
#include "host/pixel_format.h"

namespace lift {
namespace {

// ★★ M0（REQ-01M75WWFGT8ZEBGEPENQHSYTB8）：**GPU / 呈现的阻塞型宿主等待移出令牌**。
//   会阻塞的是"等 GPU / 等呈现引擎"这一类：`SDL_WaitForGPUFences`（等 GPU）·
//   `SDL_WaitAndAcquireGPUSwapchainTexture`（等 swapchain / vsync）· 以及**带 swapchain 的提交**
//   （D3D12 后端在 `D3D12_INTERNAL_Submit` 里调 `IDXGISwapChain_Present`）。
//   ★ 更正（M0.1 复审 §5）：`SDL_AcquireGPUCommandBuffer` 在 SDL 3.4.18 里**没有**阻塞合同
//   （D3D12 的 `D3D12_AcquireCommandBuffer` 池空就新建、`AcquireFence` 也不等）⇒ 本文件早先写的
//   "槽位满时会阻塞"是**猜测**、不是依据；M0.1 仍把它一起让出，但那是**同类覆盖**（见下）。
//   令牌只保护**宿主容器**（guest_token.h 的文件头），把"等 GPU"算进持有时间里，就把音频 feeder 的
//   每次交接从 µs 拖到一帧（实测单次等待中位 43.1 ms，见需求单 / `.tmp/audio-perf/token-model.md`）。
//   ⇒ 这些调用一律在 `GuestToken::YieldGuard` 里做（临时让出、回来取回）。**为什么放令牌安全**：
//     ① **没有第二条执行流会改这些对象**：`SdlGpuRaster` / `SdlWindow::Impl` / SDL 设备句柄按
//        `present.h:11` 的**单线程契约**只在主线程（`Machine::run` / shim）被调用；音频 feeder 的
//        guest 代码走的是 DS 流回调，不经过 d3d9 / present 的 shim（令牌之外没有第二条入口）。
//        ⇒ 让出期间没有第二条流会动它们（这是**契约**，不是类型系统保证）。
//     ② 跨 yield 的**不是**"没有引用"，而是"**没有第二流会改的**引用"：后端成员（`queue_` /
//        `segments_` / `staging_` / `textures_`）与调用方拥有的值/guest 平坦指针**都可能跨过去** ——
//        `d3d9.cpp:705` 的 `gs` 跨本文件的等 fence 站点、到 `d3d9.cpp:805` 还在用；`had_draws`
//        （flush 开头算的）跨 flush 的提交、到 flush 末尾还在用；`downloadInto` 的 `pixels`（arena 内
//        指针）跨回读提交与等 fence。它们的安全性来自 ①，
//        ⛔ 不是来自"重新查表"（也不许把这句写成"不持有任何容器引用"——字面不成立）。
//     ③ ⇒ 通用规则只有一条：让出时手上**没有第二条流会改的东西**。需要容器的地方才重新读成员 /
//        重新查表；今天这些站点在让出后只碰局部句柄与后端**成员**（也会**写** —— 例如 flush 提交
//        取回后 `segments_.assign` / `queue_.clear` / `staging_used_=0`；按单线程契约安全），
//        没有一个需要"重新查表"。
//   ⛔ 不要把"录一个 pass / 传一张纹理"这类**计算型**工作也搬出令牌（那是 M1/M2 的事）；
//   ⛔ 也不要在这里加别的锁（令牌是唯一的容器锁）。
//
// ★★ M0.1（REQ-01M7614GMRFD7DNE4DHNBEWZHW）：把 Present 路径上**仍未**让出的 `Acquire` / `Submit`
//   也搬进来（7 处：`:456` / `:816` / `:925` / `:1198` / `:1216` / `:1225` / `:1264`；
//   本文件的 `:NNN` 一律指 **2026-11-12 改动前**工作树的站点编号 —— 行号会随改动漂，站点不会）。
//   ★ 其中 **`:1264` 是唯一有后端源码依据**的站点（`IDXGISwapChain_Present` 就在那次提交里）；
//     其余 6 处是**同一类猜测的覆盖**（acquire 与非 swapchain 的 submit 在 3.4.18 里都没有阻塞合同）。
//     ⛔ 不许把它们写成"已定位 / 已修好 250 ms"——本单只是"把这一类宿主调用移出令牌"。
//   ★ 本单**不**碰 `:1549` / `:1562`（acquire 不判空、submit 失败被吞 ⇒ 修它属**行为变更**，另单）
//     与 `:531` / `:1425` / `:1443` / `:1582`（诊断 / 叠层 / 截图专用路径）。

// ★ 进程级诊断计数（理由见 gpu_raster.h 的 `GpuRasterStats`）：同一时刻只有一个 SDL_GPU 后端。
GpuRasterStats g_stats;

// ★ Phase 0 计时（`LIFT_RENDER_PROF`；理由与每一格的口径见 `gpu_raster.h` 的 `GpuRasterTimings`）。
GpuRasterTimings g_timings;

// prof 的墙钟取时：**只在 `renderProfEnabled()` 为真的分支里调用**（关档时一次都不调）。
std::uint64_t profNowNs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// prof 的作用域计时：构造取一次时、析构（或 `stop()`）把差值累加进 `*dst`。
// ★ `enabled == false` ⇒ 构造 / 析构都是空操作（一次 `now()` 都不调）⇒ 缺省档零成本。
// ★ 用 RAII 而不是手写成对 `now()`：本文件这些块里有多个失败出口（map 失败 / submit 失败 /
//   cmd 取不到），手写会在出口漏掉一次累加，读数就退化成"只统计成功路径"。
struct GpuProfSpan {
    bool on = false;
    std::uint64_t start_ns = 0;
    std::uint64_t* dst = nullptr;
    GpuProfSpan(bool enabled, std::uint64_t* out) : on(enabled), dst(out) {
        if (on) start_ns = profNowNs();
    }
    ~GpuProfSpan() { stop(); }
    GpuProfSpan(const GpuProfSpan&) = delete;
    GpuProfSpan& operator=(const GpuProfSpan&) = delete;
    void stop() {
        if (!on) return;
        *dst += profNowNs() - start_ns;
        on = false;
    }
};

// ★ "当前活着的 effect 后端"：`Machine::gpuRaster()` 在生产路径上给的是 `SdlWindow`（转发包装）
//   ⇒ `dynamic_cast<GpuEffectRaster*>` 对它永远失败。同一条"只有一个后端"的口径让我们可以按
//   **活着的那个**解析（`SdlGpuRaster::init` 登记、`shutdown` 清掉）。⛔ 只用于 `SdlWindow` 包装，
//   别的 GpuRaster 实现不经过它（见 `gpuSupportsEffectDraw`）。
GpuEffectRaster* g_live_effect_raster = nullptr;

#if defined(_WIN32)
// ★★ 透视校正（`REQ-01M7NC21S484PFYDAE7YTNX02J`，B 单）—— **MSL 与 DXBC 逐句一致**：
//   · 顶点缓冲里的 color / uv 是**已乘过 1/w** 的值（`d3d9_pipeline.cpp` 的 `toScreen`），
//     顶点还多带一个**逐顶点** `invw`（location 3；effect 批是 location 4）；
//   · VS 把三者原样交给光栅器（GPU 的片元属性插值在**屏幕空间线性**）；
//   · PS 里 `uv = uv_over_w / invw`、`color = color_over_w / invw` 把透视校正还原回来。
//   `w == 1` 的批（固定功能 / XYZRHW / sprite）`invw == 1` ⇒ 除法是**恒等**，逐像素与旧实现相同。
const char* kShaderSource = R"(
struct VSIn { float3 pos : TEXCOORD0; float4 color : TEXCOORD1; float2 uv : TEXCOORD2; float invw : TEXCOORD3; };
struct VSOut { float4 pos : SV_Position; float4 color : TEXCOORD0; float2 uv : TEXCOORD1; float invw : TEXCOORD2; };
VSOut VSMain(VSIn i) { VSOut o; o.pos = float4(i.pos, 1.0); o.color = i.color; o.uv = i.uv; o.invw = i.invw; return o; }
float4 PSMain(VSOut i) : SV_Target { return i.color / i.invw; }
Texture2D g_tex : register(t0, space2);
SamplerState g_samp : register(s0, space2);
// 0: MODULATE(texture, diffuse)（颜色与 alpha 都是）
float4 PSMainTex(VSOut i) : SV_Target { return g_tex.Sample(g_samp, i.uv / i.invw) * (i.color / i.invw); }
// 1: SELECTARG1(TEXTURE)（颜色与 alpha 都取纹理）
float4 PSMainTexSelect(VSOut i) : SV_Target { return g_tex.Sample(g_samp, i.uv / i.invw); }
// 2: 颜色 MODULATE，alpha 取纹理
float4 PSMainTexModAlphaTex(VSOut i) : SV_Target {
    float4 t = g_tex.Sample(g_samp, i.uv / i.invw); float4 c = t * (i.color / i.invw); c.a = t.a; return c;
}
// 3: 颜色取纹理，alpha MODULATE
float4 PSMainTexSelAlphaMod(VSOut i) : SV_Target {
    float4 t = g_tex.Sample(g_samp, i.uv / i.invw); float4 c = t; c.a = t.a * (i.color.a / i.invw); return c;
}
// 4: 颜色 MODULATE，alpha 取 diffuse
float4 PSMainTexModAlphaDiff(VSOut i) : SV_Target {
    float4 t = g_tex.Sample(g_samp, i.uv / i.invw); float4 c = t * (i.color / i.invw); c.a = i.color.a / i.invw; return c;
}
// 5: 颜色取纹理，alpha 取 diffuse
float4 PSMainTexSelAlphaDiff(VSOut i) : SV_Target {
    float4 t = g_tex.Sample(g_samp, i.uv / i.invw); float4 c = t; c.a = i.color.a / i.invw; return c;
}

// =====================================================================================
// effect draw（P2）：每 draw 一个 shader + 常量表 + 2 张纹理。⛔ 与上面 6 档固定功能置换无关。
// ★ 顶点仍是 CPU 变换后的屏幕空间三角形（design-notes 的 L3-tl-01）⇒ 这里只有一个直通 VS，
//   它**多带一套纹理坐标**（uv1 = FVF 的 TEXCOORD1；⛔ 不与 uv0 合并）。
// ★ 绑定约定 = SDL_GPU 的 DXBC 规则（片元：t/s 在 space2、uniform 在 space3）。
//   ⚠ 本文件在 mac 上只编 MSL 分支；DXBC 这一支只在 win32 上被 SDL/D3DCompile 运行期编译。
//     ⇒ **两份源没有任何编译器强制它们一致**：改一份必须手工同步另一份（逐句）。
//     ★ 读数面（2026-11-18）：win32 上的真 GPU 像素用例（`d3dx9-effect` 的 fade/blur/snow-pixels、
//     `d3d9-pipeline-gpu`）走的**就是 DXBC**；MSL 那一支只有 mac 上跑 ctest 才有运行时读数。
// =====================================================================================
struct FxVSIn { float3 pos : TEXCOORD0; float4 color : TEXCOORD1; float2 uv0 : TEXCOORD2; float2 uv1 : TEXCOORD3; float invw : TEXCOORD4; };
struct FxVSOut { float4 pos : SV_Position; float4 color : TEXCOORD0; float2 uv0 : TEXCOORD1; float2 uv1 : TEXCOORD2; float invw : TEXCOORD3; };
FxVSOut FxVSMain(FxVSIn i) { FxVSOut o; o.pos = float4(i.pos, 1.0); o.color = i.color; o.uv0 = i.uv0; o.uv1 = i.uv1; o.invw = i.invw; return o; }
Texture2D g_fx_tex0 : register(t0, space2);
Texture2D g_fx_tex1 : register(t1, space2);
SamplerState g_fx_smp0 : register(s0, space2);
SamplerState g_fx_smp1 : register(s1, space2);
cbuffer FxConstants : register(b0, space3) { float4 g_fx[2]; };
// 资源 201 `technique Fade` 的 `compile ps_2_0 FadePS()`（逐句照源文本；uv 走 `uv_over_w / invw`）
float4 PSMainFade(FxVSOut i) : SV_Target {
    float Alpha = g_fx[0].x;
    float4 c0 = g_fx_tex0.Sample(g_fx_smp0, i.uv0 / i.invw);
    float4 c1 = g_fx_tex1.Sample(g_fx_smp1, i.uv1 / i.invw);
    float4 ret = float4(0.0, 0.0, 0.0, 0.0);   // 源文本：float4 ret = 0;
    ret.a = c0.a * (1.0 - Alpha) + c1.a * Alpha;
    float ColRate = clamp(c1.a * Alpha / ret.a, 0.0, 1.0);
    ret.rgb = c0.rgb * (1.0 - ColRate) + c1.rgb * ColRate;
    return ret;
}
// 资源 200 同一 technique 的 `compile ps_1_0 FadePS()`：逐通道直接 lerp（没有 alpha 归一化）
float4 PSMainFadeLinear(FxVSOut i) : SV_Target {
    float Alpha = g_fx[0].x;
    return g_fx_tex0.Sample(g_fx_smp0, i.uv0 / i.invw) * (1.0 - Alpha) +
           g_fx_tex1.Sample(g_fx_smp1, i.uv1 / i.invw) * Alpha;
}
// 资源 203 `technique SlideBlur` 的 `compile ps_2_0 SlideBlurPS()`（逐句照源文本）
//   ★ **21 个 tap**：`for( float i = -10.0f; i <= 10.0f; i++ )`（上下界**含**）+ 每 tap `0.0476f`。
float4 PSMainSlideBlur(FxVSOut i) : SV_Target {
    const float Length = g_fx[0].x;   // float Length;
    const float Width = g_fx[0].y;    // float Width;
    const float Height = g_fx[0].z;   // float Height;
    const float Angle = g_fx[0].w;    // float Angle;
    float2 uv0 = i.uv0 / i.invw;
    float2 tmpUV;
    // 源文本：`sin( radians( Angle ) )` / `cos( radians( Angle ) )`；`radians(x)` = `x * (pi/180)`
    //   ⇒ 两份源都内联同一个常数（Metal 的 metal_stdlib **没有** `radians()`，实测编译报
    //     "use of undeclared identifier 'radians'" ⇒ 不内联就没法让 MSL 与 DXBC 说同一件事）。
    float sinT = sin(Angle * 0.017453292519943295);
    float cosT = cos(Angle * 0.017453292519943295);
    float tLen = Length / max(Width, Height) * 0.05;
    float4 retCol = float4(0.0, 0.0, 0.0, 0.0);   // 源文本：float4 retCol = 0.0f;
    for (int tap = -10; tap <= 10; ++tap) {
        const float fi = (float)tap;
        tmpUV.x = cosT * tLen * fi;
        tmpUV.y = sinT * tLen * fi;
        retCol += g_fx_tex0.Sample(g_fx_smp0, uv0 + tmpUV) * 0.0476;
    }
    return retCol;
}
// 资源 203 `technique ZoomBlur` 的 `compile ps_2_0 ZoomBlurPS()`（逐句照源文本）
//   ★ **10 个 tap**：`for( float i = 0.0f; i < 10.0f; i++ )`，权重 = 文本里的 `ratio[10]`，
//     `texelSize = 1/1024`（文本的 `static const float2 texelSize = 0.0009765625f`）。
float4 PSMainZoomBlur(FxVSOut i) : SV_Target {
    const float texelSize = 0.0009765625;                 // static const float2 texelSize
    const float ratio[10] = {0.19, 0.17, 0.15, 0.13, 0.11, 0.09, 0.07, 0.05, 0.03, 0.01};
    const float Length = g_fx[0].x;
    const float2 center = float2(g_fx[1].x, g_fx[1].y);   // center.x = CenterU; center.y = CenterV;
    float4 retCol = float4(0.0, 0.0, 0.0, 0.0);
    float2 uv0 = i.uv0 / i.invw;
    float2 dir = center - uv0;
    float2 offset = normalize(dir) * texelSize * Length * length(dir);
    for (int tap = 0; tap < 10; ++tap) {
        retCol += g_fx_tex0.Sample(g_fx_smp0, uv0 + offset * (float)tap) * ratio[tap];
    }
    return retCol;
}
// 资源 202 `technique Snow` 的 `compile ps_1_0 SnowPS()`（逐句照源文本）
//   源文本：`float4 SnowPS( float2 UV : TEXCOORD0 ) : COLOR { return tex2D(TexSmp, UV)*Color; }`
//   ★ `Color` 是 **uniform float4**（`SetVector("Color", …)` 记下的那一份），⛔ 不是顶点色；
//     `Tex` 1 张 / `uv_set = 0`（`TexSmp` 采 `UV : TEXCOORD0`）。
//   ★ `Proj`（`float4x4`）**不在这里**：那条 `vs_1_0` 由 CPU 顶点程序兑现（`transformVertexVs10`）。
//     顶点带的 `invw` 就是 `1/clip.w` ⇒ `uv0 / invw` 是 D3D9 那条透视校正的采样坐标。
float4 PSMainSnow(FxVSOut i) : SV_Target {
    const float4 Color = g_fx[0];   // float4 Color;（uniform；没 SetVector 过 ⇒ 全 0）
    return g_fx_tex0.Sample(g_fx_smp0, i.uv0 / i.invw) * Color;
}
)";
constexpr SDL_GPUShaderFormat kShaderFormat = SDL_GPU_SHADERFORMAT_DXBC;
constexpr const char* kShaderFormatName = "DXBC";
#elif defined(__APPLE__)
// SDL_GPU 的 Metal 后端直接吃 MSL 源码：
// · 顶点属性走 [[stage_in]]（location 与 pipeline 的 vertex attributes 对齐）；
// · 片段插值走 [[user(locnN)]]（与 HLSL 的 TEXCOORD0/1 对齐）；
// · 纹理/采样器 = [[texture(0)]] / [[sampler(0)]]（SDL 的 MSL 绑定约定）。
// ★★ 透视校正（`REQ-01M7NC21S484PFYDAE7YTNX02J`，B 单）—— **与上面的 DXBC 源逐句一致**：
//   顶点属性里的 color / uv 是**已乘过 1/w** 的值，外加**逐顶点** `invw`（attribute 3；effect 批
//   是 attribute 4）；VS 原样交给光栅器，PS 里 `attr / invw` 把透视校正还原回来。
//   `w == 1` 的批（固定功能 / XYZRHW / sprite）`invw == 1` ⇒ 除法恒等 ⇒ 逐像素与旧实现相同。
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

// =====================================================================================
// effect draw（P2）：每 draw 一个 shader + 常量表 + 2 张纹理（与上面 6 档固定功能置换无关）。
// ★ 顶点仍是 CPU 变换后的屏幕空间三角形 ⇒ 只有一个直通 VS；它多带一套纹理坐标（uv1）。
// ★ 绑定约定 = SDL_GPU 的 MSL 规则：[[texture(n)]] / [[sampler(n)]] / uniform 在 [[buffer(0)]]。
// =====================================================================================
struct FxVSIn {
    float3 pos [[attribute(0)]];
    float4 color [[attribute(1)]];
    float2 uv0 [[attribute(2)]];
    float2 uv1 [[attribute(3)]];
    float invw [[attribute(4)]];
};
struct FxVSOut {
    float4 pos [[position]];
    float4 color [[user(locn0)]];
    float2 uv0 [[user(locn1)]];
    float2 uv1 [[user(locn2)]];
    float invw [[user(locn3)]];
};
vertex FxVSOut FxVSMain(FxVSIn in [[stage_in]]) {
    FxVSOut out;
    out.pos = float4(in.pos, 1.0);
    out.color = in.color;
    out.uv0 = in.uv0;
    out.uv1 = in.uv1;
    out.invw = in.invw;
    return out;
}
struct FxUniforms { float4 c[2]; };
struct FxFSIn {
    float4 color [[user(locn0)]];
    float2 uv0 [[user(locn1)]];
    float2 uv1 [[user(locn2)]];
    float invw [[user(locn3)]];
};
// 资源 201 `technique Fade` 的 `compile ps_2_0 FadePS()`（逐句照源文本；uv 走 `uv_over_w / invw`）
fragment float4 PSMainFade(FxFSIn in [[stage_in]],
                           texture2d<float> tex0 [[texture(0)]],
                           sampler smp0 [[sampler(0)]],
                           texture2d<float> tex1 [[texture(1)]],
                           sampler smp1 [[sampler(1)]],
                           constant FxUniforms& u [[buffer(0)]]) {
    const float Alpha = u.c[0].x;
    float4 c0 = tex0.sample(smp0, in.uv0 / in.invw);
    float4 c1 = tex1.sample(smp1, in.uv1 / in.invw);
    float4 ret = float4(0.0, 0.0, 0.0, 0.0);   // 源文本：float4 ret = 0;
    ret.a = c0.a * (1.0 - Alpha) + c1.a * Alpha;
    float ColRate = clamp(c1.a * Alpha / ret.a, 0.0, 1.0);
    ret.rgb = c0.rgb * (1.0 - ColRate) + c1.rgb * ColRate;
    return ret;
}
// 资源 200 同一 technique 的 `compile ps_1_0 FadePS()`：逐通道直接 lerp（没有 alpha 归一化）
fragment float4 PSMainFadeLinear(FxFSIn in [[stage_in]],
                                 texture2d<float> tex0 [[texture(0)]],
                                 sampler smp0 [[sampler(0)]],
                                 texture2d<float> tex1 [[texture(1)]],
                                 sampler smp1 [[sampler(1)]],
                                 constant FxUniforms& u [[buffer(0)]]) {
    const float Alpha = u.c[0].x;
    return tex0.sample(smp0, in.uv0 / in.invw) * (1.0 - Alpha) +
           tex1.sample(smp1, in.uv1 / in.invw) * Alpha;
}
// 资源 203 `technique SlideBlur` 的 `compile ps_2_0 SlideBlurPS()`（逐句照源文本）
//   ★ **21 个 tap**：`for( float i = -10.0f; i <= 10.0f; i++ )`（上下界**含**）+ 每 tap `0.0476f`。
//   ★ 只用 1 张纹理 / 1 个 sampler ⇒ 这个 entry point 的 `num_samplers` 就是 1（见 `kFxEntries`）。
fragment float4 PSMainSlideBlur(FxFSIn in [[stage_in]],
                                texture2d<float> tex0 [[texture(0)]],
                                sampler smp0 [[sampler(0)]],
                                constant FxUniforms& u [[buffer(0)]]) {
    const float Length = u.c[0].x;   // float Length;
    const float Width = u.c[0].y;    // float Width;
    const float Height = u.c[0].z;   // float Height;
    const float Angle = u.c[0].w;    // float Angle;
    float2 uv0 = in.uv0 / in.invw;
    float2 tmpUV;
    // 源文本：`sin( radians( Angle ) )` / `cos( radians( Angle ) )`；`radians(x)` = `x * (pi/180)`
    //   ⇒ 两份源都内联同一个常数（Metal 的 metal_stdlib **没有** `radians()`，实测编译报
    //     "use of undeclared identifier 'radians'" ⇒ 不内联就没法让 MSL 与 DXBC 说同一件事）。
    float sinT = sin(Angle * 0.017453292519943295);
    float cosT = cos(Angle * 0.017453292519943295);
    float tLen = Length / max(Width, Height) * 0.05;
    float4 retCol = float4(0.0, 0.0, 0.0, 0.0);   // 源文本：float4 retCol = 0.0f;
    for (int tap = -10; tap <= 10; ++tap) {
        const float fi = float(tap);
        tmpUV.x = cosT * tLen * fi;
        tmpUV.y = sinT * tLen * fi;
        retCol += tex0.sample(smp0, uv0 + tmpUV) * 0.0476;
    }
    return retCol;
}
// 资源 203 `technique ZoomBlur` 的 `compile ps_2_0 ZoomBlurPS()`（逐句照源文本）
//   ★ **10 个 tap**：`for( float i = 0.0f; i < 10.0f; i++ )`，权重 = 文本里的 `ratio[10]`，
//     `texelSize = 1/1024`（文本的 `static const float2 texelSize = 0.0009765625f`）。
fragment float4 PSMainZoomBlur(FxFSIn in [[stage_in]],
                               texture2d<float> tex0 [[texture(0)]],
                               sampler smp0 [[sampler(0)]],
                               constant FxUniforms& u [[buffer(0)]]) {
    const float texelSize = 0.0009765625;                 // static const float2 texelSize
    const float ratio[10] = {0.19, 0.17, 0.15, 0.13, 0.11, 0.09, 0.07, 0.05, 0.03, 0.01};
    const float Length = u.c[0].x;
    const float2 center = float2(u.c[1].x, u.c[1].y);     // center.x = CenterU; center.y = CenterV;
    float4 retCol = float4(0.0, 0.0, 0.0, 0.0);
    float2 uv0 = in.uv0 / in.invw;
    float2 dir = center - uv0;
    float2 offset = normalize(dir) * texelSize * Length * length(dir);
    for (int tap = 0; tap < 10; ++tap) {
        retCol += tex0.sample(smp0, uv0 + offset * float(tap)) * ratio[tap];
    }
    return retCol;
}
// 资源 202 `technique Snow` 的 `compile ps_1_0 SnowPS()`（逐句照源文本）
//   源文本：`float4 SnowPS( float2 UV : TEXCOORD0 ) : COLOR { return tex2D(TexSmp, UV)*Color; }`
//   ★ `Color` = **uniform float4**（`SetVector("Color", …)`），⛔ 不是顶点色；`Proj` 不进 uniform
//     （CPU 顶点程序用掉它）。精度/饱和照 200 的 `PSMainFadeLinear`（同一个 `ps_1_0` 档）。
fragment float4 PSMainSnow(FxFSIn in [[stage_in]],
                           texture2d<float> tex0 [[texture(0)]],
                           sampler smp0 [[sampler(0)]],
                           constant FxUniforms& u [[buffer(0)]]) {
    const float4 Color = u.c[0];   // float4 Color;（uniform；没 SetVector 过 ⇒ 全 0）
    return tex0.sample(smp0, in.uv0 / in.invw) * Color;
}
)MSL";
constexpr SDL_GPUShaderFormat kShaderFormat = SDL_GPU_SHADERFORMAT_MSL;
constexpr const char* kShaderFormatName = "MSL";
#endif

// 纹理片元置换的 entrypoint 表（下标 = GpuTexMode 的整数值）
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

// effect 程序的 entry point 表（下标 = `GpuEffectProgram` 的整数值；★ 与 FX 文本的对应关系见
// `shims/d3dx9_effect.h` 的 `EffectProgramBinding`：201 的 ps_2_0 ⇒ FadePs20、200 的 ps_1_0 ⇒ FadePs10、
// 203 的 SlideBlur/ZoomBlur ⇒ SlideBlurPs20/ZoomBlurPs20、202 的 ps_1_0 ⇒ SnowPs10）。
//   ★ 每个 entry 还声明**它自己用几个 sampler**：Fade 采两张纹理（Tex0/Tex1 = TEXCOORD0/1），
//     203 的两个 technique 与 202 的 SnowPS 都只采一张（202 是 `TexSmp ⇒ Tex`，TEXCOORD0）
//     ⇒ ⛔ 不要给它们声明 2 个 sampler（那会让后端绑定一张用不到的纹理，且与 FX 文本不符）。
struct FxEntry {
    const char* entry;
    std::uint32_t samplers;
};
constexpr FxEntry kFxEntries[] = {
    {"PSMainFade", 2u},        // FadePs20（201 ps_2_0）
    {"PSMainFadeLinear", 2u},  // FadePs10（200 ps_1_0）
    {"PSMainSlideBlur", 1u},   // SlideBlurPs20（203 ps_2_0，21 tap）
    {"PSMainZoomBlur", 1u},    // ZoomBlurPs20（203 ps_2_0，10 tap）
    {"PSMainSnow", 1u},        // SnowPs10（202 ps_1_0，`tex2D*Color`；1 张纹理 / uv0）
};
constexpr std::size_t kFxEntryCount = sizeof(kFxEntries) / sizeof(kFxEntries[0]);
static_assert(kFxEntryCount == static_cast<std::size_t>(GpuEffectProgram::SnowPs10) + 1u,
              "kFxEntries 必须与 GpuEffectProgram 的整数值一一对应（下标 = 程序号）");

// =====================================================================================
// ★★ D3D9 屏幕空间 → 光栅器视口坐标的**唯一**换算（像素中心约定）
//
// 判据（MSDN「Coordinate Systems (Direct3D 10)」顶端的差异段，原文）：
//   「Direct3D 9 defines the center of the upper-left pixel as the origin of a render target.
//     ... In Direct3D 9, pixel centers are at integer locations.」
//   ⇒ D3D9 的屏幕坐标里，像素 (i,j) 的**中心**就是 (i,j)（渲染目标原点是左上像素的中心）。
//   而 SDL_GPU 的三个后端（D3D12 / Metal / Vulkan）都是 D3D10 口径：原点是左上**角**、
//   像素 (i,j) 的中心在 (i+0.5, j+0.5)。视口把 NDC [-1,1] 映到 [vp, vp+size] 的**边界**坐标上。
//   ⇒ 同一个点：D3D9 屏幕坐标 x 落在像素中心，光栅器要把它写成 x+0.5。
//
// ⛔ 这不是"补偿用魔数"：它是两个坐标系原点的差（MSDN 同一段写的就是 0.5 / 整数两种中心）。
// ⛔ 约定**只在这里**：⛔ 不要在 sprite / Fade quad / 线 / 投影路里再各加一次。
//   · XYZRHW（预变换）顶点与 XYZ 投影路（`toScreen` 已给出 D3D9 屏幕坐标）⇒ 直通本函数；
//   · `ID3DXSprite` 的 Draw 另有 **D3DX 自己的** −0.5 顶点偏置（sprite 的 position 是像素位置、
//     四角是像素边界）—— 见 `d3dx9_sprite.cpp` 的 `kD3dxSpriteVertexBias`。两段各管一段、
//     **必须同时在场**：只改一边 ⇒ 整层 sprite 偏半像素。
// ★ 判据（守卫）：1:1 的 RT 往返必须恒等（`d3d9p/rt-roundtrip-identity`）、同一 quad 的
//   sprite 路与 XYZRHW 路必须同像素（`d3dx9/sprite-vs-rhw-quad`）。
// =====================================================================================
constexpr float kD3d9PixelCenterBias = 0.5f;

inline float d3d9ScreenToNdcX(float x, float vp_x, float vp_w) {
    return ((x + kD3d9PixelCenterBias) - vp_x) / vp_w * 2.0f - 1.0f;
}
inline float d3d9ScreenToNdcY(float y, float vp_y, float vp_h) {
    return 1.0f - ((y + kD3d9PixelCenterBias) - vp_y) / vp_h * 2.0f;
}

// ★ 诊断用：到目前为止入队的**带批号** draw 数（`LIFT_GPU_FF_TEX` 的 `[gpu-depth]` 用它定位
//   `Clear(ZBUFFER)` 落在哪两批之间）。只在探针开启时被读，⛔ 不参与任何判据。
std::uint64_t g_ff_tag_seq = 0;

std::uint64_t hashPixels(const std::uint8_t* pixels, std::uint32_t pitch, int width, int height) {
    std::uint64_t h = 1469598103934665603ull;
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = pixels + static_cast<std::size_t>(y) * pitch;
        std::size_t i = 0;
        for (; i + 8 <= row_bytes; i += 8) {
            std::uint64_t v = 0;
            std::memcpy(&v, row + i, sizeof(v));
            h ^= v;
            h *= 1099511628211ull;
            h ^= h >> 29;
        }
        for (; i < row_bytes; ++i) {
            h ^= row[i];
            h *= 1099511628211ull;
        }
    }
    return h;
}

// 32bpp 的**内存布局**必须是 BGRA（B,G,R,X / B,G,R,A）：target、纹理上传、回读都按这个布局
// 逐字节搬运（CPU 侧 pixel_format 也按同一份掩码做换算）。⛔ 不猜其它掩码 —— 换通道会把颜色画错。
bool bgraLayout(const SurfaceFormat& f) {
    return f.bpp == 32 && f.rmask == 0x00FF0000u && f.gmask == 0x0000FF00u && f.bmask == 0x000000FFu &&
           (f.amask == 0u || f.amask == 0xFF000000u);
}

bool sameFormat(const SurfaceFormat& a, const SurfaceFormat& b) {
    return a.bpp == b.bpp && a.rmask == b.rmask && a.gmask == b.gmask && a.bmask == b.bmask && a.amask == b.amask;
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

SDL_GPUColorComponentFlags sdlColorMask(std::uint8_t mask) {
    SDL_GPUColorComponentFlags out = 0;
    // D3DCOLORWRITEENABLE_RED=1 / GREEN=2 / BLUE=4 / ALPHA=8；SDL 的位序相同但语义各自声明。
    if ((mask & 0x1u) != 0) out |= SDL_GPU_COLORCOMPONENT_R;
    if ((mask & 0x2u) != 0) out |= SDL_GPU_COLORCOMPONENT_G;
    if ((mask & 0x4u) != 0) out |= SDL_GPU_COLORCOMPONENT_B;
    if ((mask & 0x8u) != 0) out |= SDL_GPU_COLORCOMPONENT_A;
    return out;
}

class SdlGpuRaster final : public GpuRaster, public GpuDirectPresenter, public GpuEffectRaster {
public:
    ~SdlGpuRaster() override { shutdown(); }

    bool init(std::string* err) {
#if defined(_WIN32) || defined(__APPLE__)
        device_ = SDL_CreateGPUDevice(kShaderFormat, true, nullptr);
        if (device_ == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUDevice(") + kShaderFormatName + ") 失败：" + SDL_GetError();
            return false;
        }
        const char* drv = SDL_GetGPUDeviceDriver(device_);
        name_ = std::string("sdl-gpu/") + (drv ? drv : "?") + "/" + kShaderFormatName;
        if (!createShaders(err)) return false;
        g_live_effect_raster = this;  // ★ P2：effect 队列的"活着的那个后端"（见文件顶的同名注释）
        return true;
#else
        if (err) *err = "SDL_GPU 光栅化后端：当前平台没有内置 shader 后端（Windows=DXBC / macOS=MSL）";
        return false;
#endif
    }

    bool rasterActive() const override { return device_ != nullptr && vertex_shader_ != nullptr; }
    const char* rasterName() const override { return name_.c_str(); }

    // ★ 呈现放大的采样滤波器（`--scale-filter`；缺省 linear）。**唯一**设置点 =
    //   `createSdlGpuRaster` 的第二个实参（=`SdlWindowOptions::scale.filter`）。
    //   ⛔ 只用于 `directPresent` 那次 letterbox 放大 + `directReadback` 的同口径重建；
    //   ⛔ 不碰游戏内容 / D3DXSprite 的纹理 sampler（那是 `samplerFor` / `gpu_raster.h` 的 GpuSampler）。
    void setScaleFilter(ScaleFilter filter) { scale_filter_ = filter; }

    bool rasterPrepare(const SurfaceFormat& format, int width, int height, std::string* err,
                       const std::uint8_t* color_base = nullptr) override {
        if (format.bpp != 32) {
            if (err) *err = "SDL_GPU 只支持 32bpp 后缓冲";
            return false;
        }
        if (!bgraLayout(format)) {
            if (err) *err = "SDL_GPU 只支持 BGRA 内存布局的 32bpp 后缓冲（mask 不是 X8R8G8B8/A8R8G8B8）";
            return false;
        }
        const bool alpha = format.amask != 0;
        // ★ 身份 = (guest 像素基址, 尺寸, 格式)。`color_base == nullptr` = 调用方不提供身份
        //   （夹具 / 离屏上传）⇒ 只按尺寸/格式判（旧口径），⛔ 不要因此把已绑定的身份清掉。
        const bool same_identity = color_base == nullptr || target_base_ == nullptr || target_base_ == color_base;
        if (target_ != nullptr && width_ == width && height_ == height && alpha_ == alpha &&
            sameFormat(target_format_, format) && same_identity) {
            // 首次带着 base 调进来（镜像由夹具建、身份还是 nullptr）⇒ 记下身份。
            if (color_base != nullptr) target_base_ = color_base;
            return true;
        }
        // ★ 换 target（哪怕同尺寸！）：先把已入队的 draw 画进**旧**镜像并回读到旧目标的 guest 像素。
        //   ⛔ 不能把旧像素留在即将销毁/复用的纹理里，也不能让下一条 draw 画进上一块 surface 的镜像。
        if (target_ != nullptr && (dirty_ || !queue_.empty())) {
            if (!rasterFlush(err)) return false;
            if (dirty_ && target_base_ != nullptr) {
                std::string sync_err;
                const std::uint32_t old_pitch = target_pitch_ != 0 ? target_pitch_ : static_cast<std::uint32_t>(width_) * 4u;
                if (!downloadInto(const_cast<std::uint8_t*>(target_base_), old_pitch, width_, height_, &sync_err)) {
                    if (err) *err = "换 target 前读回旧镜像失败：" + sync_err;
                    return false;
                }
                dirty_ = false;
            }
        }
        // ★ 颜色的 arm **绑 target 身份** ⇒ 换 target 一律丢弃（⛔ 别清到新 target 上：那会把刚画好的
        //   RT 清成纯色，而账上一切正常）。
        //   ★ 顺序 = **先消费再丢**：紧邻的上面那块（`dirty_ || !queue_.empty()`）已经 flush + 把旧
        //     target 回读进旧目标的 guest ⇒ 清色已经落到 guest，这里丢的只是"还没被执行的那一份"。
        //     ⛔ 别把这行挪到那块**之前**（"先丢后 flush"）⇒ 清色与 guest 一起静默丢。
        //   ★ 这条依赖 `rasterRequestColorClear` 里的 `dirty_ = true`：否则上面那块会因 `dirty_ == false`
        //     整块跳过，而 `destroyColorTarget()` 之后清色就永久没了（复审 (b)(d)）。
        if (need_color_clear_) {
            need_color_clear_ = false;
            color_clear_target_ = nullptr;
        }
        // ★ 只毁**颜色目标**：`REQ-01M79MSMWGFEKF8J7C7VYWS4YP` 起"换 target"从偶发变成每帧 ≥2 次
        //   （RT 与后缓冲常不同尺寸/格式）⇒ 顺手毁 depth + 全部 pipeline 会直接撞实时预算。
        //   · depth：D3D9 的深度缓冲属**设备**、不随 color target 变 ⇒ 尺寸相同就**复用**
        //     （`depth_w_/depth_h_` 是它的身份；只有尺寸变才重建，且只有重建才置 `need_depth_clear_`）；
        //   · `pipelines_`：`pipelineFor` 的 color/depth 格式是**常量**（B8G8R8A8_UNORM / D32_FLOAT），
        //     与 target 身份无关 ⇒ ⛔ 不随换 target 清（清了就是每帧重建全部 graphics pipeline）。
        destroyColorTarget();
        width_ = width;
        height_ = height;
        alpha_ = alpha;
        target_format_ = format;
        target_base_ = color_base;
        // ★ 注意：这里先记身份；下面建纹理失败时销毁会把 target_ 清掉 ⇒ 必须同时
        //   把 target_base_ 清回去，否则 rasterTargetBase() 会指向一块**不存在**的镜像。
        target_pitch_ = static_cast<std::uint32_t>(width) * 4u;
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
            destroyColorTarget();
            target_base_ = nullptr;
            width_ = 0;
            height_ = 0;
            return false;
        }
        ++g_stats.targets_created;
        // ★ 深度：尺寸不变 ⇒ **复用**（内容也保留：D3D9 只有 `Clear(ZBUFFER)` 会清深度）。
        //   ⛔ 不要在这里无条件 `need_depth_clear_ = true` —— 今天每换一次 target 都会把深度清成
        //   1.0，而 D3D9 的深度不随 color target 变（切回后缓冲后同帧深度从 1.0 重来 ≠ 真机）。
        if (depth_ == nullptr || depth_w_ != width || depth_h_ != height) {
            if (depth_ != nullptr) {
                SDL_ReleaseGPUTexture(device_, depth_);
                depth_ = nullptr;
            }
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
            ++g_stats.depths_created;
            depth_w_ = width;
            depth_h_ = height;
            // 新建的 depth 内容是未定义的 ⇒ 必须清（这是唯一"换 target 会清深度"的情形）
            // ★ 清值 = 1.0（D3D9 新建深度附件的初值）：这条路不是 guest 的 `Clear` ⇒ 不带 z。
            need_depth_clear_ = true;
            need_depth_clear_z_ = 1.0f;
        }
        dirty_ = false;
        // 新 target 的内容是未定义的 ⇒ 不能声称"本帧已经在 target 里"
        target_current_ = false;
        return true;
    }

    bool rasterSyncFromGuest(const std::uint8_t* pixels, std::uint32_t pitch, int width, int height,
                             std::string* err) override {
        // ★ guest 是权威 ⇒ 队列里未提交的 draw / 未提交的纹理上传都会被这次覆盖。调用方必须先
        //   flush（约定见 gpu_raster.h）；这里明确拒绝，⛔ 不静默丢像素。
        if (!queue_.empty() || hasPendingUploads()) {
            if (err) *err = "SDL_GPU：队列非空（或有未提交的纹理上传）时不能从 guest 覆盖镜像（先 rasterFlush）";
            return false;
        }
        if (target_ == nullptr || width != width_ || height != height_) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        if (target_base_ != nullptr && pixels != target_base_) {
            if (err) *err = "SDL_GPU：上传的像素基址不是当前镜像的目标（换 target 必须先准备）";
            return false;
        }
        // ★ 颜色 arm 与"guest 是权威"互斥：这次会**整块覆盖** target ⇒ 留着 arm 会让下一次 flush 把
        //   刚上传的内容清成纯色（静默）。⇒ 丢弃 + **一次** warn（⛔ 不静默、⛔ 不每帧刷屏）。
        if (need_color_clear_) {
            need_color_clear_ = false;
            color_clear_target_ = nullptr;
            if (!color_clear_drop_warned_) {
                color_clear_drop_warned_ = true;
                std::fprintf(stderr,
                             "[gpu-color] dropped arm at rasterSyncFromGuest（guest 覆盖 target ⇒ 待执行的"
                             "清色作废）\n");
            }
        }
        if (!uploadGuest(pixels, pitch, width, height, err)) return false;
        // ★ 这里**不**置 need_depth_clear_：只换颜色内容（guest 后缓冲是权威）不改深度。
        //   D3D9 里只有 `Clear(ZBUFFER)`（⇒ rasterRequestDepthClear）与"新 target"会清深度；
        //   旧实现每次颜色同步都清 ⇒ 帧内 Clear(TARGET)/CPU 回退之后的下一批 draw 会把先前的
        //   深度一起清掉（多段渲染下就是"先画的深度写失效"）。
        dirty_ = false;
        target_current_ = true;
        return true;
    }

    bool rasterSyncToGuest(std::uint8_t* pixels, std::uint32_t pitch, int width, int height,
                           std::string* err) override {
        // ★ 读 target 前必须先 flush（屏障清单第一条）。队列空时是零成本。
        if (!rasterFlush(err)) return false;
        return downloadInto(pixels, pitch, width, height, err);
    }

    // target → guest 像素（BGRA8；A 字节按 guest X8 语义归一化）。只做搬运，不碰队列；
    // 调用方必须先 flush（`rasterSyncToGuest` / `rasterPrepare` 的换 target 路径各自负责）。
    bool downloadInto(std::uint8_t* pixels, std::uint32_t pitch, int width, int height, std::string* err) {
        // ★ Phase 0（`LIFT_RENDER_PROF`）：读回路径的两格（fence 等待 / fence 之后的 memcpy）+
        //   下载 TB 的 create / map / unmap（进 `tb_wait_ns`）。关档时一次取时都不做。
        const bool prof = renderProfEnabled();
        if (target_ == nullptr || width != width_ || height != height_) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        if (target_base_ != nullptr && pixels != target_base_) {
            if (err) *err = "SDL_GPU：读回的像素基址不是当前镜像的目标（换 target 未同步）";
            return false;
        }
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        ti.size = static_cast<Uint32>(static_cast<std::size_t>(width) * 4u * height);
        SDL_GPUTransferBuffer* tb = nullptr;
        {
            GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
            tb = SDL_CreateGPUTransferBuffer(device_, &ti);
        }
        if (tb == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUTransferBuffer(download) 失败：") + SDL_GetError();
            return false;
        }
        SDL_GPUCommandBuffer* cmd = nullptr;
        {   // ★ M0：取 command buffer 可能阻塞 ⇒ 放令牌（总口径见文件顶的那条注释）。
            GuestToken::YieldGuard yield(guestToken());
            cmd = SDL_AcquireGPUCommandBuffer(device_);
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
        // ★ M0.1：回读提交 = 宿主调用（**同类覆盖**：D3D12 的 `Present` 只在**带 swapchain** 的提交里，
        //   这一句不带 ⇒ 没有源码级依据；依据与站点排序见 `.tmp/audio-token/m01-design-review.md` §5）。
        //   让出安全：手上只有局部 `cmd`/`tb` 与 guest 平坦指针 `pixels`；`pixels` 是数据面（不由令牌
        //   保护），且它跨 yield 是**既有** M0 等 fence 站点（`SDL_WaitForGPUFences`）已接受的口径
        //   —— 不是本单新引入的；没有第二条流会碰它们（`present.h:11` 的单线程契约；feeder 的 guest
        //   代码不经过 d3d9/present）。
        //   取回后：只需判 `fence`，写回在下面（取回之后），不沿用任何让出前的查表结论。
        SDL_GPUFence* fence = nullptr;
        {   // ★ M0.1：只包 submit 这一句。
            GuestToken::YieldGuard yield(guestToken());
            fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        }
        if (fence != nullptr) {
            ++g_stats.submits;
            ++g_stats.submits_readback;
        }
        if (fence == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_SubmitGPUCommandBufferAndAcquireFence 失败";
            return false;
        }
        {   // ★ M0：等 GPU 完成读回是**无界**的宿主等待 ⇒ 放令牌（总口径见文件顶）。
            //   让出期间只持有局部句柄 `tb` / `fence` 与 guest 平坦指针 `pixels`（数据面，不由令牌
            //   保护）；取回后不沿用任何放令牌之前的查表结论（`dirty_` 是成员，写在下面）。
            GuestToken::YieldGuard yield(guestToken());
            GpuProfSpan wait_span(prof, &g_timings.readback_wait_ns);
            SDL_WaitForGPUFences(device_, true, &fence, 1);
        }
        SDL_ReleaseGPUFence(device_, fence);
        const void* mapped = nullptr;
        {
            GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
            mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
        }
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_MapGPUTransferBuffer(download) 失败";
            return false;
        }
        {
            // ★ `readback_copy_ns` = fence 之后的逐行 memcpy（含 alpha 归一化）；map / unmap 不在
            //   这一格里（它们在 `tb_wait_ns`）⇒ 两格不重叠。
            GpuProfSpan copy_span(prof, &g_timings.readback_copy_ns);
            for (int y = 0; y < height; ++y) {
                auto* out = pixels + static_cast<std::size_t>(y) * pitch;
                std::memcpy(out, static_cast<const std::uint8_t*>(mapped) + static_cast<std::size_t>(y) * width * 4,
                            static_cast<std::size_t>(width) * 4);
                if (!alpha_) {
                    for (int x = 0; x < width; ++x) out[x * 4 + 3] = 0;
                }
            }
        }
        {
            GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
            SDL_UnmapGPUTransferBuffer(device_, tb);
        }
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        dirty_ = false;
        return true;
    }

    // -----------------------------------------------------------------------------------
    // 诊断探针（`LIFT_GPU_FF_TEX=1`）：把一张**采样纹理**的 level 0 整级读回 CPU。
    // ★ 只读：独立的 command buffer + fence 等待，⛔ 不改任何状态、⛔ 不计入 `g_stats`
    //   （计数器的口径是"光栅化/呈现路径的提交次数"，诊断不该污染它）。
    // ★ 为什么读**整级**而不是 1×1：D3D12 的 buffer row pitch 有 256 字节对齐要求，1 texel 宽的
    //   下载会落到"行距 4 字节"这种边角上；整级读回的行距 = w*4（2048 ⇒ 8192，天然对齐），
    //   而且顺带给出"整幅是不是空"的判据。代价 = 一张 2048² 的 16 MiB 拷贝，只在探针开启时付一次。
    bool downloadTextureLevel0(SDL_GPUTexture* tex, int width, int height, std::vector<std::uint8_t>* out) {
        if (tex == nullptr || width <= 0 || height <= 0 || out == nullptr) return false;
        const std::size_t bytes = static_cast<std::size_t>(width) * 4u * static_cast<std::size_t>(height);
        if (bytes > 0xFFFFFFFFull) return false;
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        ti.size = static_cast<Uint32>(bytes);
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &ti);
        if (tb == nullptr) return false;
        SDL_GPUCommandBuffer* cmd = nullptr;
        {   // ★ M0：取 command buffer 可能阻塞 ⇒ 放令牌（总口径见文件顶）。
            GuestToken::YieldGuard yield(guestToken());
            cmd = SDL_AcquireGPUCommandBuffer(device_);
        }
        if (cmd == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            return false;
        }
        SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureRegion src{};
        src.texture = tex;
        src.w = static_cast<Uint32>(width);
        src.h = static_cast<Uint32>(height);
        src.d = 1;
        SDL_GPUTextureTransferInfo dst{};
        dst.transfer_buffer = tb;
        // 0 = 由 SDL 按目标区域宽度推行距（= w*4，紧密）⇒ 映射出来的字节就是 BGRA 紧排。
        dst.pixels_per_row = 0;
        dst.rows_per_layer = 0;
        SDL_DownloadFromGPUTexture(copy, &src, &dst);
        SDL_EndGPUCopyPass(copy);
        SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        if (fence == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            return false;
        }
        {   // ★ M0：等 GPU 完成读回是无界宿主等待 ⇒ 放令牌（总口径见文件顶）。
            //   本探针**只读**：让出期间只持有局部句柄 `tb`/`fence` 与调用方给的 `tex`；
            //   取回后不查任何表（输出写进调用方的 `out`，与容器无关）。
            GuestToken::YieldGuard yield(guestToken());
            SDL_WaitForGPUFences(device_, true, &fence, 1);
        }
        SDL_ReleaseGPUFence(device_, fence);
        bool ok = false;
        const void* mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
        if (mapped != nullptr) {
            const auto* p = static_cast<const std::uint8_t*>(mapped);
            out->assign(p, p + bytes);
            SDL_UnmapGPUTransferBuffer(device_, tb);
            ok = true;
        }
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        return ok;
    }

    // env 只读一次（`LIFT_GPU_FF_TEX` 关掉时下面所有调用点都在第一行短路）。
    static const char* ffTexProbeEnv() {
        static const char* const env = std::getenv("LIFT_GPU_FF_TEX");
        return env;
    }

    // 诊断**轨迹**总开关：`LIFT_GPU_FF_TEX`（纹理探针）**或** `LIFT_GPU_DEPTH_TRACE`（深度/批次轨迹）。
    // ★ 为什么分开：修复自身的可观测性（`[gpu-depth] arm=clear` / `[gpu-pass]` / `[gpu-ff-z]`）不该
    //   挂在"纹理探针"那个无关的 env 上 —— 只想看深度时序的人不该被迫付整级纹理下载的钱。
    static bool gpuTraceEnabled() {
        static const bool on = [] {
            const char* a = std::getenv("LIFT_GPU_FF_TEX");
            const char* b = std::getenv("LIFT_GPU_DEPTH_TRACE");
            return (a != nullptr && a[0] != '\0') || (b != nullptr && b[0] != '\0');
        }();
        return on;
    }

    // Phase 0 计时总开关：`LIFT_RENDER_PROF`（**只读一次**；关档时下面每个计时点的第一行就短路）。
    // ★ 口径 = env 存在且非空（与 `gpuTraceEnabled` 同形；`present_sdl.cpp` 的同名门与这里一致）。
    // ★ 关档 ⇒ 不取时、不写 `QueuedDraw::enqueue_ns`、不累加 `g_timings` ⇒ 缺省档零成本。
    static bool renderProfEnabled() {
        static const bool on = [] {
            const char* v = std::getenv("LIFT_RENDER_PROF");
            return v != nullptr && v[0] != '\0';
        }();
        return on;
    }

    // ★ 旧接口 = 入队 + 立即 flush（语义不变；fixtures 靠它"画完立刻能读"）。
    bool rasterDraw(const GpuRasterVertex* vertices, std::size_t count, const GpuRasterState& state,
                    std::string* err) override {
        if (!rasterQueue(vertices, count, nullptr, state, err)) return false;
        return rasterFlush(err);
    }

    bool rasterDrawTextured(const GpuRasterVertex* vertices, std::size_t count, const GpuRasterTexture& texture,
                            const GpuRasterState& state, std::string* err) override {
        if (!rasterQueue(vertices, count, &texture, state, err)) return false;
        return rasterFlush(err);
    }

    bool rasterQueue(const GpuRasterVertex* vertices, std::size_t count, const GpuRasterTexture* texture,
                     const GpuRasterState& state, std::string* err) override {
        if (count == 0) return true;
        if (target_ == nullptr || depth_ == nullptr) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        QueuedDraw draw;
        draw.vertices.assign(vertices, vertices + count);
        draw.state = state;
        draw.textured = texture != nullptr;
        // ★ pipeline 在入队时解析：flush 里只剩"录命令"，把可失败点前移（失败 ⇒ 调用方回退 CPU）。
        draw.pipeline = pipelineFor(state, draw.textured, err);
        if (draw.pipeline == nullptr) return false;
        // 顶点缓冲在入队时就长够（flush 里不再创建 GPU 缓冲）。★ 按**字节**记账：
        // effect draw 的顶点是 `FxVertex`（48 B），与固定功能的 `Vertex`（40 B）混在一条缓冲里。
        const std::uint64_t need_bytes = static_cast<std::uint64_t>(queued_vertex_bytes_) +
                                         static_cast<std::uint64_t>(count) * sizeof(Vertex);
        if (need_bytes > 0xFFFFFFFFull) {
            if (err) *err = "SDL_GPU：一批顶点的总字节数超过 4 GiB";
            return false;
        }
        if (!ensureVertexBuffer(static_cast<Uint32>(need_bytes), err)) return false;
        // ★ 纹理在**入队时**就交给后端（像素拷进 staging；⛔ 不存 guest 指针）。
        //   采样矩形先算好（后面的内容变更要拿它判"要不要切段"）；`ensureTexture` 可能因此
        //   在本段后面切开一个新段。
        const std::uint64_t uploads_before = g_stats.uploads;
        if (texture != nullptr) {
            const int tex_w = texture->pixels != nullptr ? texture->width : 1;
            const int tex_h = texture->pixels != nullptr ? texture->height : 1;
            const bool wrap_u = texture->sampler.address_u != GpuAddress::Clamp;
            const bool wrap_v = texture->sampler.address_v != GpuAddress::Clamp;
            draw.sample_rect = gpuDrawSampleRect(vertices, count, tex_w, tex_h, wrap_u, wrap_v);
            if (!ensureTexture(*texture, &draw.texture, err)) return false;
            draw.sampler = samplerFor(texture->sampler, err);
            if (draw.sampler == nullptr) return false;
        }
        draw.vertex_offset = static_cast<std::uint32_t>(queued_vertices_);
        draw.vertex_byte_offset = static_cast<std::uint32_t>(queued_vertex_bytes_);
        queued_vertices_ += count;
        queued_vertex_bytes_ += static_cast<std::size_t>(count) * sizeof(Vertex);
        // ★ 批号在**入队那一刻**取值（生产者随队列设/清）；flush 时按条目回报，⛔ 不读全局当前值。
        draw.batch_tag = gpuRasterBatchTag();
        // ★ 诊断探针（`LIFT_GPU_FF_TEX=1`）：装不装、采哪个 texel 全由纯函数判（`gpu_raster.h`）。
        //   ⛔ 这一段无论走不走都不碰像素/状态；env 关闭时 `gpuFfTexProbeWanted` 第一行就 false。
        if (gpuTraceEnabled() && draw.batch_tag != 0 && !draw.vertices.empty()) {
            ++g_ff_tag_seq;
            // 每批一行的 z 范围（`a12` §5 的 `<待核>` #1：`[draw]` 的 `z=` 只是状态位，不是顶点 z）。
            float zlo = draw.vertices[0].z;
            float zhi = zlo;
            float xlo = draw.vertices[0].x, xhi = xlo;
            float ylo = draw.vertices[0].y, yhi = ylo;
            for (const GpuRasterVertex& v : draw.vertices) {
                if (v.z < zlo) zlo = v.z;
                if (v.z > zhi) zhi = v.z;
                if (v.x < xlo) xlo = v.x;
                if (v.x > xhi) xhi = v.x;
                if (v.y < ylo) ylo = v.y;
                if (v.y > yhi) yhi = v.y;
            }
            std::fprintf(stderr,
                         "[gpu-ff-z] tag=%llu tex=%d zr=%.4f..%.4f depth=%d/%d/%u count=%zu "
                         "bb=%.1f,%.1f..%.1f,%.1f cw=%u blend=%d/%u,%u/%u\n",
                         static_cast<unsigned long long>(draw.batch_tag), draw.textured ? 1 : 0,
                         static_cast<double>(zlo), static_cast<double>(zhi), draw.state.depth_test ? 1 : 0,
                         draw.state.depth_write ? 1 : 0, draw.state.depth_func, count, static_cast<double>(xlo),
                         static_cast<double>(ylo), static_cast<double>(xhi), static_cast<double>(yhi),
                         static_cast<unsigned>(draw.state.color_write), draw.state.blend ? 1 : 0,
                         static_cast<unsigned>(draw.state.src_blend), static_cast<unsigned>(draw.state.dst_blend),
                         static_cast<unsigned>(draw.state.tex_mode));
        }
        if (texture != nullptr && texture->pixels != nullptr) {
            const int tex_w = texture->width;
            const int tex_h = texture->height;
            const std::uint64_t key = gpuTextureCacheKey(*texture, tex_w, tex_h);
            const bool already = std::find(ff_probe_keys_.begin(), ff_probe_keys_.end(), key) !=
                                 ff_probe_keys_.end();
            int px = 0;
            int py = 0;
            // ★ 探针要的是**真正的** uv（`u/w ÷ 1/w`）：`GpuRasterVertex::u/v` 是 `u/w`，
            //   `w != 1` 时直接拿它选 texel 会选到别处（诊断读数骗人）。取不到 ⇒ 退回原值。
            float probe_u = draw.vertices[0].u;
            float probe_v = draw.vertices[0].v;
            (void)gpuVertexUv(draw.vertices[0], &probe_u, &probe_v);
            if (ff_probe_keys_.size() < kFfProbeMax && ff_probe_round_ < kFfProbeRounds &&
                gpuFfTexProbeWanted(ffTexProbeEnv(), already, draw.batch_tag, true) && !draw.vertices.empty() &&
                gpuFfTexProbeTexel(probe_u, probe_v, tex_w, tex_h, &px, &py)) {
                ff_probe_keys_.push_back(key);
                draw.probe.armed = true;
                draw.probe.x = px;
                draw.probe.y = py;
                draw.probe.width = static_cast<std::uint32_t>(tex_w);
                draw.probe.height = static_cast<std::uint32_t>(tex_h);
                draw.probe.generation = texture->generation;
                draw.probe.has_alpha = texture->format.amask != 0;
                draw.probe.serial = texture->serial;
                draw.probe.upload_blocks = static_cast<std::uint32_t>(g_stats.uploads - uploads_before);
                draw.probe.round = ff_probe_round_;
                const auto rec = textures_.find(key);
                draw.probe.recorded = rec != textures_.end() ? rec->second.recorded_generation : 0u;
                const std::uint8_t* gp = texture->pixels + static_cast<std::size_t>(py) *
                                                               static_cast<std::size_t>(texture->pitch) +
                                         static_cast<std::size_t>(px) * 4u;
                std::memcpy(draw.probe.guest, gp, 4);
                // 整幅哈希：**这一条**才是"GPU 上的副本与 guest 是同一份吗"的判据（单 texel 只是定位）。
                draw.probe.guest_hash = hashPixels(texture->pixels, texture->pitch, tex_w, tex_h);
                const GpuRasterVertex& v0 = draw.vertices[0];
                // ★ 与真提交同一份换算：屏幕→NDC **用视口矩形**（`flush` 里那两行同源）。
                //   ⛔ 不要在这里继续用 target 尺寸 —— `vp != tgt` 时读数会与真正交给 GPU 的
                //   NDC 不一致（读数骗人）。视口为 0 ⇒ 回落整幅 target。
                const float diag_vp_x = static_cast<float>(draw.state.viewport_x);
                const float diag_vp_y = static_cast<float>(draw.state.viewport_y);
                const float diag_vp_w = draw.state.viewport_w > 0
                                            ? static_cast<float>(draw.state.viewport_w)
                                            : static_cast<float>(width_);
                const float diag_vp_h = draw.state.viewport_h > 0
                                            ? static_cast<float>(draw.state.viewport_h)
                                            : static_cast<float>(height_);
                const float nx = d3d9ScreenToNdcX(v0.x, diag_vp_x, diag_vp_w);
                const float ny = d3d9ScreenToNdcY(v0.y, diag_vp_y, diag_vp_h);
                // 整批 z 的范围：只打 `v0.z` 会把"深度被谁判掉"这条线索藏起来
                //   （`a12` §5 的 `<待核>` #1：`[draw]` 的 `z=` 是状态位，不是顶点 z 范围）。
                float zmin = v0.z;
                float zmax = v0.z;
                for (const GpuRasterVertex& v : draw.vertices) {
                    if (v.z < zmin) zmin = v.z;
                    if (v.z > zmax) zmax = v.z;
                }
                std::fprintf(stderr,
                             "[gpu-ff-tex] round=%zu tag=%llu texserial=%u tex=%dx%d gen=%u rec=%u up=%u "
                             "v0_screen=(%.1f,%.1f,%.4f) v0_ndc=(%.4f,%.4f,%.4f) uv=(%.4f,%.4f) zr=%.4f..%.4f "
                             "bind_off=%u count=%zu tgt=%dx%d vp=%d,%d,%d,%d sc=%d,%d..%d,%d "
                             "depth=%d/%d/%u texel_xy=%d,%d\n",
                             draw.probe.round, static_cast<unsigned long long>(draw.batch_tag), draw.probe.serial,
                             tex_w, tex_h, draw.probe.generation, draw.probe.recorded, draw.probe.upload_blocks,
                             static_cast<double>(v0.x), static_cast<double>(v0.y), static_cast<double>(v0.z),
                             static_cast<double>(nx), static_cast<double>(ny), static_cast<double>(v0.z),
                             static_cast<double>(probe_u), static_cast<double>(probe_v), static_cast<double>(zmin),
                             static_cast<double>(zmax), draw.vertex_offset, count, width_, height_,
                             draw.state.viewport_x, draw.state.viewport_y, draw.state.viewport_w,
                             draw.state.viewport_h, draw.state.scissor_x0, draw.state.scissor_y0,
                             draw.state.scissor_x1, draw.state.scissor_y1, draw.state.depth_test ? 1 : 0,
                             draw.state.depth_write ? 1 : 0, draw.state.depth_func, px, py);
            }
        }
        // ★ Phase 0：入队时刻只在 prof 开时取（关档一层 static bool 判断 ⇒ 零成本）。
        if (renderProfEnabled()) draw.enqueue_ns = profNowNs();
        queue_.push_back(std::move(draw));
        return true;
    }

    // ★ effect draw（P2）：**每 draw 一个 shader + 常量表 + 最多 2 张纹理**。与 `rasterQueue` 同契约：
    //   只入队、顶点/UV/纹理像素都在入队那一刻拷走、状态逐条保留。
    bool rasterQueueEffect(const GpuRasterVertex* vertices, std::size_t count, const float* uv1,
                           const GpuEffectDraw& effect, const GpuRasterState& state,
                           std::string* err) override {
        if (count == 0) return true;
        if (target_ == nullptr || depth_ == nullptr) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        if (effect.constant_count > kGpuEffectMaxConstants) {
            if (err) *err = "SDL_GPU：effect 常量超过 uniform 容量";
            return false;
        }
        if (effect.texture_count == 0 || effect.texture_count > kGpuEffectMaxTextures) {
            if (err) *err = "SDL_GPU：effect draw 的纹理数不在 1..2 之间";
            return false;
        }
        if (uv1 == nullptr) {
            if (err) *err = "SDL_GPU：effect draw 缺第二套 UV（TEXCOORD1）";
            return false;
        }
        QueuedDraw draw;
        draw.vertices.assign(vertices, vertices + count);
        draw.state = state;
        draw.textured = false;
        draw.effect = true;
        draw.fx = effect;
        draw.fx_uv1.assign(uv1, uv1 + count * 2u);
        draw.pipeline = pipelineForEffect(effect.program, state, err);
        if (draw.pipeline == nullptr) return false;
        const std::uint64_t need_bytes = static_cast<std::uint64_t>(queued_vertex_bytes_) +
                                         static_cast<std::uint64_t>(count) * sizeof(FxVertex);
        if (need_bytes > 0xFFFFFFFFull) {
            if (err) *err = "SDL_GPU：一批 effect 顶点的字节数超过 4 GiB";
            return false;
        }
        if (!ensureVertexBuffer(static_cast<Uint32>(need_bytes), err)) return false;
        draw.vertex_byte_offset = static_cast<std::uint32_t>(queued_vertex_bytes_);
        draw.vertex_offset = static_cast<std::uint32_t>(queued_vertices_);
        queued_vertex_bytes_ += static_cast<std::size_t>(count) * sizeof(FxVertex);
        queued_vertices_ += count;
        for (std::uint32_t i = 0; i < effect.texture_count; ++i) {
            const GpuEffectTexture& et = effect.textures[i];
            if (!ensureTexture(et.texture, &draw.fx_texture[i], err)) return false;
            draw.fx_sampler[i] = samplerFor(et.texture.sampler, err);
            if (draw.fx_sampler[i] == nullptr) return false;
        }
        draw.fx_texture_count = effect.texture_count;
        draw.batch_tag = gpuRasterBatchTag();
        // ★ Phase 0：与 `rasterQueue` 同一口径（prof 开才取时）。
        if (renderProfEnabled()) draw.enqueue_ns = profNowNs();
        queue_.push_back(std::move(draw));
        return true;
    }

    // ★ 一次 flush = **一个** command buffer，内部按段 `[copy 上传][render 画]` 交替，最后只 Submit 一次。
    //   · 队列为空且没有待上传内容 ⇒ 零成本 true（⛔ 不提交空 command buffer）；
    //   · depth 只在**本次 flush 的第一个 render pass** 清（一帧一次；分段后第二段起必须 LOAD，
    //     ⛔ 不能每段都清 —— 那会把前面已画进去的颜色/深度一起丢掉）；
    //   · 所有段的上传合到**一个** transfer buffer，每块各自 512 对齐 offset、**只写一次**
    //     ⇒ 同一 command buffer 内不会覆盖仍在途的数据（SDL 在提交之后才执行 upload）。
    bool rasterFlush(std::string* err) override {
        // ★ Phase 0 计时（`LIFT_RENDER_PROF`）：整段每格都是**累加**；`prof == false` 时下面每个
        //   计时点都在构造函数里短路（不取时）。`flushes` 在**函数入口**加 —— 口径是"调用次数
        //   （含空队列早退）"，所以下面那几处 `return true/false` 也计。
        const bool prof = renderProfEnabled();
        if (prof) ++g_timings.flushes;
        // `tail_prep_ns` 估计的输入：drain 开始时刻 + 本 flush 的 prep 增量（用全局前后差算）。
        const std::uint64_t prof_drain_start_ns = prof ? profNowNs() : 0;
        const std::uint64_t prof_prep_before_ns = prof ? g_timings.prep_ns : 0;
        std::uint64_t prof_total_verts = 0;
        std::uint64_t prof_tail_verts = 0;
        const bool has_uploads = hasPendingUploads();
        const bool had_draws = !queue_.empty();
        // ★ 早退必须含**待执行的 color clear**（`REQ-01M7W2FR9EJEMG2QDMZNG6N7WV`）：清-only 的 flush
        //   队列是空的，而它必须**真的提交一次**（`LOADOP_CLEAR` 只能由 render pass 落地）。
        //   漏了这一项 ⇒ arm 永远消费不掉 ⇒ 下一次 `rasterSyncToGuest` 先 flush（空转）再下载**旧内容**
        //   （"清色丢了而判据照绿"）。守卫：真后端 `gpu-raster` 的 clear-only 断言。
        if (!had_draws && !has_uploads && !need_color_clear_) return true;
        // ★ target 检查也要覆盖 clear-only：`had_draws == false` 但 arm 在 ⇒ 下面一样会
        //   `SDL_BeginGPURenderPass(cmd, &color, 1, &depth)` ⇒ 空 target 会当场炸（⛔ 不静默跳过）。
        if ((had_draws || need_color_clear_) && (target_ == nullptr || depth_ == nullptr)) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        // 统一按"段序 = 编码序"遍历所有待上传块
        auto for_each_upload = [&](auto&& fn) {
            for (Segment& s : segments_) {
                for (PendingUpload& u : s.uploads) fn(u);
            }
        };

        // ---- 1) 待上传纹理：所有段的所有块合到**一个** transfer buffer ----
        std::size_t texture_bytes = 0;
        for_each_upload([&](PendingUpload& u) {
            texture_bytes = (texture_bytes + 511u) & ~static_cast<std::size_t>(511u);
            texture_bytes += u.size;
        });
        if (texture_bytes > 0xFFFFFFFFull) {
            if (err) *err = "SDL_GPU：一帧待上传的纹理字节数超过 4 GiB";
            return false;
        }
        SDL_GPUTransferBuffer* tex_tb = nullptr;
        SDL_GPUTransferBuffer* vtx_tb = nullptr;
        auto release_tbs = [&]() {
            if (tex_tb != nullptr) SDL_ReleaseGPUTransferBuffer(device_, tex_tb);
            if (vtx_tb != nullptr) SDL_ReleaseGPUTransferBuffer(device_, vtx_tb);
            tex_tb = nullptr;
            vtx_tb = nullptr;
        };
        if (texture_bytes > 0) {
            SDL_GPUTransferBufferCreateInfo ti{};
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            ti.size = static_cast<Uint32>(texture_bytes);
            {
                GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
                tex_tb = SDL_CreateGPUTransferBuffer(device_, &ti);
            }
            if (tex_tb == nullptr) {
                if (err) *err = std::string("SDL_CreateGPUTransferBuffer(textures) 失败：") + SDL_GetError();
                return false;  // 队列/段保留：下次还能重试
            }
            std::uint8_t* mapped = nullptr;
            {
                GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
                mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, tex_tb, false));
            }
            if (mapped == nullptr) {
                release_tbs();
                if (err) *err = "SDL_MapGPUTransferBuffer(textures) 失败";
                return false;
            }
            {
                // ★ prep 的**第一段**：staging_ → transfer buffer 的纹理 memcpy（只算这段，不含
                //   create / map / unmap（那些进 `tb_wait_ns`））。
                GpuProfSpan prep_span(prof, &g_timings.prep_ns);
                std::size_t cursor = 0;
                for_each_upload([&](PendingUpload& u) {
                    cursor = (cursor + 511u) & ~static_cast<std::size_t>(511u);
                    u.transfer_offset = static_cast<std::uint32_t>(cursor);
                    std::memcpy(mapped + cursor, staging_.data() + u.staging_offset, u.size);
                    cursor += u.size;
                });
            }
            {
                GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
                SDL_UnmapGPUTransferBuffer(device_, tex_tb);
            }
        }

        // ---- 2) 所有顶点合到**一个** transfer buffer（在第一个 copy pass 里上传）----
        const std::size_t vertex_bytes = queued_vertex_bytes_;
        if (vertex_bytes > 0) {
            SDL_GPUTransferBufferCreateInfo ti{};
            ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            ti.size = static_cast<Uint32>(vertex_bytes);
            {
                GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
                vtx_tb = SDL_CreateGPUTransferBuffer(device_, &ti);
            }
            if (vtx_tb == nullptr) {
                release_tbs();
                if (err) *err = std::string("SDL_CreateGPUTransferBuffer(vertices) 失败：") + SDL_GetError();
                return false;
            }
            std::uint8_t* mapped = nullptr;
            {
                GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
                mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device_, vtx_tb, false));
            }
            if (mapped == nullptr) {
                release_tbs();
                if (err) *err = "SDL_MapGPUTransferBuffer(vertices) 失败";
                return false;
            }
            if (prof) {
                // `tail_prep_ns` 估计的输入（**在 prep 计时之外**算，不把它算进 prep）：本 flush
                // 的总顶点数 + "drain 前 1 ms 内才入队"的 draw 的顶点数。
                for (const QueuedDraw& d : queue_) {
                    prof_total_verts += d.vertices.size();
                    // ★ 入队时刻距本次 drain 的起点 < 1 ms。`enqueue_ns == 0` = 关档入队（不会出现在
                    //   prof 臂）⇒ 不计入。
                    if (d.enqueue_ns != 0 && prof_drain_start_ns >= d.enqueue_ns &&
                        prof_drain_start_ns - d.enqueue_ns < 1000000ull) {
                        prof_tail_verts += d.vertices.size();
                    }
                }
            }
            // ★ prep 的**第二段**：顶点屏幕→NDC 的逐顶点换算 + 写进已映射的 transfer buffer。
            //   （create / map / unmap 不在这一格里 —— 它们在 `tb_wait_ns`。）
            const std::uint64_t prof_vertex_prep_start_ns = prof ? profNowNs() : 0;
            for (const QueuedDraw& d : queue_) {
                // ★ 屏幕空间 → NDC 必须用**这一批的视口矩形**换算（与下面 render pass 的
                //   `SDL_SetGPUViewport`（NDC→窗口）互逆）。⛔ 不能用 target 尺寸：
                //   那只在 `viewport == target` 时才是它的逆，否则视口被施加**两次** ——
                //   非全幅视口下几何整体缩放/偏移（真 D3D9 的分屏 / RT 子矩形 / letterbox 很常见）。
                //   视口宽高为 0（未设 / 夹具）⇒ 回落整幅 target（等价于"没有视口"）。
                const float vp_x = static_cast<float>(d.state.viewport_x);
                const float vp_y = static_cast<float>(d.state.viewport_y);
                const float vp_w = d.state.viewport_w > 0 ? static_cast<float>(d.state.viewport_w)
                                                          : static_cast<float>(width_);
                const float vp_h = d.state.viewport_h > 0 ? static_cast<float>(d.state.viewport_h)
                                                          : static_cast<float>(height_);
                if (d.effect) {
                    auto* dst = reinterpret_cast<FxVertex*>(mapped + d.vertex_byte_offset);
                    const bool have_uv1 = d.fx_uv1.size() == d.vertices.size() * 2u;
                    for (std::size_t vi = 0; vi < d.vertices.size(); ++vi) {
                        const GpuRasterVertex& v = d.vertices[vi];
                        // ★ D3D9 像素中心约定：**只经这一个换算**（见文件上方的 `kD3d9PixelCenterBias`）。
                        dst->x = d3d9ScreenToNdcX(v.x, vp_x, vp_w);
                        dst->y = d3d9ScreenToNdcY(v.y, vp_y, vp_h);
                        dst->z = v.z;
                        dst->r = v.r;
                        dst->g = v.g;
                        dst->b = v.b;
                        dst->a = v.a;
                        dst->u0 = v.u;
                        dst->v0 = v.v;
                        // ★ 第二套 UV 缺了不猜：入队时已经查过（`fx_uv1.size()` 必须 = 2×顶点数），
                        //   这里只是把值搬过去；缺失 ⇒ 0（不会发生，入队处拒绝）。
                        dst->u1 = have_uv1 ? d.fx_uv1[vi * 2u] : 0.0f;
                        dst->v1 = have_uv1 ? d.fx_uv1[vi * 2u + 1u] : 0.0f;
                        // ★ 逐顶点 `1/w`（透视校正）：片元里 `uv_over_w / invw` / `color / invw`。
                        dst->invw = v.invw;
                        ++dst;
                    }
                    continue;
                }
                auto* dst = reinterpret_cast<Vertex*>(mapped + d.vertex_byte_offset);
                for (const GpuRasterVertex& v : d.vertices) {
                    // ★ 同上：D3D9 像素中心约定只经 `d3d9ScreenToNdcX/Y` 这一处换算。
                    dst->x = d3d9ScreenToNdcX(v.x, vp_x, vp_w);
                    dst->y = d3d9ScreenToNdcY(v.y, vp_y, vp_h);
                    dst->z = v.z;
                    dst->r = v.r;
                    dst->g = v.g;
                    dst->b = v.b;
                    dst->a = v.a;
                    dst->u = v.u;
                    dst->v = v.v;
                    // ★ 逐顶点 `1/w`（透视校正）：片元里 `uv_over_w / invw` / `color / invw`。
                    dst->invw = v.invw;
                    ++dst;
                }
            }
            if (prof) g_timings.prep_ns += profNowNs() - prof_vertex_prep_start_ns;
            {
                GpuProfSpan tb_span(prof, &g_timings.tb_wait_ns);
                SDL_UnmapGPUTransferBuffer(device_, vtx_tb);
            }
        }
        if (prof && prof_total_verts > 0) {
            // ★ `tail_prep_ns` 是**估计**（不是逐 draw 计时）：本 flush 的 prep 增量 ×"drain 前 1 ms
            //   内才入队"的 draw 的顶点占本 flush 总顶点的比例。前提见 §1.2：只有"入队即交给 worker"
            //   才能重叠，帧尾才入队的部分重叠不了。
            const std::uint64_t prep_delta_ns = g_timings.prep_ns - prof_prep_before_ns;
            g_timings.tail_prep_ns += (prep_delta_ns * prof_tail_verts) / prof_total_verts;
        }

        // ★ M0.1：取 command buffer 是宿主调用（**同类覆盖**：D3D12 上 acquire 只是从池里取/新建、
        //   `AcquireFence` 也不等 ⇒ 3.4.18 没有阻塞合同，依据见 `.tmp/audio-token/m01-design-review.md` §5）。
        //   让出安全：`tex_tb`/`vtx_tb` 已 map/unmap 完、`staging_` 内容已拷完；`queue_`/`segments_`/
        //   `staging_` 是后端成员，按 `present.h:11` 的单线程契约只有主线程碰，feeder 的 guest 代码
        //   不经过 d3d9/present ⇒ 让出期间没有第二条流会改它们。
        //   取回后：段循环本来就在 acquire **之后**、逐段重新索引 `segments_` ⇒ 不沿用让出前的索引；
        //   `had_draws`（取回前算的派生值）继续用，理由同上（不是"重新查了表"）。
        // ★ Phase 0 `record_ns`：从取 command buffer 到 submit（含录 copy/render pass）的墙钟。
        //   `stop()` 放在 submit 之后、清理之前（清理/记账/探针不属于"录制并提交"）。
        GpuProfSpan prof_record_span(prof, &g_timings.record_ns);
        SDL_GPUCommandBuffer* cmd = nullptr;
        {   // ★ M0.1：只包 acquire 这一句；段遍历/录制全留在取回之后。
            GuestToken::YieldGuard yield(guestToken());
            cmd = SDL_AcquireGPUCommandBuffer(device_);
        }
        if (cmd == nullptr) {
            release_tbs();
            if (err) *err = std::string("SDL_AcquireGPUCommandBuffer 失败：") + SDL_GetError();
            return false;  // 队列/段保留
        }

        // ---- 3) 逐段：copy pass（本段的上传）→ render pass（本段区间的 draw）----
        bool first_render_pass = true;
        bool encoded_render_pass = false;
        for (std::size_t seg_index = 0; seg_index < segments_.size(); ++seg_index) {
            Segment& seg = segments_[seg_index];
            const std::size_t draw_end =
                (seg_index + 1 < segments_.size()) ? segments_[seg_index + 1].first_draw : queue_.size();
            const bool seg_has_draws = seg.first_draw < draw_end;
            const bool first_copy_pass = seg_index == 0;
            if (first_copy_pass || !seg.uploads.empty()) {
                SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
                for (PendingUpload& u : seg.uploads) {
                    SDL_GPUTextureTransferInfo src{};
                    src.transfer_buffer = tex_tb;
                    src.offset = u.transfer_offset;
                    // 0 = 由 SDL 按 dst 区域的 w/h 推"紧密排列"（见上面 ⑥ 的注释）。
                    src.pixels_per_row = 0;
                    src.rows_per_layer = 0;
                    SDL_GPUTextureRegion dst{};
                    dst.texture = u.texture;
                    dst.mip_level = u.mip_level;
                    dst.x = static_cast<Uint32>(u.rect.x);
                    dst.y = static_cast<Uint32>(u.rect.y);
                    dst.w = static_cast<Uint32>(u.rect.w);
                    dst.h = static_cast<Uint32>(u.rect.h);
                    dst.d = 1;
                    SDL_UploadToGPUTexture(copy, &src, &dst, /*cycle=*/u.cycle);
                }
                if (first_copy_pass && vertex_bytes > 0) {
                    SDL_GPUTransferBufferLocation src{};
                    src.transfer_buffer = vtx_tb;
                    src.offset = 0;
                    SDL_GPUBufferRegion dst{};
                    dst.buffer = vertex_buffer_;
                    dst.offset = 0;
                    dst.size = static_cast<Uint32>(vertex_bytes);
                    SDL_UploadToGPUBuffer(copy, &src, &dst, true);
                }
                SDL_EndGPUCopyPass(copy);
            }
            // ★ 全幅 color clear（`REQ-01M7W2FR9EJEMG2QDMZNG6N7WV`）：**本 flush 的第一个 render pass**。
            //   清-only（这一段没有 draw）也必须编一个 pass 出来 —— 否则 arm 永远消费不掉，下一次
            //   `rasterSyncToGuest` 会先 flush（空转）再下载**旧内容**。⛔ 第二段起必须 LOAD
            //   （否则把前面画进去的颜色/深度一起清掉）。
            const bool color_clear_here = need_color_clear_ && first_render_pass;
            if (!seg_has_draws && !color_clear_here) continue;
            if (gpuTraceEnabled()) {
                std::fprintf(stderr,
                             "[gpu-pass] seg=%zu/%zu draws=%zu..%zu first=%d need_clear=%d load=%d z=%g "
                             "color_clear=%d color_load=%d queue=%zu\n",
                             seg_index, segments_.size(), seg.first_draw, draw_end, first_render_pass ? 1 : 0,
                             need_depth_clear_ ? 1 : 0,
                             static_cast<int>((need_depth_clear_ && first_render_pass) ? SDL_GPU_LOADOP_CLEAR
                                                                                        : SDL_GPU_LOADOP_LOAD),
                             static_cast<double>(need_depth_clear_ ? need_depth_clear_z_ : 1.0f),
                             color_clear_here ? 1 : 0,
                             static_cast<int>(color_clear_here ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD),
                             queue_.size());
            }
            // render pass：color 默认 LOAD（第二段起必须保留前面画的内容）
            SDL_GPUColorTargetInfo color{};
            color.texture = target_;
            color.load_op = SDL_GPU_LOADOP_LOAD;
            color.store_op = SDL_GPU_STOREOP_STORE;
            if (color_clear_here) {
                if (color_clear_target_ != nullptr && color_clear_target_ != target_base_) {
                    // 防御：arm 绑的是另一块 target（三条丢弃路径本该挡住这种情形）⇒ ⛔ 不清，
                    // 而且必须**丢掉**这个 arm（它的身份已经回不来）+ 出声（⛔ 不静默多清一份）。
                    need_color_clear_ = false;
                    color_clear_target_ = nullptr;
                    if (!color_clear_drop_warned_) {
                        color_clear_drop_warned_ = true;
                        std::fprintf(stderr,
                                     "[gpu-color] dropped arm at rasterFlush（arm 的 target 身份 != 当前"
                                     "镜像 ⇒ 不清）\n");
                    }
                } else {
                    color.load_op = SDL_GPU_LOADOP_CLEAR;
                    // ★ 清值 = 调用方给的 BGRA8 4 字节，逐位（与 `ddraw::storePixel` 写进 guest 的
                    //   字节序相同）：byte0=B / byte1=G / byte2=R / byte3=A。
                    //   ⇒ `SDL_FColor` 是 **r,g,b,a**（`SDL_pixels.h`）⇒ 通道**反着**取。
                    //   ⛔ 不要从 `D3DCOLOR` 直接猜通道顺序：这里 R/B 一换只差"清成另一个颜色"，
                    //   图形判据（"非背景像素数"）照样绿 —— 只有真后端的清值逐位断言能抓。
                    color.clear_color = SDL_FColor{
                        static_cast<float>((color_clear_bgra_ >> 16) & 0xFFu) / 255.0f,
                        static_cast<float>((color_clear_bgra_ >> 8) & 0xFFu) / 255.0f,
                        static_cast<float>(color_clear_bgra_ & 0xFFu) / 255.0f,
                        static_cast<float>((color_clear_bgra_ >> 24) & 0xFFu) / 255.0f};
                }
            }
            // ★ depth：**一帧只清一次**（本 flush 的第一个 render pass）。分段后第二段必须 LOAD，
            //   ⛔ 每段都 CLEAR 会把先画进去的深度清掉（后画的内容就会被错误接受）。
            SDL_GPUDepthStencilTargetInfo depth{};
            depth.texture = depth_;
            // ★ 清值 = **guest 给的那个 z**（`REQ-01M6RMVJTTM8PDNXB39TVJ40WN`）：`d3d9::clear` 把
            //   `Clear(...,D3DCLEAR_ZBUFFER, ..., z, ...)` 的 z 一路带到这里。⛔ 不许写死 1.0 ——
            //   那样 guest 清 0.25 时 GPU 从 1.0 起步，后续 `z_enable` 批按错的初值判深度。
            //   ★ 走"新建 depth 附件"那条路（`rasterPrepare`）时 `need_depth_clear_z_` 已被置回 1.0。
            //   ★ 诊断臂（`LIFT_GPU_DEPTH_CLEAR=frame`）没有 z 可带 ⇒ 用 D3D9 的初值 1.0。
            depth.clear_depth = need_depth_clear_ ? need_depth_clear_z_ : 1.0f;
            // ★ 诊断（`LIFT_GPU_DEPTH_CLEAR=frame`）：把"每个 flush 的第一段"当成需要清 —— 用来
            //   **验证**"深度附件自创建后没再清过"这条根因（`LIFT_GPU_FF_TEX` 的 `[gpu-depth]` 显示
            //   `arm=clear` 一次都没有）。语义上它就是"每帧清一次深度"，⛔ 缺省关闭、不是修复。
            depth.load_op = ((need_depth_clear_ || depthClearEveryFlush()) && first_render_pass)
                                ? SDL_GPU_LOADOP_CLEAR
                                : SDL_GPU_LOADOP_LOAD;
            depth.store_op = SDL_GPU_STOREOP_STORE;
            depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
            depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
            SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &color, 1, &depth);
            for (std::size_t i = seg.first_draw; i < draw_end; ++i) {
                const QueuedDraw& d = queue_[i];
                SDL_BindGPUGraphicsPipeline(pass, d.pipeline);
                SDL_GPUViewport vp{};
                vp.x = static_cast<float>(d.state.viewport_x);
                vp.y = static_cast<float>(d.state.viewport_y);
                vp.w = static_cast<float>(d.state.viewport_w);
                vp.h = static_cast<float>(d.state.viewport_h);
                vp.min_depth = 0.0f;
                vp.max_depth = 1.0f;
                SDL_SetGPUViewport(pass, &vp);
                SDL_Rect scissor{d.state.scissor_x0, d.state.scissor_y0, d.state.scissor_x1 - d.state.scissor_x0,
                                 d.state.scissor_y1 - d.state.scissor_y0};
                if (!d.state.scissor_enabled ||
                    (d.state.scissor_x0 == 0 && d.state.scissor_y0 == 0 && d.state.scissor_x1 == width_ &&
                     d.state.scissor_y1 == height_)) {
                    scissor = SDL_Rect{0, 0, width_, height_};
                }
                SDL_SetGPUScissor(pass, &scissor);
                SDL_GPUBufferBinding binding{vertex_buffer_,
                                             d.vertex_offset * static_cast<Uint32>(sizeof(Vertex))};
                SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
                if (d.effect) {
                    // ★ effect draw：顶点缓冲按**字节**偏移（stride = FxVertex）+ 两张纹理/采样器
                    //   + 一次 uniform push（常量表；`SDL_PushGPU*UniformData` 的契约是"后续 draw 用
                    //   这份数据" ⇒ 逐 draw 推是合法的，⛔ 不要每帧只推一次）。
                    SDL_GPUBufferBinding effect_binding{vertex_buffer_, d.vertex_byte_offset};
                    SDL_BindGPUVertexBuffers(pass, 0, &effect_binding, 1);
                    SDL_GPUTextureSamplerBinding fx_tsb[kGpuEffectMaxTextures]{};
                    for (std::uint32_t ti = 0; ti < d.fx_texture_count && ti < kGpuEffectMaxTextures; ++ti) {
                        fx_tsb[ti].texture = d.fx_texture[ti];
                        fx_tsb[ti].sampler = d.fx_sampler[ti];
                    }
                    SDL_BindGPUFragmentSamplers(pass, 0, fx_tsb, d.fx_texture_count);
                    SDL_PushGPUFragmentUniformData(cmd, 0, d.fx.constants,
                                                   static_cast<Uint32>(sizeof(float) * kGpuEffectMaxConstants));
                    SDL_DrawGPUPrimitives(pass, static_cast<Uint32>(d.vertices.size()), 1, 0, 0);
                    continue;
                }
                if (d.textured) {
                    SDL_GPUTextureSamplerBinding tsb{d.texture, d.sampler};
                    SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
                }
                SDL_DrawGPUPrimitives(pass, static_cast<Uint32>(d.vertices.size()), 1, 0, 0);
            }
            SDL_EndGPURenderPass(pass);
            if (color_clear_here) {
                // ★ 一次 arm 只清一次：**在这里**消费（⛔ 别挪到 flush 末尾 —— 第二段起必须 LOAD，
                //   留着 arm 到末尾没有语义上的第二个消费点）。
                need_color_clear_ = false;
                color_clear_target_ = nullptr;
            }
            first_render_pass = false;
            encoded_render_pass = true;
        }
        // ★ M0.1：flush 的绘制提交 = 宿主调用（**同类覆盖**：本句不带 swapchain，3.4.18 没有阻塞合同；
        //   依据见 `.tmp/audio-token/m01-design-review.md` §5）。
        //   让出安全：手上只有局部 `cmd`；清理段（`release_tbs` → 记账 → 探针 → 清队列）不保留跨 yield 的
        //   迭代器 —— 它重新对 `queue_`/`textures_` 做 range-for、其余经成员，而这些后端成员只有主线程碰
        //   （`present.h:11`；feeder 的 guest 代码不经过 d3d9/present）。
        //   取回后：只判返回值/记账/清理；`had_draws`（取回前算的派生值，提交后仍在用）继续用，理由同上。
        bool submitted = false;
        {   // ★ M0.1：只包 submit 这一句 —— 清理/记账/探针全部留在取回之后。
            GuestToken::YieldGuard yield(guestToken());
            submitted = SDL_SubmitGPUCommandBuffer(cmd);
        }
        prof_record_span.stop();
        if (!submitted) {
            release_tbs();
            if (err) *err = std::string("SDL_SubmitGPUCommandBuffer 失败：") + SDL_GetError();
            return false;  // 队列/段保留（没提交成功 ⇒ 下次还能重试，⛔ 不静默丢像素）
        }
        release_tbs();
        ++g_stats.submits;
        ++g_stats.submits_flush;
        // ★ 覆盖账本（`REQ-01M73PZN6R3AC3RCQ8WZEA0Y0M`）：**提交成功之后**才算是"真的录进了
        //   render pass"（提交失败的路径上面已经 `return false` 且保留队列）⇒ 这里逐条回报批号。
        //   ⛔ 不要放到 `rasterQueue` 里：那正是"入队当已覆盖"的原缺陷。
        for (const QueuedDraw& d : queue_) {
            if (d.batch_tag != 0) gpuLedgerNoteRecordedDraw(d.batch_tag);
        }

        // ---- 3b) 诊断探针（`LIFT_GPU_FF_TEX=1`）：**提交成功之后**把 level 0 读回来，与
        //   `rasterQueue` 里存下的 guest 同一 texel 对打。⛔ 只读：不改状态、不计入 `g_stats`、
        //   失败只打一行（⛔ 不许因此改 draw 的成败）。`probe.armed` 默认 false ⇒ 常态零成本。
        bool ff_probe_ran = false;
        for (const QueuedDraw& d : queue_) {
            if (!d.probe.armed || d.texture == nullptr) continue;
            ff_probe_ran = true;
            const int pw = static_cast<int>(d.probe.width);
            const int ph = static_cast<int>(d.probe.height);
            std::vector<std::uint8_t> level0;
            if (!downloadTextureLevel0(d.texture, pw, ph, &level0)) {
                std::fprintf(stderr, "[gpu-ff-tex] round=%zu texserial=%u texel=(%d,%d) download=FAILED\n",
                             d.probe.round, d.probe.serial, d.probe.x, d.probe.y);
                continue;
            }
            const std::size_t off = (static_cast<std::size_t>(d.probe.y) * static_cast<std::size_t>(pw) +
                                     static_cast<std::size_t>(d.probe.x)) * 4u;
            const std::uint8_t* g = level0.data() + off;
            std::size_t nonzero = 0;
            std::size_t alpha_nonzero = 0;
            for (std::size_t i = 0; i + 3u < level0.size(); i += 4u) {
                if ((level0[i] | level0[i + 1] | level0[i + 2] | level0[i + 3]) != 0u) ++nonzero;
                if (level0[i + 3u] != 0u) ++alpha_nonzero;
            }
            // 整幅内容对打：GPU 下载的 level 0（行距 = w*4）vs 入队时 guest 的整幅哈希。
            const std::uint64_t gpu_hash = hashPixels(level0.data(), static_cast<std::uint32_t>(pw) * 4u, pw, ph);
            const std::uint8_t* q = d.probe.guest;  // guest 原始字节序 = B,G,R,X/A
            std::fprintf(
                stderr,
                "[gpu-ff-tex] round=%zu texserial=%u texel=(%d,%d) guest=(R%u,G%u,B%u,A%u)[B%u G%u R%u X%u] "
                "gpu=(R%u,G%u,B%u,A%u) same=%d hash_same=%d gpu_nonzero=%zu alpha_nonzero=%zu n=%zu "
                "amask=%d gen=%u rec=%u up=%u tex=%dx%d\n",
                d.probe.round, d.probe.serial, d.probe.x, d.probe.y, q[2], q[1], q[0],
                d.probe.has_alpha ? q[3] : static_cast<std::uint8_t>(255), q[0], q[1], q[2], q[3], g[2], g[1],
                g[0], g[3], gpuFfTexProbeSameTexel(q, g, d.probe.has_alpha) ? 1 : 0,
                gpu_hash == d.probe.guest_hash ? 1 : 0, nonzero, alpha_nonzero, level0.size() / 4u,
                d.probe.has_alpha ? 1 : 0, d.probe.generation, d.probe.recorded, d.probe.upload_blocks, pw, ph);
        }
        if (ff_probe_ran) {
            // 这一轮的纹理键作废 ⇒ 下一轮（下一帧）按同样的门控再采一次（最多 `kFfProbeRounds` 轮）。
            ++ff_probe_round_;
            ff_probe_keys_.clear();
        }

        // ---- 4) 记账：上传已落盘、段与队列清空、depth 已经清过 ----
        for (auto& kv : textures_) kv.second.pending = false;
        segments_.assign(1, Segment{});
        staging_used_ = 0;  // 已全部落进 transfer buffer ⇒ arena 还给下一帧（容量留着）
        queue_.clear();
        queued_vertices_ = 0;
        queued_vertex_bytes_ = 0;
        // ★ 只有本次 flush **真的录过 render pass** 才算"深度已经清过"：只录 copy pass 的 flush
        //   （上传批次没配成 draw 的失败边）不许把 pending 的深度清吃掉。
        if (encoded_render_pass) need_depth_clear_ = false;
        if (had_draws) dirty_ = true;
        evictTextures();
        return true;
    }

    // ★ 语义 = 「镜像/纹理缓存 != guest」：队列非空 **或** 已提交但尚未读回 **或** 还有已入队
    //   但没提交的纹理上传。缺了最后一项，屏障会漏判（已录未提交的上传被当成已落地）。
    //   ★ Phase B 起还有"**待执行的 color clear**"这一项 —— 它由 `rasterRequestColorClear` 里的
    //   `dirty_ = true` 覆盖（arm 那一刻 target 就已经 != guest）⇒ 这里不用再加一项。
    bool rasterDirty() const override { return dirty_ || !queue_.empty() || hasPendingUploads(); }
    const void* rasterTargetBase() const override { return target_base_; }
    std::size_t rasterQueuedDraws() const override { return queue_.size(); }
    // 有没有"已入队但还没提交"的纹理上传（段里的 uploads）。
    bool hasPendingUploads() const {
        for (const Segment& s : segments_) {
            if (!s.uploads.empty()) return true;
        }
        return false;
    }

    void rasterRequestDepthClear(float z) override {
        // ★ 交付契约（与 `gpu_raster.h` 的同名注释同口径）：一次 arm ⇒ **下一次真的录到 render pass
        //   的 flush** 的第一个 render pass 用 `LOADOP_CLEAR` 清成 **z**（逐位，⛔ 不写死 1.0；见
        //   `REQ-01M6RMVJTTM8PDNXB39TVJ40WN`）；多次 arm 合并成一次；不绑 target 身份。
        //   ★ z 的接受域由**调用方**保证（`d3d9::clear` 在 arm 之前拒绝 [0,1] 之外的值 + 记账）
        //     ⇒ 这里收到的 z 一定在域内，后端只负责原样交给 `clear_depth`。
        //   ★ 调用方必须**先 flush 队列再 arm**（`REQ-01M73XEB594ZY8TA76S0EX4512` 已修）；
        //     `queue=0` 是本契约的可观测判据 ⇒ 打进诊断行。
        //   ★ 诊断（`LIFT_GPU_FF_TEX` 或 `LIFT_GPU_DEPTH_TRACE`）：`seq` = 到目前为止入队的带批号
        //   draw 数 ⇒ 能判 arm 落在哪两批之间。
        if (gpuTraceEnabled()) {
            std::fprintf(stderr, "[gpu-depth] arm=clear seq=%llu queue=%zu z=%g\n",
                         static_cast<unsigned long long>(g_ff_tag_seq), queue_.size(),
                         static_cast<double>(z));
        }
        need_depth_clear_ = true;
        need_depth_clear_z_ = z;
    }

    // ★ 全幅 color clear（`REQ-01M7W2FR9EJEMG2QDMZNG6N7WV`）：交付契约见 `gpu_raster.h` 的同名注释。
    //   与深度版的三个差别落在**这三行**上（⛔ 不要照抄深度版）：
    //     · `color_clear_target_` = 绑身份（换 target 由 `rasterPrepare` 丢弃）；
    //     · 清值每次覆盖（后者胜出）；
    //     · **`dirty_ = true`** —— 本单最承重的一行。arm 之后 target 就"可能 != guest"，
    //       clear-only 的 flush（`if (had_draws) dirty_ = true` 不执行）之后也必须继续脏，
    //       否则 `!rasterDirty()` 的三条路径把**旧 guest** 上传回去盖掉清色（静默），
    //       并且所有诊断点（dump / freeze / frameStats）读到旧帧。
    void rasterRequestColorClear(std::uint32_t bgra8_pixel) override {
        if (gpuTraceEnabled()) {
            std::fprintf(stderr, "[gpu-color] arm=clear seq=%llu queue=%zu pixel=0x%08X target=%p\n",
                         static_cast<unsigned long long>(g_ff_tag_seq), queue_.size(), bgra8_pixel,
                         static_cast<const void*>(target_base_));
        }
        need_color_clear_ = true;
        color_clear_bgra_ = bgra8_pixel;
        color_clear_target_ = target_base_;
        dirty_ = true;
    }

    void rasterDiscardTarget() override {
        // ★ 设备销毁前调用：队列与镜像都指向即将释放的 guest 像素 ⇒ 丢掉，⛔ 不回读。
        queue_.clear();
        queued_vertices_ = 0;
        queued_vertex_bytes_ = 0;
        segments_.assign(1, Segment{});
        staging_used_ = 0;
        staging_.clear();
        staging_.shrink_to_fit();
        for (auto& kv : textures_) {
            // 内容没上传过 ⇒ 缓存里的版本作废（下次按内容哈希重传 / 整幅上传）
            kv.second.pending = false;
            kv.second.hash = 0;
            kv.second.recorded_generation = 0;
        }
        destroyTargets();
        width_ = 0;
        height_ = 0;
        alpha_ = false;
        target_base_ = nullptr;
        target_pitch_ = 0;
        target_format_ = SurfaceFormat{};
        need_depth_clear_ = true;
        need_depth_clear_z_ = 1.0f;  // 重建的 depth 内容未定义 ⇒ 回到 D3D9 的初值 1.0
        // ★ 待执行的 color clear 一起丢：设备/目标都要销毁，没人会再读它（⛔ 别留给下一个 target）。
        need_color_clear_ = false;
        color_clear_target_ = nullptr;
        dirty_ = false;
        target_current_ = false;
    }

    GpuDirectPresenter* directPresenter() override { return device_ != nullptr ? this : nullptr; }

    // -----------------------------------------------------------------------------------
    // GPU 直出：窗口 swapchain（`--present window` 时由 SdlWindow 在创建窗口之后调用 attach）
    // -----------------------------------------------------------------------------------
    bool directAttachWindow(void* sdl_window, bool vsync, std::string* err) override {
        if (device_ == nullptr) {
            if (err) *err = "SDL_GPU device 未建";
            return false;
        }
        if (sdl_window == nullptr) {
            if (err) *err = "窗口指针为空";
            return false;
        }
        if (claimed_ && window_ == sdl_window) return true;
        directDetachWindow();
        window_ = static_cast<SDL_Window*>(sdl_window);
        // ★ 这是"直出到底有没有成立"的唯一判据：claim 成功才算。失败就如实交出 SDL 错误串，
        //   调用方回退 SDL_Renderer 上传路径（⛔ 不假装直出）。
        if (!SDL_ClaimWindowForGPUDevice(device_, window_)) {
            if (err) *err = std::string("SDL_ClaimWindowForGPUDevice 失败：") + SDL_GetError();
            window_ = nullptr;
            return false;
        }
        claimed_ = true;
        const SDL_GPUTextureFormat fmt = SDL_GetGPUSwapchainTextureFormat(device_, window_);
        if (fmt != SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM && fmt != SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM) {
            if (err) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "swapchain 格式 %d 不是 8 位 UNORM（无法从 BGRA8 target blit）",
                              static_cast<int>(fmt));
                *err = buf;
            }
            directDetachWindow();
            return false;
        }
        swapchain_format_ = fmt;
        // present mode：vsync=1 用 VSYNC；vsync=0 优先 IMMEDIATE，不支持再退 MAILBOX / VSYNC（并打印实际值）。
        SDL_GPUPresentMode want = vsync ? SDL_GPU_PRESENTMODE_VSYNC : SDL_GPU_PRESENTMODE_IMMEDIATE;
        if (!SDL_WindowSupportsGPUPresentMode(device_, window_, want)) {
            std::fprintf(stderr, "[present] GPU 直出：%s 不受支持 ⇒ ",
                         vsync ? "VSYNC" : "IMMEDIATE");
            if (!vsync && SDL_WindowSupportsGPUPresentMode(device_, window_, SDL_GPU_PRESENTMODE_MAILBOX)) {
                want = SDL_GPU_PRESENTMODE_MAILBOX;
                std::fprintf(stderr, "退到 MAILBOX\n");
            } else {
                want = SDL_GPU_PRESENTMODE_VSYNC;
                std::fprintf(stderr, "退到 VSYNC\n");
            }
        }
        if (!SDL_SetGPUSwapchainParameters(device_, window_, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, want)) {
            // SDR+VSYNC 是规范里"永远支持"的组合；连它也失败 ⇒ 这块窗口不能直出。
            if (err) *err = std::string("SDL_SetGPUSwapchainParameters 失败：") + SDL_GetError();
            directDetachWindow();
            return false;
        }
        present_mode_ = want;
        switch (want) {
            case SDL_GPU_PRESENTMODE_IMMEDIATE: present_mode_name_ = "immediate"; break;
            case SDL_GPU_PRESENTMODE_MAILBOX: present_mode_name_ = "mailbox"; break;
            case SDL_GPU_PRESENTMODE_VSYNC:
            default: present_mode_name_ = "vsync"; break;
        }
        return true;
    }

    void directDetachWindow() override {
        releaseOverlayTexture();
        if (claimed_ && device_ != nullptr && window_ != nullptr) SDL_ReleaseWindowFromGPUDevice(device_, window_);
        claimed_ = false;
        window_ = nullptr;
        swapchain_format_ = SDL_GPU_TEXTUREFORMAT_INVALID;
    }

    bool directActive() const override {
        return device_ != nullptr && claimed_ && window_ != nullptr &&
               swapchain_format_ != SDL_GPU_TEXTUREFORMAT_INVALID;
    }
    const char* directDriverName() const override {
        const char* drv = device_ != nullptr ? SDL_GetGPUDeviceDriver(device_) : nullptr;
        return drv != nullptr ? drv : "(unknown)";
    }
    const char* directPresentMode() const override { return present_mode_name_; }

    bool directUploadGuest(const SurfaceFormat& format, const std::uint8_t* pixels, std::uint32_t pitch, int width,
                           int height, std::string* err) override {
        if (pixels == nullptr) {
            if (err) *err = "guest 后缓冲指针为空";
            return false;
        }
        // ★ target 固定是 BGRA8（GPU 光栅化只认 32bpp）。guest 后缓冲是 16bpp / 非 BGRA8 的
        //   32bpp 时，按**同一份掩码语义**（pixel_format）转成 BGRA8 再上传 —— ⛔ 不让"直出"
        //   在这种后缓冲上退化成"窗口停在上一帧"。常规 32bpp 后缓冲走 verbatim 快路径。
        SurfaceFormat target_fmt = format;
        const bool same_bgra = format.bpp == 32 && format.rmask == 0x00FF0000u && format.gmask == 0x0000FF00u &&
                               format.bmask == 0x000000FFu;
        if (!same_bgra) {
            target_fmt = SurfaceFormat{};
            target_fmt.bpp = 32;
            target_fmt.rmask = 0x00FF0000u;
            target_fmt.gmask = 0x0000FF00u;
            target_fmt.bmask = 0x000000FFu;
            target_fmt.amask = 0u;
        }
        // ★ 上传前先 flush：队列里未提交的 draw 不属于这块 guest 像素（guest 是权威）⇒
        //   先把它们落到它们自己的 target，再整块覆盖；⛔ 不让未提交的 draw 悬在队列里。
        if (!rasterFlush(err)) return false;
        if (!rasterPrepare(target_fmt, width, height, err, pixels)) return false;
        if (same_bgra) {
            if (!uploadGuest(pixels, pitch, width, height, err)) return false;
        } else {
            std::vector<std::uint8_t> bgra(static_cast<std::size_t>(width) * 4u * static_cast<std::size_t>(height));
            const unsigned bpp = format.bytesPerPixel();
            for (int y = 0; y < height; ++y) {
                const std::uint8_t* row = pixels + static_cast<std::size_t>(y) * pitch;
                std::uint8_t* out = bgra.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4u;
                for (int x = 0; x < width; ++x) {
                    const std::uint32_t raw =
                        pixel_format::loadPixel(row + static_cast<std::size_t>(x) * bpp, bpp);
                    out[x * 4 + 0] = static_cast<std::uint8_t>(pixel_format::expandChannel(raw, format.bmask));
                    out[x * 4 + 1] = static_cast<std::uint8_t>(pixel_format::expandChannel(raw, format.gmask));
                    out[x * 4 + 2] = static_cast<std::uint8_t>(pixel_format::expandChannel(raw, format.rmask));
                    out[x * 4 + 3] = 255;
                }
            }
            if (!uploadGuest(bgra.data(), static_cast<std::uint32_t>(width) * 4u, width, height, err)) return false;
        }
        // ★ 同 rasterSyncFromGuest：整块颜色上传不等于"深度要清"。
        dirty_ = false;
        target_current_ = true;  // 上传完 target == guest
        return true;
    }

    // ★ 契约（`[present-readback]` Phase A 起**改口径**）：`current` = "**target 里有本帧最新像素**"，
    //   ⛔ 不再是"target == guest"。`d3d9::present` 在两种路径上都传 true：真正读回过（target == guest），
    //   或按 needs 谓词**只 flush 不下载**（guest 是旧的、target 才是最新）。false = 本帧没有 GPU 绘制
    //   （guest 才是权威）⇒ `submitDirect` 呈现前必须 `directUploadGuest`。
    void directSetTargetCurrent(bool current) override { target_current_ = current; }
    bool directTargetCurrent() const override { return target_current_; }

    bool directPresent(std::string* err) override {
        // ★ Phase 0（`LIFT_RENDER_PROF`）：`frames` = 本函数调用次数（含下面的每一个失败出口）。
        const bool prof = renderProfEnabled();
        if (prof) ++g_timings.frames;
        // ★ 呈现屏障：先把队列提交（正常路径 d3d9::Present 已经读过回、队列是空的，这里是零成本兜底）。
        if (!rasterFlush(err)) return false;
        if (!directActive()) {
            if (err) *err = "GPU 直出未建立（窗口没有 claim）";
            return false;
        }
        if (target_ == nullptr || width_ <= 0 || height_ <= 0) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        // ★ M0.1：取 command buffer 是宿主调用（**同类覆盖**：D3D12 的 acquire 不等；依据见
        //   `.tmp/audio-token/m01-design-review.md` §5）。让出安全：让出窗口里手上没有别的引用；
        //   **取回后照常读** `target_`/`width_`/`height_`（下面建 `SDL_GPUBlitInfo` 就用它们）——
        //   这仍然安全，因为后端成员按 `present.h:11` 的单线程契约只有主线程会动，feeder 的 guest
        //   代码不经过 d3d9/present ⇒ 让出期间没有第二条流会改它们（⛔ 不是"取回后不再读"）。
        //   取回后先判 `cmd` 非空；无容器重校验。
        SDL_GPUCommandBuffer* cmd = nullptr;
        {   // ★ M0.1：只包 acquire 这一句。
            GuestToken::YieldGuard yield(guestToken());
            cmd = SDL_AcquireGPUCommandBuffer(device_);
        }
        if (cmd == nullptr) {
            if (err) *err = std::string("SDL_AcquireGPUCommandBuffer 失败：") + SDL_GetError();
            return false;
        }
        SDL_GPUTexture* swap = nullptr;
        Uint32 sw = 0;
        Uint32 sh = 0;
        bool swap_ok = false;
        {   // ★ M0：**等 swapchain**（vsync / 呈现队列）是无界宿主等待 —— 每帧一次，
            //   是本文件里最长的一格 ⇒ 放令牌（总口径见文件顶）。
            //   让出期间只持有局部句柄 `cmd`（已取到的 command buffer）；`window_` 是设备句柄、
            //   `target_` 等成员都在取回**之后**才读 ⇒ 没有持有任何"别人会改"的容器引用。
            GuestToken::YieldGuard yield(guestToken());
            GpuProfSpan swap_span(prof, &g_timings.swap_wait_ns);
            swap_ok = SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window_, &swap, &sw, &sh);
        }
        if (!swap_ok) {
            std::string why = std::string("SDL_WaitAndAcquireGPUSwapchainTexture 失败：") + SDL_GetError();
            // ★ M0.1：swapchain 取得失败后的兜底提交 —— 与成功路径那个提交是同一句 host submit 的另一个出口
            //   （**同类覆盖**：这一帧拿不到换帧纹理，不带 swapchain 呈现）。让出安全：只持有局部 `cmd`；
            //   让出期间没有第二条流会碰设备/后端成员（`present.h:11` 的单线程契约；feeder 不经过 present）。
            //   取回后：只判成功与否，`++g_stats.*` 必须在提交**之后**；失败语义（`return false`）不变。
            bool submitted = false;
            {   // ★ M0.1：只包 submit 这一句（不包记账与 return）。
                GuestToken::YieldGuard yield(guestToken());
                // ★ Phase 0：acquire 失败出口的兜底提交也计入 `present_submit_ns`（三个出口同一口径）。
                GpuProfSpan submit_span(prof, &g_timings.present_submit_ns);
                submitted = SDL_SubmitGPUCommandBuffer(cmd);  // 不 Cancel：Cancel 与 swapchain 的状态机容易踩边界
            }
            if (submitted) {
                ++g_stats.submits;
                ++g_stats.submits_present;
            }
            if (err) *err = why;
            return false;
        }
        if (swap == nullptr || sw == 0 || sh == 0) {
            // 最小化 / 隐藏到零尺寸：这一帧没有可呈现的目标。⛔ 不算失败，也不冒充"画上去了"。
            // ★ M0.1：仍要把已取到的 command buffer 交回去 —— 这也是 host submit（本帧的"present"）。
            //   让出安全：只持有局部 `cmd`，没有容器引用；后端对象只有主线程碰（`present.h:11`）。
            //   取回后：只判成功与否再 `++g_stats.*`；`++present_skipped_` 与 `return true` 语义保持原样。
            bool submitted = false;
            {   // ★ M0.1：只包 submit 这一句。
                GuestToken::YieldGuard yield(guestToken());
                // ★ Phase 0：零尺寸出口的提交也计入 `present_submit_ns`。
                GpuProfSpan submit_span(prof, &g_timings.present_submit_ns);
                submitted = SDL_SubmitGPUCommandBuffer(cmd);
            }
            if (submitted) {
                ++g_stats.submits;
                ++g_stats.submits_present;
            }
            ++present_skipped_;
            return true;
        }
        SDL_GPUBlitInfo info{};
        info.source.texture = target_;
        info.source.w = static_cast<Uint32>(width_);
        info.source.h = static_cast<Uint32>(height_);
        info.destination.texture = swap;
        info.destination.w = static_cast<Uint32>(width_);
        info.destination.h = static_cast<Uint32>(height_);
        info.destination.x = 0;
        info.destination.y = 0;
        // ★ letterbox：窗口不一定与 target 同尺寸。整张 swapchain 先清成黑（= SDL 逻辑呈现的
        //   LETTERBOX 行为），再把目标矩形按整数像素缩放置中。
        //   ★ 放大的采样滤波器 = `--scale-filter`（缺省 **linear**）—— 与 CPU 路径
        //   `SDL_SetTextureScaleMode(...)` **同一个字段**（`ScaleSpec::filter`），⛔ 不在这里引入
        //   第二条缩放口径。真机 `AGE.EXE` 无 DPI 声明 ⇒ Windows 按 150% **平滑**放大，所以
        //   linear 才是同档；`--scale-filter nearest` 是像素党 / A/B 的**回退**档（1.5× 有锯齿）。
        //   ⛔ 这里只改"放大怎么采"，⛔ 不动 `layoutLetterbox` 的矩形算术、⛔ 不动游戏内容采样。
        //   ★ `--scale 1.0` 时源与目的同尺寸 ⇒ 两个滤波器的采样点都落在 texel 中心、逐字节同值。
        info.load_op = SDL_GPU_LOADOP_CLEAR;
        info.clear_color = SDL_FColor{0.0f, 0.0f, 0.0f, 1.0f};
        info.flip_mode = SDL_FLIP_NONE;
        info.filter = scale_filter_ == ScaleFilter::Nearest ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
        info.cycle = false;
        layoutLetterbox(static_cast<int>(sw), static_cast<int>(sh), &info.destination);
        SDL_BlitGPUTexture(cmd, &info);
        // ★ 统一合成入口（M0）：letterbox blit **之后**再 blit 一次叠层，落到 UI 层算好的
        //   **画布原点**（`overlay_dst_x_/y_`，由 `directOverlay` 传入；⛔ 不是窗口左上角，
        //   ⛔ 也不再在这里从 letterbox 的 destination 推 —— 那个是画面矩形原点，非 16:9 时
        //   与画布原点差一个居中偏移，B2/`uiCanvasOrigin` 才是唯一一份算术）。
        //   叠层保持 **1:1 窗口像素**（不随画面缩放）。
        //   `LOADOP_LOAD` 是承重墙（CLEAR 会把刚画上去的画面清掉）。
        //   ⛔ 叠层只画进 swapchain，⛔ 不碰光栅化 target（否则会经 rasterSyncToGuest 写回 guest）。
        // ★ D 单：叠层底是 `#101820CC`（alpha 204）⇒ 必须**混合**，⛔ 不能再用
        //   `SDL_BlitGPUTexture`（那是拷贝、不做混合）。这里走一条**专用混合管线**的 draw
        //   （`SRC_ALPHA / ONE_MINUS_SRC_ALPHA`），与 `directReadback` 的整数公式同值（±1 舍入）。
        //   管线 / 顶点缓冲 / sampler 懒创建；建不出来 ⇒ 一次性 stderr + 回退旧的拷贝 blit
        //   （不静默，⛔ 不是"看起来一样就不报"）。
        SDL_GPUTransferBuffer* overlay_tb = nullptr;
        if (overlay_visible_ && overlay_tex_ != nullptr) {
            overlay_dst_valid_ = true;
            std::string oerr;
            bool drawn = false;
            if (ensureOverlayGpu(&oerr)) {
                drawn = drawOverlayBlend(cmd, swap, overlay_dst_x_, overlay_dst_y_, static_cast<int>(sw),
                                         static_cast<int>(sh), &oerr, &overlay_tb);
            }
            if (!drawn) {
                if (!overlay_fallback_reported_) {
                    overlay_fallback_reported_ = true;
                    std::fprintf(stderr,
                                 "[overlay] GPU 混合绘制不可用（%s）⇒ 回退为不透明 blit（叠层底按 #101820 落地）\n",
                                 oerr.empty() ? "未知原因" : oerr.c_str());
                }
                // ★ transfer buffer 不在这里释放：它可能已经被**录进**本命令缓冲的上传段
                //   （`drawOverlayBlend` 在 copy pass 之后就把它交给调用方）⇒ 统一在 submit 之后释放。
                blitOverlay(cmd, swap, overlay_dst_x_, overlay_dst_y_, static_cast<int>(sw), static_cast<int>(sh));
            }
        } else {
            overlay_dst_valid_ = false;
        }
        // ★ M0.1：**这一次 submit 就是真的 Present** —— swapchain 纹理已在上面的
        //   `SDL_WaitAndAcquireGPUSwapchainTexture`（已让出）取得；SDL 的语义是"提交 command buffer
        //   时自动呈现"，D3D12 后端在此调 `IDXGISwapChain_Present`
        //   ⇒ 本句是本单**唯一有后端源码依据**的宿主阻塞点（其余站点是同类覆盖，见复审 §5）。
        //   让出安全：手上只有局部 `cmd`，`SDL_GPUBlitInfo` 是值拷贝；后端对象按 `present.h:11` 的单线程
        //   契约只有主线程碰，feeder 的 guest 代码不经过 d3d9/present ⇒ 让出期间没有第二条流会改它们。
        //   取回后：只需返回值；`++g_stats.*` / `++presented_` 全在提交**之后**，无任何容器重校验。
        bool submitted = false;
        {   // ★ M0.1：只包 submit 这一句。
            GuestToken::YieldGuard yield(guestToken());
            // ★ Phase 0：这是**带 swapchain 的那一次**提交 = 真实的 Present（`IDXGISwapChain_Present`
            //   就在这条命令缓冲的提交里）⇒ 成功出口也计入 `present_submit_ns`。
            GpuProfSpan submit_span(prof, &g_timings.present_submit_ns);
            submitted = SDL_SubmitGPUCommandBuffer(cmd);
        }
        // ★ 叠层的顶点是**每帧**一小块（240 B）transfer buffer 上传的：它必须活到命令缓冲提交之后
        //   （SDL_GPU 的契约：release 只是"提交完成后再真正释放"）⇒ 在这里、两个出口之前释放。
        if (overlay_tb != nullptr && device_ != nullptr) SDL_ReleaseGPUTransferBuffer(device_, overlay_tb);
        if (!submitted) {
            if (err) *err = std::string("SDL_SubmitGPUCommandBuffer 失败：") + SDL_GetError();
            return false;
        }
        ++g_stats.submits;
        ++g_stats.submits_present;
        ++presented_;
        return true;
    }

    bool directReadback(std::vector<std::uint8_t>* xrgb, int* width, int* height, std::string* err) override {
        // ★ 读 target 的屏障（截图走这里）：先 flush，否则读到的是"少几批 draw"的镜像。
        if (!rasterFlush(err)) return false;
        if (!directActive()) {
            if (err) *err = "GPU 直出未建立（窗口没有 claim）";
            return false;
        }
        if (target_ == nullptr || width_ <= 0 || height_ <= 0) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        int sw = 0;
        int sh = 0;
        SDL_GetWindowSizeInPixels(window_, &sw, &sh);
        if (sw <= 0 || sh <= 0) {
            if (err) *err = "窗口像素尺寸为 0（最小化？）";
            return false;
        }
        // ★ swapchain 纹理是 write-only（SDL 明确禁止读回），所以窗口像素来自**同一份 target**
        //   再做一次同样的 letterbox —— 呈现路径没画别的东西，这个等价关系是可核对的。
        std::vector<std::uint8_t> src;
        if (!downloadTarget(&src, err)) return false;
        xrgb->assign(static_cast<std::size_t>(sw) * static_cast<std::size_t>(sh) * 4u, 0);
        SDL_GPUBlitRegion rect{};
        rect.w = static_cast<Uint32>(width_);
        rect.h = static_cast<Uint32>(height_);
        layoutLetterbox(sw, sh, &rect);
        for (int y = 0; y < sh; ++y) {
            std::uint8_t* dst = xrgb->data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(sw) * 4u;
            const bool row_in = y >= static_cast<int>(rect.y) && y < static_cast<int>(rect.y + rect.h);
            for (int x = 0; x < sw; ++x) {
                std::uint8_t* d = dst + static_cast<std::size_t>(x) * 4u;
                if (!row_in || x < static_cast<int>(rect.x) || x >= static_cast<int>(rect.x + rect.w)) {
                    d[0] = 0;
                    d[1] = 0;
                    d[2] = 0;
                    d[3] = 0;  // letterbox 黑边（与 present 的 clear_color 同值）
                    continue;
                }
                // ★ 采样口径 = **与呈现同档**（`scale_filter_` / `--scale-filter`）：窗口像素是从
                //   target 重建的，所以这里必须用同一个滤波器 —— 否则"linear 上屏、nearest 贴图"
                //   ⇒ 截图 / 回读不再是"窗口像素"（`--present-screenshot` 与屏幕对不上）。
                //   · nearest：整像素映射回 target（1:1 时就是 x,y 本身）—— 与换滤波器之前**逐字节相同**；
                //   · linear：目的像素中心按 bilinear 采 4 个 texel（`fx = (x+0.5)·W/Dw − 0.5`，与
                //     GPU 的 LINEAR blit 同一定义；越界按 CLAMP_TO_EDGE）。1:1 时采样点正落 texel 中心
                //     ⇒ 与 nearest 逐字节同值（缺省档的既有像素断言因此不变）。
                //   ⚠ linear 档是 CPU 近似：GPU 若在 sRGB 空间混合，可能差几个单位（不是逐位等价）。
                if (scale_filter_ == ScaleFilter::Nearest) {
                    int sx =
                        static_cast<int>((static_cast<long long>(x) - rect.x) * width_ / static_cast<int>(rect.w));
                    int sy =
                        static_cast<int>((static_cast<long long>(y) - rect.y) * height_ / static_cast<int>(rect.h));
                    sx = std::clamp(sx, 0, width_ - 1);
                    sy = std::clamp(sy, 0, height_ - 1);
                    std::memcpy(d, src.data() + (static_cast<std::size_t>(sy) * width_ + sx) * 4u, 4u);
                    d[3] = 0;  // XRGB 的 X 字节没有语义（guest X8 的归一化口径见 rasterSyncToGuest）
                } else {
                    const double fx = (static_cast<double>(x) - static_cast<double>(rect.x) + 0.5) *
                                          static_cast<double>(width_) / static_cast<double>(rect.w) -
                                      0.5;
                    const double fy = (static_cast<double>(y) - static_cast<double>(rect.y) + 0.5) *
                                          static_cast<double>(height_) / static_cast<double>(rect.h) -
                                      0.5;
                    const double f0 = std::floor(fx);
                    const double f1 = std::floor(fy);
                    const int x0 = static_cast<int>(f0);
                    const int y0 = static_cast<int>(f1);
                    const double tx = fx - f0;
                    const double ty = fy - f1;
                    auto clampX = [this](int v) { return std::clamp(v, 0, width_ - 1); };
                    auto clampY = [this](int v) { return std::clamp(v, 0, height_ - 1); };
                    const std::uint8_t* p00 = src.data() + (static_cast<std::size_t>(clampY(y0)) * width_ +
                                                            clampX(x0)) * 4u;
                    const std::uint8_t* p10 = src.data() + (static_cast<std::size_t>(clampY(y0)) * width_ +
                                                            clampX(x0 + 1)) * 4u;
                    const std::uint8_t* p01 = src.data() + (static_cast<std::size_t>(clampY(y0 + 1)) * width_ +
                                                            clampX(x0)) * 4u;
                    const std::uint8_t* p11 = src.data() + (static_cast<std::size_t>(clampY(y0 + 1)) * width_ +
                                                            clampX(x0 + 1)) * 4u;
                    // 通道 0..2 = B,G,R（XRGB8888 字节序）；X 字节不参与（最后统一写 0）。
                    for (int c = 0; c < 3; ++c) {
                        const double top = static_cast<double>(p00[c]) * (1.0 - tx) + static_cast<double>(p10[c]) * tx;
                        const double bot = static_cast<double>(p01[c]) * (1.0 - tx) + static_cast<double>(p11[c]) * tx;
                        const double v = top * (1.0 - ty) + bot * ty;
                        d[c] = static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0, 255.0)));
                    }
                    d[3] = 0;
                }
            }
        }
        // ★ 统一合成入口（M0）：与 `directPresent` **同一个 origin / 同一块矩形**合成进回读像素
        //   —— 原点是 `directOverlay` 传进来的**画布原点**（`overlay_dst_x_/y_`），⛔ 不再从 letterbox
        //   的 rect 推（非 16:9 时那是画面原点，会差一个居中偏移）。
        //   swapchain 是 write-only ⇒ 窗口像素只能由 target + 同一份叠层重建；这里只改**回读缓冲**，
        //   ⛔ 不碰 target、⛔ 不碰 guest 像素。
        if (overlay_visible_ && overlay_w_ > 0 && overlay_h_ > 0 &&
            overlay_rgba_.size() >= static_cast<std::size_t>(overlay_w_) * static_cast<std::size_t>(overlay_h_) * 4u) {
            const int ox = overlay_dst_x_;
            const int oy = overlay_dst_y_;
            int ow = overlay_w_;
            int oh = overlay_h_;
            if (ox + ow > sw) ow = sw - ox;
            if (oy + oh > sh) oh = sh - oy;
            if (ow > 0 && oh > 0) {
                for (int y = 0; y < oh; ++y) {
                    std::uint8_t* drow = xrgb->data() + static_cast<std::size_t>(oy + y) *
                                                          static_cast<std::size_t>(sw) * 4u;
                    const std::uint8_t* srow =
                        overlay_rgba_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(overlay_w_) * 4u;
                    for (int x = 0; x < ow; ++x) {
                        const std::uint8_t* s = srow + static_cast<std::size_t>(x) * 4u;
                        std::uint8_t* d = drow + static_cast<std::size_t>(ox + x) * 4u;
                        // ★ D 单：与 GPU 混合管线（`SRC_ALPHA / ONE_MINUS_SRC_ALPHA`）**同一条**
                        //   8 位整数公式 `d = (s*a + d*(255-a) + 127) / 255` ⇒ 截图 / 窗口回读与
                        //   屏幕同值（±1 舍入）。a==255（字）直通、a==0 跳过（底下像素原样）。
                        const unsigned a = s[3];
                        if (a == 0u) continue;  // d[3] 已经是 0
                        if (a == 255u) {
                            d[0] = s[2];  // RGBA8 → XRGB8888 的字节序（B,G,R,X）
                            d[1] = s[1];
                            d[2] = s[0];
                        } else {
                            auto mix = [a](unsigned sc, unsigned dc) {
                                return static_cast<std::uint8_t>((sc * a + dc * (255u - a) + 127u) / 255u);
                            };
                            d[0] = mix(s[2], d[0]);
                            d[1] = mix(s[1], d[1]);
                            d[2] = mix(s[0], d[2]);
                        }
                        d[3] = 0;
                    }
                }
            }
        }
        if (width != nullptr) *width = sw;
        if (height != nullptr) *height = sh;
        return true;
    }

    // -----------------------------------------------------------------------------------
    // 统一合成入口（M0）：RGBA8 → **同一 device** 上的一张 swapchain 格式纹理 + 记下 (x,y)。
    // ★ (x,y) = **画布原点**（窗口像素；由 `PresentSink::presentGeometry` + `uiCanvasOrigin` 算好）。
    //   真正的"画到窗口"发生在 `directPresent` 的 letterbox blit 之后（`LOADOP_LOAD`），
    //   `directReadback` 用**同一个 origin** 合成回读像素。
    //   文本不变时调用方仍会每帧调用（上传可复用同尺寸纹理；节流在调用方）。
    // ★ 格式取 `SDL_GetGPUSwapchainTextureFormat` 的**实际值**（`swapchain_format_`）：
    //   blit 源/目的的兼容性由后端决定，用实际 swapchain 格式是唯一能保证的组合；
    //   不支持 SAMPLER 用法就如实失败，⛔ 不硬上。
    // -----------------------------------------------------------------------------------
    bool directOverlay(const std::uint8_t* rgba, int w, int h, int x, int y, std::string* err) override {
        if (rgba == nullptr || w <= 0 || h <= 0) {
            // ★ 关掉叠层 = 把当前 GPU 纹理**退役**（`releaseOverlayTexture` 只移入
            //   `retired_overlay_tex_`，⛔ 不立即 `SDL_ReleaseGPUTexture`：上一帧的 draw 可能仍在
            //   GPU 队列里）。真正的释放只在 `shutdown()`（设备销毁之前）统一做，
            //   `overlay_rgba_` 这个 CPU 副本也一起清掉（⛔ 不是泄漏）。
            releaseOverlayTexture();
            return true;
        }
        if (!directActive()) {
            if (err) *err = "GPU 直出未建立（窗口没有 claim）";
            return false;
        }
        if (!SDL_GPUTextureSupportsFormat(device_, swapchain_format_, SDL_GPU_TEXTURETYPE_2D,
                                         SDL_GPU_TEXTUREUSAGE_SAMPLER)) {
            if (err) *err = "swapchain 格式不支持 SAMPLER 用法（叠层不能作为 blit 源）";
            return false;
        }
        // ★ **grow-only 容量**（与 renderer 路径同一口径）：HUD 面板宽随文本变化 ⇒ 高帧率下
        //   几乎每帧尺寸都变。只有超过容量才新建；旧纹理退役到 `retired_overlay_tex_`，
        //   ⛔ 不在 `directOverlay` 里立即释放。`overlay_w_/h_` 只是**已用**尺寸。
        if (overlay_tex_ == nullptr || w > overlay_cap_w_ || h > overlay_cap_h_) {
            releaseOverlayTexture();  // 旧纹理移入 retired（⛔ 不销毁）
            const int cap_w = std::max(w, 1024);
            const int cap_h = std::max(h, 512);
            SDL_GPUTextureCreateInfo ci{};
            ci.type = SDL_GPU_TEXTURETYPE_2D;
            ci.format = swapchain_format_;
            ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
            ci.width = static_cast<Uint32>(cap_w);
            ci.height = static_cast<Uint32>(cap_h);
            ci.layer_count_or_depth = 1;
            ci.num_levels = 1;
            ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
            overlay_tex_ = SDL_CreateGPUTexture(device_, &ci);
            if (overlay_tex_ == nullptr) {
                if (err) *err = std::string("SDL_CreateGPUTexture(overlay) 失败：") + SDL_GetError();
                return false;
            }
            overlay_cap_w_ = cap_w;
            overlay_cap_h_ = cap_h;
        }
        // ★ 已用尺寸 = 本帧叠层（容量可能更大）；上传 / 采样都只碰左上 w×h 这一块。
        overlay_w_ = w;
        overlay_h_ = h;
        // RGBA8 → swapchain 的字节序（B8G8R8A8 = 交换 R/B；R8G8B8A8 = verbatim）。
        const bool bgra = swapchain_format_ == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        const std::size_t bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
        std::vector<std::uint8_t> upload(bytes);
        for (std::size_t i = 0; i + 3 < bytes; i += 4) {
            upload[i + 0] = bgra ? rgba[i + 2] : rgba[i + 0];
            upload[i + 1] = rgba[i + 1];
            upload[i + 2] = bgra ? rgba[i + 0] : rgba[i + 2];
            upload[i + 3] = rgba[i + 3];
        }
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = static_cast<Uint32>(bytes);
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &ti);
        if (tb == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUTransferBuffer(overlay) 失败：") + SDL_GetError();
            return false;
        }
        void* mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_MapGPUTransferBuffer(overlay) 失败";
            return false;
        }
        std::memcpy(mapped, upload.data(), bytes);
        SDL_UnmapGPUTransferBuffer(device_, tb);
        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
        if (cmd == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = std::string("SDL_AcquireGPUCommandBuffer(overlay) 失败：") + SDL_GetError();
            return false;
        }
        SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
        // ★ **子矩形**上传：纹理容量可能大于本帧叠层（grow-only）⇒ 只写左上 w×h 一块
        //   （`pixels_per_row` / `rows_per_layer` / `dst.w/h` 都按**已用**尺寸，⛔ 不是 cap）。
        SDL_GPUTextureTransferInfo src{};
        src.transfer_buffer = tb;
        src.pixels_per_row = static_cast<Uint32>(w);
        src.rows_per_layer = static_cast<Uint32>(h);
        SDL_GPUTextureRegion dst{};
        dst.texture = overlay_tex_;
        dst.w = static_cast<Uint32>(w);
        dst.h = static_cast<Uint32>(h);
        dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, true);
        SDL_EndGPUCopyPass(copy);
        const bool ok = SDL_SubmitGPUCommandBuffer(cmd);
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        if (!ok) {
            if (err) *err = std::string("SDL_SubmitGPUCommandBuffer(overlay) 失败：") + SDL_GetError();
            return false;
        }
        ++g_stats.submits;
        ++g_stats.submits_upload;
        // CPU 侧副本（`directReadback` 合成同一块叠层用；⛔ 不进 guest、⛔ 不进 target）。
        overlay_rgba_.assign(rgba, rgba + bytes);
        overlay_dst_x_ = x;
        overlay_dst_y_ = y;
        overlay_visible_ = true;
        return true;
    }

    // 诊断 / 夹具：上一次直出帧里叠层 blit 的 dst 原点（窗口像素；= **画布原点**）。
    // ★ 这是 B2 的回归守卫取数口：测试断言它与 `uiCanvasOrigin(pic_w,pic_h)` 算出的画布原点相等
    //   （⛔ 不是恒 0，⛔ 也不是非 16:9 时的画面矩形原点）。
    bool directLastOverlayOrigin(int* x, int* y) const override {
        if (!overlay_dst_valid_) return false;
        if (x != nullptr) *x = overlay_dst_x_;
        if (y != nullptr) *y = overlay_dst_y_;
        return true;
    }

private:
    // 整张 swapchain 里"目标矩形"的尺寸/居中偏移（letterbox）。present 与 readback 共用同一份算术。
    void layoutLetterbox(int sw, int sh, SDL_GPUBlitRegion* out) const {
        const double sx = static_cast<double>(sw) / static_cast<double>(width_);
        const double sy = static_cast<double>(sh) / static_cast<double>(height_);
        // ★ 本文件顶部已定义 `NOMINMAX` ⇒ `std::min` / `std::max` 可用；
        //   ⛔ 不要再退回 `min(...)` / `max(...)` 宏形式（那会被 `<windows.h>` 的宏吃掉）。
        const double scale = (sx < sy) ? sx : sy;
        int dw = static_cast<int>(std::lround(static_cast<double>(width_) * scale));
        int dh = static_cast<int>(std::lround(static_cast<double>(height_) * scale));
        dw = std::clamp(dw, 1, sw);
        dh = std::clamp(dh, 1, sh);
        out->x = static_cast<Uint32>((sw - dw) / 2);
        out->y = static_cast<Uint32>((sh - dh) / 2);
        out->w = static_cast<Uint32>(dw);
        out->h = static_cast<Uint32>(dh);
    }

    // 叠层纹理 → **画面**矩形左上角（窗口**像素**空间；超出 swapchain 就裁掉，⛔ 不缩放）。
    // ★ 必须在 letterbox blit 之后调用同一个 command buffer：`LOADOP_LOAD` 保留画面；
    //   原点由 `directPresent` 从 `layoutLetterbox()` 的 `info.destination` 传入。
    void blitOverlay(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* swap, int dst_x, int dst_y, int sw, int sh) {
        int dw = overlay_w_;
        int dh = overlay_h_;
        if (dst_x + dw > sw) dw = sw - dst_x;
        if (dst_y + dh > sh) dh = sh - dst_y;
        if (dw <= 0 || dh <= 0) return;
        SDL_GPUBlitInfo oi{};
        oi.source.texture = overlay_tex_;
        oi.source.w = static_cast<Uint32>(dw);  // 源也取同一块：1:1 裁剪，⛔ 不是缩放
        oi.source.h = static_cast<Uint32>(dh);
        oi.destination.texture = swap;
        oi.destination.x = static_cast<Uint32>(dst_x);
        oi.destination.y = static_cast<Uint32>(dst_y);
        oi.destination.w = static_cast<Uint32>(dw);
        oi.destination.h = static_cast<Uint32>(dh);
        oi.load_op = SDL_GPU_LOADOP_LOAD;
        oi.clear_color = SDL_FColor{0.0f, 0.0f, 0.0f, 1.0f};
        oi.flip_mode = SDL_FLIP_NONE;
        oi.filter = SDL_GPU_FILTER_NEAREST;
        oi.cycle = false;
        SDL_BlitGPUTexture(cmd, &oi);
    }

    // -----------------------------------------------------------------------------------
    // ★ D 单：直出叠层的**混合**管线（`SRC_ALPHA / ONE_MINUS_SRC_ALPHA`）。
    //   为什么不能沿用 `blitOverlay`：`SDL_BlitGPUTexture` 是**拷贝**，不做混合 ⇒ 底是
    //   `#101820CC`（alpha 204）时直出会按不透明落地（与 renderer 路径的 80% 不一致）。
    //   这里复用现有 shader，⛔ 不新增 shader 文件 / 不引依赖：
    //     · 顶点 = `VSMain` + `Vertex`（40 B：pos3 / color4 / uv2 / invw1），属性表与 `pipelineFor` 逐字段一致；
    //     · 片元 = `PSMainTexSelect`（`kTexEntries[1]`，1 个 sampler；`g_tex.Sample(g_samp, i.uv / i.invw)`）；
    //     · 顶点带 `invw=1`、`color=(1,1,1,1)`、`uv` 0..1 ⇒ PS 原样输出 texel 的 RGBA（颜色与 alpha 都取纹理）
    //       ⇒ 混合公式完全由 blend_state 决定。
    //   ★ 懒创建（首次 `directPresent` 且 `overlay_visible_`）：管线只依赖**swapchain 格式**，
    //     ⛔ 不依赖 `target_` ⇒ 换 target / RTT 不需要重建它。建不出来 ⇒ 调用方回退 `blitOverlay`
    //     （一次性 stderr，⛔ 不静默）。
    // -----------------------------------------------------------------------------------
    bool ensureOverlayGpu(std::string* err) {
        if (overlay_gpu_ready_) return true;
        if (overlay_gpu_unavailable_) return false;  // 已经失败过：不再每帧重试 / 再刷屏
        if (device_ == nullptr) {
            if (err) *err = "GPU device 未就绪";
            return false;
        }
        // 顶点属性与 `pipelineFor` **逐字段一致**（同一个 `VSMain` / 同一个 stride）：
        // 少一条 / 偏移不同都会在 SDL_GPU 校验里炸（或者更糟：静默读错字段）。
        SDL_GPUVertexAttribute attrs[4]{};
        attrs[0].location = 0;
        attrs[0].buffer_slot = 0;
        attrs[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
        attrs[0].offset = 0;
        attrs[1].location = 1;
        attrs[1].buffer_slot = 0;
        attrs[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4;
        attrs[1].offset = sizeof(float) * 3;
        attrs[2].location = 2;
        attrs[2].buffer_slot = 0;
        attrs[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        attrs[2].offset = sizeof(float) * 7;
        attrs[3].location = 3;
        attrs[3].buffer_slot = 0;
        attrs[3].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT;
        attrs[3].offset = sizeof(float) * 9;
        SDL_GPUColorTargetDescription color{};
        // ★ 目的格式 = **实际** swapchain 格式（同一台 device 上唯一保证兼容的组合；与叠层纹理同源）。
        color.format = swapchain_format_;
        // D3D9 的 `SRCALPHA / INVSRCALPHA`；alpha 通道同形（swapchain 的 alpha 不参与显示，
        // 但保持与颜色通道一致，⛔ 不留半边未定义）。
        color.blend_state.enable_blend = true;
        color.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        color.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        color.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        color.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        color.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        color.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        SDL_GPUVertexBufferDescription vb{};
        vb.slot = 0;
        vb.pitch = static_cast<Uint32>(sizeof(Vertex));
        vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexInputState vin{};
        vin.vertex_buffer_descriptions = &vb;
        vin.num_vertex_buffers = 1;
        vin.vertex_attributes = attrs;
        vin.num_vertex_attributes = 4;
        SDL_GPUShader* ps = texShaderFor(GpuTexMode::SelectTextureBoth);
        if (vertex_shader_ == nullptr || ps == nullptr) {
            if (err) *err = "叠层混合管线的 shader 不可用（VSMain / PSMainTexSelect）";
            overlay_gpu_unavailable_ = true;
            return false;
        }
        SDL_GPUGraphicsPipelineCreateInfo ci{};
        ci.vertex_shader = vertex_shader_;
        ci.fragment_shader = ps;
        ci.vertex_input_state = vin;
        ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;  // 两个三角形都正面可见（⛔ 不靠绕序）
        ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_CLOCKWISE;
        ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        // ★ 无深度附件：叠层的先后关系由**调用顺序**决定（同一条 render pass 里只画它）。
        ci.depth_stencil_state.enable_depth_test = false;
        ci.depth_stencil_state.enable_depth_write = false;
        ci.depth_stencil_state.compare_op = SDL_GPU_COMPAREOP_ALWAYS;
        ci.target_info.color_target_descriptions = &color;
        ci.target_info.num_color_targets = 1;
        ci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_INVALID;
        ci.target_info.has_depth_stencil_target = false;
        SDL_GPUGraphicsPipeline* p = SDL_CreateGPUGraphicsPipeline(device_, &ci);
        if (p == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUGraphicsPipeline(overlay-blend) 失败：") + SDL_GetError();
            overlay_gpu_unavailable_ = true;
            return false;
        }
        ++g_stats.pipelines_created;
        overlay_pipeline_ = p;
        // sampler：与 `blitOverlay` 同一口径（NEAREST / CLAMP_TO_EDGE，只采 level 0）。
        SDL_GPUSamplerCreateInfo si{};
        si.min_filter = SDL_GPU_FILTER_NEAREST;
        si.mag_filter = SDL_GPU_FILTER_NEAREST;
        si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        si.min_lod = 0.0f;
        // 与 `samplerFor` 的 `kNoMipMaxLod` 同一理由：`max_lod = 0` 会把缩小采样也钳成 MAG 过滤。
        si.max_lod = 0.49f;
        si.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        si.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        overlay_sampler_ = SDL_CreateGPUSampler(device_, &si);
        if (overlay_sampler_ == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUSampler(overlay-blend) 失败：") + SDL_GetError();
            SDL_ReleaseGPUGraphicsPipeline(device_, overlay_pipeline_);
            overlay_pipeline_ = nullptr;
            overlay_gpu_unavailable_ = true;
            return false;
        }
        // 6 个顶点 = 240 B 的**专用**顶点缓冲（⛔ 不进 `vertex_buffer_`：那是 guest 批的合批缓冲）。
        SDL_GPUBufferCreateInfo bi{};
        bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
        bi.size = static_cast<Uint32>(6u * sizeof(Vertex));
        overlay_vbuf_ = SDL_CreateGPUBuffer(device_, &bi);
        if (overlay_vbuf_ == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUBuffer(overlay-blend) 失败：") + SDL_GetError();
            releaseOverlayGpu();
            overlay_gpu_unavailable_ = true;
            return false;
        }
        overlay_gpu_ready_ = true;
        return true;
    }

    // 叠层纹理 → swapchain 的**混合**绘制（D 单）：`SRC_ALPHA / ONE_MINUS_SRC_ALPHA`。
    // ★ 必须在 letterbox blit 之后、**同一条** command buffer 里：`LOADOP_LOAD` 保留画面；
    //   ⛔ 不碰 `target_`（否则会经 `rasterSyncToGuest` 写回 guest）。
    // ★ 与 `blitOverlay` 同一套裁剪规则：`dw/dh` 先按 swap 边界 clamp（1:1，⛔ 不缩放）；
    //   裁剪时 uv 只取纹理左上块（= blitOverlay 的 `source.w/h`）。
    // ★ 顶点是**每帧** 240 B 的 transfer buffer 上传（诊断层，可接受；⛔ 不为它建大缓存）。
    //   `out_tb` 由调用方**在命令缓冲提交之后**释放（SDL_GPU 契约）。
    bool drawOverlayBlend(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* swap, int dst_x, int dst_y, int sw, int sh,
                          std::string* err, SDL_GPUTransferBuffer** out_tb) {
        if (out_tb == nullptr) {
            if (err) *err = "drawOverlayBlend 的 out_tb 为空（调用方契约）";
            return false;
        }
        int dw = overlay_w_;
        int dh = overlay_h_;
        if (dst_x + dw > sw) dw = sw - dst_x;
        if (dst_y + dh > sh) dh = sh - dst_y;
        if (dw <= 0 || dh <= 0) return true;  // 整块在窗口外：这一帧没有可画的像素（⛔ 不算失败）
        if (sw <= 0 || sh <= 0) return false;
        // 窗口像素 → NDC（y 翻转；与 flush 的 `1 - (y - vp_y) / vp_h * 2` 同一口径）。
        const float x0 = 2.0f * static_cast<float>(dst_x) / static_cast<float>(sw) - 1.0f;
        const float x1 = 2.0f * static_cast<float>(dst_x + dw) / static_cast<float>(sw) - 1.0f;
        const float y0 = 1.0f - 2.0f * static_cast<float>(dst_y) / static_cast<float>(sh);
        const float y1 = 1.0f - 2.0f * static_cast<float>(dst_y + dh) / static_cast<float>(sh);
        // 裁剪后的 uv 上限（源 = 叠层纹理**左上已用块**）。
        // ★ 分母是**容量**（纹理比用到的大：grow-only 的 cap ≥ used）⇒ 只采左上 dw×dh，
        //   ⛔ 不会把未写区域（或上一帧的旧像素）采进来；片段中心落在 [0, dw) 内，不会越界。
        const float u1 = overlay_cap_w_ > 0 ? static_cast<float>(dw) / static_cast<float>(overlay_cap_w_) : 0.0f;
        const float v1 = overlay_cap_h_ > 0 ? static_cast<float>(dh) / static_cast<float>(overlay_cap_h_) : 0.0f;
        Vertex vtx[6];
        auto put = [](Vertex& v, float x, float y, float u, float vv) {
            v.x = x;
            v.y = y;
            v.z = 0.0f;  // 无深度附件 ⇒ z 不参与（⛔ 不写 1.0 让 D3D9 的口径混淆）
            v.r = 1.0f;
            v.g = 1.0f;
            v.b = 1.0f;
            v.a = 1.0f;
            v.u = u;
            v.v = vv;
            v.invw = 1.0f;  // w = 1 ⇒ PS 的 `uv / invw` 是恒等
        };
        // 两个三角形（TL/TR/BL + TR/BR/BL）；cull = NONE ⇒ 绕序不参与。
        put(vtx[0], x0, y0, 0.0f, 0.0f);
        put(vtx[1], x1, y0, u1, 0.0f);
        put(vtx[2], x0, y1, 0.0f, v1);
        put(vtx[3], x1, y0, u1, 0.0f);
        put(vtx[4], x1, y1, u1, v1);
        put(vtx[5], x0, y1, 0.0f, v1);
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = static_cast<Uint32>(sizeof(vtx));
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &ti);
        if (tb == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUTransferBuffer(overlay-blend) 失败：") + SDL_GetError();
            return false;
        }
        void* mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_MapGPUTransferBuffer(overlay-blend) 失败";
            return false;
        }
        std::memcpy(mapped, vtx, sizeof(vtx));
        SDL_UnmapGPUTransferBuffer(device_, tb);
        // ① 上传 240 B 顶点（cycle = true：整块覆盖，⛔ 不读旧内容）
        SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTransferBufferLocation src{};
        src.transfer_buffer = tb;
        src.offset = 0;
        SDL_GPUBufferRegion dst{};
        dst.buffer = overlay_vbuf_;
        dst.offset = 0;
        dst.size = static_cast<Uint32>(sizeof(vtx));
        SDL_UploadToGPUBuffer(copy, &src, &dst, true);
        SDL_EndGPUCopyPass(copy);
        // ★ 从这一句起 tb 已经**录进命令缓冲**（copy pass 引用它）⇒ 所有权交给调用方，
        //   由它在 `SDL_SubmitGPUCommandBuffer` **之后**释放（⛔ 不在这里提前释放：那可能是一次
        //   use-after-release；SDL 的 release 只对"已提交完的帧"延迟回收）。
        *out_tb = tb;
        // ② render pass（swapchain，LOAD 保留 letterbox 画面；⛔ 无深度附件）
        SDL_GPUColorTargetInfo color{};
        color.texture = swap;
        color.load_op = SDL_GPU_LOADOP_LOAD;
        color.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &color, 1, nullptr);
        if (pass == nullptr) {
            if (err) *err = std::string("SDL_BeginGPURenderPass(overlay-blend) 失败：") + SDL_GetError();
            return false;  // tb 已交给调用方（submit 之后释放）
        }
        SDL_BindGPUGraphicsPipeline(pass, overlay_pipeline_);
        SDL_GPUViewport vp{};
        vp.x = 0.0f;
        vp.y = 0.0f;
        vp.w = static_cast<float>(sw);
        vp.h = static_cast<float>(sh);
        vp.min_depth = 0.0f;
        vp.max_depth = 1.0f;
        SDL_SetGPUViewport(pass, &vp);
        SDL_Rect scissor{0, 0, sw, sh};
        SDL_SetGPUScissor(pass, &scissor);
        SDL_GPUBufferBinding binding{overlay_vbuf_, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
        SDL_GPUTextureSamplerBinding tsb{overlay_tex_, overlay_sampler_};
        SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
        SDL_DrawGPUPrimitives(pass, 6, 1, 0, 0);
        SDL_EndGPURenderPass(pass);
        return true;
    }

    // 释放**混合绘制**的三个 device 对象（管线只依赖 swapchain 格式 ⇒ `releaseOverlayTexture` 不毁它）。
    void releaseOverlayGpu() {
        if (overlay_pipeline_ != nullptr && device_ != nullptr) SDL_ReleaseGPUGraphicsPipeline(device_, overlay_pipeline_);
        overlay_pipeline_ = nullptr;
        if (overlay_vbuf_ != nullptr && device_ != nullptr) SDL_ReleaseGPUBuffer(device_, overlay_vbuf_);
        overlay_vbuf_ = nullptr;
        if (overlay_sampler_ != nullptr && device_ != nullptr) SDL_ReleaseGPUSampler(device_, overlay_sampler_);
        overlay_sampler_ = nullptr;
        overlay_gpu_ready_ = false;
        overlay_gpu_unavailable_ = false;
    }

    // ★ 把当前叠层纹理**退役**（⛔ 不 `SDL_ReleaseGPUTexture`）：扩容 / 关叠层 / 解 claim 时，
    //   上一帧的 draw 可能仍在 GPU 队列里，提前释放会让叠层部分/整块丢失。
    //   真正的释放只在 `shutdown()`（设备销毁之前）由 `releaseRetiredOverlayTextures()` 统一做。
    void releaseOverlayTexture() {
        if (overlay_tex_ != nullptr) retired_overlay_tex_.push_back(overlay_tex_);
        overlay_tex_ = nullptr;
        overlay_w_ = 0;
        overlay_h_ = 0;
        overlay_cap_w_ = 0;
        overlay_cap_h_ = 0;
        overlay_visible_ = false;
        overlay_dst_valid_ = false;
        overlay_rgba_.clear();
    }

    // ★ 统一释放退役叠层纹理：**只在** `shutdown()`、`SDL_DestroyGPUDevice` 之前调用。
    //   （扩容次数有界；关叠层后保留到进程末尾，内存可接受。）
    void releaseRetiredOverlayTextures() {
        if (device_ == nullptr) {
            retired_overlay_tex_.clear();
            return;
        }
        for (SDL_GPUTexture*& tex : retired_overlay_tex_) {
            if (tex != nullptr) SDL_ReleaseGPUTexture(device_, tex);
            tex = nullptr;
        }
        retired_overlay_tex_.clear();
    }

    // guest 后缓冲 → target（逐行 verbatim；X8 的 X 字节按 guest 原样，与 rasterSyncToGuest 的归一化对称）
    bool uploadGuest(const std::uint8_t* pixels, std::uint32_t pitch, int width, int height, std::string* err) {
        if (target_ == nullptr || width != width_ || height != height_) {
            if (err) *err = "SDL_GPU target 未准备";
            return false;
        }
        if (pixels == nullptr) {
            if (err) *err = "guest 后缓冲指针为空";
            return false;
        }
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = static_cast<Uint32>(static_cast<std::size_t>(width) * 4u * height);
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &ti);
        if (tb == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUTransferBuffer(upload) 失败：") + SDL_GetError();
            return false;
        }
        void* mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_MapGPUTransferBuffer(upload) 失败";
            return false;
        }
        for (int y = 0; y < height; ++y) {
            std::memcpy(static_cast<std::uint8_t*>(mapped) + static_cast<std::size_t>(y) * width * 4,
                        pixels + static_cast<std::size_t>(y) * pitch, static_cast<std::size_t>(width) * 4);
        }
        SDL_UnmapGPUTransferBuffer(device_, tb);
        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
        SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureTransferInfo src{};
        src.transfer_buffer = tb;
        src.pixels_per_row = static_cast<Uint32>(width);
        src.rows_per_layer = static_cast<Uint32>(height);
        SDL_GPUTextureRegion dst{};
        dst.texture = target_;
        dst.w = static_cast<Uint32>(width);
        dst.h = static_cast<Uint32>(height);
        dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, true);
        SDL_EndGPUCopyPass(copy);
        if (SDL_SubmitGPUCommandBuffer(cmd)) {
            ++g_stats.submits;
            ++g_stats.submits_upload;
        }
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        return true;
    }

    // target → CPU（BGRA8；A 字节按 guest X8 语义归一化）。给 `--present-screenshot` 用。
    bool downloadTarget(std::vector<std::uint8_t>* out, std::string* err) {
        const int width = width_;
        const int height = height_;
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        ti.size = static_cast<Uint32>(static_cast<std::size_t>(width) * 4u * height);
        SDL_GPUTransferBuffer* tb = SDL_CreateGPUTransferBuffer(device_, &ti);
        if (tb == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUTransferBuffer(download) 失败：") + SDL_GetError();
            return false;
        }
        SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device_);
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
        if (fence != nullptr) {
            ++g_stats.submits;
            ++g_stats.submits_readback;
        }
        if (fence == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_SubmitGPUCommandBufferAndAcquireFence 失败";
            return false;
        }
        {   // ★ M0：等 GPU 完成读回是无界宿主等待 ⇒ 放令牌（总口径见文件顶）。
            //   让出期间只持有局部句柄 `tb`/`fence`；输出是调用方的 `std::vector`（宿主堆，
            //   本函数独占）⇒ 没有第二个线程会改它。
            GuestToken::YieldGuard yield(guestToken());
            SDL_WaitForGPUFences(device_, true, &fence, 1);
        }
        SDL_ReleaseGPUFence(device_, fence);
        const void* mapped = SDL_MapGPUTransferBuffer(device_, tb, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, tb);
            if (err) *err = "SDL_MapGPUTransferBuffer(download) 失败";
            return false;
        }
        out->resize(static_cast<std::size_t>(width) * 4u * height);
        for (int y = 0; y < height; ++y) {
            std::uint8_t* row = out->data() + static_cast<std::size_t>(y) * width * 4u;
            std::memcpy(row, static_cast<const std::uint8_t*>(mapped) + static_cast<std::size_t>(y) * width * 4u,
                        static_cast<std::size_t>(width) * 4u);
            if (!alpha_) {
                for (int x = 0; x < width; ++x) row[x * 4 + 3] = 0;
            }
        }
        SDL_UnmapGPUTransferBuffer(device_, tb);
        SDL_ReleaseGPUTransferBuffer(device_, tb);
        return true;
    }

    struct Vertex {
        float x, y, z;
        float r, g, b, a;   // diffuse / w
        float u, v;         // texcoord / w
        float invw;         // 1/w（逐顶点；片元里除回来做透视校正）
    };
    static_assert(sizeof(Vertex) == 40, "vertex stride");

    // ★ effect draw 的顶点：与上面同一份屏幕空间数据 + **第二套纹理坐标**（FVF 的 TEXCOORD1）。
    //   两条流共用一个 GPU 顶点缓冲（按字节偏移排），但 pipeline 的 stride / 属性表各自声明。
    struct FxVertex {
        float x, y, z;
        float r, g, b, a;   // diffuse / w
        float u0, v0;       // TEXCOORD0 / w
        float u1, v1;       // TEXCOORD1 / w
        float invw;         // 1/w（逐顶点）
    };
    static_assert(sizeof(FxVertex) == 48, "effect vertex stride");

    struct TextureEntry {
        SDL_GPUTexture* texture = nullptr;
        // 整幅内容哈希（0 = 不可用）。★ 只在"上次上传的是整幅"或"算过整幅哈希"时有效：
        // 一次脏矩形上传之后 GPU 内容与 guest 一致但没重算哈希 ⇒ 置 0（下次整幅一律重传）。
        std::uint64_t hash = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        // ★ 已**录进命令缓冲**的内容版本（= 这份内容执行完以后的 guest 版本）。0 = 未知。
        std::uint32_t recorded_generation = 0;
        std::uint64_t use = 0;
        // 有已录但未提交的上传（LRU 回收保护；flush 完清掉）。
        bool pending = false;
    };

    // 一段"内容变更边界"的上传：目标纹理的一块 **texel 子矩形** + 紧排的 BGRA 字节。
    // ★ 入队时就从 guest 像素拷走（⛔ 不保存 guest 指针）；flush 时按各自 **独立的 transfer
    //   buffer offset** 写入 ⇒ 同一 command buffer 内不会覆盖仍在途的数据。
    // ★ 字节放在**帧内 staging arena**（`staging_`）里、只记 (offset, size)：arena 的容量只增，
    //   扩容时零初始化一次就够（⛔ 不要每块 `std::vector::resize` —— 那会先 memset 再 memcpy，
    //   一帧十几 MB 的整幅上传会白白多付一倍带宽）。
    struct PendingUpload {
        SDL_GPUTexture* texture = nullptr;
        GpuTexelRect rect;            // 目标子矩形（texel；右/下开）
        // ★ 目标 mip 级（`REQ-01M73G2724479XAVS176WBZ65Q`）：0 = level 0（脏区上传），>=1 = 派生级
        //   （整级上传；源是 box filter 从**完整** level 0 逐级算出来的）。
        std::uint32_t mip_level = 0;
        std::size_t staging_offset = 0;  // `staging_` 内偏移
        std::size_t size = 0;            // 字节数 = row_pitch * rect.h
        // staging 里每行的字节数：按 **256 对齐**（D3D12 的 texture row pitch 要求 256 字节对齐；
        // 不对齐时 SDL 会替我们做一次临时拷贝 —— 那正是"只传脏区"想省的带宽）。
        std::uint32_t row_pitch = 0;
        // flush 时算出来的 transfer buffer 内偏移（512 对齐；每次 flush 重算）。
        std::uint32_t transfer_offset = 0;
        // 这块上传是否覆盖**整幅**纹理。★ 只有整幅才能给 `SDL_UploadToGPUTexture` 传 cycle=true
        //   （cycle = 丢弃该纹理原有内容）；子矩形上传传 true 会把矩形外的内容**清成未定义**
        //   —— 实测：整幅蓝 + 子矩形红 ⇒ 矩形外全变黑（真后端像素用例当场红）。
        bool whole = false;
        // ★ 真正传给 SDL 的 `cycle`：**有 mip 链的纹理一律 false** —— D3D12 的 cycle=true 会换掉
        //   整张物理纹理（`SDL_gpu_d3d12.c` 的 CycleActiveTexture），多级上传没法"cycle 一半"。
        bool cycle = false;
    };

    // 方案 C 的"段"：`uploads` 在本段第一个 draw 之前用 copy pass 上传，然后 render pass 画
    // `[first_draw, 下一段的 first_draw)`。切段只在内容变更边界发生，且**不提交**。
    // `segments_` 恒非空（`segments_[0].first_draw == 0`）；可能出现空段（只有 copy 没有 draw）。
    struct Segment {
        std::size_t first_draw = 0;
        std::vector<PendingUpload> uploads;
    };

    // 一条已入队的 draw：状态/句柄逐条保留（⛔ 不合并两条状态不同的 draw）。
    struct QueuedDraw {
        std::vector<GpuRasterVertex> vertices;  // 屏幕空间（flush 时按当时的 target 尺寸转 NDC）
        GpuRasterState state;
        SDL_GPUTexture* texture = nullptr;
        SDL_GPUSampler* sampler = nullptr;
        SDL_GPUGraphicsPipeline* pipeline = nullptr;
        bool textured = false;
        // 这条 draw 采样到的 texel 区域（`gpuDrawSampleRect`；textured 且非空）——切段判据用它。
        GpuTexelRect sample_rect;
        std::uint32_t vertex_offset = 0;  // 在 flush 的顶点缓冲里（单位 = Vertex）
        std::uint32_t vertex_byte_offset = 0;  // 同上，**字节**（effect draw 的 stride 是 44）
        // ---- effect draw（P2）：这一条不是固定功能批，而是某个 FX pass 程序 ----
        //   `textured` / `tex_mode` / `texture` / `sample_rect` 在这一档**不参与**（程序自带纹理）。
        bool effect = false;
        GpuEffectDraw fx;                                     // 程序 + 常量 + 纹理描述
        std::vector<float> fx_uv1;                            // 第二套 UV（与 vertices 同序）
        SDL_GPUTexture* fx_texture[kGpuEffectMaxTextures] = {nullptr, nullptr};
        SDL_GPUSampler* fx_sampler[kGpuEffectMaxTextures] = {nullptr, nullptr};
        std::uint32_t fx_texture_count = 0;
        // ★ 切段判据用**整幅**（保守）：effect 的两张纹理各有自己的 UV 集，逐张算采样矩形会把
        //   "哪张对应哪套 UV"再抄一遍 ⇒ 这里宁可多切一段（正确性优先），⛔ 不猜采样区域。
        bool fxSamplesTexture(const SDL_GPUTexture* tex) const {
            if (tex == nullptr) return false;
            for (std::uint32_t i = 0; i < fx_texture_count; ++i) {
                if (fx_texture[i] == tex) return true;
            }
            return false;
        }
        // ★ 覆盖账本的批号（入队那一刻的 `gpuRasterBatchTag()`；0 = 生产者没标）。
        //   flush **提交成功之后**用它回报"这条 draw 真的进了 render pass"。
        std::uint64_t batch_tag = 0;
        // ★ Phase 0（`LIFT_RENDER_PROF`）：入队时刻（`steady_clock` 绝对 ns；0 = 关档 ⇒ 零成本）。
        //   `rasterFlush` 用它估"drain 前 1 ms 内才入队"的份额（`tail_prep_ns`，顶点数加权）。
        std::uint64_t enqueue_ns = 0;
        // ---------------------------------------------------------------------------
        // ★ 诊断探针（`LIFT_GPU_FF_TEX=1`；`REQ-01M73P3GXW22Y467YGYPQSM571`）：入队时按 v0 的
        //   uv 从 **guest 像素**取同一 texel 的 4 字节（⛔ 不保存 guest 指针 —— 契约只允许在
        //   入队那一刻读），flush 提交成功之后再下载 GPU level 0 的同一 texel 对打。
        //   `armed == false` 时下面所有分支都不进（默认零成本）。
        struct FfProbe {
            bool armed = false;
            int x = 0;
            int y = 0;
            std::uint8_t guest[4] = {0, 0, 0, 0};
            std::uint32_t width = 0;
            std::uint32_t height = 0;
            std::uint32_t generation = 0;        // 入队时的 guest 内容版本（0 = 未知）
            std::uint32_t recorded = 0;          // 入队后后端记下的"已录版本"
            std::uint32_t upload_blocks = 0;     // 本次 ensureTexture 入队的上传块数（0 = 走了版本快路径）
            std::uint64_t guest_hash = 0;         // 入队那一刻 guest 整幅 level 0 的内容哈希
            std::size_t round = 0;                // 第几轮探针（1 = 首次上传那一轮；2 = 没重传那一轮）
            bool has_alpha = false;
            std::uint32_t serial = 0;
        };
        FfProbe probe;
    };

    // 帧内 staging arena：容量只增、**只在扩容时**付一次零初始化（摊薄）。
    // ★ 返回的是"本次写入起点"（调用方自己 memcpy 进去）；`staging_used_` 同时前移。
    // ★ `staging_.data()` 可能被下一次扩容搬家 ⇒ 只记 offset、⛔ 不存指针。
    bool reserveStaging(std::size_t bytes, std::uint8_t** out, std::string* err) {
        if (bytes == 0) {
            *out = staging_.data();
            return true;
        }
        if (bytes > 0xFFFFFFFFull || staging_used_ + bytes > 0xFFFFFFFFull) {
            if (err) *err = "SDL_GPU：一帧的 staging 超过 4 GiB";
            return false;
        }
        if (staging_used_ + bytes > staging_.size()) {
            std::size_t want = staging_.size() != 0 ? staging_.size() : (1u << 20);
            while (want < staging_used_ + bytes) want *= 2u;
            staging_.resize(want);
        }
        *out = staging_.data() + staging_used_;
        staging_used_ += bytes;
        return true;
    }

    // GPU 顶点缓冲 grow-only：入队时就长够，flush 里不再创建（把可失败点前移）。
    bool ensureVertexBuffer(Uint32 bytes, std::string* err) {
        if (bytes <= vertex_capacity_) return true;
        Uint32 want = vertex_capacity_ != 0 ? vertex_capacity_ : 4096u;
        while (want < bytes) {
            if (want > 0x80000000u) {
                want = bytes;
                break;
            }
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
            if (err) *err = "SDL_CreateGPUBuffer(vertex) 失败";
            return false;
        }
        return true;
    }

    // 纹理缓存：key = 纹理身份（serial / 指针）+ 尺寸 + alpha 语义；内容版本/哈希不变 ⇒ 不重传。
    // ★ 入队时把要上传的像素拷成 staging（⛔ 不保存 guest 指针），并**就地判**要不要切段：
    //   · 版本没变 ⇒ 不哈希、不重传（TITLE 的历史快路径，⛔ 不许砍）；
    //   · 版本变了 + 写区/版本链对得上 ⇒ 只传脏矩形（方案 C，字节数从"整幅"降到"这块"）；
    //   · 写区未知 ⇒ 整幅，并按整幅内容哈希比较（"版本变了但像素没变" ⇒ 不重传）；
    //   · 脏区与本段已入队、采样**同一纹理**的 draw 的采样矩形相交 ⇒ 在本边界**切段**（不提交）。
    bool ensureTexture(const GpuRasterTexture& t, SDL_GPUTexture** out, std::string* err) {
        if (t.format.bpp != 32) {
            if (err) *err = "SDL_GPU 纹理只支持 32bpp";
            return false;
        }
        if (!bgraLayout(t.format)) {
            if (err) *err = "SDL_GPU 纹理只支持 BGRA 内存布局（mask 不是 X8R8G8B8/A8R8G8B8）";
            return false;
        }
        static const std::uint8_t kWhite[4] = {255, 255, 255, 255};
        const std::uint8_t* pixels = t.pixels != nullptr ? t.pixels : kWhite;
        const std::uint32_t pitch = t.pixels != nullptr ? t.pitch : 4u;
        int width = t.width;
        int height = t.height;
        if (t.pixels == nullptr) {
            width = 1;
            height = 1;
        }
        if (width <= 0 || height <= 0 || pitch < static_cast<std::uint32_t>(width) * 4u) {
            if (err) *err = "SDL_GPU 纹理尺寸/步长非法";
            return false;
        }
        const bool has_alpha = t.format.amask != 0;
        // ★ 派生 mip 链（`REQ-01M73G2724479XAVS176WBZ65Q`）：SDL_GPU **不**替我们生成 mip
        //   （没有 glGenerateMipmap 对应物）⇒ 我们自己按 box filter 逐级算好、**逐级整级上传**；
        //   `num_levels` 必须 = 链长，sampler 的 `max_lod` 才取得到级（见 `samplerFor`）。
        //   ★ 策略与 CPU 一致：凡 32bpp 纹理都建整链（不按"这一批缩没缩小"逐批摇摆），
        //     否则同一张纹理会出现"CPU 有链、GPU 没链"的静默分叉。
        const std::uint32_t mip_levels = d3d9::mipLevelCount(static_cast<std::uint32_t>(width),
                                                             static_cast<std::uint32_t>(height));
        // ★ 身份键：serial != 0 时用进程级纹理 serial（⛔ 不用 arena 指针 / 状态块 EA —— 两者都会复用）；
        //   serial == 0（夹具的 1×1 白纹理）才退回 guest 指针键。
        const std::uint64_t key = gpuTextureCacheKey(t, width, height);
        auto it = textures_.find(key);
        const bool same_size = it != textures_.end() && it->second.texture != nullptr &&
                               it->second.width == static_cast<std::uint32_t>(width) &&
                               it->second.height == static_cast<std::uint32_t>(height);
        const std::uint32_t recorded = same_size ? it->second.recorded_generation : 0u;
        // ① 版本快路径：已**录进命令缓冲**的内容就是这个版本 ⇒ 不哈希、不重传。
        //   ★ 这里**不**看"还有没有未提交的上传"：本段里已入队 draw 看到的就是 staging 里的
        //     那份内容（录进命令缓冲后按提交序执行）⇒ 版本相同就意味着采样结果相同。
        if (same_size && t.generation != 0 && recorded == t.generation) {
            it->second.use = ++texture_use_;
            *out = it->second.texture;
            return true;
        }
        // ② 脏区判定（真后端与 Mock 共用 `gpuContentDirtyRegion`，⛔ 不要各写一份）。
        const GpuDirtyRegion dirty = gpuContentDirtyRegion(t, recorded, width, height);
        // ③ 整幅（或"够大"）时先做整幅内容哈希比较：版本变了但像素没变 ⇒ 不重传。
        //   ★ 小脏区故意**不**哈希（一整幅哈希正是历史 0.64 ms/条里的固定成本之一）；
        //   ★ `!same_size`（新纹理）也**不**哈希：没有可比对的旧哈希，算了也只能丢掉。
        std::uint64_t hash = 0;
        bool hash_valid = false;
        const std::size_t texel_area = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        const std::size_t dirty_area =
            static_cast<std::size_t>(dirty.rect.w) * static_cast<std::size_t>(dirty.rect.h);
        if (same_size && (dirty.whole || (texel_area != 0 && dirty_area * 2u >= texel_area))) {
            hash = hashPixels(pixels, pitch, width, height);
            hash_valid = true;
            if (it->second.hash != 0 && it->second.hash == hash) {
                // 版本变了但像素内容没变（例如 Unlock 后没改）⇒ 只更新版本，不重传。
                it->second.recorded_generation = t.generation;
                it->second.use = ++texture_use_;
                *out = it->second.texture;
                return true;
            }
        }
        // ④ 取/建 GPU 纹理
        SDL_GPUTexture* tex = it != textures_.end() ? it->second.texture : nullptr;
        if (tex == nullptr) {
            SDL_GPUTextureCreateInfo ci{};
            ci.type = SDL_GPU_TEXTURETYPE_2D;
            ci.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
            ci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
            ci.width = static_cast<Uint32>(width);
            ci.height = static_cast<Uint32>(height);
            ci.layer_count_or_depth = 1;
            ci.num_levels = mip_levels;
            ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
            tex = SDL_CreateGPUTexture(device_, &ci);
            if (tex == nullptr) {
                if (err) *err = std::string("SDL_CreateGPUTexture(texture) 失败：") + SDL_GetError();
                return false;
            }
            // ★ 立刻把新纹理挂回缓存：后面任何一步失败都不会留下悬垂指针（hash=0 ⇒ 下次重传）。
            TextureEntry& created = textures_[key];
            created.texture = tex;
            created.hash = 0;
            created.recorded_generation = 0;
            created.width = static_cast<std::uint32_t>(width);
            created.height = static_cast<std::uint32_t>(height);
        }
        // ⑤ 切段判定：只比**本段**已入队、且采样同一 GPU 纹理的 draw（纯函数判交）。
        //   ★ 新纹理不可能被已入队 draw 引用 ⇒ 首次上传天然不切。
        bool need_cut = false;
        {
            const Segment& seg = segments_.back();
            for (std::size_t i = seg.first_draw; i < queue_.size(); ++i) {
                const QueuedDraw& d = queue_[i];
                if (d.effect) {
                    // ★ effect draw 的两张纹理各有自己的 UV 集 ⇒ 采样区域取**整幅**（保守）：
                    //   只要这张纹理的内容在本段里变过 ⇒ 切段（正确性优先，⛔ 不猜采样区域）。
                    if (d.fxSamplesTexture(tex)) {
                        need_cut = true;
                        break;
                    }
                    continue;
                }
                if (!d.textured || d.texture != tex) continue;
                // ★ 有 mip 链时内容一变就等于**整张**变（派生级要整级重传）⇒ 一律切段；
                //   ⛔ 不能只按 dirty.rect 判交（那会让更早的 draw 采到旧的上层 mip）。
                if (mip_levels > 1u || gpuTexelRectsIntersect(dirty.rect, d.sample_rect)) {
                    need_cut = true;
                    break;
                }
            }
        }
        if (need_cut) {
            // ★ 切段 ≠ 提交：只是把命令缓冲在后面切开一个 copy 边界（新段从下一条 draw 起）。
            segments_.push_back(Segment{queue_.size(), {}});
            ++g_stats.cuts;
        }
        // ⑥ staging：**只拷脏区**，行**紧密排列**（pitch = w*4）。
        //   ⛔ 不要自己按 256 对齐：SDL 的 **Metal** 后端在 `METAL_UploadToTexture` 里**根本不读**
        //   `source->pixels_per_row` —— 它用 `BytesPerRow(destination->w, …)`（目标区域宽度）当行距
        //   （`src/gpu/metal/SDL_gpu_metal.m` @ release-3.4.18；同一个文件的 Download 路径**是**读的）。
        //   ⇒ staging 行距一旦比 w*4 宽，每行就错开 (行距 − w*4) 字节，整张纹理被削成横条
        //   （1280/1664/2048 宽的纹理 w*4 恰好 256 对齐 ⇒ 看不出来；1120x672 就必现）。
        //   ✅ **D3D12 反过来是读的**（`D3D12_UploadToTexture` 用 `pixels_per_row` 算 rowPitch，
        //   不对齐时它自己临时拷贝一份 256 对齐的）⇒ 这个坑只在 Metal 上炸。
        //   ⇒ 统一发**紧密**布局：Metal 正确、D3D12 走它自己的 temp-copy 路径（正确，代价是那次拷贝）。
        //   翻回去的判据：SDL 修好 `METAL_UploadToTexture` 之后才允许再依赖"有富余的行距"。
        const std::uint32_t row_pitch = static_cast<std::uint32_t>(dirty.rect.w) * 4u;
        const std::size_t stage_size = static_cast<std::size_t>(row_pitch) * static_cast<std::size_t>(dirty.rect.h);
        std::uint8_t* stage = nullptr;
        if (!reserveStaging(stage_size, &stage, err)) return false;
        PendingUpload up;
        up.texture = tex;
        up.rect = dirty.rect;
        up.staging_offset = staging_used_ - stage_size;
        up.size = stage_size;
        up.row_pitch = row_pitch;
        up.whole = dirty.whole;
        // ★ 有 mip 链的纹理一律不 cycle（D3D12 的 cycle 会换掉整张物理纹理，多级上传没法"cycle 一半"）。
        up.cycle = dirty.whole && mip_levels == 1u;
        for (int y = 0; y < dirty.rect.h; ++y) {
            const std::uint8_t* src_row = pixels +
                                          static_cast<std::size_t>(dirty.rect.y + y) * pitch +
                                          static_cast<std::size_t>(dirty.rect.x) * 4u;
            std::uint8_t* dst_row = stage + static_cast<std::size_t>(y) * static_cast<std::size_t>(row_pitch);
            std::memcpy(dst_row, src_row, static_cast<std::size_t>(dirty.rect.w) * 4u);
            if (!has_alpha) {
                // guest X8R8G8B8：X 字节不是 alpha。CPU 侧按 amask==0 ⇒ alpha=255。
                for (int x = 0; x < dirty.rect.w; ++x) dst_row[x * 4 + 3] = 255;
            }
        }
        segments_.back().uploads.push_back(std::move(up));
        ++g_stats.uploads;
        if (dirty.whole) ++g_stats.full_uploads;
        // ⑥b 派生 mip：**从完整 level 0**（`pixels`，不是 dirty 区）box filter 逐级算，逐级整级上传。
        //    ★ 顺序：level 0 的脏区上传已经入队在前 ⇒ 链随后覆盖。
        if (mip_levels > 1u) {
            const std::uint32_t w0 = static_cast<std::uint32_t>(width);
            const std::uint32_t h0 = static_cast<std::uint32_t>(height);
            const std::uint64_t chain_bytes = d3d9::mipChainBytes(w0, h0, 32u);
            if (chain_bytes == 0u || chain_bytes > 0x40000000ull) {
                if (err) *err = "SDL_GPU：派生 mip 链字节数非法";
                return false;
            }
            mip_scratch_.assign(static_cast<std::size_t>(chain_bytes), 0u);
            for (std::uint32_t lvl = 1u; lvl < mip_levels; ++lvl) {
                const std::uint32_t sw = d3d9::mipLevelWidth(w0, lvl - 1u);
                const std::uint32_t sh = d3d9::mipLevelHeight(h0, lvl - 1u);
                const std::uint32_t spitch = (lvl == 1u) ? pitch : d3d9::mipLevelPitch(w0, 32u, lvl - 1u);
                const std::uint8_t* s = (lvl == 1u) ? pixels
                                                    : mip_scratch_.data() +
                                                          d3d9::mipLevelOffset(w0, h0, 32u, lvl - 1u);
                const std::uint32_t dw = d3d9::mipLevelWidth(w0, lvl);
                const std::uint32_t dh = d3d9::mipLevelHeight(h0, lvl);
                const std::uint32_t dpitch = d3d9::mipLevelPitch(w0, 32u, lvl);
                d3d9::mipDownsampleBox(s, sw, sh, spitch, mip_scratch_.data() + d3d9::mipLevelOffset(w0, h0, 32u, lvl),
                                       dw, dh, dpitch, 4u);
            }
            for (std::uint32_t lvl = 1u; lvl < mip_levels; ++lvl) {
                const std::uint32_t dw = d3d9::mipLevelWidth(w0, lvl);
                const std::uint32_t dh = d3d9::mipLevelHeight(h0, lvl);
                const std::uint32_t dpitch = d3d9::mipLevelPitch(w0, 32u, lvl);
                const std::size_t lvl_bytes = static_cast<std::size_t>(dpitch) * dh;
                std::uint8_t* stage2 = nullptr;
                if (!reserveStaging(lvl_bytes, &stage2, err)) return false;
                const std::uint8_t* src_lvl =
                    mip_scratch_.data() + d3d9::mipLevelOffset(w0, h0, 32u, lvl);
                std::memcpy(stage2, src_lvl, lvl_bytes);
                if (!has_alpha) {
                    // 与 level 0 同口径：guest X8R8G8B8 的 X 字节不是 alpha ⇒ 派生级也按 255。
                    for (std::uint32_t y = 0; y < dh; ++y) {
                        std::uint8_t* row = stage2 + static_cast<std::size_t>(y) * dpitch;
                        for (std::uint32_t x = 0; x < dw; ++x) row[x * 4u + 3u] = 255;
                    }
                }
                PendingUpload mup;
                mup.texture = tex;
                mup.mip_level = lvl;
                mup.rect = GpuTexelRect{0, 0, static_cast<int>(dw), static_cast<int>(dh)};
                mup.staging_offset = staging_used_ - lvl_bytes;
                mup.size = lvl_bytes;
                mup.row_pitch = dpitch;
                mup.whole = false;
                mup.cycle = false;
                segments_.back().uploads.push_back(std::move(mup));
                ++g_stats.uploads;
            }
        }
        // ⑦ 记账：这一版的内容**即将**进 GPU（录进命令缓冲），所以 recorded = 这个版本。
        TextureEntry& e = textures_[key];
        e.texture = tex;
        e.width = static_cast<std::uint32_t>(width);
        e.height = static_cast<std::uint32_t>(height);
        e.recorded_generation = t.generation;
        // ★ 脏矩形上传后 GPU 内容 == guest 内容，但没重算整幅哈希 ⇒ 0（下次整幅一律重传）。
        e.hash = hash_valid ? hash : 0;
        e.pending = true;
        e.use = ++texture_use_;
        *out = tex;
        return true;
    }

    void evictTextures() {
        // 只防失控增长：超过 128 个纹理就回收最久未用的。
        // ★ 待上传 / 被本帧队列引用的纹理不回收（否则 flush 会写到已释放的句柄）。
        constexpr std::size_t kMaxTextures = 128;
        while (textures_.size() > kMaxTextures) {
            auto victim = textures_.end();
            for (auto it = textures_.begin(); it != textures_.end(); ++it) {
                if (it->second.pending) continue;
                if (victim == textures_.end() || it->second.use < victim->second.use) victim = it;
            }
            if (victim == textures_.end()) return;  // 全都在用（罕见）：宁可不回收
            if (victim->second.texture != nullptr) SDL_ReleaseGPUTexture(device_, victim->second.texture);
            textures_.erase(victim);
        }
    }

    SDL_GPUSampler* samplerFor(const GpuSampler& s, std::string* err) {
        // ★ `mipmap` 也进键：`MIPFILTER=NONE`（D3DTEXF_NONE）与启用 mip 的批用**两个**
        //   sampler（`max_lod = 0` vs 1000）。⛔ 它不能靠"一张纹理一档"表达 —— 那是纹理属性，
        //   而 `max_lod` 是 **per-sampler** 字段（见 `SDL_GPUSamplerCreateInfo`）。
        const std::uint32_t key = static_cast<std::uint32_t>(s.address_u) |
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
        // ★ 两档 sampler（缓存键带 `mipmap` 位）：
        //   · `MIPFILTER != NONE` ⇒ `max_lod = 1000`（按 LOD 选级；`mipmap_mode = NEAREST` = 最近级）；
        //   · `MIPFILTER == NONE`（`D3DTEXF_NONE` = "disables mipmapping"）⇒ **只采 level 0**。
        //   ⛔ 不要再写"表达不了"：`max_lod` 是 per-sampler 字段，sampler 按批建。
        //
        // ★ 为什么"只采 level 0"写 `max_lod = 0.49`（而不是 0）：Vulkan / D3D12 的采样先算
        //   `λ' = clamp(λ, min_lod, max_lod)`，再按 `λ' <= 0` 选 **MAG** 过滤、否则选 **MIN**。
        //   · `max_lod = 0` ⇒ 连缩小采样也被钳成 λ'=0 ⇒ 走 MAG 过滤（**MINFILTER 整个失效**）。
        //     实测（4:1 缩小、MAG=POINT + MIN=LINEAR）：`max_lod=0` 与 MIN=POINT 像素相同。
        //   · `max_lod = 0.49` ∈ (0, 0.5) ⇒ λ<=0（放大 / 1:1）时 λ'=λ ⇒ 仍选 MAG（正确）；
        //     λ>0（缩小）时 λ'∈(0,0.49] ⇒ 选 MIN，且最近级 round(λ') = 0（只采 level 0）。
        //   这是"只关选级、不关 MINFILTER"的最小表达 —— D3D9 的 `MIPFILTER=NONE` 正是这个语义。
        //   守卫：`d3d9p/min-filter` 的缩小臂（MIN=POINT 20 vs LINEAR 17 必须不同）+
        //   `d3d9p/mip-levels` 的 `MIPFILTER=NONE` 臂（4:1 ⇒ level 0 的 0，而不是 level 2 的 33）。
        constexpr float kNoMipMaxLod = 0.49f;
        si.min_lod = 0.0f;
        si.max_lod = s.mipmap ? 1000.0f : kNoMipMaxLod;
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

    // ★ 只毁**颜色镜像**（换 target 走这条）：depth 与 `pipelines_` 的存活期与 color target **无关** ——
    //   D3D9 的深度缓冲属设备（`Clear(ZBUFFER)` 之外不清），而 pipeline 的 color/depth 格式是常量
    //   （`pipelineFor`：B8G8R8A8_UNORM / D32_FLOAT）。RTT 让换 target 变成每帧 ≥2 次
    //   （`REQ-01M79MSMWGFEKF8J7C7VYWS4YP`）⇒ 这里顺手毁 depth / 清 pipeline 就是每帧重建。
    void destroyColorTarget() {
        if (target_ != nullptr) SDL_ReleaseGPUTexture(device_, target_);
        target_ = nullptr;
    }

    // ★ 全毁（设备销毁 / `rasterDiscardTarget`）：颜色 + 深度 + 全部 graphics pipeline。
    //   ⛔ 不要拿它做"换 target"（见 `destroyColorTarget` 的注释）。
    void destroyTargets() {
        destroyColorTarget();
        if (depth_ != nullptr) SDL_ReleaseGPUTexture(device_, depth_);
        depth_ = nullptr;
        depth_w_ = 0;
        depth_h_ = 0;
        for (auto& [k, p] : pipelines_) SDL_ReleaseGPUGraphicsPipeline(device_, p);
        pipelines_.clear();
        for (auto& [k, p] : fx_pipelines_) SDL_ReleaseGPUGraphicsPipeline(device_, p);
        fx_pipelines_.clear();
        // ★ 叠层混合绘制的 device 对象（管线只依赖 swapchain 格式，见 `releaseOverlayGpu` 的注释）。
        releaseOverlayGpu();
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

    // 建一条 graphics pipeline（固定功能批与 effect 批共用这一份：只差 shader / 属性表 / stride）。
    SDL_GPUGraphicsPipeline* buildPipeline(SDL_GPUShader* vs, SDL_GPUShader* ps,
                                          const SDL_GPUVertexAttribute* attrs, Uint32 attr_count,
                                          Uint32 stride, const GpuRasterState& state, const char* what,
                                          std::string* err) {
        SDL_GPUColorTargetDescription color{};
        color.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
        if (state.blend) {
            SDL_GPUBlendFactor sc = SDL_GPU_BLENDFACTOR_ONE;
            SDL_GPUBlendFactor dc = SDL_GPU_BLENDFACTOR_ZERO;
            SDL_GPUBlendFactor sa = SDL_GPU_BLENDFACTOR_ONE;
            SDL_GPUBlendFactor da = SDL_GPU_BLENDFACTOR_ZERO;
            SDL_GPUBlendOp cop = SDL_GPU_BLENDOP_ADD;
            SDL_GPUBlendOp aop = SDL_GPU_BLENDOP_ADD;
            if (!sdlBlendFactor(state.src_blend, &sc) || !sdlBlendFactor(state.dst_blend, &dc) ||
                !sdlBlendFactor(state.src_blend_alpha, &sa) || !sdlBlendFactor(state.dst_blend_alpha, &da) ||
                !sdlBlendOp(state.blend_op, &cop) || !sdlBlendOp(state.blend_op_alpha, &aop)) {
                if (err) *err = "SDL_GPU 不支持该 blend factor/op 组合";
                return nullptr;
            }
            color.blend_state.enable_blend = true;
            color.blend_state.src_color_blendfactor = sc;
            color.blend_state.dst_color_blendfactor = dc;
            color.blend_state.color_blend_op = cop;
            color.blend_state.src_alpha_blendfactor = sa;
            color.blend_state.dst_alpha_blendfactor = da;
            color.blend_state.alpha_blend_op = aop;
        }
        color.blend_state.enable_color_write_mask = state.color_write != 0xFu;
        color.blend_state.color_write_mask = sdlColorMask(state.color_write);
        SDL_GPUVertexBufferDescription vb{};
        vb.slot = 0;
        vb.pitch = stride;
        vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUVertexInputState vin{};
        vin.vertex_buffer_descriptions = &vb;
        vin.num_vertex_buffers = 1;
        vin.vertex_attributes = attrs;
        vin.num_vertex_attributes = attr_count;
        SDL_GPUGraphicsPipelineCreateInfo ci{};
        ci.vertex_shader = vs;
        ci.fragment_shader = ps;
        if (ci.vertex_shader == nullptr || ci.fragment_shader == nullptr) {
            if (err) *err = std::string("SDL_GPU ") + what + " 程序不可用";
            return nullptr;
        }
        ci.vertex_input_state = vin;
        ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_CLOCKWISE;
        ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        ci.depth_stencil_state.compare_op = ztestAlways() ? SDL_GPU_COMPAREOP_ALWAYS : compareOp(state.depth_func);
        ci.depth_stencil_state.enable_depth_test = state.depth_test;
        ci.depth_stencil_state.enable_depth_write = state.depth_test && state.depth_write;
        ci.target_info.color_target_descriptions = &color;
        ci.target_info.num_color_targets = 1;
        ci.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
        ci.target_info.has_depth_stencil_target = true;
        SDL_GPUGraphicsPipeline* p = SDL_CreateGPUGraphicsPipeline(device_, &ci);
        if (p == nullptr) {
            if (err) *err = std::string("SDL_CreateGPUGraphicsPipeline 失败：") + SDL_GetError();
            return nullptr;
        }
        ++g_stats.pipelines_created;
        return p;
    }

    // 固定功能批的 pipeline（顶点 = `Vertex`：pos / color / 一套 uv）。
    SDL_GPUGraphicsPipeline* pipelineFor(const GpuRasterState& state, bool textured, std::string* err) {
        const std::uint64_t key = pipelineKey(state, textured);
        auto it = pipelines_.find(key);
        if (it != pipelines_.end()) return it->second;
        SDL_GPUVertexAttribute attrs[4]{};
        attrs[0].location = 0;
        attrs[0].buffer_slot = 0;
        attrs[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
        attrs[0].offset = 0;
        attrs[1].location = 1;
        attrs[1].buffer_slot = 0;
        attrs[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4;
        attrs[1].offset = sizeof(float) * 3;
        attrs[2].location = 2;
        attrs[2].buffer_slot = 0;
        attrs[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        attrs[2].offset = sizeof(float) * 7;
        // 3 = `invw`（逐顶点 1/w；MSL 的 [[attribute(3)]] / DXBC 的 TEXCOORD3）
        attrs[3].location = 3;
        attrs[3].buffer_slot = 0;
        attrs[3].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT;
        attrs[3].offset = sizeof(float) * 9;
        SDL_GPUShader* ps = textured ? texShaderFor(state.tex_mode) : pixel_shader_;
        SDL_GPUGraphicsPipeline* p =
            buildPipeline(vertex_shader_, ps, attrs, 4, sizeof(Vertex), state, "纹理片元置换", err);
        if (p == nullptr) return nullptr;
        pipelines_[key] = p;
        return p;
    }

    // ★ effect draw 的 pipeline（P2 / P3）：顶点 = `FxVertex`（两套 uv），片元 = FX pass 程序，
    //   每个程序自己声明 sampler 数（见 `kFxEntries`）+ 1 个 uniform（常量表）。
    //   ★ 与固定功能 pipeline **不共用缓存键**（分开的 map ⇒ 不可能撞）。
    SDL_GPUGraphicsPipeline* pipelineForEffect(GpuEffectProgram program, const GpuRasterState& state,
                                               std::string* err) {
        // ★ 键里给程序号留 **3 位**（8 个程序）：`kFxEntries` 目前 5 条，⛔ 不要用 `*4` 那种
        //   "刚好够用"的步长 —— 加第 5 个程序时它会与下一个 pipelineKey 撞进同一格。
        const std::uint64_t key = pipelineKey(state, /*textured=*/false) * 8u +
                                  static_cast<std::uint64_t>(program) + 1u;
        auto it = fx_pipelines_.find(key);
        if (it != fx_pipelines_.end()) return it->second;
        const std::uint32_t index = static_cast<std::uint32_t>(program);
        if (index >= kFxEntryCount) {
            if (err) *err = "SDL_GPU：未知的 effect 程序";
            return nullptr;
        }
        SDL_GPUVertexAttribute attrs[5]{};
        attrs[0].location = 0;
        attrs[0].buffer_slot = 0;
        attrs[0].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3;
        attrs[0].offset = 0;
        attrs[1].location = 1;
        attrs[1].buffer_slot = 0;
        attrs[1].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4;
        attrs[1].offset = sizeof(float) * 3;
        attrs[2].location = 2;
        attrs[2].buffer_slot = 0;
        attrs[2].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        attrs[2].offset = sizeof(float) * 7;
        attrs[3].location = 3;
        attrs[3].buffer_slot = 0;
        attrs[3].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2;
        attrs[3].offset = sizeof(float) * 9;
        // 4 = `invw`（逐顶点 1/w；MSL 的 [[attribute(4)]] / DXBC 的 TEXCOORD4）
        attrs[4].location = 4;
        attrs[4].buffer_slot = 0;
        attrs[4].format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT;
        attrs[4].offset = sizeof(float) * 11;
        SDL_GPUGraphicsPipeline* p = buildPipeline(fx_vertex_shader_, fx_pixel_shaders_[index], attrs, 5,
                                                   sizeof(FxVertex), state, "effect", err);
        if (p == nullptr) return nullptr;
        fx_pipelines_[key] = p;
        return p;
    }

    // -----------------------------------------------------------------------------------
    // 诊断（`LIFT_GPU_ZTEST=always`）：把深度比较强制成 ALWAYS —— **下一层判据**，不是修复
    // -----------------------------------------------------------------------------------
    // ★ 用途（`REQ-01M73P3GXW22Y467YGYPQSM571` 的 D1 被否掉之后的判别实验）：
    //   GPU 光栅化臂整层丢 FF 纹理批；纹理副本已用 `LIFT_GPU_FF_TEX` 证明与 guest 逐字节相同
    //   ⇒ 下一次要分的是"**片元被深度判掉**"还是"片元根本没到 target / 采样错"。
    //   ALWAYS 让深度测试**完全不拒片元**：角色区从 0 变非 0 ⇒ 深度是机制；仍 0 ⇒ 深度被否掉。
    // ★ ⛔ 不是修复：缺省关闭、env 不设时与原行为逐指令相同（只是多读一次 static bool）。
    // ★ 诊断（`LIFT_GPU_DEPTH_CLEAR=frame`）：每个 flush 的第一段都把深度清成 1.0。
    //   用途 = 验证"深度附件只在 `rasterPrepare` 建 target 时清过一次"这条根因：
    //   `d3d9::clear(ZBUFFER)` 的 arm 走的是 `m->gpuRaster()->rasterRequestDepthClear(z)`，而
    //   `SdlWindow`（present_sdl）曾经**没有转发**这个虚函数 ⇒ 后端拿到的一直是基类 no-op
    //   （`REQ-01M73P3GXW22Y467YGYPQSM571` 已修；本单又给转发补上了 z）。
    //   ⛔ 缺省关闭、不是修复（真修法已落地：转发补在 SdlWindow + z 全链传值）。
    static bool depthClearEveryFlush() {
        static const bool on = [] {
            const char* v = std::getenv("LIFT_GPU_DEPTH_CLEAR");
            const bool want = v != nullptr && std::strcmp(v, "frame") == 0;
            if (want) {
                std::fprintf(stderr, "[gpu-depth] mode=clear-every-flush（诊断；⛔ 不是修复）\n");
            }
            return want;
        }();
        return on;
    }

    static bool ztestAlways() {        static const bool on = [] {
            const char* v = std::getenv("LIFT_GPU_ZTEST");
            const bool want = v != nullptr && std::strcmp(v, "always") == 0;
            if (want) {
                std::fprintf(stderr, "[gpu-ztest] compare_op=ALWAYS（诊断覆盖：深度不拒片元；⛔ 不是修复）\n");
            }
            return want;
        }();
        return on;
    }

    SDL_GPUShader* texShaderFor(GpuTexMode mode) const {
        for (std::size_t i = 0; i < kTexEntryCount; ++i) {
            if (kTexEntries[i].mode == mode) return pixel_shaders_tex_[i];
        }
        return nullptr;
    }

    static SDL_GPUCompareOp compareOp(std::uint32_t f) {
        switch (f) {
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

#if defined(_WIN32)
    bool createShaders(std::string* err) {
        ID3DBlob* vsb = nullptr;
        ID3DBlob* psb = nullptr;
        ID3DBlob* errors = nullptr;
        const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
        if (FAILED(D3DCompile(kShaderSource, std::strlen(kShaderSource), "d3d9_gpu.hlsl", nullptr, nullptr, "VSMain",
                              "vs_5_1", flags, 0, &vsb, &errors))) {
            if (err) *err = std::string("D3DCompile(VS) 失败：") + (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            if (errors) errors->Release();
            return false;
        }
        if (errors) { errors->Release(); errors = nullptr; }
        auto make = [&](ID3DBlob* b, SDL_GPUShaderStage stage, const char* entry, Uint32 samplers,
                        Uint32 uniforms = 0) -> SDL_GPUShader* {
            SDL_GPUShaderCreateInfo ci{};
            ci.code = static_cast<const Uint8*>(b->GetBufferPointer());
            ci.code_size = b->GetBufferSize();
            ci.entrypoint = entry;
            ci.format = kShaderFormat;
            ci.stage = stage;
            ci.num_samplers = samplers;
            ci.num_uniform_buffers = uniforms;
            return SDL_CreateGPUShader(device_, &ci);
        };
        vertex_shader_ = make(vsb, SDL_GPU_SHADERSTAGE_VERTEX, "VSMain", 0);
        vsb->Release();
        if (FAILED(D3DCompile(kShaderSource, std::strlen(kShaderSource), "d3d9_gpu.hlsl", nullptr, nullptr, "PSMain",
                              "ps_5_1", flags, 0, &psb, &errors))) {
            if (err) *err = std::string("D3DCompile(PS) 失败：") + (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            if (errors) errors->Release();
            return false;
        }
        if (errors) { errors->Release(); errors = nullptr; }
        pixel_shader_ = make(psb, SDL_GPU_SHADERSTAGE_FRAGMENT, "PSMain", 0);
        psb->Release();
        bool ok = vertex_shader_ != nullptr && pixel_shader_ != nullptr;
        for (std::size_t i = 0; i < kTexEntryCount; ++i) {
            ID3DBlob* ps = nullptr;
            if (FAILED(D3DCompile(kShaderSource, std::strlen(kShaderSource), "d3d9_gpu.hlsl", nullptr, nullptr,
                                  kTexEntries[i].entry, "ps_5_1", flags, 0, &ps, &errors))) {
                if (err) *err = std::string("D3DCompile(") + kTexEntries[i].entry + ") 失败：" +
                                (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                if (errors) errors->Release();
                ok = false;
                continue;
            }
            if (errors) { errors->Release(); errors = nullptr; }
            pixel_shaders_tex_[i] = make(ps, SDL_GPU_SHADERSTAGE_FRAGMENT, kTexEntries[i].entry, 1);
            ps->Release();
            if (pixel_shaders_tex_[i] == nullptr) ok = false;
        }
        // ---- effect 程序（P2/P3）：每个程序的 sampler 数见 `kFxEntries` + 1 个 uniform（常量表）----
        {
            ID3DBlob* fxvs = nullptr;
            if (FAILED(D3DCompile(kShaderSource, std::strlen(kShaderSource), "d3d9_gpu.hlsl", nullptr, nullptr,
                                  "FxVSMain", "vs_5_1", flags, 0, &fxvs, &errors))) {
                if (err) *err = std::string("D3DCompile(FxVSMain) 失败：") +
                                (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                if (errors) errors->Release();
                return false;
            }
            if (errors) { errors->Release(); errors = nullptr; }
            fx_vertex_shader_ = make(fxvs, SDL_GPU_SHADERSTAGE_VERTEX, "FxVSMain", 0);
            fxvs->Release();
            if (fx_vertex_shader_ == nullptr) ok = false;
        }
        for (std::size_t i = 0; i < kFxEntryCount; ++i) {
            ID3DBlob* ps = nullptr;
            if (FAILED(D3DCompile(kShaderSource, std::strlen(kShaderSource), "d3d9_gpu.hlsl", nullptr, nullptr,
                                  kFxEntries[i].entry, "ps_5_1", flags, 0, &ps, &errors))) {
                if (err) *err = std::string("D3DCompile(") + kFxEntries[i].entry + ") 失败：" +
                                (errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                if (errors) errors->Release();
                ok = false;
                continue;
            }
            if (errors) { errors->Release(); errors = nullptr; }
            fx_pixel_shaders_[i] =
                make(ps, SDL_GPU_SHADERSTAGE_FRAGMENT, kFxEntries[i].entry, kFxEntries[i].samplers, 1);
            ps->Release();
            if (fx_pixel_shaders_[i] == nullptr) ok = false;
        }
        if (!ok) {
            if (err && err->empty()) *err = std::string("SDL_CreateGPUShader(DXBC) 失败：") + SDL_GetError();
            return false;
        }
        return true;
    }
#elif defined(__APPLE__)
    bool createShaders(std::string* err) {
        auto make = [&](const char* entry, SDL_GPUShaderStage stage, Uint32 samplers,
                        Uint32 uniforms = 0) -> SDL_GPUShader* {
            SDL_GPUShaderCreateInfo ci{};
            ci.code = reinterpret_cast<const Uint8*>(kShaderSource);
            ci.code_size = std::strlen(kShaderSource);
            ci.entrypoint = entry;
            ci.format = kShaderFormat;
            ci.stage = stage;
            ci.num_samplers = samplers;
            ci.num_uniform_buffers = uniforms;
            return SDL_CreateGPUShader(device_, &ci);
        };
        vertex_shader_ = make("VSMain", SDL_GPU_SHADERSTAGE_VERTEX, 0);
        pixel_shader_ = make("PSMain", SDL_GPU_SHADERSTAGE_FRAGMENT, 0);
        bool ok = vertex_shader_ != nullptr && pixel_shader_ != nullptr;
        for (std::size_t i = 0; i < kTexEntryCount; ++i) {
            pixel_shaders_tex_[i] = make(kTexEntries[i].entry, SDL_GPU_SHADERSTAGE_FRAGMENT, 1);
            if (pixel_shaders_tex_[i] == nullptr) ok = false;
        }
        // ---- effect 程序（P2/P3）：每个程序的 sampler 数见 `kFxEntries` + 1 个 uniform（常量表）----
        fx_vertex_shader_ = make("FxVSMain", SDL_GPU_SHADERSTAGE_VERTEX, 0);
        if (fx_vertex_shader_ == nullptr) ok = false;
        for (std::size_t i = 0; i < kFxEntryCount; ++i) {
            fx_pixel_shaders_[i] = make(kFxEntries[i].entry, SDL_GPU_SHADERSTAGE_FRAGMENT,
                                       kFxEntries[i].samplers, 1);
            if (fx_pixel_shaders_[i] == nullptr) ok = false;
        }
        if (!ok) {
            if (err) *err = std::string("SDL_CreateGPUShader(MSL) 失败：") + SDL_GetError();
            return false;
        }
        return true;
    }
#else
    bool createShaders(std::string*) { return false; }
#endif

    void shutdown() {
        if (device_ == nullptr) return;
        // ★ 窗口 claim 必须在 SDL_DestroyWindow 之前释放（调用方保证这个顺序）；
        //   设备销毁也必须在 release 之后。
        queue_.clear();
        queued_vertices_ = 0;
        queued_vertex_bytes_ = 0;
        segments_.assign(1, Segment{});
        staging_used_ = 0;
        staging_.clear();
        for (auto& kv : textures_) {
            kv.second.pending = false;
        }
        directDetachWindow();   // 当前叠层纹理在这里退役（⛔ 不释放）
        destroyTargets();
        // ★ 退役叠层纹理的**唯一**释放点：设备销毁之前（当前 + 扩容 / 关叠层留下的全部）。
        releaseRetiredOverlayTextures();
        if (vertex_buffer_ != nullptr) SDL_ReleaseGPUBuffer(device_, vertex_buffer_);
        vertex_buffer_ = nullptr;
        for (auto& [k, e] : textures_) {
            if (e.texture != nullptr) SDL_ReleaseGPUTexture(device_, e.texture);
        }
        textures_.clear();
        for (auto& [k, s] : samplers_) {
            if (s != nullptr) SDL_ReleaseGPUSampler(device_, s);
        }
        samplers_.clear();
        if (vertex_shader_ != nullptr) SDL_ReleaseGPUShader(device_, vertex_shader_);
        if (pixel_shader_ != nullptr) SDL_ReleaseGPUShader(device_, pixel_shader_);
        for (SDL_GPUShader*& ps : pixel_shaders_tex_) {
            if (ps != nullptr) SDL_ReleaseGPUShader(device_, ps);
            ps = nullptr;
        }
        if (fx_vertex_shader_ != nullptr) SDL_ReleaseGPUShader(device_, fx_vertex_shader_);
        for (SDL_GPUShader*& ps : fx_pixel_shaders_) {
            if (ps != nullptr) SDL_ReleaseGPUShader(device_, ps);
            ps = nullptr;
        }
        fx_vertex_shader_ = nullptr;
        if (g_live_effect_raster == this) g_live_effect_raster = nullptr;
        vertex_shader_ = nullptr;
        pixel_shader_ = nullptr;
        SDL_DestroyGPUDevice(device_);
        device_ = nullptr;
    }

    SDL_GPUDevice* device_ = nullptr;
    SDL_GPUShader* vertex_shader_ = nullptr;
    SDL_GPUShader* pixel_shader_ = nullptr;
    SDL_GPUShader* pixel_shaders_tex_[kTexEntryCount] = {};
    // ★ P2：effect 的程序（下标 = `GpuEffectProgram` 的整数值）+ 直通 VS（带第二套 UV 属性）。
    SDL_GPUShader* fx_vertex_shader_ = nullptr;
    // ★ 下标 = `GpuEffectProgram` 的整数值 ⇒ 长度必须 = `kFxEntryCount`（static_assert 在表边）
    SDL_GPUShader* fx_pixel_shaders_[kFxEntryCount] = {};
    SDL_GPUTexture* target_ = nullptr;
    SDL_GPUTexture* depth_ = nullptr;
    SDL_GPUBuffer* vertex_buffer_ = nullptr;
    Uint32 vertex_capacity_ = 0;
    std::map<std::uint64_t, SDL_GPUGraphicsPipeline*> pipelines_;
    std::map<std::uint64_t, SDL_GPUGraphicsPipeline*> fx_pipelines_;  // effect 程序（与上面分开，⛔ 不撞键）
    std::map<std::uint64_t, TextureEntry> textures_;
    std::map<std::uint32_t, SDL_GPUSampler*> samplers_;
    std::uint64_t texture_use_ = 0;
    // ★ 诊断探针（`LIFT_GPU_FF_TEX`）：已经采过的纹理键 / 上限。
    //   上限 = "每轮每条纹理一次、最多 4 条 / 只采前 2 轮"：第 1 轮证明**首次上传**的内容对不对，
    //   第 2 轮证明**没重传的那一帧**（`up=0`、版本没变的快路径）GPU 副本是否仍等于 guest。
    static constexpr std::size_t kFfProbeMax = 4;
    static constexpr std::size_t kFfProbeRounds = 2;
    std::vector<std::uint64_t> ff_probe_keys_;
    std::size_t ff_probe_round_ = 0;
    int width_ = 0;
    int height_ = 0;
    bool alpha_ = false;
    // ★ 深度附件的身份 = **尺寸**（格式恒 D32_FLOAT）。与 `width_/height_` 分开记：
    //   color target 换尺寸/格式时才需要重建 depth；同尺寸换 target 复用同一份 depth
    //   （D3D9 的深度属设备、不随 color target 变，见 `REQ-01M79MSMWGFEKF8J7C7VYWS4YP`）。
    int depth_w_ = 0;
    int depth_h_ = 0;
    // ★ 镜像身份：这块 target 对应的 guest 像素基址（nullptr = 不知道/不参与判断）。
    //   基址 / 尺寸 / 格式任一变化 ⇒ 换 target（先 flush + 回读旧目标，见 rasterPrepare）。
    const std::uint8_t* target_base_ = nullptr;
    std::uint32_t target_pitch_ = 0;   // guest 行距（32bpp ⇒ width*4）
    SurfaceFormat target_format_{};    // 建 target 时的完整格式（⛔ 只比 bpp+alpha 会漏通道差异）
    // ★ 合批队列：只保存 CPU 拷贝的顶点 + 状态 + GPU 句柄（⛔ 不保存 guest 像素指针）。
    std::vector<QueuedDraw> queue_;
    // ★ 方案 C 的段：内容变更边界把命令缓冲切开（copy→render→copy→render…），但只有 flush 才提交。
    //   `segments_` 恒非空；`segments_[0].first_draw == 0`。
    std::vector<Segment> segments_ = std::vector<Segment>(1);
    // 帧内 staging arena（见 reserveStaging）；flush 成功或 discard 后 `staging_used_ = 0`。
    std::vector<std::uint8_t> staging_;
    std::size_t staging_used_ = 0;
    // ★ 派生 mip 的中间缓冲（等级链，按 `mipLevelOffset` 排）：容量只增、跨上传复用，
    //   ⛔ 不放 staging_（staging 只放**要上传的字节**，混用会让 offset 记账变复杂）。
    std::vector<std::uint8_t> mip_scratch_;
    std::size_t queued_vertices_ = 0;
    std::size_t queued_vertex_bytes_ = 0;  // 顶点缓冲里已经排到的**字节**位置（两种 stride 混排）
    bool need_depth_clear_ = true;
    // ★ 清深度用的 z（`REQ-01M6RMVJTTM8PDNXB39TVJ40WN`）：由 `rasterRequestDepthClear(z)` 逐位存下，
    //   flush 时**原样**进第一个 render pass 的 `clear_depth`。缺省 1.0 = D3D9 / 新建深度附件的初值
    //   （`rasterPrepare` 建/重建 depth 时回到 1.0，那条路不是 guest 的 Clear）。
    float need_depth_clear_z_ = 1.0f;
    // ★ 全幅 **color** clear 的 arm（`REQ-01M7W2FR9EJEMG2QDMZNG6N7WV`）：`d3d9::clear` 在
    //   "目标 == 当前镜像 + `Count==0`" 时调 `rasterRequestColorClear`，由本后端的**下一个 render pass**
    //   用 `LOADOP_CLEAR` 落地。⛔ 与深度版的三点不同（见 `gpu_raster.h` 的同名注释）：
    //   · `color_clear_target_` = arm 那一刻的镜像身份 ⇒ **换 target 必须丢弃**（颜色多清一次 = 把刚画好的
    //     RT 清成纯色）；`rasterPrepare` / `rasterSyncFromGuest` / `rasterDiscardTarget` 三条路各丢一次；
    //   · 每次 arm **覆盖**清值（颜色不幂等）。
    bool need_color_clear_ = false;
    std::uint32_t color_clear_bgra_ = 0;         // BGRA8，逐位（`ddraw::storePixel` 的字节序）
    const void* color_clear_target_ = nullptr;   // arm 时的 `target_base_`（换 target 即作废）
    bool color_clear_drop_warned_ = false;       // 丢弃/失配只出声一次（⛔ 不每帧刷屏）
    // ★ dirty_ = 「**已提交**但尚未读回 guest」；队列/未提交上传也算脏 —— 对外只暴露
    //   `rasterDirty() = dirty_ || !queue_.empty() || hasPendingUploads()`（见 gpu_raster.h 的语义）。
    //   ★ **Phase B 起它同时覆盖"待执行的 color clear"**：`rasterRequestColorClear` 直接置真
    //     （= "target 可能 != guest"）。所以 clear-only 的 flush 之后它仍为真 —— 那一帧 target 里是
    //     清色、guest 还是旧的，任何 `!rasterDirty() ⇒ 拿 guest 覆盖 target` 的路径都必须被挡住。
    //     ⛔ 不要把这两行拆开：arm 不置真 = 清色被下一次 `rasterSyncFromGuest` 静默盖掉。
    bool dirty_ = false;
    std::string name_;
    // ---- GPU 直出（窗口 swapchain）----
    SDL_Window* window_ = nullptr;
    bool claimed_ = false;
    // 本帧的最新像素是否已经在 target 里（d3d9::Present 在读回/同步之后声明；见 gpu_raster.h）
    bool target_current_ = false;
    SDL_GPUTextureFormat swapchain_format_ = SDL_GPU_TEXTUREFORMAT_INVALID;
    SDL_GPUPresentMode present_mode_ = SDL_GPU_PRESENTMODE_VSYNC;
    const char* present_mode_name_ = "vsync";
    std::uint64_t presented_ = 0;
    std::uint64_t present_skipped_ = 0;
    // ★ 呈现放大的滤波器（`--scale-filter`；缺省 linear = 与真机 Windows 150% DPI 位图放大同档）。
    //   只作用于 letterbox 那一次放大 blit（`SDL_GPUBlitInfo::filter`）与回读的同口径重建。
    ScaleFilter scale_filter_ = kDefaultScaleFilter;
    // ---- 调试叠层（`--overlay`；只存在于宿主送显的那一份像素里）----
    // ★ 纹理建在**同一 device**、格式 = 实际 swapchain 格式（blit 源/目的兼容的唯一保证）。
    SDL_GPUTexture* overlay_tex_ = nullptr;
    // ★ `overlay_w_/h_` 是**已用**尺寸，`overlay_cap_w_/h_` 是纹理**容量**（grow-only）。
    //   面板宽随 fps/worst/frame 文本变化 ⇒ 按已用尺寸重建会把在飞的 draw 源纹理提前释放。
    int overlay_w_ = 0;
    int overlay_h_ = 0;
    int overlay_cap_w_ = 0;
    int overlay_cap_h_ = 0;
    // ★ 扩容 / 关叠层 / 解 claim 退役下来的旧纹理：只在 `shutdown()`（设备销毁前）统一释放。
    std::vector<SDL_GPUTexture*> retired_overlay_tex_;
    bool overlay_visible_ = false;           // `directPresent` 是否要在 letterbox 之后再 blit 一次
    int overlay_dst_x_ = 0;                  // 叠层 dst 原点（窗口像素 = **画布原点**；由 directOverlay 传入）
    int overlay_dst_y_ = 0;
    bool overlay_dst_valid_ = false;         // false = 上一帧没画叠层（隐藏 / 还没 present 过）
    std::vector<std::uint8_t> overlay_rgba_;  // CPU 副本：`directReadback` 合成用（RGBA8）
    // ★ D 单：直出叠层的**混合**绘制（`SRC_ALPHA / ONE_MINUS_SRC_ALPHA`；懒创建）。
    //   只依赖 `swapchain_format_` / 固定功能 shader ⇒ ⛔ 不随 `target_` 重建
    //   （`releaseOverlayTexture` 不毁它们；只有 `destroyTargets` / 设备销毁才释放）。
    SDL_GPUGraphicsPipeline* overlay_pipeline_ = nullptr;
    SDL_GPUBuffer* overlay_vbuf_ = nullptr;   // 6 顶点 = 240 B（每帧 upload 覆盖）
    SDL_GPUSampler* overlay_sampler_ = nullptr;  // NEAREST / CLAMP_TO_EDGE（与 blitOverlay 同口径）
    bool overlay_gpu_ready_ = false;
    bool overlay_gpu_unavailable_ = false;    // 懒创建失败过：⛔ 不每帧重试
    bool overlay_fallback_reported_ = false;  // 一次性 stderr（回退到不透明 blit 时）
};

}  // namespace

GpuRasterStats gpuRasterStats() { return g_stats; }

// ★ Phase 0 计时（`LIFT_RENDER_PROF`）：只读诊断，形状与 `gpuRasterStats()` 相同（进程级一份）。
//   返回**引用**（调用方只读；写入点全在本文件的 prof 分支里）。
GpuRasterTimings& gpuRasterTimings() { return g_timings; }

// ---------------------------------------------------------------------------------------
// 覆盖账本的批号通道（声明与"为什么"见 `gpu_raster.h`）
// ---------------------------------------------------------------------------------------
// ★ 生产者（`d3d9_pipeline.cpp`）在每次 `rasterQueue` 前后设/清；后端只读**入队那一刻**的值，
//   存进队列条目 ⇒ flush 时按条目回报（一条 draw 一个批号，⛔ 不按"当前值"猜）。
namespace {
std::uint64_t g_batch_tag = 0;
}  // namespace

void gpuRasterSetBatchTag(std::uint64_t tag) { g_batch_tag = tag; }

std::uint64_t gpuRasterBatchTag() { return g_batch_tag; }

std::unique_ptr<GpuRaster> createSdlGpuRaster(std::string* err, ScaleFilter filter) {
    auto r = std::make_unique<SdlGpuRaster>();
    r->setScaleFilter(filter);
    if (!r->init(err)) return nullptr;
    return r;
}


// ---------------------------------------------------------------------------------------
// effect draw 的交付入口（P2）：见 `d3d9_effect_gpu.h` 的同名注释
// ---------------------------------------------------------------------------------------
bool gpuSupportsEffectDraw(GpuRaster* gpu) {
    if (gpu == nullptr) return false;
    if (dynamic_cast<GpuEffectRaster*>(gpu) != nullptr) return true;
    // 生产路径：`SdlWindow` 是转发包装 ⇒ 看"活着的那个"后端在不在。
    if (dynamic_cast<SdlWindow*>(gpu) != nullptr) return g_live_effect_raster != nullptr;
    return false;  // ⛔ 其它实现不猜（没有 effect 管线就是没有）
}

bool gpuQueueEffectDraw(GpuRaster* gpu, const GpuRasterVertex* vertices, std::size_t count,
                        const float* uv1, const GpuEffectDraw& effect, const GpuRasterState& state,
                        std::string* err) {
    GpuEffectRaster* fx = dynamic_cast<GpuEffectRaster*>(gpu);
    if (fx == nullptr && dynamic_cast<SdlWindow*>(gpu) != nullptr) fx = g_live_effect_raster;
    if (fx == nullptr) {
        if (err) *err = "没有 effect 管线（每 draw 一个 shader + 常量表 + 2 纹理）的后端";
        return false;
    }
    return fx->rasterQueueEffect(vertices, count, uv1, effect, state, err);
}

}  // namespace lift
