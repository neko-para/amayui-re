// emulator-lift · GUI target 的**原生配置界面**（v1：SDL 原生对话框，不建自绘窗口 / 第二事件循环）
//
// ★ 只被 `gui_main.cpp` 使用；CLI target ⛔ 不链接 / 不 include 本头。
// ★ 全部界面动作都在 `runApp` 的 guest init（`SdlWindow` / `AotHost`）之前完成 ⇒ 天然满足
//   "对话框必须在 guest 初始化之前关掉"。
#pragma once

#include <string>

#include "aot/aot_app.h"
#include "aot/app_config.h"

namespace lift::aot {

class GuiConfigHooks final : public AppHooks {
public:
    GuiConfigHooks() = default;
    ~GuiConfigHooks() override = default;

    bool loadConfig(const AppGuiOptions& gui, const std::string& exe_dir,
                    const std::string& dist_root, AppConfig* config, AppError* err) override;
    bool preflight(const AppPreflightInput& in, AppPreflightResult* out, AppError* err) override;

private:
    // 错误面：stderr 永远打；交互模式同时弹一次原生 message box。
    void report(const AppError& err) const;
    bool ensureAppData(const AppPreflightInput& in, std::string* out, AppError* err);
    bool chooseGameDir(const AppPreflightInput& in, const std::string& why, std::string* out);
    bool ensureSdlEvents();
    // 返回按钮 id（0 开始 / 1 修改目录 / 2 退出）；弹不出来 ⇒ -1。
    int showSummary(const std::string& game_dir, const std::string& appdata) const;

    std::string config_path_;
    bool config_found_ = false;
    AppConfig stored_;
    bool no_ui_ = false;
    bool sdl_events_ready_ = false;
};

}  // namespace lift::aot
