// emulator-lift-aot · CLI 入口（Shape A）
//
// ★ 本文件是**瘦 main**：整段"解析 → 分层 → 装配 → run → 退出码"已抽到
//   `src/aot/aot_app.cpp` 的 `lift::aot::runApp()`（CLI / GUI 两个 target 共用同一份 core）。
// ★ CLI 的**行为一个字节都不变**：不读配置、不弹窗、不做 appdata 缺省、不做
//   `require_game_dir` 校验（那些只经 `AppOptions::hooks` / `require_game_dir` 生效，CLI 两者都不给）。
#include <cstdlib>

#include "entry/run_app.h"

int main(int argc, char** argv) {
    lift::aot::AppOptions options;
    // ★ dev 构建的硬编码安装树探测（今天的 CLI 行为）：**只由 CLI target 传入**；
    //   发行入口 GUI 传空（⛔ 发行版不猜路径）。
    options.dev_game_dir_probe = "E:\\Games\\Eushully\\天結";
    return lift::aot::runApp(argc, argv, options);
}
