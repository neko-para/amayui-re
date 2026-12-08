// emulator-lift · D3D9 状态 / 像素层（M2 · 第一帧的前置）
//
// ★ 读 `runtime/d3d9.h` 的文件头先：范围、结构偏移的来源（实测 EA vs 头文件推断）、状态放哪儿。
// ★ 本文件**不认 COM**：IDirect3D9 / IDirect3DDevice9 的对象与 vtable 在 `runtime/com.h`，
//   方法 shim 在 `shims/d3d9.cpp`；这里只提供它们调用的语义。
// ★ 一切"真的做"的部分都在这里落地：
//     · Clear  **真的**把后缓冲像素清成给定颜色（按像素格式换算，32bpp 写 0xAARRGGBB）
//     · Present **真的**把后缓冲交给 HeadlessPresenter（frameCount / lastHash / 帧号日志）
//   ⛔ 不是"返回 S_OK 就算做了"。
#include "win32-obj/d3d9.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "core/com.h"
#include "win32-obj/d3d9_pipeline.h"
#include "core/exec.h"
#include "win32-obj/ddraw_surface.h"
#include "host/gpu_raster.h"
#include "core/heap.h"
#include "host/pixel_format.h"
#include "core/host_services.h"
#include "win32-obj/host_stop.h"
#include "core/memory.h"
#include "host/present.h"
#include "core/surface.h"
#include "core/d3d_log.h"
#include "core/log.h"
#include "core/x86.h"

namespace lift {
namespace d3d9 {

namespace {
std::uint64_t steadyNowNs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
}  // namespace
namespace {

// 抽样统计：每 64 个像素取一个（1280×720 ⇒ 14400 个），返回非黑个数 / 采样数 / FNV-1a hash。
void samplePixels(X86& cpu, std::uint32_t arena, std::uint32_t w, std::uint32_t h, std::uint32_t pitch,
                  std::uint32_t bpp, std::uint32_t* nonzero, std::uint32_t* sampled, std::uint64_t* hash) {
    std::uint64_t hs = 1469598103934665603ull;
    std::uint32_t nz = 0;
    std::uint32_t ns = 0;
    const std::uint64_t total = static_cast<std::uint64_t>(w) * h;
    for (std::uint64_t i = 0; i < total; i += 64u) {
        const std::uint32_t y = static_cast<std::uint32_t>(i / w);
        const std::uint32_t x = static_cast<std::uint32_t>(i % w);
        const std::uint32_t ea = arena + y * pitch + x * bpp;
        if (!cpu.mem->committed(ea, bpp)) continue;
        const std::uint32_t px = (bpp == 2u) ? cpu.mem->rd16(ea) : cpu.mem->rd32(ea);
        ++ns;
        if ((px & (bpp == 2u ? 0x0FFFu : 0x00FFFFFFu)) != 0u) ++nz;
        hs ^= px;
        hs *= 1099511628211ull;
    }
    if (nonzero) *nonzero = nz;
    if (sampled) *sampled = ns;
    if (hash) *hash = hs;
}

// 设备状态块布局（**我们自己的**布局；⛔ 不是 Win32 结构体）
enum DevOff : std::uint32_t {
    kDvMagic = 0,       // 'D9D1'
    kDvArena = 4,       // 后缓冲像素块（SurfaceArena EA）
    kDvWidth = 8,
    kDvHeight = 12,
    kDvFormat = 16,     // D3DFORMAT
    kDvBpp = 20,
    kDvPitch = 24,
    kDvDeviceType = 28,
    kDvBehavior = 32,
    kDvHwnd = 36,
    kDvWindowed = 40,
    kDvAutoDepthFormat = 44,
    kDvPresents = 48,
    kDvClears = 52,
    // ★ `SetSoftwareVertexProcessing(+0x134)` 的 BOOL（P0）：只记录（本线顶点处理恒为 CPU）。
    kDvSoftwareVp = 64,
    kDvBytes = 68,
};
constexpr std::uint32_t kDvMagicValue = 0x31443944u;  // 'D9D1'

// ★ **先判可见性，再拼前缀**（`REQ-01M7FRXZ3K23M0WVTJQ9NNN35B` 第 2 项）：逐调用日志在 Debug，
//   默认日志级别下不可见，而 `setRenderState` 这类热路径**每次调用**都要走一遍这里 ⇒ 原来每次都白做一次 `snprintf`。
//   实测 260,675 次 × ~0.7 µs ≈ 180 ms。⛔ 输出文本与门控行为一个字都不变（判据仍是 `logVisible`）。
// ★ 逐调用日志 = **编译期开关** `LIFT_D3D9_LOG`（`core/d3d_log.h`），**默认 OFF**：
//   OFF 档调用点整体消失（实参不求值）；ON 档 + `--log-level debug` 才可见。
#if LIFT_D3D9_LOG_ON
[[maybe_unused]] void d3d9LogImpl(const char* what, const char* fmt, ...) {
    if (!logVisible(LogLevel::Debug, LogD3d9)) return;
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3d9] %s: ", what ? what : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Debug, LogD3d9, prefix, fmt, ap);
    va_end(ap);
}
#define d3d9Log(...) d3d9LogImpl(__VA_ARGS__)
#else
#define d3d9Log(...) ((void)sizeof(::lift::d3d_log_detail::discard(__VA_ARGS__)))
#endif

// 契约级失败（guest 违约）用它：默认 warn 级别就看得见（逐调用 Debug 要 `--log-level debug`）。
void d3d9Warn(const char* what, const char* fmt, ...) {
    if (!logVisible(LogLevel::Warn, LogD3d9)) return;  // 同上：先判可见性再拼前缀
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3d9] %s: ", what ? what : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Warn, LogD3d9, prefix, fmt, ap);
    va_end(ap);
}

// 与 DDraw 的 requireMachine 同形（同一条装配口径：这台 cpu 必须被**本**宿主装配了服务）
bool requireMachine(X86& cpu, HostServices** out, std::string* why) {
    HostServices* m = hostOf(cpu);
    // ★ 归属判据（`ownsCpu`）：宿主非空**且**这台 cpu 就是它装配的那一份（见 host_services.h）。
    if (m == nullptr || !m->ownsCpu(cpu)) {
        if (why) *why = "D3D9：这台 cpu 没有可用的宿主服务（hostOf(cpu) 为空，或不是该宿主装配的那份 X86）";
        return false;
    }
    if (!m->surfaces().ready()) {
        if (why) *why = "D3D9：SurfaceArena 未初始化";
        return false;
    }
    *out = m;
    return true;
}

// ---- 适配器模式表（确定性；与 DDraw 的虚拟显示器同一组分辨率）----
struct Resolution {
    int width;
    int height;
};
constexpr Resolution kResolutions[] = {
    {640, 480},   {800, 600},   {1024, 768},  {1152, 864},  {1280, 720},
    {1280, 800},  {1280, 960},  {1280, 1024}, {1366, 768},  {1440, 900},
    {1600, 900},  {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200},
};
constexpr std::size_t kResolutionCount = sizeof(kResolutions) / sizeof(kResolutions[0]);

bool isSupportedModeFormat(std::uint32_t format) { return format == kFmtX8R8G8B8 || format == kFmtR5G6B5; }

// D3DFORMAT → 像素布局（⛔ 不用 formatForBpp 一刀切：桌面 32bpp 是 **X**8R8G8B8，顶字节无意义）
bool formatForD3dFormat(std::uint32_t format, SurfaceFormat* out) {
    SurfaceFormat f;
    switch (format) {
        case kFmtA8R8G8B8:
            f.bpp = 32;
            f.rmask = 0x00FF0000u;
            f.gmask = 0x0000FF00u;
            f.bmask = 0x000000FFu;
            f.amask = 0xFF000000u;
            break;
        case kFmtX8R8G8B8:
            f.bpp = 32;
            f.rmask = 0x00FF0000u;
            f.gmask = 0x0000FF00u;
            f.bmask = 0x000000FFu;
            f.amask = 0u;  // X：顶字节不携带信息
            break;
        case kFmtR5G6B5:
            f.bpp = 16;
            f.rmask = 0xF800u;
            f.gmask = 0x07E0u;
            f.bmask = 0x001Fu;
            f.amask = 0u;
            break;
        case kFmtX1R5G5B5:
            f.bpp = 16;
            f.rmask = 0x7C00u;
            f.gmask = 0x03E0u;
            f.bmask = 0x001Fu;
            f.amask = 0u;
            break;
        case kFmtA1R5G5B5:
            f.bpp = 16;
            f.rmask = 0x7C00u;
            f.gmask = 0x03E0u;
            f.bmask = 0x001Fu;
            f.amask = 0x8000u;
            break;
        case kFmtA4R4G4B4:
            f.bpp = 16;
            f.rmask = 0x0F00u;
            f.gmask = 0x00F0u;
            f.bmask = 0x000Fu;
            f.amask = 0xF000u;
            break;
        default:
            return false;
    }
    *out = f;
    return true;
}

bool bppForD3dFormat(std::uint32_t format, unsigned* bpp) {
    SurfaceFormat f;
    if (!formatForD3dFormat(format, &f)) return false;
    *bpp = f.bpp;
    return true;
}

bool committedOut(X86& cpu, std::uint32_t ea, std::size_t n, const char* what, std::string* why) {
    if (ea == 0) {
        if (why) *why = std::string("D3D9：") + what + " 为 NULL";
        return false;
    }
    if (!cpu.mem->committed(ea, n)) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "D3D9：%s = 0x%08X 起 %u 字节未提交（guest 缓冲区非法）", what, ea,
                      static_cast<unsigned>(n));
        if (why) *why = buf;
        return false;
    }
    return true;
}

void wrFloat(X86& cpu, std::uint32_t ea, float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    cpu.mem->wr32(ea, bits);
}

// CheckDeviceFormat 的环形诊断记录（宿主侧；⛔ 不是语义状态，见 d3d9.h）
CheckFormatQuery g_check_format_log[kCheckFormatLogCapacity];
std::size_t g_check_format_count = 0;  // 累计调用次数（环形只保留最近 16 条）

}  // namespace

// ---------------------------------------------------------------------------------------
// 适配器
// ---------------------------------------------------------------------------------------
std::uint32_t displayFormatForBpp(unsigned bpp) {
    // 桌面模式没有 alpha ⇒ 32bpp 报 X8R8G8B8；16bpp 报 R5G6B5（本模拟器只有这两种像素布局）
    return bpp == 16 ? kFmtR5G6B5 : kFmtX8R8G8B8;
}

bool adapterDisplayMode(X86& cpu, AdapterMode* out, std::string* why) {
    int width = 0;
    int height = 0;
    unsigned bpp = 0;
    // ★ 与 DDraw **共用**同一台虚拟显示器：`set:ScreenX/ScreenY/FullScreenBit` 落在 DDraw 的设备状态页，
    //   D3D9 报同一份模式 ⇒ 两个 API 不会各自发明一个桌面。
    if (!ddraw::displayMode(cpu, &width, &height, &bpp, nullptr)) {
        if (why) *why = "D3D9：读不到虚拟显示器的显示模式（DDraw 设备状态页读失败）";
        return false;
    }
    out->width = width;
    out->height = height;
    out->refresh = ddraw::kRefreshRate;
    out->format = displayFormatForBpp(bpp);
    return true;
}

std::uint32_t adapterModeCount(std::uint32_t format) {
    return isSupportedModeFormat(format) ? static_cast<std::uint32_t>(kResolutionCount) : 0u;
}

bool adapterModeAt(std::uint32_t format, std::uint32_t index, AdapterMode* out) {
    if (!isSupportedModeFormat(format)) return false;
    if (index >= kResolutionCount) return false;
    const Resolution& r = kResolutions[index];
    out->width = r.width;
    out->height = r.height;
    out->refresh = ddraw::kRefreshRate;
    out->format = format;
    return true;
}

bool writeDisplayMode(X86& cpu, std::uint32_t ea, const AdapterMode& mode, std::string* why) {
    if (!committedOut(cpu, ea, kDisplayModeBytes, "D3DDISPLAYMODE", why)) return false;
    cpu.mem->wr32(ea + kDmWidth, static_cast<std::uint32_t>(mode.width));
    cpu.mem->wr32(ea + kDmHeight, static_cast<std::uint32_t>(mode.height));
    cpu.mem->wr32(ea + kDmRefreshRate, mode.refresh);
    cpu.mem->wr32(ea + kDmFormat, mode.format);
    return true;
}

// ---------------------------------------------------------------------------------------
// D3DPRESENT_PARAMETERS
// ---------------------------------------------------------------------------------------
// ★ 白名单判定（裁决 / 反汇编锚见 `runtime/d3d9.h` 的 "PresentationInterval" 段）。
//   **纯函数**：不读 guest 内存、不打日志、不停机器 —— 停机器的是**调用点**
//   （`readPresentParams` 按本文件既有约定 `*why = …; return false`，再由 `shims/d3d9.cpp`
//   的 `d3d9Trap` 打现场并 `stop_kind = Trap`）。⇒ 纯夹具能逐值断言它（`tests/present_interval.cpp`）。
bool presentIntervalSupported(std::uint32_t interval) {
    return interval == kPresentIntervalImmediate;
}

bool readPresentParams(X86& cpu, std::uint32_t ea, PresentParams* out, std::string* why) {
    if (!committedOut(cpu, ea, kPresentParamsBytes, "D3DPRESENT_PARAMETERS", why)) return false;
    PresentParams p;
    p.width = cpu.mem->rd32(ea + kPpBackBufferWidth);
    p.height = cpu.mem->rd32(ea + kPpBackBufferHeight);
    p.format = cpu.mem->rd32(ea + kPpBackBufferFormat);
    p.back_buffer_count = cpu.mem->rd32(ea + kPpBackBufferCount);
    p.multi_sample_type = cpu.mem->rd32(ea + kPpMultiSampleType);
    p.multi_sample_quality = cpu.mem->rd32(ea + kPpMultiSampleQuality);
    p.swap_effect = cpu.mem->rd32(ea + kPpSwapEffect);
    p.device_window = cpu.mem->rd32(ea + kPpHDeviceWindow);
    p.windowed = cpu.mem->rd32(ea + kPpWindowed) != 0;
    p.auto_depth_stencil = cpu.mem->rd32(ea + kPpEnableAutoDepthStencil) != 0;
    p.auto_depth_stencil_format = cpu.mem->rd32(ea + kPpAutoDepthStencilFormat);
    p.flags = cpu.mem->rd32(ea + kPpFlags);
    p.refresh_hz = cpu.mem->rd32(ea + kPpFullScreenRefreshRateInHz);
    p.presentation_interval = cpu.mem->rd32(ea + kPpPresentationInterval);
    // ★ 白名单外的 interval ⇒ **响亮停**（唯一调用点；裁决见 `runtime/d3d9.h`）。
    //   为什么不能静默按 IMMEDIATE 继续：我们没有 vblank 源，"当成 IMMEDIATE"就是假装尊重了
    //   guest 的请求 —— 真机在 `ONE/TWO/...` 下会被 vblank 挡住，我们会跑得更快。
    //   消息必须带**实际值**（十六进制）并点名配置键 `display:PresentInterval`（用户唯一的改法）。
    //   停法 = 本文件既有约定（`*why` + false）⇒ `shims/d3d9.cpp` 的 `d3d9Trap` 打现场、
    //   `stop_kind = Trap` ⇒ AOT 臂 `!r.ok()` ⇒ 退出码 **2**（`aot_main.cpp`）。
    if (!presentIntervalSupported(p.presentation_interval)) {
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "D3D9：D3DPRESENT_PARAMETERS.PresentationInterval=0x%08X 不在白名单（只有 "
                      "D3DPRESENT_INTERVAL_IMMEDIATE=0x%08X）⇒ 本线不实现\"等 vblank\"，拒绝静默放行；"
                      "配置键 display:PresentInterval 必须是 0（引擎默认值），改成其它值真机会被 vblank "
                      "挡住、本线做不到",
                      p.presentation_interval, kPresentIntervalImmediate);
        if (why) *why = buf;
        return false;
    }
    *out = p;
    return true;
}

// ★ 深度请求的**可回查记录**（影响评估 §2.5；SCOPE 候选"3D 深度恒 float32"）：本线深度**恒 32bpp float**
//   （`createForDevice` 无条件建 float 表面，guest 拿不到深度值 ⇒ 对 guest 不可见）。
//   这里只补"请求值 + 不自洽组合"的记录，⛔ 不实现 D24S8、⛔ 不失败（当前唯一调用点恒 1/75）。
//   判据由单取自影响评估：`enable==0 && format!=0` 或 `enable!=0 && format!=75(D24S8)`。
void warnDepthRequestMismatch(const char* what, const PresentParams& present) {
    const bool mismatch = (!present.auto_depth_stencil && present.auto_depth_stencil_format != 0u) ||
                          (present.auto_depth_stencil && present.auto_depth_stencil_format != 75u);
    if (!mismatch) return;
    d3d9Warn(what,
             "深度请求不自洽：EnableAutoDepthStencil=%d、AutoDepthStencilFormat=%u ⇒ 本线深度恒 float32；"
             "请求的格式/开关被记录但不切换实现",
             present.auto_depth_stencil ? 1 : 0, present.auto_depth_stencil_format);
}

// ---------------------------------------------------------------------------------------
// 设备状态
// ---------------------------------------------------------------------------------------
std::uint32_t createDeviceState(X86& cpu, const CreateRequest& req, std::string* why) {
    HostServices* m = nullptr;
    if (!requireMachine(cpu, &m, why)) return 0;
    if (!cpu.mem) {
        if (why) *why = "D3D9：cpu.mem 为空";
        return 0;
    }
    if (!cpu.heap || !cpu.heap->ready()) {
        if (why) *why = "D3D9：guest 堆未就绪（设备状态块要放在 guest 堆上）";
        return 0;
    }
    // ① 后缓冲尺寸 / 格式（0 = 用当前显示模式，与真机的窗口化语义一致）
    AdapterMode desktop;
    const bool need_desktop = req.present.width == 0 || req.present.height == 0 ||
                              req.present.format == kFmtUnknown;
    if (need_desktop && !adapterDisplayMode(cpu, &desktop, why)) return 0;
    const std::int32_t width = static_cast<std::int32_t>(
        req.present.width != 0 ? req.present.width : static_cast<std::uint32_t>(desktop.width));
    const std::int32_t height = static_cast<std::int32_t>(
        req.present.height != 0 ? req.present.height : static_cast<std::uint32_t>(desktop.height));
    const std::uint32_t format = req.present.format != kFmtUnknown ? req.present.format : desktop.format;
    unsigned bpp = 0;
    if (!bppForD3dFormat(format, &bpp)) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "D3D9：后缓冲格式 D3DFORMAT=%u 不在本线支持集（21/22 的 32bpp、23/24/25/26 的 16bpp）",
                      format);
        if (why) *why = buf;
        return 0;
    }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：后缓冲尺寸非法（%dx%d）", width, height);
        if (why) *why = buf;
        return 0;
    }
    SurfaceFormat fmt;
    if (!formatForD3dFormat(format, &fmt)) {  // bppForD3dFormat 已经过了 ⇒ 这里不可能失败，但别假设
        if (why) *why = "D3D9：像素格式换算失败";
        return 0;
    }
    // ② 后缓冲像素（guest 地址空间；SurfaceArena 会清零）
    const std::uint32_t arena = m->surfaces().create(width, height, fmt);
    if (arena == 0) {
        if (why) *why = std::string("D3D9：SurfaceArena.create 失败：") + m->surfaces().lastError();
        return 0;
    }
    GuestSurface* gs = m->surfaces().find(arena);
    // ★ 两个 D3DPRESENT_PARAMETERS 字段今天**被丢弃**，而它们决定后缓冲能不能锁：
    //   · Flags & D3DPRESENTFLAG_LOCKABLE_BACKBUFFER（本安装实测 = 1，`0x498F1B/0x498F98`）
    //   · MultiSampleType != NONE ⇒ 多重采样后缓冲**不能**锁（D3D9 文档明说）
    //   落点只能是**像素块**（`GuestSurface`）：`'D9D1'` 64 B 全满、`'TEX1'` 的锁字段会踩别人的。
    if (gs != nullptr) {
        gs->d3d9_lockable = (req.present.flags & kPresentFlagLockableBackbuffer) != 0;
        gs->d3d9_multisample = req.present.multi_sample_type;
    }
    // ③ 状态块（guest 堆；EA 挂在对象 obj+8 的扩展位上）
    const std::uint32_t state = cpu.heap->alloc(kDvBytes, /*zero=*/true);
    if (state == 0) {
        m->surfaces().destroy(arena);
        if (why) *why = std::string("D3D9：guest 堆分配设备状态块失败：") + cpu.heap->lastError();
        return 0;
    }
    cpu.mem->wr32(state + kDvMagic, kDvMagicValue);
    cpu.mem->wr32(state + kDvArena, arena);
    cpu.mem->wr32(state + kDvWidth, static_cast<std::uint32_t>(width));
    cpu.mem->wr32(state + kDvHeight, static_cast<std::uint32_t>(height));
    cpu.mem->wr32(state + kDvFormat, format);
    cpu.mem->wr32(state + kDvBpp, bpp);
    cpu.mem->wr32(state + kDvPitch, gs ? gs->pitch : 0u);
    cpu.mem->wr32(state + kDvDeviceType, req.device_type);
    cpu.mem->wr32(state + kDvBehavior, req.behavior_flags);
    cpu.mem->wr32(state + kDvHwnd, req.hfocus_window);
    cpu.mem->wr32(state + kDvWindowed, req.present.windowed ? 1u : 0u);
    cpu.mem->wr32(state + kDvAutoDepthFormat, req.present.auto_depth_stencil_format);
    // SetSoftwareVertexProcessing 的初值 = 0（D3D9 的缺省：由 caps/behavior 决定，本线不切换路径）；
    // 显式写一次（堆按 zero=true 分配，但这条与 magic 同属"必须有确定值"的字段）。
    cpu.mem->wr32(state + kDvSoftwareVp, 0u);
    // ★ 流水线状态机（fixed-function：变换 / 渲染状态 / 光栅 / 深度缓冲）—— 追加式挂在这里，
    //   与设备状态块同一生命周期（Release 到 0 时由 destroyDeviceState 一并回收）。
    if (d3d9::createForDevice(cpu, state, width, height, why) == 0) {
        cpu.mem->wr32(state + kDvMagic, 0u);
        m->surfaces().destroy(arena);
        cpu.heap->free(state);
        return 0;
    }
    warnDepthRequestMismatch("CreateDevice", req.present);
    d3d9Log("CreateDevice",
            "后缓冲 %dx%d D3DFORMAT=%u（%ubpp，pitch=%u）· device_type=%u · behavior=0x%X · hFocusWindow=0x%08X "
            "· windowed=%d · EnableAutoDepthStencil=%d · AutoDepthStencilFormat=%u "
            "· 像素块 0x%08X · 状态块 0x%08X",
            width, height, format, bpp, gs ? gs->pitch : 0u, req.device_type, req.behavior_flags,
            req.hfocus_window, req.present.windowed ? 1 : 0, req.present.auto_depth_stencil ? 1 : 0,
            req.present.auto_depth_stencil_format, arena, state);
    return state;
}

bool deviceInfoOfState(X86& cpu, std::uint32_t state, DeviceInfo* out, std::string* why) {
    if (state == 0) {
        if (why) *why = "D3D9：设备状态块 EA 为 0";
        return false;
    }
    if (!cpu.mem->committed(state, kDvBytes)) {
        if (why) *why = "D3D9：设备状态块未提交（野指针？）";
        return false;
    }
    const std::uint32_t magic = cpu.mem->rd32(state + kDvMagic);
    if (magic != kDvMagicValue) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：设备状态块 0x%08X 的 magic 是 0x%08X（应为 'D9D1'）", state, magic);
        if (why) *why = buf;
        return false;
    }
    DeviceInfo d;
    d.state = state;
    d.object = cpu.mem->rd32(state + kDeviceStateObjectOff);
    d.arena = cpu.mem->rd32(state + kDvArena);
    d.pipeline = cpu.mem->rd32(state + 56u);  // 流水线状态块（'DL01'；见 d3d9_pipeline.h）
    d.width = static_cast<int>(cpu.mem->rd32(state + kDvWidth));
    d.height = static_cast<int>(cpu.mem->rd32(state + kDvHeight));
    d.format = cpu.mem->rd32(state + kDvFormat);
    d.bpp = cpu.mem->rd32(state + kDvBpp);
    d.pitch = cpu.mem->rd32(state + kDvPitch);
    d.device_type = cpu.mem->rd32(state + kDvDeviceType);
    d.behavior = cpu.mem->rd32(state + kDvBehavior);
    d.hwnd = cpu.mem->rd32(state + kDvHwnd);
    d.windowed = cpu.mem->rd32(state + kDvWindowed) != 0;
    d.auto_depth_format = cpu.mem->rd32(state + kDvAutoDepthFormat);
    d.presents = cpu.mem->rd32(state + kDvPresents);
    d.clears = cpu.mem->rd32(state + kDvClears);
    d.software_vertex_processing = cpu.mem->rd32(state + kDvSoftwareVp) != 0u;
    *out = d;
    return true;
}

bool deviceInfo(X86& cpu, std::uint32_t object, DeviceInfo* out, std::string* why) {
    if (!cpu.com) {
        if (why) *why = "D3D9：cpu.com 为空（不是 COM 对象）";
        return false;
    }
    const std::uint32_t state = cpu.com->userOf(object);
    if (state == 0) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：0x%08X 不是本模块建的设备对象（obj+8 没有状态块）", object);
        if (why) *why = buf;
        return false;
    }
    return deviceInfoOfState(cpu, state, out, why);
}

// ★ 热路径：只回答"这个对象对应的设备状态块 EA 是多少、它是否仍然有效"。
//   **判据链与 `deviceInfo` 逐条相同**（下面四条），只是不把 15 个字段读出来、也不构造 why。
bool deviceStateOf(X86& cpu, std::uint32_t object, std::uint32_t* out) {
    if (!cpu.com) return false;
    const std::uint32_t state = cpu.com->userOf(object);
    if (state == 0) return false;
    if (!cpu.mem->committed(state, kDvBytes)) return false;
    if (cpu.mem->rd32(state + kDvMagic) != kDvMagicValue) return false;
    *out = state;
    return true;
}

void destroyDeviceState(X86& cpu, std::uint32_t state) {
    if (state == 0 || !cpu.mem || !cpu.mem->committed(state, kDvBytes)) return;
    if (cpu.mem->rd32(state + kDvMagic) != kDvMagicValue) return;
    // ★ 先取 owner 再动 magic（本单）：清 magic 与 free 状态块都是不可逆的，判据只能在此之前成立。
    //   用 `hostOf(cpu)`（`X86::host`，装配时接上的服务视图）而不是 `activeMachine()`（会被别的 Machine / 析构改写）。
    HostServices* m = hostOf(cpu);
    // ★ 设备销毁：GPU 队列与镜像指向即将释放的 guest 像素 ⇒ 丢掉（⛔ 不回读到已释放/复用的 arena）。
    //   放在 destroyForDevice 之前：它可能 release 掉"当 RT 用的纹理"（其像素与镜像目标相关）。
    //   `rasterDiscardTarget()` 只碰宿主态（队列 / staging / 缓存），不读 guest ⇒ 顺序安全。
    if (m != nullptr) {
        if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr) gpu->rasterDiscardTarget();
    }
    d3d9::destroyForDevice(cpu, state);  // 流水线状态块 + 深度缓冲（含 SetTexture AddRef 的纹理）
    const std::uint32_t arena = cpu.mem->rd32(state + kDvArena);
    cpu.mem->wr32(state + kDvMagic, 0);
    if (m != nullptr && arena != 0) m->surfaces().destroy(arena);
    if (cpu.heap) cpu.heap->free(state);
}

// ---------------------------------------------------------------------------------------
// Reset（+0x40）的**最小可用**语义（口径 / 偏差全文见 `runtime/d3d9.h` 的同名注释块）
//
// ★ 次序是判据的一部分：**先建新的、成功后才拆旧的**。中途任何一步失败都保持旧状态
//   （旧 arena / 旧流水线 / 旧深度一字节不动）并答 `D3DERR_INVALIDCALL` —— ⛔ 不留半个设备。
// ★ 校验与 `CreateDevice` **同源**：尺寸 / 格式支持集（`formatForD3dFormat`）、MSAA==0、
//   SwapEffect ∈ {DISCARD(1), COPY(3)}、BackBufferCount <= 1；interval 白名单已在
//   `readPresentParams`（shim 的调用点）判过。
// ---------------------------------------------------------------------------------------
std::uint32_t resetDeviceState(X86& cpu, std::uint32_t state, const PresentParams& present, std::string* why) {
    HostServices* m = nullptr;
    if (!requireMachine(cpu, &m, why)) return kInvalidCall;
    DeviceInfo dev;
    if (!deviceInfoOfState(cpu, state, &dev, why)) return kInvalidCall;
    (void)dev;  // 只用它验状态块有效（字段在下面按新 present params 写）

    // ① present params 校验（顺序与 `shimCreateDevice` 同：MSAA → SwapEffect → BackBufferCount → 尺寸/格式）
    if (present.multi_sample_type != 0u) {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "D3D9：Reset 的 MultiSampleType=%u —— 本线不实现多重采样（只接受 NONE）⇒ 不重置",
                      present.multi_sample_type);
        if (why) *why = buf;
        return kInvalidCall;
    }
    if (present.swap_effect != 1u && present.swap_effect != 3u) {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "D3D9：Reset 的 SwapEffect=%u（只认 DISCARD=1 / COPY=3）⇒ 不重置", present.swap_effect);
        if (why) *why = buf;
        return kInvalidCall;
    }
    if (present.back_buffer_count > 1u) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "D3D9：Reset 的 BackBufferCount=%u（本线只建 1 个后缓冲）⇒ 不重置",
                      present.back_buffer_count);
        if (why) *why = buf;
        return kInvalidCall;
    }
    // 尺寸 / 格式：0 = 用当前显示模式（与 `createDeviceState` 逐条同义）
    AdapterMode desktop;
    const bool need_desktop = present.width == 0 || present.height == 0 || present.format == kFmtUnknown;
    if (need_desktop && !adapterDisplayMode(cpu, &desktop, why)) return kInvalidCall;
    const std::int32_t width = static_cast<std::int32_t>(
        present.width != 0 ? present.width : static_cast<std::uint32_t>(desktop.width));
    const std::int32_t height = static_cast<std::int32_t>(
        present.height != 0 ? present.height : static_cast<std::uint32_t>(desktop.height));
    const std::uint32_t format = present.format != kFmtUnknown ? present.format : desktop.format;
    unsigned bpp = 0;
    if (!bppForD3dFormat(format, &bpp)) {
        char buf[192];
        std::snprintf(buf, sizeof(buf),
                      "D3D9：Reset 的后缓冲格式 D3DFORMAT=%u 不在本线支持集（21/22 的 32bpp、23/24/25/26 "
                      "的 16bpp）⇒ 不重置",
                      format);
        if (why) *why = buf;
        return kInvalidCall;
    }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "D3D9：Reset 的后缓冲尺寸非法（%dx%d）⇒ 不重置", width, height);
        if (why) *why = buf;
        return kInvalidCall;
    }
    SurfaceFormat fmt;
    if (!formatForD3dFormat(format, &fmt)) {  // bppForD3dFormat 已经过了 ⇒ 这里不可能失败，但别假设
        if (why) *why = "D3D9：Reset 的像素格式换算失败";
        return kInvalidCall;
    }

    // ② 先建**新后缓冲**（arena 会清零）。失败 ⇒ 旧状态原样保留。
    const std::uint32_t new_arena = m->surfaces().create(width, height, fmt);
    if (new_arena == 0) {
        if (why) *why = std::string("D3D9：Reset 的后缓冲分配失败：") + m->surfaces().lastError();
        return kInvalidCall;
    }
    GuestSurface* gs = m->surfaces().find(new_arena);
    if (gs == nullptr) {
        m->surfaces().destroy(new_arena);
        if (why) *why = "D3D9：Reset 的新后缓冲不在 arena 里";
        return kInvalidCall;
    }
    // 与 `createDeviceState` 同口径：后缓冲能不能锁由**像素块**记（'D9D1' 状态块已满，不塞这里）。
    gs->d3d9_lockable = (present.flags & kPresentFlagLockableBackbuffer) != 0;
    gs->d3d9_multisample = present.multi_sample_type;

    // ③ 再建**新流水线 + 新深度**。`createForDevice` 会把新流水线 EA 写进 `state+56` ⇒ 先存旧值、
    //    把它清 0 再调；失败时恢复旧值（`createForDevice` 自己负责回收它已分配的块 / 深度）。
    const std::uint32_t old_pipeline = cpu.mem->rd32(state + 56u);
    const std::uint32_t old_arena = cpu.mem->rd32(state + kDvArena);
    cpu.mem->wr32(state + 56u, 0u);
    const std::uint32_t new_pipeline = createForDevice(cpu, state, width, height, why);
    if (new_pipeline == 0) {
        cpu.mem->wr32(state + 56u, old_pipeline);  // ⇒ 旧流水线 / 旧深度 / 旧后缓冲照旧可用
        m->surfaces().destroy(new_arena);
        if (why && why->empty()) *why = "D3D9：Reset 建新流水线 / 深度失败";
        return kInvalidCall;
    }

    // ④ 新的建好了 ⇒ 现在才拆旧的。GPU 队列 / 镜像可能指向旧后缓冲或"当 RT 绑着的纹理"的像素
    //    （`destroyForDevice` 会 release 掉那批绑定）⇒ 先丢宿主侧目标（⛔ 不回读到已释放的 arena）。
    if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr) gpu->rasterDiscardTarget();
    cpu.mem->wr32(state + 56u, old_pipeline);
    destroyForDevice(cpu, state);  // 释放旧流水线 + 旧深度（含绑定的纹理 / 流 / 索引 / RT 引用）⇒ +56 清 0
    cpu.mem->wr32(state + 56u, new_pipeline);
    if (old_arena != 0) m->surfaces().destroy(old_arena);

    // ⑤ 回写 kDv*（`presents` / `clears` 是设备生命周期计数，⛔ 不因 Reset 清零）
    cpu.mem->wr32(state + kDvArena, new_arena);
    cpu.mem->wr32(state + kDvWidth, static_cast<std::uint32_t>(width));
    cpu.mem->wr32(state + kDvHeight, static_cast<std::uint32_t>(height));
    cpu.mem->wr32(state + kDvFormat, format);
    cpu.mem->wr32(state + kDvBpp, bpp);
    cpu.mem->wr32(state + kDvPitch, gs->pitch);
    cpu.mem->wr32(state + kDvHwnd, present.device_window);
    cpu.mem->wr32(state + kDvWindowed, present.windowed ? 1u : 0u);
    cpu.mem->wr32(state + kDvAutoDepthFormat, present.auto_depth_stencil_format);
    warnDepthRequestMismatch("Reset", present);
    d3d9Log("Reset",
            "后缓冲 %dx%d D3DFORMAT=%u（%ubpp，pitch=%u）· 新 arena 0x%08X（旧 0x%08X）· 新流水线 0x%08X"
            "（旧 0x%08X）· EnableAutoDepthStencil=%d · AutoDepthStencilFormat=%u · 状态 / 深度已重置",
            width, height, format, bpp, gs->pitch, new_arena, old_arena, new_pipeline, old_pipeline,
            present.auto_depth_stencil ? 1 : 0, present.auto_depth_stencil_format);
    return kOk;
}

bool setSoftwareVertexProcessing(X86& cpu, std::uint32_t state, bool enabled) {
    if (state == 0 || !cpu.mem || !cpu.mem->committed(state, kDvBytes)) return false;
    if (cpu.mem->rd32(state + kDvMagic) != kDvMagicValue) return false;
    cpu.mem->wr32(state + kDvSoftwareVp, enabled ? 1u : 0u);
    return true;
}

// ---------------------------------------------------------------------------------------
// effect draw 作用域（P1 的临时口径；口径见 d3d9.h 的同名注释块）
// ---------------------------------------------------------------------------------------
namespace {
EffectDrawScope g_effect_scope;
std::uint32_t g_effect_scope_serial = 0;
}  // namespace

EffectDrawScope effectDrawScope() { return g_effect_scope; }

void noteEffectDrawBegin(std::uint32_t state, std::uint32_t effect_object, std::uint32_t resource_id,
                         const std::string& technique) {
    g_effect_scope = EffectDrawScope{};
    g_effect_scope.active = true;
    g_effect_scope.state = state;
    g_effect_scope.effect_object = effect_object;
    g_effect_scope.resource_id = resource_id;
    g_effect_scope.technique = technique;
    g_effect_scope.serial = ++g_effect_scope_serial;
}

void noteEffectDrawTechnique(const std::string& technique) {
    if (!g_effect_scope.active) return;
    g_effect_scope.technique = technique;
}

void noteEffectDrawBeginPass(std::uint32_t pass_index) {
    if (!g_effect_scope.active) return;
    g_effect_scope.in_pass = true;
    g_effect_scope.pass_index = pass_index;
}

void noteEffectDrawEndPass() {
    if (!g_effect_scope.active) return;
    g_effect_scope.in_pass = false;
}

void noteEffectDrawEnd() { g_effect_scope = EffectDrawScope{}; }

void noteEffectDrawDestroyed(std::uint32_t state) {
    // ⛔ 只清"这一个 effect"的作用域：另一个 effect 的 Begin 不该被它的销毁抹掉。
    if (state == 0 || g_effect_scope.state == state) g_effect_scope = EffectDrawScope{};
}

void noteEffectDrawProgram(const EffectDrawProgram& program) {
    if (!g_effect_scope.active) return;
    g_effect_scope.program = program;
}

// ---------------------------------------------------------------------------------------
// D3DCAPS9
// ---------------------------------------------------------------------------------------
// ★ P4（`REQ-01M7MXHYR1M72JW77J136GT3ZG`）：shader caps 固定按**真实实现能力**报 —— 没有
//   开发用的 psver opt-in 了（env 解析 / 值域校验 / readout 整条删除）。
//   声明值与实现集的**硬等式**由 `shims/d3dx9_effect.cpp` 的 `effectCapsGuard` 在
//   `GetDeviceCaps` 路径上判：缺一个 program ⇒ 启动 Trap（⛔ 不是 warn / gap / 白名单）。
std::uint32_t fillCaps(X86& cpu, std::uint32_t caps_ea, std::string* why) {
    if (!committedOut(cpu, caps_ea, kCapsBytes, "D3DCAPS9", why)) return kInvalidCall;
    // ① 先整块清零：引擎按 352 B 栈缓冲读，残留字节会变成随机能力（⛔ 不留未初始化）
    cpu.mem->fillBytes(caps_ea, 0, kCapsBytes);
    // ② 再把**有意义的**字段写成确定值
    // ★ 声明位一律取 `d3d9.h` 的 `kCaps*Claim`（实现/守卫共用一份；判据见 `d3d9/caps-claims`）：
    //   本线只能**响亮拒绝**的能力必须清位 —— caps 没有"拒绝"动作（`REQ-01M79PP97ZD65BJG9GMAJ08MJ3`）。
    cpu.mem->wr32(caps_ea + kCapsDeviceType, kDevTypeHal);
    cpu.mem->wr32(caps_ea + kCapsAdapterOrdinal, 0u);
    cpu.mem->wr32(caps_ea + kCapsPresentationIntervals, kCapsPresentationIntervalsClaim);
    cpu.mem->wr32(caps_ea + kCapsCursorCaps, kCapsCursorClaim);
    // 固定功能流水线可用（本线不实现绘制，但**能力**这层不谎称没有硬件光栅化）
    cpu.mem->wr32(caps_ea + kCapsDevCaps, 0x00080250u);
    cpu.mem->wr32(caps_ea + kCapsRasterCaps, kCapsRasterClaim);  // 只有 ZTEST（⛔ 不是 ZFOG）
    cpu.mem->wr32(caps_ea + kCapsZCmpCaps, kCapsZCmpClaim);
    cpu.mem->wr32(caps_ea + kCapsSrcBlendCaps, kCapsSrcBlendClaim);
    cpu.mem->wr32(caps_ea + kCapsDestBlendCaps, kCapsDestBlendClaim);
    cpu.mem->wr32(caps_ea + kCapsAlphaCmpCaps, kCapsZCmpClaim);
    cpu.mem->wr32(caps_ea + kCapsShadeCaps, kCapsShadeClaim);
    cpu.mem->wr32(caps_ea + kCapsTextureCaps, kCapsTextureClaim);
    cpu.mem->wr32(caps_ea + kCapsTextureFilterCaps, 0x03030303u);
    cpu.mem->wr32(caps_ea + kCapsTextureAddressCaps, 0x0000001Fu);
    cpu.mem->wr32(caps_ea + kCapsLineCaps, kCapsLineClaim);
    // ★ 引擎唯一读的两个字段（0x499128 / 0x49912E）
    cpu.mem->wr32(caps_ea + kCapsMaxTextureWidth, kMaxTextureWidth);
    cpu.mem->wr32(caps_ea + kCapsMaxTextureHeight, kMaxTextureHeight);
    cpu.mem->wr32(caps_ea + kCapsMaxVolumeExtent, kCapsMaxVolumeExtentClaim);
    cpu.mem->wr32(caps_ea + kCapsMaxTextureRepeat, 8192u);
    cpu.mem->wr32(caps_ea + kCapsMaxTextureAspectRatio, kMaxTextureWidth);
    cpu.mem->wr32(caps_ea + kCapsMaxAnisotropy, kCapsMaxAnisotropyClaim);
    wrFloat(cpu, caps_ea + kCapsMaxVertexW, 1.0e10f);
    cpu.mem->wr32(caps_ea + kCapsStencilCaps, kCapsStencilClaim);
    cpu.mem->wr32(caps_ea + kCapsFVFCaps, 0x00000008u);   // 8 个纹理坐标
    cpu.mem->wr32(caps_ea + kCapsTextureOpCaps, 0x02000000u);
    cpu.mem->wr32(caps_ea + kCapsMaxTextureBlendStages, 8u);
    cpu.mem->wr32(caps_ea + kCapsMaxSimultaneousTextures, 8u);
    cpu.mem->wr32(caps_ea + kCapsVertexProcessingCaps, kCapsVertexProcessingClaim);
    cpu.mem->wr32(caps_ea + kCapsMaxActiveLights, 8u);
    cpu.mem->wr32(caps_ea + kCapsMaxUserClipPlanes, kCapsMaxUserClipPlanesClaim);
    cpu.mem->wr32(caps_ea + kCapsMaxVertexBlendMatrices, kCapsMaxVertexBlendMatricesClaim);
    cpu.mem->wr32(caps_ea + kCapsMaxVertexBlendMatrixIndex, 0u);
    wrFloat(cpu, caps_ea + kCapsMaxPointSize, kCapsMaxPointSizeClaim);
    cpu.mem->wr32(caps_ea + kCapsMaxPrimitiveCount, 0xFFFFFu);
    cpu.mem->wr32(caps_ea + kCapsMaxVertexIndex, 0xFFFFFu);
    cpu.mem->wr32(caps_ea + kCapsMaxStreams, 16u);
    cpu.mem->wr32(caps_ea + kCapsMaxStreamStride, 255u);
    // ★ P4：shader caps = **真实实现能力**（固定值，⛔ 没有 env / 没有"报低一档"）。
    //   这四个值兑现得了：4 份 effect 资源的 5 条 PS binding 都在后端实现集里；`vs_1_0` 由
    //   CPU 顶点程序 `transformVertexVs10`（202 的 `SnowVS`）兑现。设备侧的
    //   `Create/SetVertexShader` 仍未实现 —— 那是**已声明边界**（被调用即 comUnsupported），
    //   ⛔ 不进 caps/实现集等式（见 `docs/03-emulator/caps.md` §2.1/§3）。
    cpu.mem->wr32(caps_ea + kCapsVertexShaderVersion, kCapsVertexShaderVersionClaim);
    cpu.mem->wr32(caps_ea + kCapsMaxVertexShaderConst, kCapsMaxVertexShaderConstClaim);
    cpu.mem->wr32(caps_ea + kCapsPixelShaderVersion, kCapsPixelShaderVersionClaim);
    wrFloat(cpu, caps_ea + kCapsMaxPixelShaderValue, kCapsMaxPixelShaderValueClaim);
    // 每次问 caps 都记一行 Debug（默认 `Warn` 档看不见）；**默认可见**的启动 readout 在 shim 层
    // 的启动守卫里（`shims/d3dx9_effect.cpp:effectCapsGuard` —— 它同时判"声明 == 实现集"）。
    d3d9Log("GetDeviceCaps",
            "D3DCAPS9（%u B）⇒ PixelShaderVersion=0x%08X VertexShaderVersion=0x%08X "
            "MaxVertexShaderConst=%u MaxPixelShaderValue=%g",
            kCapsBytes, kCapsPixelShaderVersionClaim, kCapsVertexShaderVersionClaim,
            kCapsMaxVertexShaderConstClaim, static_cast<double>(kCapsMaxPixelShaderValueClaim));
    d3d9Log("GetDeviceCaps", "MaxTextureWidth=%u MaxTextureHeight=%u（engine 只读 +0x58/+0x5C）",
            kMaxTextureWidth, kMaxTextureHeight);
    return kOk;
}

// ---------------------------------------------------------------------------------------
// CheckDeviceFormat 诊断记录
// ---------------------------------------------------------------------------------------
void resetCheckFormatQueries() {
    g_check_format_count = 0;
    for (CheckFormatQuery& q : g_check_format_log) q = CheckFormatQuery{};
}
void recordCheckFormatQuery(const CheckFormatQuery& q) {
    g_check_format_log[g_check_format_count % kCheckFormatLogCapacity] = q;
    ++g_check_format_count;
}
std::size_t checkFormatQueryCount() { return g_check_format_count; }
bool checkFormatQueryAt(std::size_t newest, CheckFormatQuery* out) {
    if (newest >= g_check_format_count || newest >= kCheckFormatLogCapacity) return false;
    *out = g_check_format_log[(g_check_format_count - 1 - newest) % kCheckFormatLogCapacity];
    return true;
}

// ---------------------------------------------------------------------------------------
// CheckDeviceFormat：用**同一份支持集**回答（⛔ 不另写一张格式表）
// ---------------------------------------------------------------------------------------
// ★ 支持集只有一份：`formatForD3dFormat`（上面那个 switch 的 6 个纹理格式 —— 21/22 的 32bpp、
//   23/24/25/26 的 16bpp）。纹理创建（`createTextureState`）用的就是它 ⇒ CheckDeviceFormat 必须
//   答"真的能建出来"的那一份；否则引擎会拿着 S_OK 去建一个必然失败的资源（假支持）。
//
// 判定规则（D3D9 语义 + 本线的真实能力）：
//   · RType == D3DRTYPE_TEXTURE(3)：`Usage` 只接受 0 / D3DUSAGE_RENDERTARGET(1)（其它位 ⇒ 不支持）；
//     格式必须在支持集内；`D3DUSAGE_RENDERTARGET` 只接受 32bpp 的两个 —— 本线 RT 只在 32bpp 上工作
//     （`createForDevice` / 渲染目标路径按 32bpp 像素走）。
//   · RType == D3DRTYPE_SURFACE(1)：`Usage == D3DUSAGE_DEPTHSTENCIL(2)` 时只接受本线**真的建**的
//     深度格式 D3DFMT_D24S8(75)：`createForDevice` 建的是 32bpp 深度面（见 d3d9_pipeline.cpp 的
//     `pixel_format::formatForBpp(32)`），字节足迹 = D24S8；D16(80) 是 16bpp ⇒ ⛔ 不放行。
//     其它 Usage（含 0 / RENDERTARGET）⇒ 不支持（本线没有可做 RT 的普通 surface）。
//   · 其它 RType（VOLUME 等）⇒ 不支持。
//   · 未知格式一律不支持（⛔ 不"放行未知"；`formatForD3dFormat` 的 default 就是这条判据）。
//
// ★ 返回码：支持 ⇒ `kOk`；不支持 ⇒ `kNotAvailable`（D3DERR_NOTAVAILABLE = 0x8876086A，真机语义）。
// ★ 诊断不受影响：调用方**先** `recordCheckFormatQuery`（答 no 的也留痕）。
std::uint32_t checkDeviceFormat(const CheckFormatQuery& q) {
    SurfaceFormat fmt;
    const bool format_supported = formatForD3dFormat(q.check_format, &fmt);
    switch (q.resource_type) {
        case kRTypeTexture:
            if (q.usage != 0u && q.usage != kUsageRenderTarget) return kNotAvailable;
            if (!format_supported) return kNotAvailable;
            // RT 只在 32bpp 上工作（21/22）；16bpp 的 23/24/25/26 当 RT ⇒ 不支持。
            if (q.usage == kUsageRenderTarget && fmt.bpp != 32u) return kNotAvailable;
            return kOk;
        case kRTypeSurface:
            // 普通 surface 的 Usage 只有 DEPTHSTENCIL 有意义；深度格式只认真的建的 D24S8。
            if (q.usage != kUsageDepthStencil) return kNotAvailable;
            return q.check_format == kFmtD24S8 ? kOk : kNotAvailable;
        default:
            return kNotAvailable;
    }
}

// ---------------------------------------------------------------------------------------
// 渲染动作
// ---------------------------------------------------------------------------------------
// ★ 实现在 runtime/pixel_format（唯一一份掩码换算）；这里只留**薄转发**，既有 API 不变。
std::uint32_t pixelFromColor(const SurfaceFormat& fmt, std::uint32_t argb) {
    return pixel_format::pixelFromColor(fmt, argb);
}

// ★ 诊断（见 `frameSeq()` 的注释）：清过后缓冲的次数 = 帧序号。只读、不参与语义、不进基线。
static std::uint32_t g_frame_seq = 0;

std::uint32_t frameSeq() { return g_frame_seq; }

// ---------------------------------------------------------------------------------------
// 诊断：**整幅 GPU→guest 回读（`rasterSyncToGuest`）的调用点归因**（`[present-readback]` Phase B）
// ---------------------------------------------------------------------------------------
// ★ 为什么在这里而不是 `GpuRasterStats`：这里记的是"**谁**要了这次回读"（d3d9 层的账），
//   不是后端的账。`submits_readback` 只给总数，看不出是 `Clear` / `Present` / 换 target 在打。
// ★ 归因闭合（Step 0 的口径）：`readback = rb_clear + rb_present + 其余`，其余 = 换 target / 7 个读点。
//   剩下的那部分必须与 `targets=`（本帧建了几个 color target = 换了几次 target）一起看 ——
//   "其余 > 0 但一次 target 都没换"就是一条未归因的下载（B2 的判据）。
static std::uint64_t g_rb_clear = 0;    // `clear()` 的屏障里那一次（`d3d9.cpp:clear` 的 sync 分支）
static std::uint64_t g_rb_present = 0;  // `present()` 的屏障里那一次（`d3d9.cpp:present` 的 sync 分支）

std::uint32_t clear(X86& cpu, const DeviceInfo& dev, std::uint32_t count, std::uint32_t rects_ea,
                    std::uint32_t flags, std::uint32_t color, float z, std::uint32_t stencil,
                    std::string* why) {
    // ★ 诊断计数：清后缓冲 = 新的一帧（见 `frameSeq()` 的注释）。只读、不参与语义、不进基线。
    if ((flags & kClearTarget) != 0) ++g_frame_seq;
    HostServices* m = nullptr;
    if (!requireMachine(cpu, &m, why)) return kFail;
    const std::uint32_t allowed = kClearTarget | kClearZBuffer | kClearStencil;
    if ((flags & ~allowed) != 0) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "D3D9：Clear 的 Flags=0x%08X 含未定义的位（只认 TARGET/ZBUFFER/STENCIL）",
                      flags);
        if (why) *why = buf;
        return kInvalidCall;
    }
    // ★ 深度清必须**真的落到 GPU**：D3D9 的深度缓冲在 guest 内存里只有一份 CPU 镜像
    //   （`clearDepth` 写它），宿主的 D32 是另一块纹理。这里把"清深度"的请求交给后端，
    //   由它在下一个 render pass 用 CLEAR 落地 —— ⛔ 不要指望"颜色同步顺带清"。
    //   ★ 放在 TARGET 位的早退之前：`Clear(0,NULL,D3DCLEAR_ZBUFFER,..)` 也要生效。
    //
    // ★ 两单合并后的口径（`REQ-01M6RMVJTTM8PDNXB39TVJ40WN` + `REQ-01M73XEB594ZY8TA76S0EX4512`）：
    //   ① **z 全链传值**：arm 带 guest 给的 z（逐位），GPU pass 的 `clear_depth` 就用它；
    //      修前这里不带参数、`d3d9_gpu.cpp` 写死 1.0f ⇒ guest 清 0.25 时 GPU 从 1.0 起步。
    //   ② **先 flush 再 arm（有序屏障）**：修前是"先 arm 后 flush"，队列非空时那条 CLEAR 会落到
    //      **包含更早 draw 的那一个 pass 的开头**（第一帧实测 `arm=clear seq=0 queue=1`）。
    //      ⇒ arm 现在一律排在"队列已经落成 pass"**之后**：TARGET 分支在既有屏障之后 arm，
    //      ZBUFFER-only 分支自己先 flush-only 一次再 arm（不动颜色 ⇒ 不需要回读）。
    //   ③ z ∉ [0,1]（含 NaN）⇒ 显式拒绝 + 记账（⛔ 不 clamp、⛔ 不静默丢弃）：CPU 镜像与 GPU arm
    //      都不写，具名位 42 进 `unsupported :`，另有一行默认可见的 warn。
    const bool z_mask = (flags & kClearZBuffer) != 0;
    const bool z_ok = !z_mask || depthClearZInRange(z);
    if (z_mask && !z_ok) noteDepthClearZRejected(cpu, dev.pipeline, z);
    // ★ "队列里还有更早的 draw 就先落成 pass"——⛔ 队列非空时 arm 会把它们已经写下的深度一起清掉。
    auto flushForDepthClear = [&]() {
        GpuRaster* gpu = m->gpuRaster();
        if (gpu == nullptr || !gpu->rasterActive() || !gpu->rasterDirty()) return;
        std::string gerr;
        if (!gpu->rasterFlush(&gerr)) d3d9Warn("Clear", "清深度前的队列 flush 失败：%s", gerr.c_str());
    };
    // arm（调用点必须保证队列已经空 / 已经 flush 过）
    auto armDepthClear = [&]() {
        if (!z_mask || !z_ok) return;
        GpuRaster* gpu = m->gpuRaster();
        if (gpu == nullptr || !gpu->rasterActive()) return;
        gpu->rasterRequestDepthClear(z);
    };
    // ★ 当前颜色目标走**唯一一份**判据（`colorTargetOfState`）：修前这里直读
    //   `renderTargetArena(cpu, dev.pipeline)` 再 `!=0 ? … : dev.arena`，与 `unlockRect` 各写一遍
    //   "目标是哪一块" ⇒ 两份判据一份规则（`REQ-01M79ZRTXJCG303FKVEBFMNFPJ`）。
    //   `colorTargetOfState` 失败时 `*out` 是零值（arena=0）⇒ 行为与修前的 `?: dev.arena` 逐位相同。
    ColorTarget target;
    colorTargetOfState(cpu, dev.pipeline, &target, nullptr);
    const std::uint32_t color_arena = target.arena;
    GuestSurface* gs = m->surfaces().find(color_arena != 0 ? color_arena : dev.arena);
    if (!gs) {
        if (why) *why = color_arena != 0 ? "D3D9：Clear 的渲染目标像素不在 arena 里"
                                         : "D3D9：Clear 的后缓冲像素不在 arena 里（设备状态与 arena 不一致）";
        return kInvalidCall;
    }
    if ((flags & kClearTarget) == 0) {
        // ★ 有序屏障（`REQ-01M73XEB594ZY8TA76S0EX4512`）：这条路径**不动颜色** ⇒ 不需要回读，
        //   但必须先把队列落成 pass，再 arm —— 否则 CLEAR 会盖到"含更早 draw 的那个 pass 的开头"。
        flushForDepthClear();
        armDepthClear();
        // 真机：没有 TARGET 位 ⇒ 不动颜色（S_OK）。也要出声，否则"什么都没清"会被当成清了。
        d3d9Log("Clear", "Flags=0x%08X 没有 D3DCLEAR_TARGET ⇒ 颜色保持不变（z=%.3f stencil=%u）", flags,
                static_cast<double>(z), stencil);
        cpu.mem->wr32(dev.state + kDvClears, dev.clears + 1u);
        return kOk;
    }
    // ★ `pixel` / `base` **提前**算（`pixelFromColor` 是纯函数、无副作用）：下面的改道要用 `pixel`
    //   当 GPU 清值，而 `base` 是"本次 Clear 的那个 surface 的 guest 像素"（= 判据的一半）。
    const std::uint32_t pixel = pixelFromColor(gs->format, color);
    std::uint8_t* base = m->surfaces().pixels(*gs);
    // GPU 光栅化：CPU 即将改写 guest 像素，先把 GPU 未读回的绘制落回 guest。
    // ★ 合批后 `rasterDirty()` 含"队列非空" ⇒ 这条屏障同时完成 flush + 读回。
    // ★ 但只有**这块 guest 像素就是当前镜像的目标**时才回读：同尺寸纹理当 RT 时，把后缓冲镜像
    //   写进纹理是错的（⛔ 静默写错 surface）。不是目标就只 flush，让队列落到它自己的 target。
    //
    // ★★ **Phase B 的改道点**（`REQ-01M7W2FR9EJEMG2QDMZNG6N7WV`）：全幅 `Clear` 的目标**就是**当前
    //   GPU 镜像时，不再"整幅下载 + 在 guest 里填色"，而是把清值交给 GPU 侧的 `LOADOP_CLEAR`。
    //   · 判据 = **`rasterTargetBase() == base && Count == 0`**（`base` = 本次 Clear 的那个 surface）。
    //     ⛔ 不是"== 后缓冲"：`Clear` 的目标可能是同尺寸的 RT，那时镜像仍是后缓冲 —— 走 arm 会
    //     "用 RT 的清色去清后缓冲"，而 RT 的 guest 一位没写（清色静默丢失）。
    //   · `mirror != base` 那一支**逐字保留**（只 flush），而且下面 `:808` 起的 CPU 填色照旧执行 ——
    //     今天 `:762` 的 sync 是**条件性**的、CPU 填色是**无条件**的 ⇒ "Clear 一张镜像不是它的 surface"
    //     时 guest 仍被填对。把整个全幅分支换成"只 arm"就会丢掉这一支的清色。
    bool color_clear_armed = false;
    if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr && gpu->rasterActive()) {
        const bool mirror_is_target = gpu->rasterTargetBase() != nullptr && gpu->rasterTargetBase() == base;
        const bool gpu_side_clear = mirror_is_target && count == 0 && base != nullptr;
        if (gpu->rasterDirty()) {
            std::string gerr;
            if (!mirror_is_target) {
                if (!gpu->rasterFlush(&gerr)) d3d9Log("Clear", "GPU 队列 flush 失败：%s", gerr.c_str());
            } else if (gpu_side_clear) {
                // 全幅 + 目标就是镜像 ⇒ **只 flush**（把更早的 draw 落成 pass），⛔ 不下载、⛔ 不清 guest。
                // 清值由下面的 arm 做成 `LOADOP_CLEAR`（`rasterFlush` 的早退已含"待执行的 color clear"）。
                if (!gpu->rasterFlush(&gerr)) d3d9Log("Clear", "GPU 队列 flush 失败：%s", gerr.c_str());
            } else if (!gpu->rasterSyncToGuest(base, gs->pitch, gs->width, gs->height, &gerr)) {
                d3d9Log("Clear", "GPU 光栅化读回失败：%s", gerr.c_str());
            } else {
                ++g_rb_clear;  // 诊断：这次整幅回读的调用点是 `Clear`（Phase B 之后它应该恒为 0）
            }
        }
        // ★ 有序屏障（与深度**同一条**）：上面一定已经 flush 过（队列落成 pass）⇒ 现在 arm 才安全。
        //   ⛔ 先 arm 后 flush 会让 CLEAR 落到"含更早 draw 的那个 pass 的开头"（`REQ-01M73XEB…`）。
        if (gpu_side_clear) {
            gpu->rasterRequestColorClear(pixel);
            color_clear_armed = true;
        }
    }
    // ★ 有序屏障的第二半：上面的屏障已经把队列落成 pass（队列空 / 本就没有队列）⇒ 现在 arm 才安全。
    //   ⛔ 不要把它挪回函数开头：那正是 `REQ-01M73XEB594ZY8TA76S0EX4512` 的缺陷形态。
    armDepthClear();
    const std::uint32_t bytes_per_pixel = gs->format.bytesPerPixel();
    if (!base || bytes_per_pixel == 0) {
        if (why) *why = "D3D9：Clear 的后缓冲像素指针为空";
        return kFail;
    }
    // 目标矩形：Count==0 ⇒ 整块；否则读 Count 个 D3DRECT（4 个 LONG = 16 B）
    std::uint32_t cleared_pixels = 0;
    auto clear_area = [&](int x1, int y1, int x2, int y2) {
        if (x1 < 0) x1 = 0;
        if (y1 < 0) y1 = 0;
        if (x2 > gs->width) x2 = gs->width;
        if (y2 > gs->height) y2 = gs->height;
        if (x2 <= x1 || y2 <= y1) return;
        // ★ **行级填充**（`REQ-01M7FRXZ3K23M0WVTJQ9NNN35B` 第 1 项）：原实现**逐像素**算地址再调
        //   `ddraw::storePixel`（每次一次 `memcpy`），921,600 px 实测 5.28 ms。
        //   现在：**用同一份 `storePixel` 构造一行模板**（落 `width` 次，不是 `width×height` 次），
        //   再逐行 `memcpy` 到目标 —— 写入的**字节序列与前实现逐位相同**。
        //   ⛔ 裁剪口径 / `cleared_pixels` / 返回码都没动；模板行 `thread_local` 复用，不产生每次 Clear 的分配。
        const std::size_t pixels = static_cast<std::size_t>(x2 - x1);
        const std::size_t row_bytes = pixels * bytes_per_pixel;
        static thread_local std::vector<std::uint8_t> row;
        if (row.size() < row_bytes) row.resize(row_bytes);
        for (std::size_t i = 0; i < pixels; ++i) {
            ddraw::storePixel(row.data() + i * bytes_per_pixel, gs->format.bpp, pixel);
        }
        std::uint8_t* const dst0 = base + static_cast<std::size_t>(y1) * gs->pitch +
                                   static_cast<std::size_t>(x1) * bytes_per_pixel;
        for (int y = y1; y < y2; ++y) {
            std::memcpy(dst0 + static_cast<std::size_t>(y - y1) * gs->pitch, row.data(), row_bytes);
        }
        cleared_pixels += static_cast<std::uint32_t>((x2 - x1) * (y2 - y1));
    };
    if (color_clear_armed) {
        // ★ 全幅清色已经在 GPU 侧（`LOADOP_CLEAR`）⇒ ⛔ 不再往 guest 写字节，也 ⛔ 不再调 `clear_area`
        //   （调了就等于还是 CPU 清 —— 搬运省了，但"用 CPU 在 guest 里填一遍"的活照付）。
        //   `cleared_pixels` 仍然记账：它是 `[Clear]` 那行（"清 N 个像素"）与"本引擎用不用 rect Clear"
        //   的**唯一**证据面 ⇒ 留 0 会让日志写"清 0 个像素"（复审 A4）。
        cleared_pixels = static_cast<std::uint32_t>(gs->width) * static_cast<std::uint32_t>(gs->height);
    } else if (count == 0) {
        clear_area(0, 0, gs->width, gs->height);
    } else {
        const std::size_t need = static_cast<std::size_t>(count) * 16u;
        if (!committedOut(cpu, rects_ea, need, "Clear 的 pRects 表", why)) return kInvalidCall;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t ea = rects_ea + i * 16u;
            const int x1 = static_cast<int>(cpu.mem->rd32(ea + 0));
            const int y1 = static_cast<int>(cpu.mem->rd32(ea + 4));
            const int x2 = static_cast<int>(cpu.mem->rd32(ea + 8));
            const int y2 = static_cast<int>(cpu.mem->rd32(ea + 12));
            if (x2 <= x1 || y2 <= y1) {
                d3d9Log("Clear", "第 %u 个 D3DRECT 是空矩形（%d,%d,%d,%d）⇒ 跳过", i, x1, y1, x2, y2);
                continue;
            }
            clear_area(x1, y1, x2, y2);
        }
    }
    cpu.mem->wr32(dev.state + kDvClears, dev.clears + 1u);
    if ((flags & kClearZBuffer) != 0) {
        // ★ z 越界 ⇒ **两处都不写**（CPU 镜像与 GPU arm 同一判据）：已经由 `noteDepthClearZRejected`
        //   记账 + 出声（⛔ 不 clamp、⛔ 不静默丢弃、⛔ 不谎称清了）。
        if (!z_ok) {
            // 这里不再打第二行（上面那条 warn 已经说清"深度缓冲未改"）⇒ 日志不重复。
        } else if (dev.pipeline != 0) {
            // ★ 2026-11-05：fixed-function 流水线落地后**有**深度缓冲了 ⇒ 真的清（不再是"只记录"）
            std::string zwhy;
            if (!clearDepth(cpu, dev.pipeline, z, &zwhy)) {
                d3d9Log("Clear", "ZBUFFER 位在，但深度清失败：%s", zwhy.c_str());
            } else {
                d3d9Log("Clear", "ZBUFFER 位 ⇒ 深度缓冲清成 z=%.6f", static_cast<double>(z));
            }
        } else {
            d3d9Log("Clear", "ZBUFFER 位在，但这个设备没有流水线状态块 ⇒ 深度没清（⛔ 不谎称清了）");
        }
    }
    if ((flags & kClearStencil) != 0) {
        // 本线不建模板缓冲（D3DPRESENT_PARAMETERS 的 AutoDepthStencilFormat 只记录）
        d3d9Log("Clear", "STENCIL 位在，但本线没有模板缓冲 ⇒ 只记录（⛔ 不谎称清了，stencil=%u）", stencil);
    }
    d3d9Log("Clear", "清 %u 个像素为 D3DCOLOR=0x%08X（像素值 0x%08X，%ubpp，%dx%d）", cleared_pixels, color, pixel,
            gs->format.bpp, gs->width, gs->height);
    if (color_clear_armed) {
        // 清色的**落点**也要出声（否则"清 N 个像素"看着像 CPU 填过，实际一位没写）。
        d3d9Log("Clear", "颜色清交 GPU 侧（LOADOP_CLEAR，像素值 0x%08X 逐位；本次不写 guest 后缓冲）", pixel);
    }
    return kOk;
}

std::uint32_t present(X86& cpu, const DeviceInfo& dev, std::string* why) {
    HostServices* m = nullptr;
    if (!requireMachine(cpu, &m, why)) return kFail;
    GuestSurface* gs = m->surfaces().find(dev.arena);
    if (!gs) {
        if (why) *why = "D3D9：Present 的后缓冲像素不在 arena 里（设备状态与 arena 不一致）";
        return kInvalidCall;
    }
    // ★ 帧导出（宿主诊断）：路径里的 `{frame}` 换成**即将呈现**的帧号（4 位）。
    //   不含占位符时每次覆盖同一文件；配合 --max-frames 1 就能稳定拿第一帧。
    std::string dump_path = cpu.shim.frame_dump;
    if (!dump_path.empty()) {
        char frame_buf[16];
        std::snprintf(frame_buf, sizeof(frame_buf), "%04llu",
                      static_cast<unsigned long long>(m->presenter().frameCount() + 1u));
        const std::string token = "{frame}";
        for (std::size_t pos = dump_path.find(token); pos != std::string::npos;
             pos = dump_path.find(token, pos + std::strlen(frame_buf))) {
            dump_path.replace(pos, token.size(), frame_buf);
        }
    }
    std::string err;
    // ★ GPU 光栅化 + 呈现。两种情形分清（决定窗口能不能直接用 GPU target 的像素）：
    //   ① `dirty` = target 里有尚未落回 guest 的绘制 ⇒ target 才是最新的。
    //      若有消费者要 guest 像素（见下面的 needs 谓词）⇒ 先读回 guest；读回后 target == guest。
    //      若没有消费者 ⇒ **只 flush，不下载**（`[present-readback]` Phase A）：target 仍是最新，
    //      窗口直出照旧；guest 那块字节留在旧帧（语义边界见 present.h 的 needs 注释）。
    //   ② `!dirty` = 本帧没有 GPU 绘制（`Clear` / CPU 回退 / sprite 的 CPU 路径都先同步过）
    //      ⇒ **guest 才是最新的**，target 可能是上一帧 ⇒ 由呈现汇点在 blit 之前把 guest 上传
    //      （`directSetTargetCurrent(false)`；见 present_sdl.cpp 的 submitDirect）。
    PresentBreakdown& pb = presentBreakdown();
    pb = PresentBreakdown{};
    GpuRaster* gpu = m->gpuRaster();
    const bool gpu_active = gpu != nullptr && gpu->rasterActive();
    GpuDirectPresenter* direct = gpu_active ? gpu->directPresenter() : nullptr;
    const bool direct_active = direct != nullptr && direct->directActive();
    bool gpu_dirty = gpu_active && gpu->rasterDirty();
    pb.direct = direct_active;
    // ★ **needs 谓词（内联；`[present-readback]` R5）**：这一帧有没有任何消费者要 guest 后缓冲的
    //   CPU 字节。它是"每帧整幅回读"的**唯一**开关 —— 风险面是**接线**（漏一个消费者 = 静默旧帧），
    //   所以判据在 `tests/present_readback.cpp` 的 mock 接线用例上，⛔ 不抽纯函数。
    //   · sink：renderer 回退路径要（`SdlWindow::needsGuestPixels()`）；直出 / headless / 测试替身不要；
    //   · `--dump-frame`：要（当场写的那张必须是这一帧）；
    //   · presenter：freeze / sampler / `--frame-log` / `--profile`（`wantsGuestPixels()`）；
    //   · `frameStats`：要（它数 guest 后缓冲像素，只在 Debug 日志可见时才跑）；
    //   · `LIFT_PRESENT_EAGER=1`：强制旧行为（Phase A 的回退开关，缺省不设）。
    const char* eager_env = std::getenv("LIFT_PRESENT_EAGER");
    const bool eager = eager_env != nullptr && std::strcmp(eager_env, "1") == 0;
    // ★ 编译期开关先参与：OFF 档 `want_stats` 是常量 false ⇒ 整幅直方图连代码都不留
    //   （否则 OFF 档 + `--log-level debug` 会白付 ~54 ms/帧，而输出根本不可能出现）。
    const bool want_stats = LIFT_D3D9_LOG_ON && logVisible(LogLevel::Debug, LogD3d9);
    const bool want_hash = want_stats || eager;
    const PresentSink* sink = m->presenter().sink();
    const bool want_guest = eager || want_hash || !dump_path.empty() ||
                            (sink != nullptr && sink->needsGuestPixels()) ||
                            m->presenter().wantsGuestPixels();
    // ★ 本帧的 guest 后缓冲是不是**这一帧**（交给 presenter 守 dump / freeze / hash 的帧归属）。
    //   镜像身份不符那一支（下面）flush 之后 guest 就是权威 ⇒ 仍是 true（= 今天写出的那块字节）。
    bool materialized = true;
    const std::uint64_t readback_begin = steadyNowNs();
    if (gpu_dirty) {
        std::string gerr;
        std::uint8_t* back = m->surfaces().pixels(*gs);
        // ★ 镜像身份必须是后缓冲：同尺寸纹理当 RT 且没切回来时，把镜像读进后缓冲是错的。
        //   这种情况下先 flush（队列落到它自己的 target），并按"guest 才是后缓冲最新内容"处理。
        //   ⛔ 这一支逐字不变（不归 needs 谓词管）。
        if (gpu->rasterTargetBase() != nullptr && gpu->rasterTargetBase() != back) {
            if (!gpu->rasterFlush(&gerr)) d3d9Log("Present", "GPU 队列 flush 失败：%s", gerr.c_str());
            gpu_dirty = false;
        } else if (!want_guest) {
            // ★ 本帧没有消费者要 guest 像素 ⇒ 只把队列落到 target（`rasterFlush` 空队列零成本），
            //   ⛔ 不下载、不等 fence。`materialized=false` ⇒ dump/freeze 拒写、`lastHash()==0`。
            if (!gpu->rasterFlush(&gerr)) d3d9Log("Present", "GPU 队列 flush 失败：%s", gerr.c_str());
            materialized = false;
        } else if (!gpu->rasterSyncToGuest(back, gs->pitch, gs->width, gs->height, &gerr)) {
            // 读回失败 ⇒ guest 那块**不是**这一帧 ⇒ 同样不许 dump / freeze 拿它冒充。
            d3d9Log("Present", "GPU 光栅化读回失败：%s", gerr.c_str());
            materialized = false;
        } else {
            ++g_rb_present;  // 诊断：这次整幅回读的调用点是 `Present`（直出 + 无诊断档应恒为 0）
        }
    }
    pb.readback_ns = steadyNowNs() - readback_begin;
    // ★ 告诉呈现汇点"本帧的像素在哪儿"：
    //   · 刚读过回 ⇒ target == guest（target 就是最新内容）⇒ 直出可以直接 blit；
    //   · 没读过回（本帧没有 GPU 绘制，或 Phase A 的 needs 门跳过了下载）⇒ guest 可能是旧的
    //     ⇒ 由 sink 在呈现前把 guest 上传。
    //   ★ 契约 = "**target 是本帧最新**"（⛔ 不是"target == guest"）：skip 路径 flush 之后 target
    //     就是最新 ⇒ 传 `gpu_dirty`（仍为 true）正确；⛔ 不要为了让旧契约成立改传 false —— 那会把
    //     guest 的旧字节上传，窗口停在上一帧（`present_sdl.cpp` 的 submitDirect）。
    if (direct_active) direct->directSetTargetCurrent(gpu_dirty);
    if (!m->presenter().present(m->surfaces(), *gs, dump_path, &err, materialized, want_hash)) {
        if (why) *why = "D3D9：HeadlessPresenter.present 失败：" + err;
        return kFail;
    }
    // ★ 诊断（`LIFT_GPU_SUBMITS=1`，缺省关、零成本）：每帧的 GPU 提交/切段/上传计数。
    //   "提交次数"是合批改造的判据 ⇒ 把它变成可观测数字，⛔ 不靠"从 End 次数推导"。
    //   记在 present 之后 ⇒ 本帧的 delta 含"画的那一次 + 读回那一次 + 直出那一次"。
    if (gpu_active && std::getenv("LIFT_GPU_SUBMITS") != nullptr) {
        static std::uint64_t last_submits = 0;
        static std::uint64_t last_flush = 0;
        static std::uint64_t last_readback = 0;
        static std::uint64_t last_upload = 0;
        static std::uint64_t last_present = 0;
        static std::uint64_t last_cuts = 0;
        static std::uint64_t last_readback_clear = 0;
        static std::uint64_t last_readback_present = 0;
        static std::uint64_t last_targets = 0;
        const GpuRasterStats now = gpuRasterStats();
        // ★ `rb_clear` / `rb_present` / `targets`（`[present-readback]` Phase B）：把"整幅回读"按
        //   **调用点**归因，并给出"这一帧换了几次 target"这个独立事件。
        //   · `readback - rb_clear - rb_present` = 换 target / 7 个读点打的那份（"其余"）；
        //   · 判据（⛔ 不是断言当前数字）：`rb_clear==0 && rb_present==0`，且凡"其余 > 0"的帧
        //     `targets >= 1`（换过 target 才允许有那份额外的下载）。
        std::fprintf(stderr,
                     "[gpu-submits] frame=%llu submits=%llu (flush=%llu readback=%llu upload=%llu "
                     "present=%llu) cuts=%llu uploads=%llu full=%llu rb_clear=%llu rb_present=%llu "
                     "targets=%llu\n",
                     static_cast<unsigned long long>(m->presenter().frameCount()),
                     static_cast<unsigned long long>(now.submits - last_submits),
                     static_cast<unsigned long long>(now.submits_flush - last_flush),
                     static_cast<unsigned long long>(now.submits_readback - last_readback),
                     static_cast<unsigned long long>(now.submits_upload - last_upload),
                     static_cast<unsigned long long>(now.submits_present - last_present),
                     static_cast<unsigned long long>(now.cuts - last_cuts),
                     static_cast<unsigned long long>(now.uploads),
                     static_cast<unsigned long long>(now.full_uploads),
                     static_cast<unsigned long long>(g_rb_clear - last_readback_clear),
                     static_cast<unsigned long long>(g_rb_present - last_readback_present),
                     static_cast<unsigned long long>(now.targets_created - last_targets));
        last_submits = now.submits;
        last_flush = now.submits_flush;
        last_readback = now.submits_readback;
        last_upload = now.submits_upload;
        last_present = now.submits_present;
        last_cuts = now.cuts;
        last_readback_clear = g_rb_clear;
        last_readback_present = g_rb_present;
        last_targets = now.targets_created;
    }
    if (!dump_path.empty() && materialized) d3d9Log("Present", "帧 BMP 已写入 %s", dump_path.c_str());
    cpu.mem->wr32(dev.state + kDvPresents, dev.presents + 1u);
    // ★ 第一帧的**像素判据**：后缓冲里"非背景像素数"（背景 = 出现次数最多的那个像素值）。
    //   ⛔ 不是猜，也不是"看截图"：直接数 guest 后缓冲的像素（确定性；同一份输入两次跑同值）。
    // ★ 这个直方图只喂下面那条 **Debug** 日志（缺省 `warn` 级别根本看不到它），但它是逐像素
    //   `std::map` ⇒ 1280×720 的 TITLE 帧实测 ~54 ms（比整条呈现路径还贵）。
    //   ⇒ 按**日志可见性**门控：`--log-level debug` 时算法与输出逐字不变，
    //   默认级别下不再为一个看不见的行付一次全帧直方图。⛔ 这不是"删功能"，也不是跳过 guest 语义
    //   （frameCount / dump 都在别处照旧；hash 按 needs 谓词算 —— 这里 `want_stats` 已进谓词）。
    //   ★ 同一判据只取一次（`want_stats`）：`logVisible` 不会在这个函数里改变，取两次没有意义。
    if (want_stats) {
        FrameStats st;
        const std::uint64_t stats_begin = steadyNowNs();
        const bool stats_ok =
            frameStats(gs->format, m->surfaces().pixels(*gs), gs->pitch, gs->width, gs->height, &st);
        presentBreakdown().stats_ns = steadyNowNs() - stats_begin;
        if (stats_ok) {
            d3d9Log("Present",
                    "第 %llu 帧 hash=0x%016llX（%dx%d %ubpp）· 背景像素值 0x%08X（%u 个）· 非背景 %u / %u · "
                    "不同颜色 %u · 像素哈希 0x%016llX",
                    static_cast<unsigned long long>(m->presenter().frameCount()),
                    static_cast<unsigned long long>(m->presenter().lastHash()), dev.width, dev.height, dev.bpp,
                    st.background_color, st.background_pixels, st.non_background_pixels, st.total_pixels,
                    st.distinct_colors, static_cast<unsigned long long>(st.hash));
        } else {
            d3d9Log("Present", "第 %llu 帧 hash=0x%016llX（像素统计失败：后缓冲指针/尺寸非法）",
                    static_cast<unsigned long long>(m->presenter().frameCount()),
                    static_cast<unsigned long long>(m->presenter().lastHash()));
        }
    }
    if (cpu.shim.max_frames != 0 && m->presenter().frameCount() >= cpu.shim.max_frames) {
        // 帧数上限是宿主侧控制；停止原因走既有的 StopReason::Stopped。
        cpu.running = false;
        cpu.stop_why = "max-frames";
        d3d9Log("Present", "已到 --max-frames %u ⇒ 主动停", cpu.shim.max_frames);
    }
    // ★ 关窗 / ESC 的**观察点**（设计 v2 §4.1）：Present 之后（`SdlWindow::submitFrame` 已在
    //   `present()` 内部泵过一次 ⇒ 这一行同时覆盖"Present 后"与"帧末宿主泵后"）。
    //   放在 `--max-frames` **之后**：那条先写 `running=false` ⇒ helper 的 `!running` 早退，
    //   帧数上限的优先级与旧块边界逐字一致。
    noteHostStopIfRequested(cpu);
    return kOk;
}

// ---------------------------------------------------------------------------------------
// IDirect3DTexture9（追加式；M2 纹理簇）
// ---------------------------------------------------------------------------------------
namespace {

// 纹理状态块布局（**我们自己的**；⛔ 不是 Win32 结构体）
enum TexOff : std::uint32_t {
    kTxMagic = 0,   // 'TEX1'
    kTxDevice = 4,  // IDirect3DDevice9 对象 EA
    kTxArena = 8,   // 像素块（SurfaceArena）
    kTxWidth = 12,
    kTxHeight = 16,
    kTxFormat = 20,
    kTxBpp = 24,
    kTxPitch = 28,
    kTxLevels = 32,
    kTxUsage = 36,
    kTxPool = 40,
    kTxLocks = 44,
    kTxLocked = 48,
    // ★ 内容版本（GPU 纹理上传缓存）：0 = 未知；非 0 = 已知内容的**单调序列号**。
    //   112 行附近的 `TextureInfo::version` 注释是口径真源；这里只放布局。
    kTxVersion = 52,
    kTxVersionSeq = 56,  // 下一个可发的序列号（⛔ 永不复用已发过的号；0 保留给"未知"）
    kTxSerial = 60,      // 进程级单调纹理身份（GPU 缓存键；⛔ 不复用 guest 指针/状态块 EA）
    // ★ 内容写入区域（方案 C 的脏矩形判据）：最近一次 UnlockRect 的写入矩形 + 版本链。
    kTxWriteX0 = 64,
    kTxWriteY0 = 68,
    kTxWriteX1 = 72,
    kTxWriteY1 = 76,
    kTxWriteVersion = 80,      // 这次写的版本号（0 = 写区不可信：没解锁 / RT 降级）
    kTxPrevWriteVersion = 84,  // 上一次写的版本号（0 = 没有）
    kTxPendingX0 = 88,         // 本次 LockRect 的矩形（解锁时搬到 kTxWrite*）
    kTxPendingY0 = 92,
    kTxPendingX1 = 96,
    kTxPendingY1 = 100,
    // ★ 独立 render-target 表面（`CreateRenderTarget` 建的；`setRenderTarget` 的 ownerless 判据用）。
    //   0 = 普通纹理 / 离屏 plain surface（D3D9 语义：不能当 RT），1 = 独立 RT。
    kTxStandalone = 104,
    kTxBytes = 108,  // ⚠ 与 P0 的 `kDvBytes`（68）是**不同块**；改这里不影响设备状态块。
};
constexpr std::uint32_t kTxMagicValue = 0x31584554u;  // 'TEX1'

// ---- 派生 mip 链的宿主旁路表（口径与理由见 d3d9.h 的「派生 mip 链」段 + 本文件实现段）----
std::map<std::uint32_t, TextureMipChain> g_mip_chains;
std::uint64_t g_mip_use = 0;
std::uint64_t g_mip_builds = 0;
std::uint64_t g_mip_level0_fallbacks = 0;
// "轮"序号：`beginMipEpoch` 每次 Draw +1；同轮的链**不许被 LRU 回收**（否则同一次 Draw 里
// 前一个 stage 刚拿到的指针会被后一个 stage 的重建收掉；见 d3d9.h 的生命周期段）。
std::uint64_t g_mip_epoch = 1;
// 只防失控增长：超过就按 LRU 回收（2048² A8R8G8B8 的链 ≈ 5.59 MiB）。
constexpr std::uint64_t kMipCacheMaxBytes = 192ull * 1024ull * 1024ull;

// 行距（字节）：DWORD 对齐 —— 与 `SurfaceArena` 的 pitch 口径一致（16/32bpp 都够用）。
std::uint32_t alignedRowPitch(std::uint32_t width, std::uint32_t bytes_per_pixel) {
    return (width * bytes_per_pixel + 3u) & ~3u;
}

}  // namespace

bool surfaceFormatForD3DFormat(std::uint32_t format, SurfaceFormat* out) {
    return formatForD3dFormat(format, out);
}

// ★ Phase 1：纹理创建观察者（单线程；见 d3d9.h）。
struct TextureCreateObserverEntry {
    void* user = nullptr;
    TextureCreateObserver fn = nullptr;
};
std::vector<TextureCreateObserverEntry> g_texture_observers;

void textureCreateAddObserver(void* user, TextureCreateObserver fn) {
    for (TextureCreateObserverEntry& entry : g_texture_observers) {
        if (entry.user == user) {
            entry.fn = fn;
            return;
        }
    }
    g_texture_observers.push_back({user, fn});
}

void textureCreateRemoveObserver(void* user) {
    g_texture_observers.erase(
        std::remove_if(g_texture_observers.begin(), g_texture_observers.end(),
                       [user](const TextureCreateObserverEntry& entry) { return entry.user == user; }),
        g_texture_observers.end());
}

std::uint32_t createTextureState(X86& cpu, std::uint32_t device_object, std::uint32_t width,
                                 std::uint32_t height, std::uint32_t levels, std::uint32_t usage,
                                 std::uint32_t format, std::uint32_t pool, std::string* why,
                                 bool* out_of_memory, bool standalone) {
    if (out_of_memory) *out_of_memory = false;
    HostServices* m = nullptr;
    if (!requireMachine(cpu, &m, why)) return 0;
    if (!cpu.heap || !cpu.heap->ready()) {
        if (why) *why = "D3D9：guest 堆未就绪（纹理状态块要放在 guest 堆上）";
        return 0;
    }
    DeviceInfo dev;
    if (!deviceInfo(cpu, device_object, &dev, why)) {
        if (why) *why = std::string("D3D9：建纹理的设备不是本模块的 IDirect3DDevice9：") + *why;
        return 0;
    }
    SurfaceFormat fmt;
    if (!formatForD3dFormat(format, &fmt)) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "D3D9：纹理格式 D3DFORMAT=%u 不在本线支持集（21/22 的 32bpp、23/24/25/26 的 16bpp）",
                      format);
        if (why) *why = buf;
        return 0;
    }
    if (width == 0 || height == 0 || width > kMaxTextureWidth || height > kMaxTextureHeight) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：纹理尺寸非法（%ux%u；上限 %u）", width, height, kMaxTextureWidth);
        if (why) *why = buf;
        return 0;
    }
    if (levels != 1u) {
        // 本线不生成 mip 链：D3DXCreateTexture 传 0（= 全链）或 >1 都会到这里。
        // ⛔ 不假装有 mip：明确拒绝（真机会建出链；本线只要 level 0）。
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：本线只建 level 0，MipLevels=%u 不支持（⛔ 不假装有 mip 链）",
                      levels);
        if (why) *why = buf;
        return 0;
    }
    const std::uint32_t arena = m->surfaces().create(static_cast<int>(width), static_cast<int>(height), fmt);
    if (arena == 0) {
        // ★ 资源耗尽（不是"这条导出没实现"）：调用方必须报 E_OUTOFMEMORY / 独立措辞。
        if (out_of_memory) *out_of_memory = true;
        if (why) *why = std::string("D3D9：SurfaceArena.create 失败：") + m->surfaces().lastError();
        return 0;
    }
    const GuestSurface* gs = m->surfaces().find(arena);
    const std::uint32_t state = cpu.heap->alloc(kTxBytes, /*zero=*/true);
    if (state == 0) {
        if (out_of_memory) *out_of_memory = true;
        m->surfaces().destroy(arena);
        if (why) *why = std::string("D3D9：guest 堆分配纹理状态块失败：") + cpu.heap->lastError();
        return 0;
    }
    cpu.mem->wr32(state + kTxMagic, kTxMagicValue);
    cpu.mem->wr32(state + kTxDevice, device_object);
    cpu.mem->wr32(state + kTxArena, arena);
    cpu.mem->wr32(state + kTxWidth, width);
    cpu.mem->wr32(state + kTxHeight, height);
    cpu.mem->wr32(state + kTxFormat, format);
    cpu.mem->wr32(state + kTxBpp, fmt.bpp);
    cpu.mem->wr32(state + kTxPitch, gs ? gs->pitch : 0u);
    cpu.mem->wr32(state + kTxLevels, levels);
    cpu.mem->wr32(state + kTxUsage, usage);
    cpu.mem->wr32(state + kTxPool, pool);
    cpu.mem->wr32(state + kTxStandalone, standalone ? 1u : 0u);
    // ★ 进程级单调纹理身份：⛔ 不用指针 / 状态块 EA（arena 与 guest 堆都会复用）。
    static std::uint32_t next_texture_serial = 0;
    std::uint32_t serial = ++next_texture_serial;
    if (serial == 0) serial = ++next_texture_serial;  // 跳过 0（0 = "没有身份"）
    cpu.mem->wr32(state + kTxSerial, serial);
    // ★ 内容版本：像素块是 `SurfaceArena::create` 分配的（`GuestHeap::alloc(bytes, zero=true)` ⇒
    //   整块清零，回收复用的块也一样）⇒ **建完的内容就是已知的全 0**，版本可以从 1 起。
    //   序列号从 2 起：1 已经用给初值，下一次"已知"写（UnlockRect）必须是一个**没出现过**的号。
    cpu.mem->wr32(state + kTxVersion, 1u);
    cpu.mem->wr32(state + kTxVersionSeq, 2u);
    d3d9Log("CreateTexture",
            "%ux%u D3DFORMAT=%u（%ubpp，pitch=%u）· MipLevels=%u · Usage=0x%X · Pool=%u · 设备 0x%08X"
            " ⇒ 像素块 0x%08X / 状态块 0x%08X%s",
            width, height, format, fmt.bpp, gs ? gs->pitch : 0u, levels, usage, pool, device_object, arena,
            state, standalone ? "（独立 RT 表面）" : "");
    // ★ Phase 1：纹理创建观察者（**只读**广播）。放在 serial / 尺寸都写好之后、返回之前 ——
    //   消费方拿到的是可直接 join 的身份。没有观察者时只付一次空 vector 检查。
    if (!g_texture_observers.empty()) {
        TextureCreateObs obs;
        obs.serial = serial;
        obs.width = width;
        obs.height = height;
        obs.usage = usage;
        obs.state_ea = state;
        obs.device_ea = device_object;
        for (const TextureCreateObserverEntry& entry : g_texture_observers) {
            if (entry.fn != nullptr) entry.fn(entry.user, obs);
        }
    }
    return state;
}

bool textureInfoOfState(X86& cpu, std::uint32_t state, TextureInfo* out, std::string* why) {
    if (state == 0) {
        if (why) *why = "D3D9：纹理状态块 EA 为 0";
        return false;
    }
    if (!cpu.mem->committed(state, kTxBytes)) {
        if (why) *why = "D3D9：纹理状态块未提交（野指针？）";
        return false;
    }
    const std::uint32_t magic = cpu.mem->rd32(state + kTxMagic);
    if (magic != kTxMagicValue) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：纹理状态块 0x%08X 的 magic 是 0x%08X（应为 'TEX1'）", state, magic);
        if (why) *why = buf;
        return false;
    }
    TextureInfo t;
    t.state = state;
    t.device = cpu.mem->rd32(state + kTxDevice);
    t.arena = cpu.mem->rd32(state + kTxArena);
    t.width = cpu.mem->rd32(state + kTxWidth);
    t.height = cpu.mem->rd32(state + kTxHeight);
    t.format = cpu.mem->rd32(state + kTxFormat);
    t.bpp = cpu.mem->rd32(state + kTxBpp);
    t.pitch = cpu.mem->rd32(state + kTxPitch);
    t.levels = cpu.mem->rd32(state + kTxLevels);
    t.usage = cpu.mem->rd32(state + kTxUsage);
    t.pool = cpu.mem->rd32(state + kTxPool);
    t.standalone = cpu.mem->rd32(state + kTxStandalone) != 0;
    t.locks = cpu.mem->rd32(state + kTxLocks);
    t.locked = cpu.mem->rd32(state + kTxLocked) != 0;
    t.version = cpu.mem->rd32(state + kTxVersion);
    t.serial = cpu.mem->rd32(state + kTxSerial);
    t.write_version = cpu.mem->rd32(state + kTxWriteVersion);
    t.prev_write_version = cpu.mem->rd32(state + kTxPrevWriteVersion);
    for (int i = 0; i < 4; ++i) {
        t.write_rect[i] = static_cast<std::int32_t>(cpu.mem->rd32(state + kTxWriteX0 + static_cast<std::uint32_t>(i) * 4u));
    }
    *out = t;
    return true;
}

bool textureInfo(X86& cpu, std::uint32_t object, TextureInfo* out, std::string* why) {
    if (!cpu.com) {
        if (why) *why = "D3D9：cpu.com 为空（不是 COM 对象）";
        return false;
    }
    const std::uint32_t state = cpu.com->userOf(object);
    if (state == 0) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：0x%08X 不是本模块建的纹理对象（obj+8 没有状态块）", object);
        if (why) *why = buf;
        return false;
    }
    return textureInfoOfState(cpu, state, out, why);
}

// 纹理像素抽样（**只读**；`tests/movie_logo.cpp` 的像素判据用）。
// 每 64 个像素取一个（1280×720 ⇒ 14400 个），只支持 4bpp（影片纹理 = A8R8G8B8）。
bool sampleTexture(X86& cpu, std::uint32_t object, TexturePixels* out) {
    if (out == nullptr) return false;
    *out = TexturePixels{};
    TextureInfo tex;
    if (!textureInfo(cpu, object, &tex, nullptr)) return false;
    // ★ `TextureInfo::bpp` 是**位**（A8R8G8B8 ⇒ 32）；`samplePixels` 要的是**字节/像素**。
    const std::uint32_t bytes_per_pixel = tex.bpp / 8u;
    if ((bytes_per_pixel != 4u && bytes_per_pixel != 2u) || tex.width == 0 || tex.height == 0 ||
        tex.arena == 0) {
        return false;
    }
    out->width = tex.width;
    out->height = tex.height;
    samplePixels(cpu, tex.arena, tex.width, tex.height, tex.pitch, bytes_per_pixel, &out->nonzero,
                 &out->sampled, &out->hash);
    return out->sampled != 0;
}

bool surfaceInfoOfState(X86& cpu, std::uint32_t state, TextureInfo* out, std::string* why) {
    TextureInfo tex;
    if (textureInfoOfState(cpu, state, &tex, nullptr)) {
        *out = tex;
        return true;
    }
    DeviceInfo dev;
    if (!deviceInfoOfState(cpu, state, &dev, why)) return false;
    TextureInfo t;
    t.state = state;
    t.device = dev.object;  // 后缓冲 surface 的 GetDevice 回答设备对象（+60）
    t.arena = dev.arena;
    t.width = static_cast<std::uint32_t>(dev.width);
    t.height = static_cast<std::uint32_t>(dev.height);
    t.format = dev.format;
    t.bpp = dev.bpp;
    t.pitch = dev.pitch;
    t.levels = 1;
    t.usage = 0;
    t.pool = 0;
    *out = t;
    return true;
}

void destroyTextureState(X86& cpu, std::uint32_t state) {
    if (state == 0 || !cpu.mem || !cpu.mem->committed(state, kTxBytes)) return;
    if (cpu.mem->rd32(state + kTxMagic) != kTxMagicValue) return;
    const std::uint32_t arena = cpu.mem->rd32(state + kTxArena);
    // ★ 派生 mip 链是**宿主旁路表**的一项（键 = serial）：纹理对象没了就必须一起删，
    //   ⛔ 不能等 LRU（那会在 serial 早已不存在的表里留一条"没人认领"的链，把内存账弄脏）。
    //   判据与下面要清 magic 的顺序无关，但**必须在清 magic 之前**读（清了就再进不了本函数）。
    const std::uint32_t serial = cpu.mem->rd32(state + kTxSerial);
    // ★ 先取 owner，**再**清 magic / free 状态块（本单 REQ-01M6X4MSCMMFEXYXCSK6V61QR2）：
    //   这两步不可逆（magic 清了就再进不了本函数、状态块会随堆复用），所以"该不该回收"的判据
    //   必须在它们之前成立。服务视图来自 `Machine::wire()`（`X86::host`），不受 `activeMachine()` 被改写的影响。
    HostServices* m = hostOf(cpu);
    cpu.mem->wr32(state + kTxMagic, 0);
    if (serial != 0u) g_mip_chains.erase(serial);
    if (m != nullptr && arena != 0) m->surfaces().destroy(arena);
    if (cpu.heap) cpu.heap->free(state);
}

bool writeTextureDesc(X86& cpu, const TextureInfo& tex, std::uint32_t level, std::uint32_t desc_ea,
                      std::string* why) {
    if (level != 0) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "D3D9：GetLevelDesc 的 Level=%u（本线只有 level 0）", level);
        if (why) *why = buf;
        return false;
    }
    if (!committedOut(cpu, desc_ea, kTextureDescBytes, "D3DSURFACE_DESC", why)) return false;
    cpu.mem->fillBytes(desc_ea, 0, kTextureDescBytes);
    cpu.mem->wr32(desc_ea + kSdFormat, tex.format);
    cpu.mem->wr32(desc_ea + kSdType, kRTypeSurface);
    cpu.mem->wr32(desc_ea + kSdUsage, tex.usage);
    cpu.mem->wr32(desc_ea + kSdPool, tex.pool);
    cpu.mem->wr32(desc_ea + kSdMultiSampleType, 0u);
    cpu.mem->wr32(desc_ea + kSdMultiSampleQuality, 0u);
    cpu.mem->wr32(desc_ea + kSdWidth, tex.width);
    cpu.mem->wr32(desc_ea + kSdHeight, tex.height);
    return true;
}

bool lockRect(X86& cpu, const TextureInfo& tex, std::uint32_t level, std::uint32_t locked_rect_ea,
              std::uint32_t rect_ea, std::uint32_t flags, std::string* why) {
    if (level != 0) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "D3D9：LockRect 的 Level=%u（本线只有 level 0）", level);
        if (why) *why = buf;
        return false;
    }
    if (tex.locked) {
        if (why) *why = "D3D9：LockRect 在已锁的 level 上（真机也是 D3DERR_INVALIDCALL）";
        return false;
    }
    if (!committedOut(cpu, locked_rect_ea, 8u, "D3DLOCKED_RECT", why)) return false;
    HostServices* m = nullptr;
    if (!requireMachine(cpu, &m, why)) return false;
    GuestSurface* gs = m->surfaces().find(tex.arena);
    if (!gs) {
        if (why) *why = "D3D9：纹理像素不在 arena 里（纹理状态与 arena 不一致）";
        return false;
    }
    // ★ 屏障（屏障清单「LockRect」）：如果这块纹理正是当前 GPU 镜像的目标（纹理当 RT），
    //   guest 像素是过期的 ⇒ 先 flush + 读回。不是目标就不热路径（⛔ 不把别的 target 读进来）。
    if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr && gpu->rasterActive() && gpu->rasterDirty()) {
        std::uint8_t* base = m->surfaces().pixels(*gs);
        if (gpu->rasterTargetBase() != nullptr && gpu->rasterTargetBase() == base) {
            std::string sync_err;
            if (!gpu->rasterSyncToGuest(base, gs->pitch, gs->width, gs->height, &sync_err)) {
                if (why) *why = "D3D9：LockRect 前 GPU 像素读回失败：" + sync_err;
                return false;
            }
        }
    }
    const int bpp = static_cast<int>(gs->format.bytesPerPixel());
    int left = 0;
    int top = 0;
    int right = gs->width;
    int bottom = gs->height;
    if (rect_ea != 0) {
        if (!committedOut(cpu, rect_ea, 16u, "LockRect 的 RECT", why)) return false;
        left = static_cast<int>(cpu.mem->rd32(rect_ea + 0));
        top = static_cast<int>(cpu.mem->rd32(rect_ea + 4));
        right = static_cast<int>(cpu.mem->rd32(rect_ea + 8));
        bottom = static_cast<int>(cpu.mem->rd32(rect_ea + 12));
        if (left < 0 || top < 0 || right > gs->width || bottom > gs->height || right <= left || bottom <= top) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "D3D9：LockRect 的 RECT=(%d,%d,%d,%d) 越界 / 空（纹理 %dx%d）", left, top,
                          right, bottom, gs->width, gs->height);
            if (why) *why = buf;
            return false;
        }
    }
    const std::uint32_t bits = tex.arena + static_cast<std::uint32_t>(top) * gs->pitch +
                               static_cast<std::uint32_t>(left) * static_cast<std::uint32_t>(bpp);
    // D3DLOCKED_RECT = { INT Pitch; void* pBits; }（32 位进程 ⇒ 8 B）
    cpu.mem->wr32(locked_rect_ea + 0, gs->pitch);
    cpu.mem->wr32(locked_rect_ea + 4, bits);
    cpu.mem->wr32(tex.state + kTxLocks, tex.locks + 1u);
    cpu.mem->wr32(tex.state + kTxLocked, 1u);
    // ★ 记下本次锁允许写的矩形（GPU 后端只上传这块；`rect==NULL` = 整幅）。
    //   ⚠ 语义根据：D3D9 契约只允许 guest 写锁定矩形内的像素；矩形外直写是未定义行为。
    cpu.mem->wr32(tex.state + kTxPendingX0, static_cast<std::uint32_t>(left));
    cpu.mem->wr32(tex.state + kTxPendingY0, static_cast<std::uint32_t>(top));
    cpu.mem->wr32(tex.state + kTxPendingX1, static_cast<std::uint32_t>(right));
    cpu.mem->wr32(tex.state + kTxPendingY1, static_cast<std::uint32_t>(bottom));
    // ★ 锁期间内容 = "未知"：guest 拿到 pBits 之后可能随时改像素，而它**不一定**会 Unlock 再被采样。
    //   置 0 ⇒ 采样退回内容哈希（未优化前的行为）。⛔ 不要留旧版本号：那会让"锁内写"被缓存跳过。
    cpu.mem->wr32(tex.state + kTxVersion, 0u);
    if (flags != 0) {
        // DISCARD/NOOVERWRITE/READONLY 对"guest 内存里的像素"没有可观察差异 ⇒ 只记录（不静默）
        d3d9Log("LockRect", "Flags=0x%08X 被记录（guest 像素没有 DISCARD/READONLY 语义）", flags);
    }
    d3d9Log("LockRect", "Level=0 ⇒ Pitch=%u pBits=0x%08X（矩形 %d,%d..%d,%d）", gs->pitch, bits, left, top, right,
            bottom);
    return true;
}

bool unlockRect(X86& cpu, const TextureInfo& tex, std::uint32_t level, std::string* why) {
    if (level != 0) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "D3D9：UnlockRect 的 Level=%u（本线只有 level 0）", level);
        if (why) *why = buf;
        return false;
    }
    if (!tex.locked) {
        if (why) *why = "D3D9：UnlockRect 在未锁的 level 上（真机也是 D3DERR_INVALIDCALL）";
        return false;
    }
    cpu.mem->wr32(tex.state + kTxLocked, 0u);
    // ★ 解锁 ⇒ 内容**已知**（guest 内存此刻就是真值），发一个**没出现过**的序列号。
    //   为什么不是 `version + 1`：version 可能被 lock（或 RT 降级）置成 0，加 1 会回落到 1/旧号，
    //   撞上 GPU 缓存里同号 generation ⇒ 静默用旧纹理。序列号只增不复用 ⇒ 不可能撞。
    //
    // ★ 例外：这块纹理**正被当成 render target**（`SetRenderTarget` 绑的就是它的表面）。
    //   那种情况下解锁之后宿主仍会往同一块像素写（Clear / CPU 光栅回退 / GPU 读回），
    //   而它们都不经过 unlockRect ⇒ 版本号不能再声称"已知"。保持 0（未知）。
    //   （不做这条的话：bind 置 0 → 解锁赋新号 → 再写 RT → 采样时快路径命中 ⇒ 旧图。）
    std::uint32_t version = 0;  // 0 = 保持"未知"
    // 判"这块纹理是不是当前 render target"。判不出来（设备状态块不在了）也按"未知"处理：
    // 宁可多哈希（慢），也不要发一个可能错的"已知"号（静默旧图）。
    //   ★ 判据与 Clear / `prepareContext` **同一个函数**（`colorTargetOfState`）：
    //     修前这里直读 `renderTargetArena`（`REQ-01M79ZRTXJCG303FKVEBFMNFPJ`）。
    //     判不出状态块（magic / committed 不对）⇒ 与修前逐位相同地当作"不是 RT"（`arena=0`）。
    const bool is_render_target = [&] {
        DeviceInfo dev;
        if (!deviceInfo(cpu, tex.device, &dev, nullptr)) return true;
        ColorTarget target;
        return colorTargetOfState(cpu, dev.pipeline, &target, nullptr) && target.arena == tex.arena;
    }();
    if (!is_render_target) {
        std::uint32_t seq = cpu.mem->rd32(tex.state + kTxVersionSeq);
        if (seq == 0) seq = 2u;  // 序列号回绕保护（0 是"未知"哨兵，⛔ 不能发出去）
        version = seq;
        // 4e9 次 unlock 之后才会回绕到 0；那时重新从 2 起发号 —— 实际上不可达，写在这里只是
        // 让"0 永不作为版本值"这条不变量成立（真到那一步，理论上可能撞旧号）。
        cpu.mem->wr32(tex.state + kTxVersionSeq, seq + 1u);
    }
    cpu.mem->wr32(tex.state + kTxVersion, version);
    // ★ 写区历史（方案 C）：解锁 ⇒ 本次 LockRect 的矩形成为"这一版内容"的写入区域；
    //   上一次的版本号退到 prev。RT 降级（version==0）⇒ 整条链作废：后端必须按整幅处理。
    if (version != 0) {
        cpu.mem->wr32(tex.state + kTxPrevWriteVersion, cpu.mem->rd32(tex.state + kTxWriteVersion));
        for (std::uint32_t i = 0; i < 4u; ++i) {
            cpu.mem->wr32(tex.state + kTxWriteX0 + i * 4u, cpu.mem->rd32(tex.state + kTxPendingX0 + i * 4u));
        }
        cpu.mem->wr32(tex.state + kTxWriteVersion, version);
    } else {
        cpu.mem->wr32(tex.state + kTxWriteVersion, 0u);
        cpu.mem->wr32(tex.state + kTxPrevWriteVersion, 0u);
    }

    return true;
}

// =====================================================================================
// 派生 mip 链（REQ-01M73G2724479XAVS176WBZ65Q）
// ★ 为什么**不**放进状态块 / SurfaceArena（与需求单的字面落点不同，理由在 d3d9.h 的口径里）：
//   ① `cpu.heap` 就是 **guest 自己的进程堆**（`HeapAlloc` / `LocalAlloc` / `GlobalAlloc` 全走它）⇒
//      三张 2048² A8R8G8B8 的链 ≈ 16.8 MiB 会直接和游戏抢地址空间，而 Draw 时才申请连续块
//      ⇒ 随机帧资源耗尽（那是硬停，不是"少一档画质"）。
//   ② `SurfaceArena` 是另一本账（128 MiB，后缓冲 / 纹理像素都在里面）：每级建一个 surface 会改
//      `surfaceCount()` / `bytesInUse()` —— `tests/d3dx9.cpp` 与 `tests/d3d9_pipeline.cpp` 拿它们当基线断言。
//   ③ 链是**内部派生数据**（guest 不可见：`LockRect` / `GetLevelDesc` 仍只有 level 0）⇒ 放宿主侧
//      旁路表最省事，也不给 guest 一个"能读到 mip"的假象。
// ★ 键 = `TextureInfo::serial`（进程级单调、永不复用）；条目在 `destroyTextureState` 里删。
// =====================================================================================

std::uint32_t mipLevelWidth(std::uint32_t width, std::uint32_t level) {
    if (width == 0u) return 0u;
    std::uint32_t w = width;
    for (std::uint32_t i = 0; i < level; ++i) {
        if (w <= 1u) return 1u;
        w >>= 1u;
    }
    return w;
}

std::uint32_t mipLevelHeight(std::uint32_t height, std::uint32_t level) {
    if (height == 0u) return 0u;
    std::uint32_t h = height;
    for (std::uint32_t i = 0; i < level; ++i) {
        if (h <= 1u) return 1u;
        h >>= 1u;
    }
    return h;
}

std::uint32_t mipLevelCount(std::uint32_t width, std::uint32_t height) {
    if (width == 0u || height == 0u) return 1u;
    std::uint32_t levels = 1u;
    std::uint32_t w = width;
    std::uint32_t h = height;
    while (w > 1u || h > 1u) {
        w = w > 1u ? (w >> 1u) : 1u;
        h = h > 1u ? (h >> 1u) : 1u;
        ++levels;
    }
    return levels;
}

std::uint32_t mipLevelPitch(std::uint32_t width, std::uint32_t bpp, std::uint32_t level) {
    const std::uint32_t bytes_per_pixel = bpp / 8u;
    if (bytes_per_pixel == 0u) return 0u;
    return alignedRowPitch(mipLevelWidth(width, level), bytes_per_pixel);
}

std::uint32_t mipLevelOffset(std::uint32_t width, std::uint32_t height, std::uint32_t bpp, std::uint32_t level) {
    const std::uint32_t count = mipLevelCount(width, height);
    if (level == 0u || level >= count) return 0u;
    std::uint32_t off = 0u;
    for (std::uint32_t i = 1u; i < level; ++i) {
        off += mipLevelPitch(width, bpp, i) * mipLevelHeight(height, i);
    }
    return off;
}

std::uint64_t mipChainBytes(std::uint32_t width, std::uint32_t height, std::uint32_t bpp) {
    const std::uint32_t count = mipLevelCount(width, height);
    std::uint64_t bytes = 0;
    for (std::uint32_t i = 1u; i < count; ++i) {
        bytes += static_cast<std::uint64_t>(mipLevelPitch(width, bpp, i)) * mipLevelHeight(height, i);
    }
    return bytes;
}

void mipDownsampleBox(const std::uint8_t* src, std::uint32_t src_w, std::uint32_t src_h, std::uint32_t src_pitch,
                      std::uint8_t* dst, std::uint32_t dst_w, std::uint32_t dst_h, std::uint32_t dst_pitch,
                      std::uint32_t bytes_per_pixel) {
    if (src == nullptr || dst == nullptr || bytes_per_pixel == 0u || bytes_per_pixel > 4u) return;
    if (src_w == 0u || src_h == 0u || dst_w == 0u || dst_h == 0u) return;
    // 只做"减半"这一档：尺寸对不上就什么都不做（⛔ 不猜调用方想要别的缩放）。
    if (dst_w != (src_w > 2u ? src_w / 2u : 1u) || dst_h != (src_h > 2u ? src_h / 2u : 1u)) return;
    for (std::uint32_t y = 0; y < dst_h; ++y) {
        // 覆盖范围 = [y*src_h/dst_h, (y+1)*src_h/dst_h)：偶数尺寸下正好是 2 行；
        // 奇数尺寸不丢最后一行（例如 3→1 取 3 行）。
        std::uint32_t sy0 = static_cast<std::uint32_t>((static_cast<std::uint64_t>(y) * src_h) / dst_h);
        std::uint32_t sy1 = static_cast<std::uint32_t>((static_cast<std::uint64_t>(y + 1u) * src_h) / dst_h);
        if (sy1 <= sy0) sy1 = sy0 + 1u;
        if (sy1 > src_h) sy1 = src_h;
        for (std::uint32_t x = 0; x < dst_w; ++x) {
            std::uint32_t sx0 = static_cast<std::uint32_t>((static_cast<std::uint64_t>(x) * src_w) / dst_w);
            std::uint32_t sx1 = static_cast<std::uint32_t>((static_cast<std::uint64_t>(x + 1u) * src_w) / dst_w);
            if (sx1 <= sx0) sx1 = sx0 + 1u;
            if (sx1 > src_w) sx1 = src_w;
            std::uint32_t sum[4] = {0u, 0u, 0u, 0u};
            std::uint32_t count = 0u;
            for (std::uint32_t sy = sy0; sy < sy1; ++sy) {
                const std::uint8_t* row = src + static_cast<std::size_t>(sy) * src_pitch;
                for (std::uint32_t sx = sx0; sx < sx1; ++sx) {
                    const std::uint8_t* p = row + static_cast<std::size_t>(sx) * bytes_per_pixel;
                    for (std::uint32_t c = 0; c < bytes_per_pixel; ++c) sum[c] += p[c];
                    ++count;
                }
            }
            std::uint8_t* d = dst + static_cast<std::size_t>(y) * dst_pitch +
                              static_cast<std::size_t>(x) * bytes_per_pixel;
            for (std::uint32_t c = 0; c < bytes_per_pixel; ++c) {
                // 逐通道 (sum + n/2) / n（含 alpha；⛔ 不做 premultiply —— D3D 的 mip 生成也不做）。
                d[c] = static_cast<std::uint8_t>((sum[c] + count / 2u) / count);
            }
        }
    }
}

void beginMipEpoch() {
    ++g_mip_epoch;
    if (g_mip_epoch == 0u) g_mip_epoch = 1u;  // 回绕保护（4e9 次 Draw 才可能）
}

const TextureMipChain* ensureTextureMipChain(X86& cpu, const TextureInfo& tex, bool* rebuilt, std::string* why) {
    if (rebuilt != nullptr) *rebuilt = false;
    if (tex.serial == 0u) {
        if (why) *why = "D3D9：纹理没有身份 serial（不是本模块建的纹理）";
        return nullptr;
    }
    const std::uint32_t bytes_per_pixel = tex.bpp / 8u;
    if (bytes_per_pixel == 0u || bytes_per_pixel > 4u || tex.width == 0u || tex.height == 0u) {
        if (why) *why = "D3D9：纹理尺寸 / 像素格式不支持派生 mip（bpp/尺寸非法）";
        return nullptr;
    }
    auto it = g_mip_chains.find(tex.serial);
    if (it != g_mip_chains.end()) {
        TextureMipChain& c = it->second;
        // ★ 失效判据：内容版本**已知**且与生成时一致。version == 0（Lock 中 / RT 降级 /
        //   markTextureContentUnknown）永远不命中 ⇒ 每批重建（⛔ 不许"未知就只采 level 0"）。
        if (c.valid && tex.version != 0u && c.version == tex.version && c.width == tex.width &&
            c.height == tex.height && c.bpp == tex.bpp && c.levels == mipLevelCount(tex.width, tex.height)) {
            c.use = ++g_mip_use;
            c.epoch = g_mip_epoch;  // 本轮用过 ⇒ 本轮的 LRU 回收不许碰它
            return &c;
        }
    }
    HostServices* m = hostOf(cpu);
    if (m == nullptr) {
        if (why) *why = "D3D9：派生 mip 拿不到宿主服务（纹理像素在 SurfaceArena 里）";
        return nullptr;
    }
    GuestSurface* gs = m->surfaces().find(tex.arena);
    if (!gs) {
        if (why) *why = "D3D9：派生 mip 找不到纹理像素块（状态块与 arena 不一致）";
        return nullptr;
    }
    const std::uint8_t* base = m->surfaces().pixels(*gs);
    if (base == nullptr) {
        if (why) *why = "D3D9：派生 mip 的 level 0 像素指针为空";
        return nullptr;
    }
    if (gs->width != static_cast<int>(tex.width) || gs->height != static_cast<int>(tex.height)) {
        if (why) *why = "D3D9：派生 mip 的 arena 尺寸与状态块不一致";
        return nullptr;
    }
    // ★ 逐级生成**从 level 1 开始、必须真的从 level 0 的像素算**：`mipLevels` 里 level 0 的源码
    //   就是 arena 里的像素（pitch = gs->pitch，可能比 w*4 宽 —— 按它读，⛔ 不假设紧密）。
    const std::uint32_t levels = mipLevelCount(tex.width, tex.height);
    const std::uint64_t bytes = mipChainBytes(tex.width, tex.height, tex.bpp);
    TextureMipChain& c = g_mip_chains[tex.serial];
    if (c.bytes.size() != bytes) c.bytes.assign(static_cast<std::size_t>(bytes), 0u);
    c.serial = tex.serial;
    c.levels = levels;
    c.width = tex.width;
    c.height = tex.height;
    c.bpp = tex.bpp;
    for (std::uint32_t lvl = 1u; lvl < levels; ++lvl) {
        const std::uint32_t sw = mipLevelWidth(tex.width, lvl - 1u);
        const std::uint32_t sh = mipLevelHeight(tex.height, lvl - 1u);
        const std::uint32_t spitch = (lvl == 1u) ? gs->pitch : mipLevelPitch(tex.width, tex.bpp, lvl - 1u);
        const std::uint8_t* s = (lvl == 1u)
                                   ? base
                                   : c.bytes.data() + mipLevelOffset(tex.width, tex.height, tex.bpp, lvl - 1u);
        const std::uint32_t dw = mipLevelWidth(tex.width, lvl);
        const std::uint32_t dh = mipLevelHeight(tex.height, lvl);
        const std::uint32_t dpitch = mipLevelPitch(tex.width, tex.bpp, lvl);
        std::uint8_t* d = c.bytes.data() + mipLevelOffset(tex.width, tex.height, tex.bpp, lvl);
        mipDownsampleBox(s, sw, sh, spitch, d, dw, dh, dpitch, bytes_per_pixel);
    }
    c.version = tex.version;
    c.valid = tex.version != 0u;
    c.use = ++g_mip_use;
    c.epoch = g_mip_epoch;
    ++g_mip_builds;
    if (rebuilt != nullptr) *rebuilt = true;
    // LRU：总量超上限就收最久没用的（⛔ 不收刚建出来的这张、也⛔ 不收本轮用过的任何一条
    //   —— 调用方可能正拿着它的指针）。
    for (;;) {
        std::uint64_t total = 0u;
        auto victim = g_mip_chains.end();
        for (auto i2 = g_mip_chains.begin(); i2 != g_mip_chains.end(); ++i2) {
            total += i2->second.bytes.size();
            if (i2->first == tex.serial) continue;
            // ★ 本轮（这次 Draw）用过的一律不动：调用方可能正拿着它的指针（见 d3d9.h 的契约）。
            if (i2->second.epoch == g_mip_epoch) continue;
            if (victim == g_mip_chains.end() || i2->second.use < victim->second.use) victim = i2;
        }
        if (total <= kMipCacheMaxBytes || victim == g_mip_chains.end()) break;
        g_mip_chains.erase(victim);
    }
    return &g_mip_chains[tex.serial];
}

MipCacheStats mipCacheStats() {
    MipCacheStats s;
    s.chains = g_mip_chains.size();
    for (const auto& kv : g_mip_chains) s.bytes += kv.second.bytes.size();
    s.builds = g_mip_builds;
    s.level0_fallbacks = g_mip_level0_fallbacks;
    return s;
}

void resetMipCache() {
    g_mip_chains.clear();
    g_mip_use = 0;
    g_mip_builds = 0;
    g_mip_level0_fallbacks = 0;
    g_mip_epoch = 1;
}

void noteMipLevel0Sampled() { ++g_mip_level0_fallbacks; }

// ★ 顶点声明对象 → 元素表（'VDCL' 头 + `CreateVertexDeclaration` 当时那份 D3DVERTEXELEMENT9 数组）。
//   光栅侧要按声明取顶点就必须能读到它；⛔ 不猜布局：magic / 长度不对就返回 false，由调用方响亮拒绝。
bool declarationElements(X86& cpu, std::uint32_t decl_object, const std::uint8_t** data, std::uint32_t* bytes) {
    if (data) *data = nullptr;
    if (bytes) *bytes = 0;
    if (decl_object == 0 || !cpu.com) return false;
    const std::uint32_t state = cpu.com->userOf(decl_object);
    if (state == 0 || !cpu.mem->committed(state, kVdHeader)) return false;
    if (cpu.mem->rd32(state) != kVdMagicValue) return false;
    const std::uint32_t n = cpu.mem->rd32(state + kVdBytes);
    if (n == 0 || n % 8u != 0 || !cpu.mem->committed(state + kVdData, n)) return false;
    if (data) *data = cpu.mem->host(state + kVdData);
    if (bytes) *bytes = n;
    return data != nullptr ? *data != nullptr : true;
}

// ---------------------------------------------------------------------------------------
// 后缓冲 surface 的 LockRect / UnlockRect（状态块 = 'D9D1'）
// ---------------------------------------------------------------------------------------
namespace {

// 状态块 → 像素块。判据不成立 = **本仓状态崩坏**（`*broken=true`），不是 guest 违约。
// ★ 这个判据必须在 `deviceInfoOfState` 之后：调用方（shim）已经用它区分了纹理路（'TEX1'）与后缓冲路。
bool backBufferSurface(X86& cpu, std::uint32_t state, HostServices** m_out, GuestSurface** gs_out, bool* broken,
                       std::string* why) {
    if (broken) *broken = false;
    if (m_out) *m_out = nullptr;
    if (gs_out) *gs_out = nullptr;
    HostServices* m = nullptr;
    if (!requireMachine(cpu, &m, why)) {
        if (broken) *broken = true;
        return false;
    }
    DeviceInfo dev;
    if (!deviceInfoOfState(cpu, state, &dev, why)) {
        if (broken) *broken = true;
        return false;
    }
    GuestSurface* gs = m->surfaces().find(dev.arena);
    if (gs == nullptr) {
        if (broken) *broken = true;
        if (why) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "D3D9：后缓冲像素块 0x%08X 不在 arena 里（设备状态与 arena 不一致）",
                          dev.arena);
            *why = buf;
        }
        return false;
    }
    *m_out = m;
    *gs_out = gs;
    return true;
}

}  // namespace

bool lockBackBuffer(X86& cpu, std::uint32_t state, std::uint32_t locked_rect_ea, std::uint32_t rect_ea,
                    std::uint32_t flags, bool* broken, std::string* why) {
    if (broken) *broken = false;
    HostServices* m = nullptr;
    GuestSurface* gs = nullptr;
    if (!backBufferSurface(cpu, state, &m, &gs, broken, why)) return false;

    // ---- 契约级检查（D3D9 的正常失败面 ⇒ 调用方答 D3DERR_INVALIDCALL；⛔ 不 trap）----
    // ① 后缓冲只有 swap chain 带 D3DPRESENTFLAG_LOCKABLE_BACKBUFFER 才可锁。
    if (!gs->d3d9_lockable) {
        if (why) *why = "D3D9：后缓冲没有 D3DPRESENTFLAG_LOCKABLE_BACKBUFFER ⇒ 不能锁";
        return false;
    }
    // ② 多重采样后缓冲不能锁（文档明说；本线 CreateDevice 先拒绝了 MSAA，这里是 LockRect 侧的兜底）。
    if (gs->d3d9_multisample != 0) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：后缓冲是多重采样（MultiSampleType=%u）⇒ 不能锁",
                      gs->d3d9_multisample);
        if (why) *why = buf;
        return false;
    }
    // ③ 面 LockRect 的合法 flags 里没有 NOOVERWRITE；未定义的位也不静默吞掉。
    if ((flags & ~kLockSurfaceAllowed) != 0) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "D3D9：后缓冲 LockRect 的 Flags=0x%08X 含面不认识的位（合法集 = "
                                        "DISCARD/DONOTWAIT/NO_DIRTY_UPDATE/NOSYSLOCK/READONLY）",
                      flags);
        if (why) *why = buf;
        return false;
    }
    // ④ DISCARD 只对 dynamic 资源合法；后缓冲不是 dynamic ⇒ 必失败（且 DISCARD 还禁止带子矩形）。
    if ((flags & kLockDiscard) != 0) {
        if (why) *why = "D3D9：后缓冲不是 dynamic 资源 ⇒ D3DLOCK_DISCARD 非法";
        return false;
    }
    // ⑤ 非嵌套：已锁再锁 = INVALIDCALL（纹理路同义，但那边失败会 trap —— 见 defects.md 的已知分歧）。
    if (gs->d3d9_locked) {
        if (why) *why = "D3D9：LockRect 在已锁的后缓冲上（D3DERR_INVALIDCALL）";
        return false;
    }
    if (!committedOut(cpu, locked_rect_ea, 8u, "D3DLOCKED_RECT", why)) return false;
    int left = 0;
    int top = 0;
    int right = gs->width;
    int bottom = gs->height;
    if (rect_ea != 0) {
        if (!committedOut(cpu, rect_ea, 16u, "LockRect 的 RECT", why)) return false;
        left = static_cast<int>(cpu.mem->rd32(rect_ea + 0));
        top = static_cast<int>(cpu.mem->rd32(rect_ea + 4));
        right = static_cast<int>(cpu.mem->rd32(rect_ea + 8));
        bottom = static_cast<int>(cpu.mem->rd32(rect_ea + 12));
        if (left < 0 || top < 0 || right > gs->width || bottom > gs->height || right <= left || bottom <= top) {
            char buf[160];
            std::snprintf(buf, sizeof(buf), "D3D9：LockRect 的 RECT=(%d,%d,%d,%d) 越界 / 空（后缓冲 %dx%d）", left,
                          top, right, bottom, gs->width, gs->height);
            if (why) *why = buf;
            return false;
        }
    }
    const std::uint32_t bpp = gs->format.bytesPerPixel();
    if (bpp == 0 || gs->pitch == 0) {
        if (broken) *broken = true;
        if (why) *why = "D3D9：后缓冲的像素格式 / 行距非法（状态崩坏）";
        return false;
    }

    // ★ 屏障（屏障清单「LockRect」，与纹理路同一形状）：这块 guest 像素若是当前 GPU 镜像目标，
    //   guest 拿到 pBits 之前必须把未读回的绘制落回 guest；不是目标 ⇒ 队列里的 draw 不写这块像素，
    //   只 flush（⛔ 不把别的 target 读回来）。
    if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr && gpu->rasterActive() && gpu->rasterDirty()) {
        std::uint8_t* base = m->surfaces().pixels(*gs);
        if (base == nullptr) {
            if (broken) *broken = true;
            if (why) *why = "D3D9：后缓冲像素指针为空（状态崩坏）";
            return false;
        }
        std::string gerr;
        if (gpu->rasterTargetBase() != nullptr && gpu->rasterTargetBase() == base) {
            if (!gpu->rasterSyncToGuest(base, gs->pitch, gs->width, gs->height, &gerr)) {
                if (broken) *broken = true;
                if (why) *why = "D3D9：LockRect 前 GPU 像素读回失败：" + gerr;
                return false;
            }
        } else if (!gpu->rasterFlush(&gerr)) {
            // 队列里的绘制不写这块像素 ⇒ flush 失败不影响本次锁的像素；但要出声（⛔ 不静默）。
            d3d9Warn("LockRect(backbuffer)", "GPU 队列 flush 失败：%s（锁的像素不是当前目标，继续）",
                     gerr.c_str());
        }
    }

    // ★ D3DLOCKED_RECT = { INT Pitch; void* pBits; }（32 位进程 ⇒ 8 B）
    //   · Pitch = **整幅**行距（锁子矩形不改）—— 真机逐行 memcpy 的源行距就是它（0x4A5018）
    //   · pBits = 像素首字节 + top*pitch + left*bpp ⇒ **矩形左上**（真机把它当目标首指针）
    const std::uint32_t bits = gs->ea + static_cast<std::uint32_t>(top) * gs->pitch +
                               static_cast<std::uint32_t>(left) * bpp;
    cpu.mem->wr32(locked_rect_ea + 0, gs->pitch);
    cpu.mem->wr32(locked_rect_ea + 4, bits);
    gs->d3d9_locked = true;
    gs->d3d9_lock_rect[0] = left;
    gs->d3d9_lock_rect[1] = top;
    gs->d3d9_lock_rect[2] = right;
    gs->d3d9_lock_rect[3] = bottom;
    ++gs->d3d9_lock_serial;
    if (flags != 0) {
        d3d9Log("LockRect(backbuffer)", "Flags=0x%08X 被记录（guest 像素没有 READONLY/NOSYSLOCK 语义）", flags);
    }
    d3d9Log("LockRect(backbuffer)",
            "Pitch=%u pBits=0x%08X（矩形 %d,%d..%d,%d）· 第 %u 次锁", gs->pitch, bits, left, top, right, bottom,
            gs->d3d9_lock_serial);
    return true;
}

bool unlockBackBuffer(X86& cpu, std::uint32_t state, bool* broken, std::string* why) {
    if (broken) *broken = false;
    HostServices* m = nullptr;
    GuestSurface* gs = nullptr;
    if (!backBufferSurface(cpu, state, &m, &gs, broken, why)) return false;
    if (!gs->d3d9_locked) {
        if (why) *why = "D3D9：UnlockRect 在未锁的后缓冲上（D3DERR_INVALIDCALL）";
        return false;
    }
    gs->d3d9_locked = false;
    // ★ 解锁**不**标脏 / 不发版本号：guest 是权威。下一次绘制在 `!rasterDirty()` 时会
    //   `rasterSyncFromGuest` 把 guest 像素上传（d3d9_pipeline / d3dx9_sprite 的既有口径）。
    //
    // ★ 锁期间竟然画了东西（D3D9 契约外）⇒ 出声。判据只在"这块像素就是当前镜像目标"时成立：
    //   非目标分支的 flush 也会把 dirty 置回 true（`d3d9_gpu.cpp` 的 rasterFlush 语义），那不是
    //   "锁期间有人改像素"。
    if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr && gpu->rasterActive() && gpu->rasterDirty()) {
        const std::uint8_t* base = m->surfaces().pixels(*gs);
        if (base != nullptr && gpu->rasterTargetBase() == base) {
            d3d9Warn("UnlockRect(backbuffer)",
                     "锁期间有未读回的 GPU 绘制 ⇒ guest 的写入可能在下一次读回时被覆盖");
        }
    }
    d3d9Log("UnlockRect(backbuffer)", "解锁（第 %u 次锁的矩形 %d,%d..%d,%d）", gs->d3d9_lock_serial,
            gs->d3d9_lock_rect[0], gs->d3d9_lock_rect[1], gs->d3d9_lock_rect[2], gs->d3d9_lock_rect[3]);
    return true;
}

std::uint32_t updateSurface(X86& cpu, std::uint32_t src_surface, std::uint32_t src_rect_ea,
                            std::uint32_t dst_surface, std::uint32_t dst_point_ea, std::string* why) {
    if (!cpu.com) {
        if (why) *why = "D3D9：UpdateSurface 没有 ComRegistry";
        return kFail;
    }
    auto surfaceInfo = [&](std::uint32_t obj, const char* name, TextureInfo* ti, std::uint32_t* state) -> bool {
        const char* iface = cpu.com->ifaceOf(obj);
        if (iface == nullptr || std::strcmp(iface, "IDirect3DSurface9") != 0) {
            if (why) *why = std::string("D3D9：UpdateSurface 的 ") + name + " 不是本模块的 IDirect3DSurface9";
            return false;
        }
        *state = cpu.com->userOf(obj);
        if (*state == 0) {
            if (why) *why = std::string("D3D9：UpdateSurface 的 ") + name + " 没有状态块";
            return false;
        }
        return surfaceInfoOfState(cpu, *state, ti, why);
    };
    TextureInfo src;
    TextureInfo dst;
    std::uint32_t src_state = 0;
    std::uint32_t dst_state = 0;
    if (!surfaceInfo(src_surface, "pSourceSurface", &src, &src_state)) return kInvalidCall;
    if (!surfaceInfo(dst_surface, "pDestinationSurface", &dst, &dst_state)) return kInvalidCall;
    if (src.format != dst.format) {
        char buf[200];
        std::snprintf(buf, sizeof(buf),
                      "D3D9：UpdateSurface 的源 / 目标格式不同（%u vs %u）⇒ D3DERR_INVALIDCALL", src.format,
                      dst.format);
        if (why) *why = buf;
        return kInvalidCall;
    }
    // 源矩形：缺省 = 整幅；越界 / 空 ⇒ INVALIDCALL（真机不做隐式裁剪）。
    std::int32_t sx = 0, sy = 0, sw = static_cast<std::int32_t>(src.width),
                 sh = static_cast<std::int32_t>(src.height);
    if (src_rect_ea != 0) {
        if (!committedOut(cpu, src_rect_ea, 16u, "pSourceRect", why)) return kInvalidCall;
        const std::int32_t l = static_cast<std::int32_t>(cpu.mem->rd32(src_rect_ea + 0));
        const std::int32_t t = static_cast<std::int32_t>(cpu.mem->rd32(src_rect_ea + 4));
        const std::int32_t r = static_cast<std::int32_t>(cpu.mem->rd32(src_rect_ea + 8));
        const std::int32_t b = static_cast<std::int32_t>(cpu.mem->rd32(src_rect_ea + 12));
        sx = l;
        sy = t;
        sw = r - l;
        sh = b - t;
        if (l < 0 || t < 0 || r > static_cast<std::int32_t>(src.width) ||
            b > static_cast<std::int32_t>(src.height) || sw <= 0 || sh <= 0) {
            if (why) *why = "D3D9：UpdateSurface 的 pSourceRect 越界 / 空（D3DERR_INVALIDCALL）";
            return kInvalidCall;
        }
    }
    std::int32_t dx = 0, dy = 0;
    if (dst_point_ea != 0) {
        if (!committedOut(cpu, dst_point_ea, 8u, "pDestPoint", why)) return kInvalidCall;
        dx = static_cast<std::int32_t>(cpu.mem->rd32(dst_point_ea + 0));
        dy = static_cast<std::int32_t>(cpu.mem->rd32(dst_point_ea + 4));
    }
    if (dx < 0 || dy < 0 || dx + sw > static_cast<std::int32_t>(dst.width) ||
        dy + sh > static_cast<std::int32_t>(dst.height)) {
        if (why) *why = "D3D9：UpdateSurface 的目标区域放不下（D3DERR_INVALIDCALL）";
        return kInvalidCall;
    }
    HostServices* m = hostOf(cpu);
    if (m == nullptr) {
        if (why) *why = "D3D9：UpdateSurface 拿不到宿主服务";
        return kFail;
    }
    GuestSurface* sg = m->surfaces().find(src.arena);
    GuestSurface* dg = m->surfaces().find(dst.arena);
    if (sg == nullptr || dg == nullptr) {
        if (why) *why = "D3D9：UpdateSurface 的源 / 目标像素不在 arena 里（状态与 arena 不一致）";
        return kFail;
    }
    // 屏障（与 lockRect / getRenderTargetData 同一形状）：源是当前 GPU 镜像目标 ⇒ 先读回。
    if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr && gpu->rasterActive() && gpu->rasterDirty()) {
        std::uint8_t* sbase = m->surfaces().pixels(*sg);
        std::string gerr;
        if (gpu->rasterTargetBase() != nullptr && gpu->rasterTargetBase() == sbase) {
            if (!gpu->rasterSyncToGuest(sbase, sg->pitch, sg->width, sg->height, &gerr)) {
                if (why) *why = "D3D9：UpdateSurface 前 GPU 像素读回失败：" + gerr;
                return kFail;
            }
        } else if (!gpu->rasterFlush(&gerr)) {
            if (why) *why = "D3D9：UpdateSurface 前 GPU 队列 flush 失败：" + gerr;
            return kFail;
        }
    }
    const std::uint32_t bpp = sg->format.bytesPerPixel();
    const std::uint32_t row_bytes = static_cast<std::uint32_t>(sw) * bpp;
    if (bpp == 0 || sg->pitch == 0 || dg->pitch == 0 || row_bytes > sg->pitch || row_bytes > dg->pitch) {
        if (why) *why = "D3D9：UpdateSurface 的格式 / 行距非法（状态崩坏）";
        return kFail;
    }
    const std::uint8_t* sbase = m->surfaces().pixels(*sg);
    std::uint8_t* dbase = m->surfaces().pixels(*dg);
    for (std::int32_t y = 0; y < sh; ++y) {
        std::memcpy(dbase + static_cast<std::size_t>(dy + y) * dg->pitch +
                        static_cast<std::size_t>(dx) * bpp,
                    sbase + static_cast<std::size_t>(sy + y) * sg->pitch +
                        static_cast<std::size_t>(sx) * bpp,
                    row_bytes);
    }
    markTextureContentUnknown(cpu, dst_state);
    d3d9Log("UpdateSurface", "surface 0x%08X (%d,%d %dx%d) → 0x%08X (%d,%d)：%d 行 × %u B", src_surface, sx, sy, sw,
            sh, dst_surface, dx, dy, sh, row_bytes);
    return kOk;
}

// ---------------------------------------------------------------------------------------
// `D3DXLoadSurfaceFromSurface` 的语义层（导出在 `shims/d3dx9.cpp`）
// ---------------------------------------------------------------------------------------
namespace {

// 32bpp 的两套通道序（D3DFORMAT 值）：None = 不是这两套里的任何一个。
enum class ChannelOrder32 { None, BgraBytes, RgbaBytes };
ChannelOrder32 channelOrder32(std::uint32_t format) {
    switch (format) {
        case kFmtA8R8G8B8:  // 内存字节序 B,G,R,A
        case kFmtX8R8G8B8:  // 内存字节序 B,G,R,X
            return ChannelOrder32::BgraBytes;
        case kFmtA8B8G8R8:  // 内存字节序 R,G,B,A
        case kFmtX8B8G8R8:  // 内存字节序 R,G,B,X
            return ChannelOrder32::RgbaBytes;
        default:
            return ChannelOrder32::None;
    }
}

}  // namespace

SurfaceCopyPlan surfaceCopyPlan(std::uint32_t src_format, std::uint32_t dst_format) {
    SurfaceCopyPlan plan;
    SurfaceFormat sfmt;
    SurfaceFormat dfmt;
    const bool s_known = surfaceFormatForD3DFormat(src_format, &sfmt);
    const bool d_known = surfaceFormatForD3DFormat(dst_format, &dfmt);
    // ① 同一个 D3DFORMAT（纹理支持集里的 21/22/23/24/25/26）：逐字节直拷，bpp 取支持集那一份。
    if (s_known && d_known && src_format == dst_format) {
        plan.supported = true;
        plan.bytes_per_pixel = sfmt.bytesPerPixel();
        return plan;
    }
    // ②③ 32bpp 的两套通道序：同序 ⇒ 恒等映射（21↔22、32↔33 只差顶字节算不算 alpha）；
    //    跨序 ⇒ 只换 R/B（{2,1,0,3}），顶字节原样照抄（⛔ 不臆造 X8 的 0xFF / 0x00）。
    const ChannelOrder32 so = channelOrder32(src_format);
    const ChannelOrder32 dow = channelOrder32(dst_format);
    if (so != ChannelOrder32::None && dow != ChannelOrder32::None) {
        // ★ 裁决（`REQ-01M7K04EY6D3GQNB5DRWP0DYJ8` 洞 1）：**`22→21` 一律不支持** ⇒ 调用方响亮停
        //   （`Unsupported` ⇒ `Trap`）。理由：本仓格式表里 X8 的顶字节 `amask = 0u`（不携带信息），
        //   照抄会把它写成目标的 **alpha** ⇒ 目标被采样 / 混色时像素变透明。
        //   ⛔ 不填 0xFF / 0x00（那是"猜一个转换语义"，与 §6 准入门冲突；真机口径未取证）。
        //   ★ 反方向 `21→22`（丢 alpha）**保持允许** —— 那是丢信息，不是造信息。
        //   ⚠ 邻臂 `33→32`（X8B8G8R8 → A8B8G8R8）是**同一个形状**，但 32/33 建不出真 surface、
        //     父级裁决只点名 `22→21` ⇒ 这一格**保持原状**（未裁决 ⇒ 不改，⛔ 不越权改裁决）。
        if (src_format == kFmtX8R8G8B8 && dst_format == kFmtA8R8G8B8) return plan;  // supported = false
        plan.supported = true;
        plan.bytes_per_pixel = 4u;
        if (so != dow) {
            plan.byte_map[0] = 2u;
            plan.byte_map[2] = 0u;
        }
        return plan;
    }
    // ④ 其它（16bpp ↔ 32bpp、不同 16bpp 格式、未知格式、深度格式…）⇒ 不支持。
    return plan;
}

SurfaceCopyResult copySurfaceRect(X86& cpu, std::uint32_t src_surface, std::uint32_t src_rect_ea,
                                  std::uint32_t dst_surface, std::uint32_t dst_rect_ea,
                                  std::uint32_t color_key, std::string* why) {
    if (!cpu.com) {
        if (why) *why = "D3DXLoadSurfaceFromSurface：没有 ComRegistry（装配问题）";
        return SurfaceCopyResult::Broken;
    }
    // 色键：文档**明写** "ColorKey … always a 32-bit ARGB color … Alpha is significant"
    //   （https://learn.microsoft.com/en-us/windows/win32/direct3d9/d3dxloadsurfacefromsurface）
    //   ⇒ 比较口径**不是**无法定义，是**本期没实现**（洞 3：旧文案说"文档没写死"，那是错的）。
    // ★ 调用方传 0 是正常路径（0 = 禁用色键），不是缺口。
    if (color_key != 0) {
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "D3DXLoadSurfaceFromSurface：ColorKey=0x%08X 本期未实现（文档已定义：32-bit ARGB、"
                      "alpha 参与比较 ⇒ 匹配像素写成透明黑；见 "
                      "https://learn.microsoft.com/en-us/windows/win32/direct3d9/d3dxloadsurfacefromsurface）"
                      "⇒ 本线不做，⛔ 不猜",
                      color_key);
        if (why) *why = buf;
        return SurfaceCopyResult::Unsupported;
    }
    // 两边都必须是本模块建的 IDirect3DSurface9；不是 ⇒ 契约错（D3DERR_INVALIDCALL，可继续）；
    // 是我们的对象却没有状态块 / 状态块 magic 不对 ⇒ 装配崩坏（响亮停）。
    auto resolve = [&](std::uint32_t obj, const char* name, TextureInfo* ti, std::uint32_t* state,
                       SurfaceCopyResult* fail) -> bool {
        if (obj == 0) {
            if (why) *why = std::string("D3DXLoadSurfaceFromSurface：") + name + " 为 NULL";
            *fail = SurfaceCopyResult::Contract;
            return false;
        }
        const char* iface = cpu.com->ifaceOf(obj);
        if (iface == nullptr || std::strcmp(iface, "IDirect3DSurface9") != 0) {
            if (why) *why = std::string("D3DXLoadSurfaceFromSurface：") + name + " 不是本模块的 IDirect3DSurface9";
            *fail = SurfaceCopyResult::Contract;
            return false;
        }
        *state = cpu.com->userOf(obj);
        if (*state == 0) {
            if (why) *why = std::string("D3DXLoadSurfaceFromSurface：") + name + " 没有状态块（装配崩坏）";
            *fail = SurfaceCopyResult::Broken;
            return false;
        }
        if (!surfaceInfoOfState(cpu, *state, ti, why)) {
            const std::string detail = why != nullptr ? *why : std::string();
            if (why) *why = std::string("D3DXLoadSurfaceFromSurface：") + name + " 的状态块不可用：" + detail;
            *fail = SurfaceCopyResult::Broken;
            return false;
        }
        return true;
    };
    TextureInfo src;
    TextureInfo dst;
    std::uint32_t src_state = 0;
    std::uint32_t dst_state = 0;
    SurfaceCopyResult fail = SurfaceCopyResult::Contract;
    if (!resolve(src_surface, "pSourceSurface", &src, &src_state, &fail)) return fail;
    if (!resolve(dst_surface, "pDestinationSurface", &dst, &dst_state, &fail)) return fail;

    // ★ 裁决（洞 2）：**同一个 surface 的自拷贝一律 `D3DERR_INVALIDCALL`**（可继续的契约错）。
    //   理由：下面按行 `memcpy` 且不比较源 / 目标对象；矩形错位时行区间重叠 ⇒ `memcpy` UB，
    //   而且会把**尚未读到的源行**先覆盖掉（像素搬花）。真机行为未取证
    //   ⇒ ⛔ 不猜"应该支持自拷贝"（也不做"先拷到临时缓冲"那种猜出来的语义）。
    //   ⚠ 只判**对象身份**（父级裁决的口径）；两个不同对象包同一个状态块（同一块 arena）的
    //     别名情形未裁决 ⇒ 不在这里扩权（见需求单"判不了"）。
    if (src_surface == dst_surface) {
        if (why)
            *why = "D3DXLoadSurfaceFromSurface：pSourceSurface == pDestinationSurface（同一 surface 的"
                   "自拷贝会让行区间重叠 ⇒ memcpy UB + 覆盖尚未读到的源行；真机行为未取证）"
                   "⇒ D3DERR_INVALIDCALL，⛔ 不猜\"应该支持自拷贝\"";
        return SurfaceCopyResult::Contract;
    }

    // 半开矩形 [left,right) × [top,bottom)；rect == NULL ⇒ **整幅该 surface**。
    // 越界 / 空 / 指针不可读 ⇒ 契约错（⛔ 不隐式裁剪，与 updateSurface 同口径）。
    auto read_rect = [&](std::uint32_t ea, std::uint32_t w, std::uint32_t h, const char* name,
                         std::int32_t* l, std::int32_t* t, std::int32_t* r, std::int32_t* b) -> bool {
        if (ea == 0) {
            *l = 0;
            *t = 0;
            *r = static_cast<std::int32_t>(w);
            *b = static_cast<std::int32_t>(h);
            return true;
        }
        if (!committedOut(cpu, ea, 16u, name, why)) return false;
        *l = static_cast<std::int32_t>(cpu.mem->rd32(ea + 0));
        *t = static_cast<std::int32_t>(cpu.mem->rd32(ea + 4));
        *r = static_cast<std::int32_t>(cpu.mem->rd32(ea + 8));
        *b = static_cast<std::int32_t>(cpu.mem->rd32(ea + 12));
        if (*l < 0 || *t < 0 || *r > static_cast<std::int32_t>(w) ||
            *b > static_cast<std::int32_t>(h) || *r <= *l || *b <= *t) {
            char buf[220];
            std::snprintf(buf, sizeof(buf),
                          "D3DXLoadSurfaceFromSurface：%s=(%d,%d,%d,%d) 越界 / 空（面 %ux%u）⇒ D3DERR_INVALIDCALL"
                          "（⛔ 不隐式裁剪）",
                          name, *l, *t, *r, *b, w, h);
            if (why) *why = buf;
            return false;
        }
        return true;
    };
    std::int32_t sl = 0, st = 0, sr = 0, sb = 0;
    std::int32_t dl = 0, dt = 0, dr = 0, db = 0;
    if (!read_rect(src_rect_ea, src.width, src.height, "pSrcRect", &sl, &st, &sr, &sb))
        return SurfaceCopyResult::Contract;
    if (!read_rect(dst_rect_ea, dst.width, dst.height, "pDestRect", &dl, &dt, &dr, &db))
        return SurfaceCopyResult::Contract;
    const std::int32_t sw = sr - sl;
    const std::int32_t sh = sb - st;
    const std::int32_t dw = dr - dl;
    const std::int32_t dh = db - dt;
    // 文档：尺寸不等时按 Filter 缩放。本线只做 1:1；⛔ 不静默按左上角硬拷（"尺寸对、内容错"）。
    if (sw != dw || sh != dh) {
        char buf[220];
        std::snprintf(buf, sizeof(buf),
                      "D3DXLoadSurfaceFromSurface：源矩形 %dx%d ≠ 目标矩形 %dx%d（文档口径 = 按 Filter 缩放；"
                      "本线只做 1:1 ⇒ 不实现，⛔ 不按左上角硬拷）",
                      sw, sh, dw, dh);
        if (why) *why = buf;
        return SurfaceCopyResult::Unsupported;
    }
    const SurfaceCopyPlan plan = surfaceCopyPlan(src.format, dst.format);
    if (!plan.supported) {
        char buf[220];
        std::snprintf(buf, sizeof(buf),
                      "D3DXLoadSurfaceFromSurface：D3DFORMAT %u → %u 的转换未实现（本线只做 1:1 直拷、"
                      "32bpp 的 RGBA↔BGRA、同序 32bpp；其它组合 ⛔ 不猜）",
                      src.format, dst.format);
        if (why) *why = buf;
        return SurfaceCopyResult::Unsupported;
    }
    HostServices* m = hostOf(cpu);
    if (m == nullptr) {
        if (why) *why = "D3DXLoadSurfaceFromSurface：拿不到宿主服务";
        return SurfaceCopyResult::Broken;
    }
    GuestSurface* sg = m->surfaces().find(src.arena);
    GuestSurface* dg = m->surfaces().find(dst.arena);
    if (sg == nullptr || dg == nullptr) {
        if (why) *why = "D3DXLoadSurfaceFromSurface：源 / 目标像素不在 arena 里（状态与 arena 不一致）";
        return SurfaceCopyResult::Broken;
    }
    const std::uint32_t bpp = plan.bytes_per_pixel;
    if (bpp == 0 || sg->format.bytesPerPixel() != bpp || dg->format.bytesPerPixel() != bpp ||
        sg->pitch == 0 || dg->pitch == 0) {
        if (why) *why = "D3DXLoadSurfaceFromSurface：格式 / 行距与计划不一致（状态崩坏）";
        return SurfaceCopyResult::Broken;
    }
    const std::uint32_t row_bytes = static_cast<std::uint32_t>(sw) * bpp;
    if (row_bytes > sg->pitch || row_bytes > dg->pitch) {
        if (why) *why = "D3DXLoadSurfaceFromSurface：行字节数超过行距（状态崩坏）";
        return SurfaceCopyResult::Broken;
    }
    std::uint8_t* sbase = m->surfaces().pixels(*sg);
    std::uint8_t* dbase = m->surfaces().pixels(*dg);
    if (sbase == nullptr || dbase == nullptr) {
        if (why) *why = "D3DXLoadSurfaceFromSurface：像素指针为空（状态崩坏）";
        return SurfaceCopyResult::Broken;
    }
    // 屏障（与 lockRect / updateSurface / getRenderTargetData 同一形状）：
    //   源是当前 GPU 镜像目标 ⇒ 先把未读回的绘制落回 guest；目标是同一块镜像 ⇒ 同做（否则拷贝会被读回盖掉）；
    //   都不是 ⇒ 只 flush（队列里的绘制不写这两块像素）。
    if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr && gpu->rasterActive() && gpu->rasterDirty()) {
        std::string gerr;
        const void* target = gpu->rasterTargetBase();
        if (target != nullptr && (target == sbase || target == dbase)) {
            const bool target_is_src = target == sbase;
            GuestSurface* tg = target_is_src ? sg : dg;
            if (!gpu->rasterSyncToGuest(target_is_src ? sbase : dbase, tg->pitch, tg->width, tg->height, &gerr)) {
                if (why) *why = "D3DXLoadSurfaceFromSurface：拷贝前 GPU 像素读回失败：" + gerr;
                return SurfaceCopyResult::Broken;
            }
        } else if (!gpu->rasterFlush(&gerr)) {
            if (why) *why = "D3DXLoadSurfaceFromSurface：拷贝前 GPU 队列 flush 失败：" + gerr;
            return SurfaceCopyResult::Broken;
        }
    }
    const bool identity = plan.byte_map[0] == 0u && plan.byte_map[1] == 1u && plan.byte_map[2] == 2u &&
                          plan.byte_map[3] == 3u;
    for (std::int32_t y = 0; y < sh; ++y) {
        const std::uint8_t* srow = sbase + static_cast<std::size_t>(st + y) * sg->pitch +
                                   static_cast<std::size_t>(sl) * bpp;
        std::uint8_t* drow = dbase + static_cast<std::size_t>(dt + y) * dg->pitch +
                             static_cast<std::size_t>(dl) * bpp;
        if (identity) {
            std::memcpy(drow, srow, row_bytes);
        } else {
            for (std::int32_t x = 0; x < sw; ++x) {
                const std::uint8_t* s = srow + static_cast<std::size_t>(x) * bpp;
                std::uint8_t* d = drow + static_cast<std::size_t>(x) * bpp;
                for (std::uint32_t k = 0; k < bpp; ++k) d[k] = s[plan.byte_map[k]];
            }
        }
    }
    // 宿主写了目标的像素 ⇒ 内容版本降级为"未知"（与 updateSurface / getRenderTargetData 同一口径）。
    markTextureContentUnknown(cpu, dst_state);
    d3d9Log("D3DXLoadSurfaceFromSurface", "0x%08X (%d,%d %dx%d) → 0x%08X (%d,%d)：%d 行 × %u B", src_surface, sl,
            st, sw, sh, dst_surface, dl, dt, sh, row_bytes);
    return SurfaceCopyResult::Ok;
}

std::uint32_t getRenderTargetData(X86& cpu, std::uint32_t render_target, std::uint32_t dest_surface,
                                  std::string* why) {
    if (!cpu.com) {
        if (why) *why = "D3D9：GetRenderTargetData 没有 ComRegistry";
        return kFail;
    }
    auto surfaceInfo = [&](std::uint32_t obj, const char* name, TextureInfo* ti, std::uint32_t* state) -> bool {
        const char* iface = cpu.com->ifaceOf(obj);
        if (iface == nullptr || std::strcmp(iface, "IDirect3DSurface9") != 0) {
            if (why) *why = std::string("D3D9：GetRenderTargetData 的 ") + name + " 不是本模块的 IDirect3DSurface9";
            return false;
        }
        *state = cpu.com->userOf(obj);
        if (*state == 0) {
            if (why) *why = std::string("D3D9：GetRenderTargetData 的 ") + name + " 没有状态块";
            return false;
        }
        return surfaceInfoOfState(cpu, *state, ti, why);
    };
    TextureInfo src;
    TextureInfo dst;
    std::uint32_t src_state = 0;
    std::uint32_t dst_state = 0;
    if (!surfaceInfo(render_target, "pRenderTarget", &src, &src_state)) return kInvalidCall;
    if (!surfaceInfo(dest_surface, "pDestSurface", &dst, &dst_state)) return kInvalidCall;
    // 真机：pRenderTarget 必须是 render target，pDestSurface 必须是 offscreen plain surface，
    // 且两者尺寸 / 格式相同；不同 ⇒ D3DERR_INVALIDCALL（⛔ 不做隐式缩放 / 格式转换）。
    if (src.width != dst.width || src.height != dst.height || src.format != dst.format) {
        char buf[200];
        std::snprintf(buf, sizeof(buf),
                      "D3D9：GetRenderTargetData 的源 / 目标不一致（源 %ux%u fmt=%u，目标 %ux%u fmt=%u）"
                      "⇒ D3DERR_INVALIDCALL",
                      src.width, src.height, src.format, dst.width, dst.height, dst.format);
        if (why) *why = buf;
        return kInvalidCall;
    }
    HostServices* m = hostOf(cpu);
    if (m == nullptr) {
        if (why) *why = "D3D9：GetRenderTargetData 拿不到宿主服务";
        return kFail;
    }
    GuestSurface* sg = m->surfaces().find(src.arena);
    GuestSurface* dg = m->surfaces().find(dst.arena);
    if (sg == nullptr || dg == nullptr) {
        if (why) *why = "D3D9：GetRenderTargetData 的源 / 目标像素不在 arena 里（状态与 arena 不一致）";
        return kFail;
    }
    // ★ 屏障（与 `lockRect` 同一形状）：源若是当前 GPU 镜像目标（纹理当 RT），guest 像素是过期的
    //   ⇒ 先 flush + 读回；不是目标 ⇒ 只 flush（队列里的 draw 不写这块像素，⛔ 不把别的 target 读进来）。
    if (GpuRaster* gpu = m->gpuRaster(); gpu != nullptr && gpu->rasterActive() && gpu->rasterDirty()) {
        std::uint8_t* sbase = m->surfaces().pixels(*sg);
        std::string gerr;
        if (gpu->rasterTargetBase() != nullptr && gpu->rasterTargetBase() == sbase) {
            if (!gpu->rasterSyncToGuest(sbase, sg->pitch, sg->width, sg->height, &gerr)) {
                if (why) *why = "D3D9：GetRenderTargetData 前 GPU 像素读回失败：" + gerr;
                return kFail;
            }
        } else if (!gpu->rasterFlush(&gerr)) {
            if (why) *why = "D3D9：GetRenderTargetData 前 GPU 队列 flush 失败：" + gerr;
            return kFail;
        }
    }
    const std::uint32_t bpp = sg->format.bytesPerPixel();
    const std::uint32_t row_bytes = src.width * bpp;
    if (bpp == 0 || sg->pitch == 0 || dg->pitch == 0 || row_bytes > sg->pitch || row_bytes > dg->pitch) {
        if (why) *why = "D3D9：GetRenderTargetData 的格式 / 行距非法（状态崩坏）";
        return kFail;
    }
    const std::uint8_t* sbase = m->surfaces().pixels(*sg);
    std::uint8_t* dbase = m->surfaces().pixels(*dg);
    for (std::uint32_t y = 0; y < src.height; ++y) {
        std::memcpy(dbase + static_cast<std::size_t>(y) * dg->pitch,
                    sbase + static_cast<std::size_t>(y) * sg->pitch, row_bytes);
    }
    // ★ 宿主写了目标的像素 ⇒ 内容版本降级为"未知"（与 Clear / CPU 光栅回退同一口径）。
    markTextureContentUnknown(cpu, dst_state);
    d3d9Log("GetRenderTargetData",
            "%ux%u fmt=%u：surface 0x%08X → 0x%08X（%u 行 × %u B；src pitch=%u / dst pitch=%u）",
            src.width, src.height, src.format, render_target, dest_surface, src.height, row_bytes, sg->pitch,
            dg->pitch);
    return kOk;
}

void markTextureContentUnknown(X86& cpu, std::uint32_t state) {
    // ★ 判据必须是 `'TEX1'` magic（`textureInfoOfState`）：`surfaceInfoOfState` 对后缓冲的
    //   `'D9D1'` 设备状态也返回 true，按它写会踩坏设备状态块（+52 = Clear 计数、+56/60 = 设备字段）。
    TextureInfo ti;
    if (!textureInfoOfState(cpu, state, &ti, nullptr)) return;
    cpu.mem->wr32(state + kTxVersion, 0u);
    // ★ 写区链也要**一起作废**：宿主（Clear / CPU 光栅回退 / GPU 读回）会往这块像素写而不经过
    //   `unlockRect`。留着旧链的话，下一次"只锁一小块 + Unlock"会拿到 `prev = 旧 write_version`，
    //   后端据此只上传那一小块 ⇒ RT 期间改过的其余像素**永远不进缓存**（静默旧纹理）。
    //   作废之后 `prev = 0` ⇒ `gpuContentDirtyRegion` 退整幅（保守但不猜）。
    cpu.mem->wr32(state + kTxWriteVersion, 0u);
    cpu.mem->wr32(state + kTxPrevWriteVersion, 0u);
    // ★ 派生 mip 链**一起作废**（显式，不靠"version==0 时取链的那条判据"兜）：这里之后像素
    //   会被宿主写，链与内容对不上；`valid=false` 是给下一个人看的"这条链已经不能信"。
    auto it = g_mip_chains.find(ti.serial);
    if (it != g_mip_chains.end()) it->second.valid = false;
}

}  // namespace d3d9
}  // namespace lift
