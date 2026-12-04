// amayui · **发行入口**（GUI target）
//
// ★ 与 CLI target 共用 `lift::aot::runApp`（同一份 core）：`--help` / 未知参数 / `--user-run` 锁 /
//   退出码映射都在 core 里，⛔ 本文件不复制解析器。
// ★ 产品 GUI 的参数面（父级裁决 2026-12-05）：`argv` 原样交给 `runApp`，但它在 product 模式
//   只认 `--user-run` / `--appdata` / `--game-dir`（+ `--help`）；其余一律 `未知参数` + exit 2。
//   ⛔ 本文件不自己过滤 / 白名单 —— 解析器只有一份（在 core 里）。
// ★ 与 CLI 的**唯一**差异：`require_game_dir=true`（缺/无效游戏目录 ⇒ exit 2）+ `hooks`
//   （配置载入 / appdata 缺省 / 原生配置界面 / 写回）。CLI target 两者都不给 ⇒ 行为逐字节不变。
// ★ 发行入口 ⛔ 不猜游戏目录：`dev_game_dir_probe` 留空（CLI 的 `E:\Games\Eushully\天結` 探测
//   只属于开发构建）。
// ★ A2（2026-12-04）：`runApp` 住在 `amayui-core.dll`（8 份 AOT IR + app + runtime 的
//   **唯一**一份 LTO）。本 exe 只留 `main()` + `GuiConfigHooks`（`config_ui.cpp` 仍编进壳）⇒
//   改 UI / 入口不重跑 LTO。壳的链接行**不带** `-flto`（configure 期硬闸断言）。
//   （增量读数的判据就是这一行：改本文件 ⇒ 只重编 + 重链这个 exe，DLL 与另一个 exe 都不动。）
#include <cstdlib>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "entry/run_app.h"
#include "runtime/log.h"
#include "gui/config_ui.h"

namespace {

// ★ DPI awareness 必须在**任何 SDL 调用**之前定（`--scale auto` 的前提；口径与唯一语义实现见
//   `runtime/present_sdl.cpp` 的 `lift::ensureProcessDpiAware()`，它在起 VIDEO 之前也会再调一次）。
// ★ 为什么壳里保留这一段：壳**不链** `amayui-runtime`（否则 runtime 的静态成员与它的
//   INTERFACE `-flto` 会把"壳里没有 IR / 运行库代码"这条 A2 形状判据破掉，壳也就不再是秒级重链）。
//   ⇒ 这里只提前施加**同一个平台调用**，⛔ 不加新判据、不改失败处置（ACCESS_DENIED 不是失败）。
void ensureDpiAwareBeforeSdl() {
#if defined(_WIN32) && defined(WINVER) && WINVER >= 0x0605
    if (::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
    const DWORD e = ::GetLastError();
    if (e != ERROR_ACCESS_DENIED) {
        lift::logAt(lift::LogLevel::Info, lift::LogVideo, "[present] ",
                    "SetProcessDpiAwarenessContext(per-monitor-v2) 失败（error=%lu）⇒ 沿用当前 awareness；"
                    "--scale auto 可能因此报 1.0",
                    static_cast<unsigned long>(e));
    }
#endif
}

}  // namespace

int main(int argc, char** argv) {
    // ★ 第一句：任何 `SDL_Init` 之前定 DPI awareness（Windows per-monitor v2；其它平台 no-op）。
    ensureDpiAwareBeforeSdl();

    lift::aot::GuiConfigHooks hooks;
    lift::aot::AppOptions options;
    options.require_game_dir = true;
    options.hooks = &hooks;
    return lift::aot::runApp(argc, argv, options);
}
