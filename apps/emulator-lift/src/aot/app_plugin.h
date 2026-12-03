// emulator-lift · 启动配置界面里的**插件管理模型**（C2）
//
// ★ 本头 **header-only、零第三方头、零 SDL**：`lift-gui-config`（pure CTest）直接 include 就能判，
//   GUI / CLI 共用同一份 `AppPreflightInput` 也不需要把 `plugin/plugin_index.h` 拖进来。
// ★ 本头只回答五件事：条目怎么显示 / 下一项怎么走 / 设置菜单改目录落在哪一步 / 启停表怎么改 /
//   对话框里放什么。
//   ⛔ 不读 `resources/plugins/index.json`、⛔ 不扫目录、⛔ 不执行脚本、⛔ 不碰文件系统。
//
// 判据（红了意味着什么）：
//   ① `setPluginEnabled` 把随包项写进 `user_enabled`（或反过来）⇒ 玩家点一次开关，下次启动
//      状态从另一张表读，看起来"没保存"；且会静默多/少装一个插件。
//   ② 坏 id 也写进配置 ⇒ 玩家在界面上启用一个名字带空格 / 中文的脚本，**下次启动直接硬错**。
//   ③ 对话框 spec 的按钮语义按位置而不是 id ⇒ macOS（NSAlert 把首按钮放最右）与 Windows
//          （TaskDialog 从左往右）上"退出"会落到"开始游戏"。
//   ④ `setPluginEnabled` 不幂等 ⇒ 反复按同一个按钮会不断往表里塞重复项。
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace lift::aot {

// ---- 条目模型（`aot_app` 在 preflight 之前用 C1b 的 catalog / scan 填好）----------------------
enum class AppPluginSource { Bundled, User };

struct AppPluginEntry {
    std::string id;        // 随包 = 清单 id；用户 = 文件名 stem
    std::string name;      // 显示名（随包缺省回 id；用户 = 文件名）
    std::string rel_path;  // 相对 distRoot（"resources/plugins/x.ts" / "plugins/x.js"）
    std::string path;      // 宿主绝对路径（错误文案 / 诊断用；UI 不靠它装载）
    AppPluginSource source = AppPluginSource::Bundled;
    bool enabled = false;  // ★ 由 core 按配置算好；UI **不重算**（不读 schema / 不查文件）
};

// `amayui.json` 的两张表。随包改 `disabled`（稀疏禁用）；用户改 `user_enabled`（显式启用）。
struct AppPluginState {
    std::vector<std::string> disabled;
    std::vector<std::string> user_enabled;
};

// ---- 对话框 spec（纯数据；`config_ui.cpp` 只做 spec → SDL message box）-----------------------
enum class AppDialogKind { Info, Warning, Error };

struct AppDialogButton {
    int id = 0;
    std::string label;
    bool return_default = false;
    bool escape_default = false;
};

// 不变式（`gui-config-preflight` 的 `plugin-ui-model` 纯段钉）：
//   · `buttons.size()` ∈ {1, 3}；
//   · id 唯一且 ⊆ {0,1,2}；
//   · `return_default` / `escape_default` 各至多一个；1 按钮时它同时是两者。
//   ⛔ 不按按钮下标判语义（macOS / Windows 的默认排列方向不同）。
struct AppDialog {
    AppDialogKind kind = AppDialogKind::Info;
    std::string title;
    std::string body;
    std::vector<AppDialogButton> buttons;
};

inline constexpr int kDialogPrimary = 0;
inline constexpr int kDialogSecondary = 1;
inline constexpr int kDialogTertiary = 2;
// SDL 失败 / 返回的 buttonid 对不上任何 spec 按钮（X / 平台未定义）⇒ 与"取消"同义。
inline constexpr int kDialogDismissed = -1;

// ---- 纯函数 --------------------------------------------------------------------------------

/** `plugins.*` 元素形状：`^[A-Za-z0-9._-]{1,64}$`（与 `app_config_json.cpp` / `plugin_index.cpp` 同一判据）。 */
inline bool isAppPluginId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char c : id) {
        const bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        const bool digit = c >= '0' && c <= '9';
        if (!alpha && !digit && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

inline bool containsPluginId(const std::vector<std::string>& ids, const std::string& id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

inline void addPluginIdOnce(std::vector<std::string>* ids, const std::string& id) {
    if (ids != nullptr && !containsPluginId(*ids, id)) ids->push_back(id);
}

inline void removePluginId(std::vector<std::string>* ids, const std::string& id) {
    if (ids == nullptr) return;
    ids->erase(std::remove(ids->begin(), ids->end(), id), ids->end());
}

/**
 * 下一项（回绕）：`n == 0` ⇒ 0（不越界）；`i + 1 < n` ⇒ i + 1；否则 0。
 * ★ 回绕而不是"最后一项变返回"：三按钮文案稳定，`插件 k/N` 兜底；少一条分支。
 */
inline std::size_t nextPluginIndex(std::size_t i, std::size_t n) {
    if (n == 0) return 0;
    if (i + 1 < n) return i + 1;
    return 0;
}

/**
 * 设置菜单里"修改游戏目录"之后的落点（F1 裁决）：
 *   · 选到**有效**目录 ⇒ 回摘要（让玩家看到新的游戏目录）；
 *   · 取消 / 选到无效目录 ⇒ **留在设置菜单**（⛔ 不退出启动器、⛔ 不设致命错误；
 *     无效目录的错误框由调用方弹，取消则静默回菜单）。
 * ★ 判据：取消一次改目录不该让启动器消失 —— 同层的 [返回] / [Esc] 都只回上一层。
 */
enum class SettingsDirStep { StayInSettings, BackToSummary };
inline SettingsDirStep settingsDirStep(bool picked, bool valid) {
    return (picked && valid) ? SettingsDirStep::BackToSummary : SettingsDirStep::StayInSettings;
}

/**
 * 把一项写成"启用 / 禁用"（**只改它自己那张表**）：
 *   · 随包 ⇒ `state->disabled`（稀疏禁用表）；用户 ⇒ `state->user_enabled`（显式启用表）；
 *   · 幂等：重复启用 / 禁用不产生重复项 ⇒ 不触发写盘；
 *   · `id` 形状非法 ⇒ **不改 state + 返回 false**（防写出"下次载入硬错"的配置）；
 *   · `state == nullptr` ⇒ false（调用方 bug，不静默）。
 */
inline bool setPluginEnabled(const AppPluginEntry& entry, bool enabled, AppPluginState* state) {
    if (state == nullptr) return false;
    if (!isAppPluginId(entry.id)) return false;
    // ★ 两张表的极性不同：`disabled` 是"禁用了谁"，`user_enabled` 是"启用了谁"。
    //   ⛔ 不能用一个 `if (enabled) remove(...)` 套两张表 —— 那会把用户项启用写成删除。
    if (entry.source == AppPluginSource::Bundled) {
        if (enabled) {
            removePluginId(&state->disabled, entry.id);
        } else {
            addPluginIdOnce(&state->disabled, entry.id);
        }
    } else {
        if (enabled) {
            addPluginIdOnce(&state->user_enabled, entry.id);
        } else {
            removePluginId(&state->user_enabled, entry.id);
        }
    }
    return true;
}

/**
 * **同来源内**同 id 只留第一个（保持输入顺序）；跨来源同 id 是**两个对象**（随包项与用户脚本
 * 各自可启停）。★ 跨来源不合并：`collectPluginPaths` / `scanUserPlugins` 按来源独立匹配 ⇒ 合成一条
 * 不会少装载一个，只会让那个脚本**装载却看不见、关不掉**。
 * `scanUserPlugins` 的"同 stem 只留排序第一"是**同一来源内**的同一口径。
 */
inline std::vector<AppPluginEntry> dedupePluginEntries(std::vector<AppPluginEntry> entries) {
    std::vector<AppPluginEntry> out;
    out.reserve(entries.size());
    std::vector<std::string> seen_bundled;
    std::vector<std::string> seen_user;
    for (AppPluginEntry& entry : entries) {
        std::vector<std::string>& seen =
            entry.source == AppPluginSource::Bundled ? seen_bundled : seen_user;
        if (containsPluginId(seen, entry.id)) continue;
        seen.push_back(entry.id);
        out.push_back(std::move(entry));
    }
    return out;
}

inline std::size_t countEnabled(const std::vector<AppPluginEntry>& entries, AppPluginSource source) {
    std::size_t n = 0;
    for (const AppPluginEntry& entry : entries) {
        if (entry.source == source && entry.enabled) ++n;
    }
    return n;
}

inline std::size_t countSource(const std::vector<AppPluginEntry>& entries, AppPluginSource source) {
    std::size_t n = 0;
    for (const AppPluginEntry& entry : entries) {
        if (entry.source == source) ++n;
    }
    return n;
}

// ---- 对话框 builders（文案见 `docs/03-emulator/plugin-management.md` §5）---------------------

inline std::string pluginCountsLine(const std::vector<AppPluginEntry>& entries) {
    return "插件：随包 " + std::to_string(countSource(entries, AppPluginSource::Bundled)) + " 项（启用 " +
           std::to_string(countEnabled(entries, AppPluginSource::Bundled)) + "）· 用户 " +
           std::to_string(countSource(entries, AppPluginSource::User)) + " 项（启用 " +
           std::to_string(countEnabled(entries, AppPluginSource::User)) + "）";
}

/** 每次启动的摘要框：3 按钮 [开始游戏 0·Return] [设置… 1] [退出 2·Esc]。 */
inline AppDialog buildSummaryDialog(const std::string& game_dir, const std::string& appdata_dir,
                                    const std::vector<AppPluginEntry>& plugins) {
    AppDialog dialog;
    dialog.kind = AppDialogKind::Info;
    dialog.title = "AmayuiCN";
    dialog.body = "游戏目录：" + game_dir + "\nAppData：" + appdata_dir + "\n" +
                  pluginCountsLine(plugins) + "\n设置项在游戏内 HUD 设置页里调整。";
    dialog.buttons = {
        AppDialogButton{kDialogPrimary, "开始游戏", true, false},
        AppDialogButton{kDialogSecondary, "设置…", false, false},
        AppDialogButton{kDialogTertiary, "退出", false, true},
    };
    return dialog;
}

/** 设置二级菜单：3 按钮 [修改游戏目录 0·Return] [插件管理 1] [返回 2·Esc]。 */
inline AppDialog buildSettingsMenuDialog(const std::string& game_dir,
                                         const std::vector<AppPluginEntry>& plugins) {
    AppDialog dialog;
    dialog.kind = AppDialogKind::Info;
    dialog.title = "AmayuiCN";
    dialog.body = "启动设置\n游戏目录：" + game_dir + "\n" + pluginCountsLine(plugins) +
                  "\n命令行 --plugin 指定的插件总是装载，不受这里影响。";
    dialog.buttons = {
        AppDialogButton{kDialogPrimary, "修改游戏目录", true, false},
        AppDialogButton{kDialogSecondary, "插件管理", false, false},
        AppDialogButton{kDialogTertiary, "返回", false, true},
    };
    return dialog;
}

/**
 * 没有可管理的插件：**1 按钮** [返回]（同时是 Return 与 Esc）。
 * `note` = `PluginCatalog::note`（开发构建的一行说明）；`user_dir_exists` 决定"不存在 / 为空"。
 * ★ 文案只说"没有**可用的**插件脚本"：目录里可能全是非法文件名 / `.txt`（`scanUserPlugins` 静默丢）
 *   ⇒ ⛔ 不承诺"放进去就能看到"（F5）。
 */
inline AppDialog buildNoPluginDialog(const std::string& note, bool user_dir_exists) {
    AppDialog dialog;
    dialog.kind = AppDialogKind::Info;
    dialog.title = "AmayuiCN";
    dialog.body = "没有可用的插件脚本（只认合法文件名的 .ts / .js / .mts）\n"
                  "随包清单：resources/plugins/index.json（不存在 = 开发构建 / 空包）\n";
    if (!note.empty()) dialog.body += "  " + note + "\n";
    dialog.body += std::string("用户脚本目录：plugins/") +
                   (user_dir_exists ? "（为空）" : "（不存在）") +
                   "\n插件的设置项在游戏内 HUD 设置页里调整；本界面只管启停。";
    dialog.buttons = {AppDialogButton{kDialogPrimary, "返回", true, true}};
    return dialog;
}

/**
 * 逐项框：3 按钮 [启用/禁用 0] [下一条 1·Return] [返回 2·Esc]。
 * ★ 切换按钮**不做** Return 默认键（Enter 落在"改配置"上是最不该发生的事故）。
 * `extra_note` = 刚切换成功后的"已保存…"一行（只在同一项重画时给）。
 * 越界 / 空列表 ⇒ 退回"没有插件"框（纯函数保持全定义域）。
 */
inline AppDialog buildPluginDialog(const std::vector<AppPluginEntry>& entries, std::size_t index,
                                   const std::string& extra_note = std::string()) {
    if (entries.empty()) return buildNoPluginDialog(std::string(), false);
    if (index >= entries.size()) index = 0;
    const AppPluginEntry& entry = entries[index];

    AppDialog dialog;
    dialog.kind = entry.source == AppPluginSource::User ? AppDialogKind::Warning
                                                       : AppDialogKind::Info;
    dialog.title = "AmayuiCN";
    dialog.body = "插件 " + std::to_string(index + 1) + "/" + std::to_string(entries.size()) +
                  "\nid：" + entry.id + "\n名称：" + entry.name + "\n来源：" +
                  (entry.source == AppPluginSource::Bundled ? "随包" : "用户") + "（" +
                  entry.rel_path + "）\n状态：" + (entry.enabled ? "启用" : "禁用");
    if (entry.source == AppPluginSource::User) {
        dialog.body += entry.enabled ? "（用户脚本）" : "（用户脚本缺省不装载）";
        dialog.body += "\n⚠ 启用后本次启动即装载（会执行顶层代码）。";
    }
    dialog.body += "\n设置项在游戏内 HUD 设置页里调整；本界面只管启停。";
    if (!extra_note.empty()) dialog.body += "\n" + extra_note;

    dialog.buttons = {
        AppDialogButton{kDialogPrimary, entry.enabled ? "禁用" : "启用", false, false},
        AppDialogButton{kDialogSecondary, "下一条", true, false},
        AppDialogButton{kDialogTertiary, "返回", false, true},
    };
    return dialog;
}

}  // namespace lift::aot
