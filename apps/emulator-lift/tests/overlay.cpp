// emulator-lift · 窗口调试叠层（`--overlay`）的守卫
//
// 判据（红了意味着什么，缺一条都不算）：
//   ① **3 s 窗口**：`uiWorstPush` / `uiWorstMax` 是纯函数 ⇒ 用**假时间戳**测：
//      窗口外的旧样本必须被丢、窗口内取最大、空窗口 ⇒ `has_worst=false`（⛔ 不编 0）；
//      时间倒退的样本丢弃；边界（恰好 3 s）仍在窗口内。
//   ② **身份载荷**：`uiScriptPayload` 的降级形态 = `id:0x%08X（降级）`（⛔ 不猜名字）。
//   ③ **renderer 路径**（`--present window`、SDL_Renderer 上传）：`SdlWindow` 用 software 渲染器
//      提交一帧 ⇒ 窗口像素的**画布原点**（16:9 帧 ⇒ == 画面原点）出现 HUD（深底 + 亮字），
//      矩形外仍是 guest 后缓冲的颜色；关掉 `setOverlay(false)` ⇒ 恢复成纯画面（逐像素）；
//      两种情况下 **guest 像素逐字节不变**。
//   ④ **直出路径**（`--present window`）：claim 成功 ⇒ 同一组断言在 GPU 直出上成立
//      （窗口不可 claim / 没有 GPU / 缺宿主字体 ⇒ SKIP 77 + 实测原因，⛔ 不拿 renderer 假绿）。
//   ④b **直出 letterbox / 画布原点**（B2 回归守卫）：把窗口强制成 1000×1000（target 320×240 ⇒
//      画面居中、上下有黑边）⇒ 叠层 blt 的 dst 原点必须 == **画布原点**
//      （画面原点 + `uiCanvasOrigin` 的居中偏移 `(0,93)` ⇒ `(0,218)`），窗口 (0,0) 是黑边。
//      ⛔ 不是"窗口 (0,0)"，⛔ 也不是"画面矩形原点"；⛔ 不依赖真实鼠标 / 真实分辨率。
//   ⑤ **尺寸 churn**（`overlay/size-churn`，renderer 与 `--gpu` 都跑）：`worst` 在
//      `wall=9.9` / `wall=100.0` 之间交替 + `frame` 每帧变 ⇒ HUD 面板宽每几帧就变一次；
//      连提 **200 帧**，每 10 帧回读**画布原点** = 期望 blend。红了 = 尺寸变化后叠层丢了 /
//      错位了（叠层纹理按尺寸销毁重建 ⇒ 在飞的 draw 源被提前释放的回归）。
//      ★ 这条**不**断言具体面板尺寸（`fps` 是本机读数）；只钉"原点必须还是那块混合底"。
//   ⑥ **S5 指针映射链**（`overlay/pointer-map-*`，纯函数、SDL-free）：overlay 的 hover 位置
//      = guest 客户区 → `letterboxFor` 窗口点 → `pixel/logical` 窗口像素。三条判据：
//      · 1:1 DPR + letterbox（含非 16:9 的纵向偏移）必须按公式落数；
//      · DPR=2 时像素翻倍（漏掉这一跳的实现在这里读出 (125,63) ⇒ 红）；
//      · 同一像素喂 `ClickRouter::hoverKey` ⇒ rect 内给出该 key、rect 外为空；
//      · 几何非正（窗口 / 帧 / 像素尺寸 0）⇒ false 且**不写**输出（⛔ 不猜）。
//      红了 ⇒ hover 与命中表分处两个空间（HUD 高亮系统性偏移），或又回去读 OS 光标
//      （SDL 的 `GetMouseState`）⇒ 注入 / 控制层移动带不动 hover。
//   ⑦ **D4 叠层热键**（`overlay/key-*`，纯 / SDL-free）：固定 `kOverlayKeyVk=0x78`（F9）；
//      `overlayKeyStep` 四条 + 饱和（⛔ 不回绕）；无源（`overlay_key_ok=false`）⇒ 经典
//      `game.overlayKeySeq` 与插件 `ctx.game.overlayKeySeq` 都 `undefined`，有源 ⇒ 同一个数字。
//      红了 ⇒ 显隐切换要么切不过来、要么每帧都切 / 无源被编成 0。
//   ⑧ **alpha-0 的 Rect**（`overlay/rect-alpha-zero`，纯 / 无字体）：`fill.a == 0` 的 Rect **不画**
//      （不改已有像素、自己的区域仍透明），但**仍留在命中表里**（`key` 非空 ⇒ 命中区）。
//      红了 ⇒ D4 的 `settings…` 入口要么把面板 / 文本擦成透明（写成 `(0,0,0,0)`），要么点不中。
//
// ★ B（2026-11-18）：HUD 的**内容**由外置脚本 `scripts/ui/hud.js` 产出（QuickJS 同步跑），
//   C++ 侧只剩"读数 → 脚本 → 栅格化 → `presentOverlay`"。⇒ **期望面板**只能由**同一个脚本 +
//   `FontEngine`** 跑一遍得到：取它产出的第一条 Rect 的 w/h（⛔ 不硬编码一个面板尺寸 ——
//   那会放过"脚本版式变了"的回归）。
// ★ 颜色：`#101820` / `#EBFFEB` 是 `hud.js` 里的 `BG` / `FG`，这里用**本地常量**（测试不引生产头）。
// ★ 本文件的断言只写**不变量**（行数 / 矩形边界 / 颜色精确值），⛔ 不断言 fps 或帧号
//   的具体数值（那是读数，不是契约）。★ 缺宿主字体 ⇒ SKIP 77。
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "runtime/cursor_map.h"
#include "runtime/font.h"
#include "runtime/host_encoding.h"
#include "runtime/host_window.h"  // S9：router 的装/卸判据（WindowManager::uiInputRouter）
#include "runtime/memory.h"
#include "runtime/overlay_key.h"  // D4：F9 的按下沿计数（纯函数；本条不依赖窗口）
#include "runtime/present_sdl.h"
#include "runtime/surface.h"
#include "runtime/ui_readings.h"
#include "runtime/vfs.h"  // openHostFileUtf8（Windows 的 UTF-8 脚本路径）
#include "ui/canvas.h"
#include "ui/element.h"
#include "ui/hit.h"
#include "ui/plugin.h"  // D4：`ctx.game.overlayKeySeq`（插件面的 getter）
#include "ui/raster.h"
#include "ui/script.h"

#include <SDL3/SDL.h>

namespace {

// HUD 的两种颜色（与 `scripts/ui/hud.js` 的 `BG` / `FG` 一致；⛔ 不从生产头里取 —— 生产侧已经
// 没有这两个常量了，脚本才是版式/颜色的真源）。
// ★ 底是 `#101820CC`（alpha 204 ⇒ **80% 不透明**）：renderer 与直出**两条路径都按 alpha 与画面混合**
//   （直出 = 一条 `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` 的专用混合管线；D 单之前那一轮是拷贝 blit ⇒ 不透明）。
constexpr std::uint32_t kOverlayBgRgb = 0x101820u;  // #101820（RGB；alpha 见下）
constexpr int kOverlayBgAlpha = 204;                // #101820CC
constexpr std::uint8_t kOverlayFg[4] = {235, 255, 235, 255};  // #EBFFEB（alpha 255：字不变淡）

// ★ 半透明底的**唯一**一份整数混合公式（与 `d3d9_gpu.cpp` 的 CPU 混合同源）：
//     d = (s*a + d*(255-a) + 127) / 255
//   它只用在**期望值**这一侧：`kOverlayBgAlpha` = 204 时"底 80% + 画面 20%"。
constexpr std::uint32_t blendChannel(std::uint32_t s, std::uint32_t d, int a) {
    return (s * static_cast<std::uint32_t>(a) + d * static_cast<std::uint32_t>(255 - a) + 127u) / 255u;
}

constexpr std::uint32_t blendOver(std::uint32_t src_rgb, std::uint32_t dst_rgb, int a) {
    return (blendChannel((src_rgb >> 16) & 0xFFu, (dst_rgb >> 16) & 0xFFu, a) << 16) |
           (blendChannel((src_rgb >> 8) & 0xFFu, (dst_rgb >> 8) & 0xFFu, a) << 8) |
           blendChannel(src_rgb & 0xFFu, dst_rgb & 0xFFu, a);
}

// 两个 RGB 是否在 ±`tol` 内相等（逐通道）。★ GPU 的 alpha blend 在浮点上算，与本文件的整数公式
// 可能差 1 ⇒ 混合那一侧给 1 的容差（字 alpha = 255，直通 ⇒ 仍然**精确**比较）。
constexpr bool nearRgb(std::uint32_t got, std::uint32_t want, int tol) {
    for (int shift = 0; shift <= 16; shift += 8) {
        const long a = static_cast<long>((got >> shift) & 0xFFu);
        const long b = static_cast<long>((want >> shift) & 0xFFu);
        if (a - b > tol || b - a > tol) return false;
    }
    return true;
}

// =======================================================================================
// ① 最近 3 s 窗口：纯函数 + **假时间戳**（⛔ 不依赖真实时钟 / 真实帧）
// =======================================================================================
std::chrono::steady_clock::time_point fakeAt(std::int64_t ms) {
    return std::chrono::steady_clock::time_point{} + std::chrono::milliseconds(ms);
}

lift::UiFrameSample sampleAt(std::int64_t ms, double wall, double guest, double shim) {
    lift::UiFrameSample s;
    s.at = fakeAt(ms);
    s.wall_ms = wall;
    s.guest_ms = guest;
    s.shim_ms = shim;
    return s;
}

void caseWorstWindow() {
    lift_test::g_current_case = "overlay/worst-window";

    // 空窗口 ⇒ has_worst=false（⛔ 不编 0 的一行）
    const lift::UiWorst empty = lift::uiWorstMax({});
    LIFT_CHECK(!empty.has_worst);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(empty.wall_max_ms * 10.0), 0);

    std::deque<lift::UiFrameSample> q;
    lift::uiWorstPush(q, sampleAt(0, 100.0, 1.0, 2.0));
    lift::uiWorstPush(q, sampleAt(1000, 50.0, 3.0, 9.0));
    lift::uiWorstPush(q, sampleAt(2500, 75.0, 2.0, 1.0));
    // 窗口 = 最新样本往前 3 s ⇒ 这里 3 个都还在
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(q.size()), 3);
    lift::UiWorst w = lift::uiWorstMax(q);
    LIFT_CHECK(w.has_worst);
    LIFT_CHECK(w.wall_max_ms == 100.0);
    LIFT_CHECK(w.guest_max_ms == 3.0);
    LIFT_CHECK(w.shim_max_ms == 9.0);

    // ★ 推一个 3500 的样本 ⇒ cutoff = 500 ⇒ t=0 的旧样本**必须被丢**
    //   （把窗口改成 30 s ⇒ 这一条当场红：旧样本还在 ⇒ size=4 / wall_max 仍 100）。
    lift::uiWorstPush(q, sampleAt(3500, 10.0, 0.5, 0.5));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(q.size()), 3);
    LIFT_CHECK(q.front().at == fakeAt(1000));
    w = lift::uiWorstMax(q);
    LIFT_CHECK(w.wall_max_ms == 75.0);
    LIFT_CHECK(w.guest_max_ms == 3.0);
    LIFT_CHECK(w.shim_max_ms == 9.0);

    // 空窗之后的第一个样本：窗口内**只剩它**（⛔ 不把上一轮的读数带过来）
    lift::uiWorstPush(q, sampleAt(10000, 12.0, 0.0, 0.0));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(q.size()), 1);
    w = lift::uiWorstMax(q);
    LIFT_CHECK(w.has_worst);
    LIFT_CHECK(w.wall_max_ms == 12.0);
    LIFT_CHECK(w.guest_max_ms == 0.0);
    LIFT_CHECK(w.shim_max_ms == 0.0);

    // 时间倒退的样本直接丢（窗口口径只认"最新样本"；⛔ 不排序 / 不猜）
    lift::uiWorstPush(q, sampleAt(9000, 999.0, 999.0, 999.0));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(q.size()), 1);
    w = lift::uiWorstMax(q);
    LIFT_CHECK(w.wall_max_ms == 12.0);

    // 边界：恰好 3 s 差的样本仍在窗口内（窗口 = [at-3s, at]），再旧 1 ms 就丢
    std::deque<lift::UiFrameSample> edge;
    lift::uiWorstPush(edge, sampleAt(0, 5.0, 0.0, 0.0));
    lift::uiWorstPush(edge, sampleAt(3000, 6.0, 0.0, 0.0));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(edge.size()), 2);
    lift::uiWorstPush(edge, sampleAt(3001, 7.0, 0.0, 0.0));
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(edge.size()), 2);  // t=0 被丢，剩 3000 / 3001
    LIFT_CHECK(edge.front().at == fakeAt(3000));
}

// =======================================================================================
// ② 身份载荷（降级形态不依赖名字表）
// =======================================================================================
void caseScriptPayload() {
    lift_test::g_current_case = "overlay/script-payload";
    LIFT_CHECK(lift::uiScriptPayload("startup", false, 0x0000002Au) == "startup");
    // 名字为空但**没**降级 ⇒ 原样（空串）：是不是要省略这一行由消费者（脚本）判空串。
    LIFT_CHECK(lift::uiScriptPayload("", false, 0x0000002Au).empty());
    LIFT_CHECK(lift::uiScriptPayload("", true, 0x0000002Au) == "id:0x0000002A（降级）");
    // 降级时**不用**传进来的名字（⛔ 不猜）
    LIFT_CHECK(lift::uiScriptPayload("startup", true, 0x0000002Au) == "id:0x0000002A（降级）");
    LIFT_CHECK(lift::uiScriptPayload("startup", true, 0xDEADBEEFu) == "id:0xDEADBEEF（降级）");
}

// =======================================================================================
// ⑥ S5：overlay 指针映射链（`runtime/cursor_map.h` 的纯函数，SDL-free）
// =======================================================================================
//   链：guest **客户区** → `letterboxFor` + `imageToWindowPixel`（窗口点）→ `pixel/logical`
//   （窗口像素，命中表空间）。所有期望值**按生产公式手算**（⛔ 不抄实测），推导写在断言旁。
void casePointerMapLetterbox() {
    lift_test::g_current_case = "overlay/pointer-map-letterbox";
    int px = -1;
    int py = -1;
    // ① 1:1 DPR + 恰好铺满的画面（无黑边）：
    //    letterboxFor(1600,900,1280,720)：sx=1600/1280=1.25、sy=900/720=1.25 ⇒ scale=1.25、
    //      off_x=(1600-1280*1.25)/2=0、off_y=(900-720*1.25)/2=0。
    //    imageToWindowPixel(100,50)：x=lround(0+100*1.25)=125、
    //      y=lround(0+50*1.25)=lround(62.5)=63（`lround` 半程远离 0）。
    //    pixel==logical ⇒ 窗口点就是窗口像素 ⇒ (125,63)。
    LIFT_CHECK(lift::overlayPointerWindowPixels(100, 50, 1600, 900, 1600, 900, 1280, 720, &px, &py));
    LIFT_CHECK_EQ_I64(px, 125);
    LIFT_CHECK_EQ_I64(py, 63);

    // ② 非 16:9（上下有黑边）⇒ letterbox 的 off_y **必须**进结果：
    //    letterboxFor(1600,1000,1280,720)：sx=1.25、sy=1000/720≈1.3889 ⇒ scale=1.25、
    //      off_y=(1000-720*1.25)/2=(1000-900)/2=50。
    //    (100,50) ⇒ (125, lround(50+50*1.25)=lround(112.5)=113)。
    LIFT_CHECK(lift::overlayPointerWindowPixels(100, 50, 1600, 1000, 1600, 1000, 1280, 720, &px, &py));
    LIFT_CHECK_EQ_I64(px, 125);
    LIFT_CHECK_EQ_I64(py, 113);
}

void casePointerMapDpr() {
    lift_test::g_current_case = "overlay/pointer-map-dpr";
    int px = -1;
    int py = -1;
    // 同一几何，但窗口像素 3200×1800（logical 1600×900 ⇒ DPR=2）：
    //    窗口点仍是 (125,63)（见上一条的推导）⇒ 像素 = lround(125*2), lround(63*2) = (250,126)。
    //  ★ 分辨力：漏掉 DPR 那一跳（只做 letterbox）的实现在这里读出 (125,63) ⇒ 当场红。
    LIFT_CHECK(lift::overlayPointerWindowPixels(100, 50, 1600, 900, 3200, 1800, 1280, 720, &px, &py));
    LIFT_CHECK_EQ_I64(px, 250);
    LIFT_CHECK_EQ_I64(py, 126);
}

void casePointerMapHover() {
    lift_test::g_current_case = "overlay/pointer-map-hover";
    // 命中表 = 上一帧成功 present 的 resolved rect（**窗口像素**，见 `ui/hit.h`）。
    //   rect：x∈[110,210)、y∈[45,95) ⇒ 上一条算出的 (125,63) 落在里面。
    //   ★ 左边界 110 是**故意的**：漏掉 letterbox 缩放（把 guest 客户区当窗口像素 ⇒ (100,50)）的
    //     实现会让指针落在 rect 外 ⇒ 下面的 `hoverKey == "hud"` 当场红。
    lift::ui::ClickRouter router;
    std::vector<lift::ui::HitRegion> hits;
    hits.push_back(lift::ui::HitRegion{"hud", 110, 45, 100, 50});
    router.commitFrame(std::move(hits));
    int px = -1;
    int py = -1;
    LIFT_CHECK(lift::overlayPointerWindowPixels(100, 50, 1600, 900, 1600, 900, 1280, 720, &px, &py));
    LIFT_CHECK_EQ_I64(px, 125);
    LIFT_CHECK_EQ_I64(py, 63);
    LIFT_CHECK(router.hoverKey(px, py) == "hud");
    // 指针移出 HUD：guest client (0,0) ⇒ 窗口像素 (0,0)（rect 外）⇒ hover 必须为空。
    //   ★ 不是"没有命中表"：命中表仍在（`hasFrame()`）⇒ 这条区分的是**坐标**而不是空表。
    LIFT_CHECK(router.hasFrame());
    LIFT_CHECK(lift::overlayPointerWindowPixels(0, 0, 1600, 900, 1600, 900, 1280, 720, &px, &py));
    LIFT_CHECK_EQ_I64(px, 0);
    LIFT_CHECK_EQ_I64(py, 0);
    LIFT_CHECK(router.hoverKey(px, py).empty());
}

void casePointerMapNoGeometry() {
    lift_test::g_current_case = "overlay/pointer-map-invalid-geometry";
    // 几何非正 ⇒ false 且输出**保持原值**（⛔ 不猜一个位置：0 / 上次的值都可能是错的）。
    int px = -7;
    int py = -9;
    // 窗口逻辑尺寸 0（最小化 / 还没建）。
    LIFT_CHECK(!lift::overlayPointerWindowPixels(100, 50, 0, 900, 1600, 900, 1280, 720, &px, &py));
    LIFT_CHECK_EQ_I64(px, -7);
    LIFT_CHECK_EQ_I64(py, -9);
    // 帧尺寸 0（还没有呈现过）。
    LIFT_CHECK(!lift::overlayPointerWindowPixels(100, 50, 1600, 900, 1600, 900, 0, 720, &px, &py));
    LIFT_CHECK_EQ_I64(px, -7);
    LIFT_CHECK_EQ_I64(py, -9);
    // 窗口像素尺寸 0（DPR 那一跳没有比例）。
    LIFT_CHECK(!lift::overlayPointerWindowPixels(100, 50, 1600, 900, 0, 0, 1280, 720, &px, &py));
    LIFT_CHECK_EQ_I64(px, -7);
    LIFT_CHECK_EQ_I64(py, -9);
    // 输出指针为空 ⇒ false（不写任何东西）。
    LIFT_CHECK(!lift::overlayPointerWindowPixels(100, 50, 1600, 900, 1600, 900, 1280, 720, nullptr, &py));
}

// =======================================================================================
// ⑦ S9：`--ui-input=consume|pass` 的**纯解析**与选项缺省
// =======================================================================================
//   判据（红了意味着什么）：
//   · 合法值两个都认，且大小写 / 空白 / 空串 / nullptr **都不是**"认不出就当 consume"（那会让
//     `--ui-input=pas` 静默变成 consume —— 用户以为点击穿过去了，实际被叠层吃掉）；
//   · 缺省选项 = Consume（D2 / R3 的"默认档带 UI 时点 HUD 就是点 HUD"）。
//   ★ 这是 pure 用例：不建窗口、不需要字体 / GPU（CLI 的整链判据在 `cli-aot-flags`，Windows 专有；
//     POSIX 上那条 SKIP 时这一条仍然给出同一个值域的机械证据）。
void caseUiInputParse() {
    lift_test::g_current_case = "overlay/ui-input-parse";
    using lift::UiInputMode;
    lift::UiInputModeParse p = lift::parseUiInputMode("consume");
    LIFT_CHECK(p.ok);
    LIFT_CHECK(p.mode == UiInputMode::Consume);
    p = lift::parseUiInputMode("pass");
    LIFT_CHECK(p.ok);
    LIFT_CHECK(p.mode == UiInputMode::Pass);

    const char* const kBad[] = {"", "Consume", "PASS", "pas", "consume ", " consume", "consume=pass", nullptr};
    for (const char* bad : kBad) {
        const lift::UiInputModeParse r = lift::parseUiInputMode(bad);
        LIFT_CHECK(!r.ok);
        // 错误串必须**点名合法值**（人照着改），且不是一句空话。
        LIFT_CHECK(r.error != nullptr);
        if (r.error != nullptr) {
            LIFT_CHECK(std::strstr(r.error, "consume") != nullptr);
            LIFT_CHECK(std::strstr(r.error, "pass") != nullptr);
        }
    }
    // `SdlWindowOptions` 的缺省 = Consume（`--ui-input` 不写时就是它）。
    LIFT_CHECK(lift::SdlWindowOptions{}.ui_input == UiInputMode::Consume);
    // `kUiInputModeValues` 是 help / 报错共用的同一份词表。
    LIFT_CHECK(std::strcmp(lift::kUiInputModeValues, "consume|pass") == 0);
    // 读数（不是断言）：合法值两个都认 / 非法值一个都不认 / 选项缺省。
    std::printf("[ui-input-parse] consume=ok pass=ok invalid=%zu default=%s values=%s\n",
                sizeof(kBad) / sizeof(kBad[0]),
                lift::SdlWindowOptions{}.ui_input == UiInputMode::Consume ? "consume" : "pass",
                lift::kUiInputModeValues);
}

// =======================================================================================
// ⑦ 叠层热键读数（D4；2026-11-25 父级裁决）：固定 F9，`game.overlayKeySeq` = 单调按下计数
//   · `overlayKeyStep` 四条（按下沿 / 保持 / 释放 / 重按）+ **饱和**（0xFFFFFFFF 不回绕）；
//   · 无源（`overlay_key_ok=false` = 没有 WindowManager / headless）⇒ 经典 `game.overlayKeySeq`
//     与插件 `ctx.game.overlayKeySeq` 都是 **`undefined`**（⛔ 不编 0）；
//   · 有源 ⇒ 两者读到同一个当帧计数（同一份 `jsGameProperty` / 同一份 readings）。
// ★ 纯 / SDL-free 的那一半先跑（在窗口 SKIP 之前）：本条**不依赖**窗口 / 字体 / GPU。
// ★ 采样端（`present_sdl.cpp` 的 `drawOverlay` → `windows->keyDown(kOverlayKeyVk)`）不在本条：
//   它要真窗口 + 真键盘；本用例钉"语义 + JS 面"，采样点由代码形状（`windows == nullptr ⇒ 不填`）保证。
// =======================================================================================
std::string soleOverlayText(const lift::ui::UiBuilder& builder) {
    for (const lift::ui::Element& e : builder.elements()) {
        if (e.kind == lift::ui::ElementKind::Text) return e.text;
    }
    return {};
}

const char* kOverlayKeyClassicScript = R"JS(
globalThis.render = function render() {
  const v = game.overlayKeySeq;
  ui.text({ x: 0, y: 0, text: 'seq=' + (v === undefined ? 'undefined' : v), size: 1 });
};
)JS";

const char* kOverlayKeyPluginSource = R"JS(
registerPlugin({
  name: "overlay-key-plugin",
  render(ctx) {
    const v = ctx.game.overlayKeySeq;
    ctx.draw.text(0, 0, 'seq=' + (v === undefined ? 'undefined' : v), { size: 1 });
  },
});
)JS";

void caseOverlayKey() {
    // ---- ① 纯函数：四条边沿 ----
    lift_test::g_current_case = "overlay/key-edges";
    LIFT_CHECK_EQ_U32(lift::kOverlayKeyVk, 0x78u);  // 固定 F9
    LIFT_CHECK(std::strcmp(lift::kOverlayKeyName, "F9") == 0);
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(false, true, 0u), 1u);   // 按下沿
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(true, true, 1u), 1u);    // 保持
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(true, false, 1u), 1u);   // 释放
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(false, true, 1u), 2u);   // 重按
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(false, true, 41u), 42u);
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(false, false, 7u), 7u);  // 空闲

    // ---- ② 饱和：0xFFFFFFFF 之后不再增长（⛔ 回绕成 0）----
    lift_test::g_current_case = "overlay/key-saturate";
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(false, true, 0xFFFFFFFFu), 0xFFFFFFFFu);
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(true, true, 0xFFFFFFFFu), 0xFFFFFFFFu);
    LIFT_CHECK_EQ_U32(lift::overlayKeyStep(true, false, 0xFFFFFFFFu), 0xFFFFFFFFu);

    // ---- ③ 经典 `game.overlayKeySeq`：无源 ⇒ undefined；有源 ⇒ 当帧数字 ----
    lift_test::g_current_case = "overlay/key-classic";
    {
        auto runtime = lift::ui::makeQuickJsRuntime();
        std::string err;
        std::unique_ptr<lift::ui::UiScript> script =
            runtime->load(kOverlayKeyClassicScript, "overlay-key.js", nullptr, &err);
        LIFT_CHECK(script != nullptr);
        if (script != nullptr) {
            lift::ui::UiFrameReadings none;
            lift::ui::UiBuilder b0;
            LIFT_CHECK(script->render(b0, none, &err));
            LIFT_CHECK(soleOverlayText(b0) == "seq=undefined");

            lift::ui::UiFrameReadings seq;
            seq.overlay_key_ok = true;
            seq.overlay_key_seq = 42;
            lift::ui::UiBuilder b1;
            LIFT_CHECK(script->render(b1, seq, &err));
            LIFT_CHECK(soleOverlayText(b1) == "seq=42");
        }
    }

    // ---- ④ 插件 `ctx.game.overlayKeySeq`：同一份读数、同一份"无源 ⇒ undefined" ----
    lift_test::g_current_case = "overlay/key-plugin";
    {
        std::string err;
        lift::ui::PluginLoadOptions opts;
        opts.origin = "overlay-key-plugin.js";
        std::unique_ptr<lift::ui::PluginScript> script =
            lift::ui::makeQuickJsPlugin(kOverlayKeyPluginSource, opts, &err);
        LIFT_CHECK(script != nullptr);
        if (script != nullptr) {
            lift::ui::UiFrameReadings none;
            lift::ui::UiBuilder b0;
            LIFT_CHECK(script->render(b0, none, &err));
            LIFT_CHECK(soleOverlayText(b0) == "seq=undefined");

            lift::ui::UiFrameReadings seq;
            seq.overlay_key_ok = true;
            seq.overlay_key_seq = 42;
            lift::ui::UiBuilder b1;
            LIFT_CHECK(script->render(b1, seq, &err));
            LIFT_CHECK(soleOverlayText(b1) == "seq=42");
        }
    }
}


// =======================================================================================
// 窗口路径夹具（③ renderer / ④ 直出）
// =======================================================================================
struct Fx {
    lift::GuestMemory mem;
    lift::SurfaceArena arena;
    std::uint32_t ea = 0;
    lift::GuestSurface* s = nullptr;
};

lift::SurfaceFormat format32() {
    lift::SurfaceFormat f;
    f.bpp = 32;
    f.rmask = 0x00FF0000u;
    f.gmask = 0x0000FF00u;
    f.bmask = 0x000000FFu;
    f.amask = 0;
    return f;
}

bool make(Fx& f, int w, int h, std::uint32_t argb) {
    if (!f.mem.reserve() || !f.arena.init(&f.mem, 0x10000000u, 0x00100000u)) return false;
    f.ea = f.arena.create(w, h, format32());
    f.s = f.arena.find(f.ea);
    if (f.ea == 0 || f.s == nullptr) return false;
    auto* p = f.arena.pixels(*f.s);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            std::memcpy(p + static_cast<std::size_t>(y) * f.s->pitch + static_cast<std::size_t>(x) * 4, &argb, 4);
        }
    }
    return true;
}

constexpr std::uint32_t kGuestArgb = 0x008040C0u;  // R=80 G=40 B=C0（X8R8G8B8）
constexpr std::uint32_t kGuestRgb = kGuestArgb & 0x00FFFFFFu;

// 扫窗口像素里叠层覆盖的那块区域（起点 = **画布原点**）；返回统计。⛔ 不依赖文字内容的具体
// 长度 —— 这里只问"深底占了这块、亮字出现了、矩形外还是 guest 色"。
struct TopLeftScan {
    long bg = 0;
    long fg = 0;
    long guest = 0;
    long other = 0;
};

// `want_bg` / `bg_tol`：这一条路径的**期望底色**（两条路径都是 80% 混合值 ±1）。
bool scanRegion(lift::SdlWindow& win, int x0, int y0, int w, int h, std::uint32_t want_bg, int bg_tol,
                TopLeftScan* out, std::string* err) {
    for (int y = y0; y < y0 + h; ++y) {
        for (int x = x0; x < x0 + w; ++x) {
            std::uint32_t argb = 0;
            if (!win.readbackPixel(x, y, &argb, err)) return false;
            const std::uint32_t rgb = argb & 0x00FFFFFFu;
            if (nearRgb(rgb, want_bg, bg_tol)) {
                ++out->bg;
            } else if (rgb == (static_cast<std::uint32_t>(kOverlayFg[0]) << 16 |
                               static_cast<std::uint32_t>(kOverlayFg[1]) << 8 | kOverlayFg[2])) {
                ++out->fg;
            } else if (rgb == kGuestRgb) {
                ++out->guest;
            } else {
                ++out->other;
            }
        }
    }
    return true;
}

// 脚本画出的一个矩形（窗口像素；画布原点 + `uiCanvasOrigin` 的 scale 之后）。
struct PixelRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

// 所有"叠层矩形"之外必须**逐像素**还是 guest 色（叠层"只占脚本画出的那几块"，⛔ 不遮别的区域）。
// ★ 切片 3 起叠层不止一个矩形（面板 + 面板下方的 PROFILE 按钮）⇒ 覆盖集 = **每个 Rect 的并集**，
//   ⛔ 不是它们的包围盒（面板与按钮之间那条 PAD 缝里仍是 guest 画面，包围盒会把它当成合法覆盖）。
// ★ `covered` = `expectedPanel()` 用**生产脚本**跑出来的实际矩形（⛔ 不要拍脑袋给尺寸 ——
//   那可能比实际叠层更大，等于放过"叠层画到矩形外"的回归）。
void expectGuestUntouched(lift::SdlWindow& win, const lift::GuestSurface& s,
                          const std::vector<PixelRect>& covered) {
    std::string err;
    for (int y = 0; y < s.height; y += 7) {
        for (int x = 0; x < s.width; x += 11) {
            std::uint32_t argb = 0;
            if (!win.readbackPixel(x, y, &argb, &err)) {
                LIFT_CHECK(false);
                return;
            }
            if ((argb & 0x00FFFFFFu) != kGuestRgb) {
                // 叠层实际矩形内会被覆盖 ⇒ 那里不要求 guest 色
                bool inside = false;
                for (const PixelRect& r : covered) {
                    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
                        inside = true;
                        break;
                    }
                }
                if (inside) continue;
                lift_test::failf(__FILE__, __LINE__, "(%d,%d) 被遮住了：expected %06X, got %06X", x, y, kGuestRgb,
                                 argb & 0xFFFFFFu);
                ++lift_test::g_checks;
                continue;
            }
            ++lift_test::g_checks;
        }
    }
}

// 生产回退的同一份脚本路径（CMake 注入 `LIFT_UI_SCRIPT_DIR`；`SdlWindow` 的 `loadUiScript` 用它）。
std::string hudScriptPath() { return std::string(LIFT_UI_SCRIPT_DIR) + "/hud.js"; }

bool readAll(const std::string& path, std::string* out) {
    std::FILE* f = lift::openHostFileUtf8(path, "rb");
    if (f == nullptr) return false;
    char buf[8192];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out->append(buf, n);
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    return !bad;
}

// 第一帧的叠层矩形，**用生产脚本跑一遍**算出来（⛔ 不猜宽度；面板尺寸由脚本 + 宿主字体决定）。
// ★ 第一帧的读数（与 `SdlWindow::drawOverlay` 的取值同源）：frame = 1（Present 计数），
//   fps = 1.0（最近 1 s 只有这一次 Present），没有 mouse（测试不挂 `WindowManager`）、
//   没有 script / worst（`Machine` 没跑）。
// ★ `frame_w/h` = 被呈现的帧尺寸（画布 `s` 从 `uiCanvasOrigin` 取）。
// ★ `covered` = 脚本画出的**每一个 Rect**（切片 3 起 = 面板 + 设置入口；`expectGuestUntouched`
//   按它判"叠层只占画出的那几块"）。
// ★ D4（2026-11-25）：面板**贴左、垂直居中** ⇒ 它的窗口坐标不再是画布原点（`y ≈ 360 - panelH/2`）。
//   取样点必须用**面板自己的**左上角（`x` / `y`），而不是画布原点（旧 `(0,0)` 现在是面板上方的 guest）。
struct PanelGeom {
    int canvas_x = 0;  // 画布原点（窗口像素）
    int canvas_y = 0;
    int ref_x = 0;     // 面板左上角（1280×720 参考像素）
    int ref_y = 0;
    int x = 0;         // 面板左上角（窗口像素）
    int y = 0;
    int w = 0;         // 面板尺寸（窗口像素）
    int h = 0;
    std::vector<PixelRect> covered;
};

bool expectedPanel(lift::FontEngine& font, int frame_w, int frame_h, PanelGeom* out) {
    std::string source;
    if (!readAll(hudScriptPath(), &source)) return false;
    auto runtime = lift::ui::makeQuickJsRuntime();
    if (runtime == nullptr) return false;
    std::string err;
    std::unique_ptr<lift::ui::UiScript> script = runtime->load(source, hudScriptPath(), &font, &err);
    if (script == nullptr) return false;
    lift::ui::UiFrameReadings readings;
    readings.frame = 1;
    readings.fps_ok = true;
    readings.fps = 1.0;
    lift::ui::UiBuilder builder;
    if (!script->render(builder, readings, &err)) return false;
    if (builder.elements().empty()) return false;
    const lift::ui::CanvasOrigin canvas = lift::ui::uiCanvasOrigin(frame_w, frame_h);
    const lift::ui::Element& panel = builder.elements().front();
    if (panel.kind != lift::ui::ElementKind::Rect) return false;
    out->canvas_x = canvas.offset_x;  // 画面原点 = (0,0)（窗口 = 帧尺寸）
    out->canvas_y = canvas.offset_y;
    out->ref_x = panel.x;
    out->ref_y = panel.y;
    out->x = canvas.offset_x + static_cast<int>(static_cast<long long>(panel.x) * canvas.scale + 0.5);
    out->y = canvas.offset_y + static_cast<int>(static_cast<long long>(panel.y) * canvas.scale + 0.5);
    out->w = static_cast<int>(static_cast<long long>(panel.w) * canvas.scale + 0.5);
    out->h = static_cast<int>(static_cast<long long>(panel.h) * canvas.scale + 0.5);
    if (out->w < 1) out->w = 1;
    if (out->h < 1) out->h = 1;
    out->covered.clear();
    for (const lift::ui::Element& e : builder.elements()) {
        if (e.kind != lift::ui::ElementKind::Rect) continue;
        PixelRect r;
        r.x = canvas.offset_x + static_cast<int>(static_cast<long long>(e.x) * canvas.scale + 0.5);
        r.y = canvas.offset_y + static_cast<int>(static_cast<long long>(e.y) * canvas.scale + 0.5);
        r.w = static_cast<int>(static_cast<long long>(e.w) * canvas.scale + 0.5);
        r.h = static_cast<int>(static_cast<long long>(e.h) * canvas.scale + 0.5);
        if (r.w < 1) r.w = 1;
        if (r.h < 1) r.h = 1;
        out->covered.push_back(r);
    }
    return !out->covered.empty();
}

std::vector<std::uint8_t> guestBytes(Fx& f) {
    const auto* p = f.arena.pixels(*f.s);
    return std::vector<std::uint8_t>(p, p + static_cast<std::size_t>(f.s->pitch) * f.s->height);
}

// ③ renderer 路径：software 渲染器（CTest 里配 SDL_VIDEODRIVER=dummy）。
// 返回 false **只**表示环境不可用（没有窗口系统 / 缺宿主字体）；真实回归用 LIFT_CHECK 记红。
bool caseRendererWindow(std::string* skip_why) {
    lift_test::g_current_case = "overlay/renderer-window";
    lift::FontEngine font;
    if (!font.fontFileAvailable(false)) {
        *skip_why = "缺宿主字体 Amayui-CN_cnjp.ttf（LIFT_HOST_FONT_PATH / corpus/assets/fonts）";
        return false;
    }
    // ★ 16:9 帧 ⇒ 画布原点 == 画面矩形原点（B2 的第一条用例）。
    Fx f;
    if (!make(f, 640, 360, kGuestArgb)) {
        LIFT_CHECK(false);
        return true;
    }
    const std::vector<std::uint8_t> before = guestBytes(f);

    // ★ S9：`WindowManager` 必须在 `win` **之前**声明（析构晚于 win）—— `SdlWindow::shutdown()` 会把
    //   router 从它身上摘掉；反过来会让 shutdown 摸一个已销毁的 `WindowManager`。
    lift::WindowManager wm;
    lift::SdlWindow win;

    lift::SdlWindowOptions opt;
    opt.title = "emulator-lift overlay test (renderer)";
    opt.driver_list = "software";
    opt.hidden = true;
    opt.overlay = true;  // ui_script 空 ⇒ 走开发回退（`LIFT_UI_SCRIPT_DIR/hud.js`）
    win.setCaptureForTest(true);
    std::string err;
    if (!win.init(opt, &err)) {
        *skip_why = "窗口系统 / HUD 脚本不可用：" + err;
        return false;
    }
    LIFT_CHECK(win.overlayEnabled());
    // ★ S9：注入 router 的**装/卸**（`WindowManager` 只存非拥有指针；装的条件 = `overlay && ui_script`）。
    //   判据：init 已装好脚本 ⇒ attach 后**有** router；`setOverlay(false)` 卸脚本 ⇒ 必须**摘掉**；
    //   再打开 ⇒ 重新装上；detach（nullptr）⇒ 摘掉。红了 = 注入点击会问一个不存在的叠层，
    //   或者关闭叠层后仍继续吞 guest 的点击（静默丢输入）。
    win.attachWindowManager(&wm);
    LIFT_CHECK(wm.uiInputRouter() != nullptr);
    win.setOverlay(false);
    LIFT_CHECK(wm.uiInputRouter() == nullptr);
    win.setOverlay(true);
    LIFT_CHECK(win.overlayEnabled());
    LIFT_CHECK(wm.uiInputRouter() != nullptr);
    win.attachWindowManager(nullptr);
    LIFT_CHECK(wm.uiInputRouter() == nullptr);
    win.attachWindowManager(&wm);  // 供后面的 `setOverlay(false)` 段继续验证"关 ⇒ 卸"
    LIFT_CHECK(wm.uiInputRouter() != nullptr);
    int ox = 0;
    int oy = 0;
    int rw = 0;
    int rh = 0;
    std::vector<PixelRect> covered;
    PanelGeom panel;
    if (!expectedPanel(font, 640, 360, &panel)) {
        LIFT_CHECK(false);
        win.shutdown();
        return true;
    }
    ox = panel.canvas_x;
    oy = panel.canvas_y;
    rw = panel.w;
    rh = panel.h;
    covered = panel.covered;
    LIFT_CHECK_EQ_I64(ox, 0);  // 16:9 ⇒ 居中偏移 0
    LIFT_CHECK_EQ_I64(oy, 0);
    // ★ renderer 路径：底是 `#101820CC`（alpha 204）⇒ 它**与底下的 guest 画面混合**（SDL_BLENDMODE_BLEND）。
    //   期望 = 混合值；⛔ 不是 `#101820` —— 那个值意味着"半透明没生效"。
    //   ★ 混合是 GPU 的浮点运算，与本文件的整数公式可能差 1 ⇒ 容差 1（不透明侧仍精确）。
    const std::uint32_t want_bg = blendOver(kOverlayBgRgb, kGuestRgb, kOverlayBgAlpha);
    LIFT_CHECK(want_bg != kOverlayBgRgb);  // 有区分力：204 ≠ 255 ⇒ 混合值必须不同于不透明值
    if (!win.submitFrame(f.arena, *f.s, &err)) {
        LIFT_CHECK(false);
        win.shutdown();
        return true;
    }
    TopLeftScan scan;
    if (!scanRegion(win, panel.x, panel.y, rw, rh, want_bg, 1, &scan, &err)) LIFT_CHECK(false);
    // 深底（80% 混合值）+ 亮字真的出现（扫描范围 = 生产脚本算出的**面板**矩形）
    LIFT_CHECK(scan.bg > 0);
    LIFT_CHECK(scan.fg > 0);
    LIFT_CHECK(scan.other == 0);
    LIFT_CHECK(scan.guest == 0);
    // 面板左上角那一个像素是**混合后的底**（不是 guest / 不是黑 / 也不是不透明的 #101820）
    // —— 80% 半透明的像素级证据（D4 起面板贴左、垂直居中 ⇒ 取样点是面板自己的左上角）。
    std::uint32_t argb = 0;
    LIFT_CHECK(win.readbackPixel(panel.x, panel.y, &argb, &err));
    // ★ 读数（不是断言）：`ctest -V` 直接看到 renderer 这一路的取样点实际值与期望值。
    std::printf("overlay/renderer-window: canvas_origin=(%d,%d) panel=(%d,%d) 像素=#%06X 期望 #%06X（80%% 混合，tol=1）\n",
                ox, oy, panel.x, panel.y, argb & 0x00FFFFFFu, want_bg);
    LIFT_CHECK(nearRgb(argb & 0x00FFFFFFu, want_bg, 1));
    LIFT_CHECK(!nearRgb(argb & 0x00FFFFFFu, kOverlayBgRgb, 1));
    expectGuestUntouched(win, *f.s, covered);
    LIFT_CHECK(guestBytes(f) == before);  // ⛔ 叠层不写 guest 像素

    // 关掉开关 ⇒ 整窗**逐像素**恢复成纯画面（证明"默认关 / 可关"，不是一直在画）
    win.setOverlay(false);
    LIFT_CHECK(!win.overlayEnabled());
    if (!win.submitFrame(f.arena, *f.s, &err)) LIFT_CHECK(false);
    long not_guest = 0;
    for (int y = 0; y < f.s->height; ++y) {
        for (int x = 0; x < f.s->width; ++x) {
            if (!win.readbackPixel(x, y, &argb, &err)) {
                ++not_guest;
                continue;
            }
            if ((argb & 0x00FFFFFFu) != kGuestRgb) ++not_guest;
        }
    }
    LIFT_CHECK_EQ_I64(not_guest, 0);
    LIFT_CHECK(guestBytes(f) == before);
    win.shutdown();
    return true;
}

// ④ 直出路径：真 GPU claim（没有 GPU / claim 不成立 ⇒ SKIP，⛔ 不拿 renderer 假绿）。
// ★ 帧用 **4:3（320×240）**：画布纵向居中偏移 30 px ⇒ 同时钉住 B2 的非 16:9 分支。
bool caseDirectWindow(std::string* skip_why) {
    lift_test::g_current_case = "overlay/direct-window";
    lift::FontEngine font;
    if (!font.fontFileAvailable(false)) {
        *skip_why = "缺宿主字体 Amayui-CN_cnjp.ttf（LIFT_HOST_FONT_PATH / corpus/assets/fonts）";
        return false;
    }
    Fx f;
    if (!make(f, 320, 240, kGuestArgb)) {
        LIFT_CHECK(false);
        return true;
    }
    const std::vector<std::uint8_t> before = guestBytes(f);

    lift::SdlWindow win;
    lift::SdlWindowOptions opt;
    opt.title = "emulator-lift overlay test (direct)";
    opt.hidden = true;
    opt.raster_gpu = true;
    opt.overlay = true;  // ui_script 空 ⇒ 走开发回退（`LIFT_UI_SCRIPT_DIR/hud.js`）
    win.setCaptureForTest(true);
    std::string err;
    if (!win.init(opt, &err)) {
        *skip_why = "GPU / 窗口 / HUD 脚本不可用：" + err;
        return false;
    }
    if (!win.directPresentActive()) {
        *skip_why = std::string("GPU 直出未成立：") + win.describe();
        win.shutdown();
        return false;
    }
    LIFT_CHECK(win.overlayEnabled());
    int ox = 0;
    int oy = 0;
    int rw = 0;
    int rh = 0;
    std::vector<PixelRect> covered;
    PanelGeom panel;
    if (!expectedPanel(font, 320, 240, &panel)) {
        LIFT_CHECK(false);
        win.shutdown();
        return true;
    }
    ox = panel.canvas_x;
    oy = panel.canvas_y;
    rw = panel.w;
    rh = panel.h;
    covered = panel.covered;
    LIFT_CHECK_EQ_I64(ox, 0);
    LIFT_CHECK_EQ_I64(oy, 30);  // 4:3 ⇒ 画布纵向居中 30 px（B2）
    // ★ **两条路径都是 80% 混合**（D 单）：renderer 走 `SDL_BLENDMODE_BLEND`；直出走一条
    //   `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` 的专用混合管线（⛔ 不再是拷贝 blit）。
    //   期望 = 混合值；⛔ 不是 `#101820` —— 那个值意味着"半透明没生效"。
    //   ★ 混合是 GPU 的浮点运算，与本文件的整数公式可能差 1 ⇒ 容差 1（字仍是精确的 255）。
    const std::uint32_t want_bg = blendOver(kOverlayBgRgb, kGuestRgb, kOverlayBgAlpha);
    LIFT_CHECK(want_bg != kOverlayBgRgb);  // 有区分力：204 ≠ 255 ⇒ 混合值必须不同于不透明值
    if (!win.submitFrame(f.arena, *f.s, &err)) {
        LIFT_CHECK(false);
        win.shutdown();
        return true;
    }
    TopLeftScan scan;
    if (!scanRegion(win, panel.x, panel.y, rw, rh, want_bg, 1, &scan, &err)) LIFT_CHECK(false);
    LIFT_CHECK(scan.bg > 0);
    LIFT_CHECK(scan.fg > 0);
    LIFT_CHECK(scan.other == 0);
    LIFT_CHECK(scan.guest == 0);
    std::uint32_t argb = 0;
    LIFT_CHECK(win.readbackPixel(panel.x, panel.y, &argb, &err));
    // ★ 直出这一条读的是 `directReadback` 的**同一份**窗口像素（截图 / 窗口像素与屏幕同值）：
    //   它按与 GPU 混合管线同一条整数公式合成 ⇒ 混合值（容差 1），⛔ 不再是不透明 `#101820`。
    // ★ 读数（不是断言）：`ctest -V` 直接看到直出这一路的取样点实际值与期望值。
    std::printf("overlay/direct-window: canvas_origin=(%d,%d) panel=(%d,%d) 像素=#%06X 期望 #%06X（80%% 混合，tol=1）\n",
                ox, oy, panel.x, panel.y, argb & 0x00FFFFFFu, want_bg);
    LIFT_CHECK(nearRgb(argb & 0x00FFFFFFu, want_bg, 1));
    LIFT_CHECK(!nearRgb(argb & 0x00FFFFFFu, kOverlayBgRgb, 1));
    // 画布原点上方（画面原点那一块）仍是 guest 色 ⇒ 证明原点不是恒 0、也不是画面原点。
    LIFT_CHECK(win.readbackPixel(0, 0, &argb, &err));
    LIFT_CHECK_EQ_U32(argb & 0x00FFFFFFu, kGuestRgb);
    expectGuestUntouched(win, *f.s, covered);
    LIFT_CHECK(guestBytes(f) == before);

    win.setOverlay(false);
    if (!win.submitFrame(f.arena, *f.s, &err)) LIFT_CHECK(false);
    long not_guest = 0;
    for (int y = 0; y < f.s->height; ++y) {
        for (int x = 0; x < f.s->width; ++x) {
            if (!win.readbackPixel(x, y, &argb, &err)) {
                ++not_guest;
                continue;
            }
            if ((argb & 0x00FFFFFFu) != kGuestRgb) ++not_guest;
        }
    }
    LIFT_CHECK_EQ_I64(not_guest, 0);
    LIFT_CHECK(guestBytes(f) == before);

    // ---- B2 回归守卫：窗口 > 画面 ⇒ letterbox；叠层必须锚在**画布原点** ----
    // ★ 用 SDL 自己的窗口 API 强制一个与 target 不同尺寸的窗口（test-only，不改生产路径；
    //   `submitDirect` 只在 **surface 尺寸变化** 时跟随窗口 ⇒ 这里窗口会保持 1000×1000）。
    win.setOverlay(true);
    LIFT_CHECK(win.overlayEnabled());
    SDL_Window* sdl_window = SDL_GetWindowFromID(win.windowIdForTest());
    LIFT_CHECK(sdl_window != nullptr);
    if (sdl_window != nullptr) {
        LIFT_CHECK(SDL_SetWindowSize(sdl_window, 1000, 1000));
        SDL_SyncWindow(sdl_window);
        // 连提两帧：第一帧给 swapchain 跟上 resize 的机会，判据只看第二帧。
        if (!win.submitFrame(f.arena, *f.s, &err)) LIFT_CHECK(false);
        if (!win.submitFrame(f.arena, *f.s, &err)) LIFT_CHECK(false);
        int pw = 0;
        int ph = 0;
        SDL_GetWindowSizeInPixels(sdl_window, &pw, &ph);
        LIFT_CHECK(pw > 320 && ph > 240);
        // ① 画面矩形（letterbox 320×240 → 窗口像素 pw×ph）独立算一遍。
        const double sx = static_cast<double>(pw) / 320.0;
        const double sy = static_cast<double>(ph) / 240.0;
        const double scale = sx < sy ? sx : sy;
        const int dw = static_cast<int>(std::lround(320.0 * scale));
        const int dh = static_cast<int>(std::lround(240.0 * scale));
        const int ex = (pw - dw) / 2;
        const int ey = (ph - dh) / 2;
        LIFT_CHECK(ex > 0 || ey > 0);  // 真的出现黑边（否则这条断言没有区分力）
        // ② 画布原点 = 画面原点 + `uiCanvasOrigin(画面宽,画面高)` 的居中偏移（**唯一一份**算术）。
        const lift::ui::CanvasOrigin canvas = lift::ui::uiCanvasOrigin(dw, dh);
        const int want_x = ex + canvas.offset_x;
        const int want_y = ey + canvas.offset_y;
        LIFT_CHECK(want_y > ey);  // 4:3 ⇒ 画布原点真的低于画面原点（否则区分不了两个口径）
        // ★ D4：叠层的 bbox 原点 = **面板左上角**（贴左、垂直居中），不是画布原点。
        const int want_panel_x =
            want_x + static_cast<int>(static_cast<long long>(panel.ref_x) * canvas.scale + 0.5);
        const int want_panel_y =
            want_y + static_cast<int>(static_cast<long long>(panel.ref_y) * canvas.scale + 0.5);
        lift::GpuDirectPresenter* dp = win.directPresenter();
        LIFT_CHECK(dp != nullptr);
        int got_x = -1;
        int got_y = -1;
        LIFT_CHECK(dp != nullptr && dp->directLastOverlayOrigin(&got_x, &got_y));
        std::printf(
            "letterbox: window=%dx%d picture=(%d,%d %dx%d) canvas_origin=(%d,%d) overlay_origin=(%d,%d) "
            "want_panel=(%d,%d)\n",
            pw, ph, ex, ey, dw, dh, want_x, want_y, got_x, got_y, want_panel_x, want_panel_y);
        LIFT_CHECK_EQ_I64(got_x, want_panel_x);
        LIFT_CHECK_EQ_I64(got_y, want_panel_y);
        // ③ 像素级证据：叠层底色在**面板左上角**（D4：贴左、垂直居中 ⇒ 不是画布原点）；
        //    画面原点处仍是 guest 色；窗口原点 (0,0) 是黑边。
        std::uint32_t px = 0;
        const int panel_x = want_panel_x;
        const int panel_y = want_panel_y;
        LIFT_CHECK(win.readbackPixel(panel_x, panel_y, &px, &err));
        LIFT_CHECK(nearRgb(px & 0x00FFFFFFu, want_bg, 1));  // D 单：直出也按 80% 混合落地
        LIFT_CHECK(win.readbackPixel(ex, ey, &px, &err));
        LIFT_CHECK_EQ_U32(px & 0x00FFFFFFu, kGuestRgb);
        LIFT_CHECK(win.readbackPixel(0, 0, &px, &err));
        LIFT_CHECK_EQ_U32(px & 0x00FFFFFFu, 0u);
        LIFT_CHECK(guestBytes(f) == before);
    }
    win.shutdown();
    return true;
}

// ⑤ 尺寸 churn（renderer 与直出共用）：`worst` 交替 + `frame` 变化 ⇒ 面板宽度每几帧变一次。
// ★ 期望值 = **画布原点那一个像素**的混合底（与 ③④ 同一条整数公式）；⛔ 不猜面板尺寸，
//   也⛔ 不断言 fps（那是本机读数）—— 只问"尺寸变过之后原点还是不是那块 80% 混合底"。
bool caseSizeChurn(bool gpu, std::string* skip_why) {
    lift_test::g_current_case = "overlay/size-churn";
    lift::FontEngine font;
    if (!font.fontFileAvailable(false)) {
        *skip_why = "缺宿主字体 Amayui-CN_cnjp.ttf（LIFT_HOST_FONT_PATH / corpus/assets/fonts）";
        return false;
    }
    const int frame_w = gpu ? 320 : 640;
    const int frame_h = gpu ? 240 : 360;
    Fx f;
    if (!make(f, frame_w, frame_h, kGuestArgb)) {
        LIFT_CHECK(false);
        return true;
    }
    const std::vector<std::uint8_t> before = guestBytes(f);

    lift::SdlWindow win;
    lift::SdlWindowOptions opt;
    opt.title = gpu ? "emulator-lift overlay churn (direct)" : "emulator-lift overlay churn (renderer)";
    if (!gpu) opt.driver_list = "software";
    opt.hidden = true;
    opt.raster_gpu = gpu;
    opt.overlay = true;  // ui_script 空 ⇒ 走开发回退（`LIFT_UI_SCRIPT_DIR/hud.js`）
    win.setCaptureForTest(true);
    std::string err;
    if (!win.init(opt, &err)) {
        *skip_why = "窗口系统 / HUD 脚本不可用：" + err;
        return false;
    }
    if (gpu && !win.directPresentActive()) {
        *skip_why = std::string("GPU 直出未成立：") + win.describe();
        win.shutdown();
        return false;
    }
    LIFT_CHECK(win.overlayEnabled());

    // 画布原点：窗口 == 帧尺寸 ⇒ 画面原点 (0,0) + `uiCanvasOrigin` 的居中偏移（与 ③④ 同一份算术）。
    const lift::ui::CanvasOrigin canvas = lift::ui::uiCanvasOrigin(frame_w, frame_h);
    // ★ D4：取样点 = **面板左上角**（贴左、垂直居中；旧 `(0,0)` 现在是面板上方的 guest）。
    //   面板**行数**在这一轮里不变（只有 worst 的文本宽度 / frame 位数变）⇒ y 固定。
    PanelGeom panel;
    if (!expectedPanel(font, frame_w, frame_h, &panel)) {
        LIFT_CHECK(false);
        win.shutdown();
        return true;
    }
    LIFT_CHECK_EQ_I64(panel.x, canvas.offset_x);  // ref x = 0 ⇒ 面板贴左（16:9 / 4:3 都成立）
    const std::uint32_t want_bg = blendOver(kOverlayBgRgb, kGuestRgb, kOverlayBgAlpha);
    LIFT_CHECK(want_bg != kOverlayBgRgb);  // 有区分力：与"半透明没生效"的不透明值不同
    int sampled = 0;
    int wrong = 0;
    std::uint32_t first = 0;
    for (int i = 1; i <= 200; ++i) {
        lift::UiReadings readings;
        readings.has_worst = true;
        // 面板宽变：偶数帧 `wall=100.0ms`、奇数帧 `9.9ms`；`frame` 本身每帧都变（位数 1→2→3）。
        readings.wall_max_ms = (i % 2 == 0) ? 100.0 : 9.9;
        readings.shim_max_ms = (i % 3 == 0) ? 10.0 : 1.0;
        // `guest=--`（4 个字符）与 `guest=3.3ms`（5 个字符）交替 ⇒ 再变一次宽度。
        readings.has_guest = (i % 5 == 0);
        readings.guest_max_ms = 3.3;
        win.setUiReadings(readings);
        if (!win.submitFrame(f.arena, *f.s, &err)) {
            LIFT_CHECK(false);
            break;
        }
        if (i % 10 != 0) continue;
        std::uint32_t argb = 0;
        if (!win.readbackPixel(panel.x, panel.y, &argb, &err)) {
            LIFT_CHECK(false);
            continue;
        }
        ++sampled;
        if (i == 10) first = argb & 0x00FFFFFFu;
        if (!nearRgb(argb & 0x00FFFFFFu, want_bg, 1)) ++wrong;
        LIFT_CHECK(nearRgb(argb & 0x00FFFFFFu, want_bg, 1));
    }
    std::printf(
        "overlay/size-churn (%s): 200 frames, sampled=%d canvas_origin=(%d,%d) panel=(%d,%d) 首读=#%06X 期望=#%06X 错=%d\n",
        gpu ? "direct" : "renderer", sampled, canvas.offset_x, canvas.offset_y, panel.x, panel.y, first, want_bg,
        wrong);
    LIFT_CHECK_EQ_I64(sampled, 20);
    LIFT_CHECK_EQ_I64(wrong, 0);
    // churn 200 帧之后叠层仍然**活着**（⛔ 不是失败后被 `disableOverlay` 静默关掉）。
    LIFT_CHECK(win.overlayEnabled());
    LIFT_CHECK(guestBytes(f) == before);  // ⛔ 叠层不写 guest 像素

    win.shutdown();
    return true;
}

// =======================================================================================
// ⑧ `fill.a == 0` 的 Rect：**不画**，但仍是命中区（D4 的 `settings…` 入口）
// =======================================================================================
// 判据（红了意味着什么）：
//   ① alpha-0 的 Rect **不改已有像素**：先画一块不透明底，再把全透明矩形压在它上面 ⇒ 重叠区必须
//      还是底的四元组。若实现把它当普通 Rect 逐像素覆盖（写 `(0,0,0,0)`），重叠区会被**擦掉** ⇒ 红。
//   ② 同一 display list 里带 `key` 的 alpha-0 Rect **仍然产出命中区**：`buildHitRegions` 只看
//      `kind == Rect && !key.empty()`、**不看 `fill`** ⇒ 命中表恰好那一条，rect 全域都能命中。
//   ★ 两条在**同一条用例**里对**同一份 display list**断言 ⇒ 命中表在同一函数体可达，不需要分开。
//   ★ 不需要宿主字体：display list 只有 Rect ⇒ `rasterize` 一次 `font.*` 都不调（缺字体也照跑，
//     所以这条即使在 `SKIP 77` 的机器上也不会把契约整段跳掉）。
void caseRectAlphaZero() {
    lift_test::g_current_case = "overlay/rect-alpha-zero";
    lift::ui::UiBuilder builder;
    const lift::ui::Color base{0x10, 0x20, 0x30, 0xFF};
    const lift::ui::Color clear{0xFF, 0x00, 0xFF, 0x00};  // 醒目 RGB + alpha 0：真画出来一眼能认
    builder.rect(0, 0, 8, 8, base);
    lift::ui::Element& hot = builder.rect(4, 4, 8, 8, clear);
    hot.key = "settings";

    lift::ui::RasterImage image;
    lift::FontEngine font;
    std::string err;
    LIFT_CHECK(lift::ui::rasterize(builder.elements(), lift::ui::CanvasOrigin{1.0, 0, 0}, 0, 0, font,
                                   &image, &err));
    // bbox = 两条的**并集** (0,0)-(12,12)：alpha-0 那条参与 bbox（它只是不落像素）。
    LIFT_CHECK_EQ_I64(image.x, 0);
    LIFT_CHECK_EQ_I64(image.y, 0);
    LIFT_CHECK_EQ_I64(image.w, 12);
    LIFT_CHECK_EQ_I64(image.h, 12);

    // RGBA8 → 0xRRGGBBAA（断言里按一个数比较，失败时能直接读出是哪一通道变了）。
    const auto rgbaAt = [&image](int x, int y) -> std::uint32_t {
        const std::size_t at = (static_cast<std::size_t>(y) * static_cast<std::size_t>(image.w) +
                                static_cast<std::size_t>(x)) * 4u;
        return (static_cast<std::uint32_t>(image.rgba[at + 0]) << 24) |
               (static_cast<std::uint32_t>(image.rgba[at + 1]) << 16) |
               (static_cast<std::uint32_t>(image.rgba[at + 2]) << 8) |
               static_cast<std::uint32_t>(image.rgba[at + 3]);
    };

    // 先证明底真的画上了（否则"没被覆盖"可能只是"什么都没画"）。
    LIFT_CHECK_EQ_U32(rgbaAt(0, 0), 0x102030FFu);
    LIFT_CHECK_EQ_U32(rgbaAt(7, 7), 0x102030FFu);  // 底自己的右下角（同时在 alpha-0 的范围内）
    // ① 重叠区 (4..7, 4..7) = 底**原样**：全透明矩形没有覆盖它。
    {
        bool intact = true;
        for (int y = 4; y < 8; ++y) {
            for (int x = 4; x < 8; ++x) {
                if (rgbaAt(x, y) != 0x102030FFu) intact = false;
            }
        }
        ++lift_test::g_checks;
        if (!intact) {
            lift_test::failf(__FILE__, __LINE__,
                             "alpha-0 Rect 改了已有像素（重叠区应保持 0x102030FF；实测例如 (%d,%d)=0x%08X）",
                             4, 4, rgbaAt(4, 4));
        }
    }
    // alpha-0 矩形**独占**的区域（8..11）必须还是初始 0：它一点像素都没落。
    LIFT_CHECK_EQ_U32(rgbaAt(10, 10), 0x00000000u);

    // ② 命中表里有它（同一条 display list；`fill` 不参与命中判据）。
    const std::vector<lift::ui::HitRegion> hits =
        lift::ui::buildHitRegions(builder.elements(), lift::ui::CanvasOrigin{1.0, 0, 0}, 0, 0);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(hits.size()), 1);  // 底没有 key ⇒ 只有一条
    if (hits.size() == 1) {
        LIFT_CHECK(hits[0].key == "settings");
        LIFT_CHECK_EQ_I64(hits[0].x, 4);
        LIFT_CHECK_EQ_I64(hits[0].y, 4);
        LIFT_CHECK_EQ_I64(hits[0].w, 8);
        LIFT_CHECK_EQ_I64(hits[0].h, 8);
    }
    const lift::ui::HitRegion* overlap = lift::ui::hitTest(hits, 5, 5);
    LIFT_CHECK(overlap != nullptr && overlap->key == "settings");
    // ★ 只有 alpha-0 覆盖的那一格（10,10）也**能**命中：命中区是整块 rect，不是"画出来的那部分"。
    const lift::ui::HitRegion* only_alpha0 = lift::ui::hitTest(hits, 10, 10);
    LIFT_CHECK(only_alpha0 != nullptr && only_alpha0->key == "settings");
    // rect 右/下边界（12,12）之外不命中（左闭右开，与 `ui-hit` 同一口径）。
    LIFT_CHECK(lift::ui::hitTest(hits, 12, 12) == nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    using namespace lift_test;
    const std::vector<std::string> args = lift::argvUtf8(argc, argv);
    const bool gpu = args.size() >= 2 && args[1] == "--gpu";

    caseScriptPayload();
    caseWorstWindow();
    // ★ S5 的纯映射先跑：它们**不依赖**窗口 / 字体 / GPU ⇒ 上面任何一条 SKIP 都不会把它们藏起来。
    casePointerMapLetterbox();
    casePointerMapDpr();
    casePointerMapHover();
    casePointerMapNoGeometry();
    // ★ S9：`--ui-input` 的纯解析 + 选项缺省（同样不依赖窗口 / 字体 / GPU）。
    caseUiInputParse();
    // ★ D4：F9 的按下沿计数 + 两个 getter 的"无源 ⇒ undefined"（同样不依赖窗口）。
    caseOverlayKey();
    // ★ ⑧：`fill.a == 0` 的 Rect = 不画 / 仍作命中区（纯：只要 Rect，不需要字体 / 窗口 / GPU）。
    caseRectAlphaZero();

    std::string skip_why;
    if (gpu) {
        if (!caseDirectWindow(&skip_why)) LIFT_SKIP(skip_why.c_str());
        if (!caseSizeChurn(true, &skip_why)) LIFT_SKIP(skip_why.c_str());
    } else {
        if (!caseRendererWindow(&skip_why)) LIFT_SKIP(skip_why.c_str());
        if (!caseSizeChurn(false, &skip_why)) LIFT_SKIP(skip_why.c_str());
    }
    return finish("overlay");
}
