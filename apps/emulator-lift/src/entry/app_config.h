// emulator-lift · 配置文件（`<distRoot>/amayui.json`）的**中立值类型**与载入/写回声明
//
// ★ 本头**零第三方头**（nlohmann 只在 `app_config_json.cpp` / `cli_config_json.cpp` 里 include）
//   ⇒ CLI target 也能安全地把 `AppConfig` 当 seed 结构用，且不把 JSON 依赖拖进产品二进制。
// ★ 键 / 值域 / 严格性见 `docs/03-emulator/release-packaging.md` §4 与本文件各字段注释。
#pragma once

#include <string>
#include <vector>

#include "entry/export.h"

namespace lift::aot {

enum class AppDataMode {
    Unset,   // 缺键 / 空对象 ⇒ GUI 回落 `<distRoot>/AppData`
    Custom,  // {"mode":"custom","path":"…"}（path 空 ⇒ 回落 <distRoot>/AppData）
    System,  // v1 未实现 ⇒ 载入期硬错（⛔ 不静默回落）
    Install, // 发行版不支持 ⇒ 载入期硬错（⛔ 引擎回退写安装树）
};

// 配置的**已解析、可应用**形态：`has_*` 与值分开（⛔ 不用"空串"判"给没给"）。
struct AppConfig {
    int schema = 1;

    bool has_game_dir = false;
    std::string game_dir;

    bool has_exe = false;
    std::string exe;

    bool has_bundle_dir = false;
    std::string bundle_dir;

    AppDataMode appdata_mode = AppDataMode::Unset;
    bool has_appdata_path = false;
    std::string appdata_path;

    bool has_present = false;
    std::string present;

    bool has_audio = false;
    std::string audio_mode;
    bool has_sound = false;
    bool sound = false;

    bool has_font_face = false;
    std::string font_face;

    // 插件开关（父级裁决 2026-12-03；严格 schema，见 `app_config_json.cpp`）：
    //   · `plugins.disabled` = 随包插件的**稀疏禁用表**（缺省 / 空 = 全启用；新增随包插件自动启用）；
    //   · `plugins.user_enabled` = 用户脚本（`<distRoot>/plugins/*.ts|js|mts`）的**显式启用表**
    //     （缺省 / 空 = 全禁用）。
    //   ★ 这两个表只影响 **GUI target 的自动装载**；CLI 仍只认 `--plugin`（显式优先）。
    std::vector<std::string> plugins_disabled;
    std::vector<std::string> plugins_user_enabled;
};

// 坏配置的**结构化**错误：文件 / 键 / 期望（三者都要能落到一行给人看）。
struct AppError {
    std::string file;
    std::string key;
    std::string message;

    bool empty() const { return message.empty(); }
};

// 严格 JSON 载入（语法错 / 未知键 / schema 不符 ⇒ false + err）。
// ★ 默认配置文件**不存在**不是错误：调用方先判存在性；这里读不到文件 ⇒ false + err。
LIFT_CORE_API bool loadAppConfig(const std::string& path, AppConfig* out, AppError* err);

// 原子写回（`<path>.tmp` + rename）。失败 ⇒ false + err（只读介质 ⇒ 明确报错，⛔ 不静默降级）。
LIFT_CORE_API bool writeAppConfig(const std::string& path, const AppConfig& cfg, AppError* err);

// 把 `AppError` 渲染成多行、玩家能看懂的一段（"哪个文件、哪个键、期望什么"）。
LIFT_CORE_API std::string formatAppError(const AppError& err);

// ---- 以下两个由 `app_config_json.cpp` 实现（唯一 include nlohmann 的 TU；`app_config.cpp` 调用） ----
// 严格 JSON 文本 → AppConfig。`file` 只用于错误消息。
LIFT_CORE_API bool parseAppConfigJsonText(const std::string& text, const std::string& file, AppConfig* out,
                            AppError* err);
// AppConfig → 稳定顺序的 JSON 文本（写回用；带 `_readme` 说明，忽略键在载入时被丢弃）。
LIFT_CORE_API bool serializeAppConfigJsonText(const AppConfig& cfg, std::string* out);

}  // namespace lift::aot
