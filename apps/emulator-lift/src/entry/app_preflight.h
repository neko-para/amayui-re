// emulator-lift · GUI 启动前检的**纯判定**（不弹窗、不建目录、不碰 GPU）
//
// ★ 为什么单独一份：产品 GUI 的启动硬校验（插件清单 / mac `.app` 包完整性 / game_dir）与
//   `gui-config-preflight` 的纯模型必须问**同一个判据**。写两份必然漂：
//   一边放行、另一边 exit 2，而两边都不会红。
// ★ 落点：`GuiConfigHooks::preflight`（`config_ui.cpp`）先问它；测试 `tests/gui_config.cpp`
//   直接 include 本头调它 —— ⛔ 不 spawn GUI 子进程来证明"拒绝点在 GPU 之前"。
// ★ 边界：本头只做**判定**。会改文件系统的动作（`<distRoot>/AppData` 建目录、写回
//   `amayui.json`）不在这里；它们仍由 `config_ui.cpp` 在判定之后做。
// ★ 顺序 = 旧 `preflight` 的早退顺序：插件清单 → 包完整性 → game_dir。
#pragma once

#include <filesystem>
#include <string>
#include <system_error>

#include "entry/run_app.h"
#include "entry/app_paths.h"

namespace lift::aot {

// 第一处阻塞原因。`key` 空 = 通过。
//   key = "plugins" / "fonts" / "resources" / "game_dir"（与 `AppPreflightInput` 的字段同名，
//   便于读日志的人知道该修哪一项）。
struct AppPreflightCheck {
    std::string key;
    AppError error;

    bool ok() const { return key.empty(); }
};

/**
 * 纯判定：给定 `AppPreflightInput`，返回**第一处**阻塞原因。
 *
 * `game_dir` 的那一条 = 产品在 GPU bring-up 之前的硬校验（`require_game_dir` 的同一条判据）。
 * 交互窗口路径允许"先让玩家选目录"，所以 `GuiConfigHooks::preflight` 只在
 * `key == "game_dir"` 时把它当窗口的初始错误（⛔ 不是 exit 2）；其余两键直接失败。
 * 消息里点名 `game_dir` / `AGE.EXE`（玩家能懂），⛔ 不含任何 GPU / 后端文案。
 */
inline AppPreflightCheck checkAppPreflight(const AppPreflightInput& in) {
    AppPreflightCheck out;
    if (!in.plugins_fatal.empty()) {
        out.key = "plugins";
        out.error = AppError{std::string(), "plugins", in.plugins_fatal};
        return out;
    }
    if (in.app_bundle) {
        const char* required[] = {"fonts", "resources"};
        for (const char* name : required) {
            std::error_code ec;
            const std::string candidate = joinHostPath(in.dist_root, name);
            if (!std::filesystem::is_directory(hostPathFromUtf8(candidate), ec) || ec) {
                out.key = name;
                out.error = AppError{in.dist_root, name,
                                     std::string("包不完整：缺兄弟目录 ") + name +
                                         "/（.app 必须与 fonts/ resources/ 一起分发）"};
                return out;
            }
        }
    }
    std::string why;
    if (!validateGameDir(in.game_dir, &why)) {
        out.key = "game_dir";
        out.error = AppError{joinHostPath(in.dist_root, "amayui.json"), "game_dir",
                             why + "；期望：游戏安装目录（含 AGE.EXE）"};
        return out;
    }
    return out;
}

}  // namespace lift::aot
