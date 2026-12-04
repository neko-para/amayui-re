// emulator-lift · GUI target 的**单一配置窗口**钩子（Dear ImGui；一个窗口 + 启动 / 设置两个 tab）
//
// ★ 只被 `gui_main.cpp` 使用；CLI target ⛔ 不链接 / 不 include 本头。
// ★ 全部界面动作都在 `runApp` 的 guest init（`SdlWindow` / `AotHost`）之前完成 ⇒ 天然满足
//   "窗口必须在 guest 初始化之前关掉"（`config_window.cpp` 在返回前销毁窗口）。
// ★ `--no-ui`：只 stderr，⛔ 不建窗口、不等待输入（与旧行为逐字节一致）。
#pragma once

#include <chrono>
#include <memory>
#include <string>

#include "aot/aot_app.h"
#include "aot/app_config.h"
#include "ui/config_window.h"

namespace lift::aot {

// 异步目录选择器的共享状态（`config_ui.cpp` 定义；回调可能在另一个线程）。
struct GuiFolderPickState;

class GuiConfigHooks final : public AppHooks, public ConfigWindowHost {
public:
    GuiConfigHooks() = default;
    ~GuiConfigHooks() override;

    bool loadConfig(const AppGuiOptions& gui, const std::string& exe_dir,
                    const std::string& dist_root, AppConfig* config, AppError* err) override;
    bool preflight(const AppPreflightInput& in, AppPreflightResult* out, AppError* err) override;

    // ---- ConfigWindowHost：窗口里的"立即写盘"与系统目录选择器 ----
    bool writePluginState(const AppPluginState& state, std::string* why) override;
    bool commitStart(const std::string& game_dir, bool game_dir_picked, std::string* why) override;
    void setNativeWindow(SDL_Window* window) override;
    void beginChooseGameDir(const std::string& initial) override;
    bool pollChooseGameDir(std::string* picked) override;

private:
    // 错误面：stderr 永远打；交互模式另开一个**只读错误窗口**（⛔ 不再用 message box）。
    void report(const AppError& err) const;
    void showFatalWindow(const std::string& dist_root, const std::string& font_face,
                         const std::string& text) const;
    bool ensureAppData(const AppPreflightInput& in, std::string* out, AppError* err);

    std::string config_path_;
    bool config_found_ = false;
    AppConfig stored_;
    bool no_ui_ = false;
    // 窗口循环期间的有效输入（`preflight` 的栈对象；只在 `runConfigWindow` 内有效）。
    const AppPreflightInput* active_input_ = nullptr;
    std::string active_appdata_;
    SDL_Window* native_window_ = nullptr;  // 窗口循环期间有效（对话框父窗口）
    std::shared_ptr<GuiFolderPickState> folder_pick_;
    std::chrono::steady_clock::time_point folder_pick_deadline_{};
};

}  // namespace lift::aot
