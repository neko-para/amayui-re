// emulator-lift-gui · **发行入口**（GUI target）
//
// ★ 与 CLI target 共用 `lift::aot::runApp`（同一份 core）：`--help` / 未知参数 / `--user-run` 锁 /
//   退出码映射都在 core 里，⛔ 本文件不复制解析器。
// ★ 与 CLI 的**唯一**差异：`require_game_dir=true`（缺/无效游戏目录 ⇒ exit 2）+ `hooks`
//   （配置载入 / appdata 缺省 / 原生配置界面 / 写回）。CLI target 两者都不给 ⇒ 行为逐字节不变。
// ★ 发行入口 ⛔ 不猜游戏目录：`dev_game_dir_probe` 留空（CLI 的 `E:\Games\Eushully\天結` 探测
//   只属于开发构建）。
#include <cstdlib>

#include "aot/aot_app.h"
#include "runtime/present_sdl.h"
#include "ui/config_ui.h"

int main(int argc, char** argv) {
    // ★ 第一句：任何 `SDL_Init` 之前定 DPI awareness（Windows per-monitor v2；其它平台 no-op）。
    lift::ensureProcessDpiAware();

    lift::aot::GuiConfigHooks hooks;
    lift::aot::AppOptions options;
    options.require_game_dir = true;
    options.hooks = &hooks;
    return lift::aot::runApp(argc, argv, options);
}
