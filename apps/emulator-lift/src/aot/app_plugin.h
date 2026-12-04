// emulator-lift · 启动配置界面里的**插件管理模型**（C2）
//
// ★ 本头 **header-only、零第三方头、零 SDL、零 ImGui**：`lift-gui-config`（pure CTest）直接
//   include 就能判，GUI 窗口（`ui/config_window.*`）也用它算启停表 / 计数。
//   ⛔ 不读 `resources/plugins/index.json`、⛔ 不扫目录、⛔ 不执行脚本、⛔ 不碰文件系统。
// ★ 本头只回答三件事：启停表怎么改 / 同来源怎么去重 / 界面上怎么数。
//   （窗口的 tab / 写回决策在 `ui/config_window.h`；旧的原生 message box spec 已随 v2 窗口删除。）
//
// 判据（红了意味着什么）：
//   ① `setPluginEnabled` 把随包项写进 `user_enabled`（或反过来）⇒ 玩家点一次开关，下次启动
//      状态从另一张表读，看起来"没保存"；且会静默多/少装一个插件。
//   ② 坏 id 也写进配置 ⇒ 玩家在界面上启用一个名字带空格 / 中文的脚本，**下次启动直接硬错**。
//   ③ `setPluginEnabled` 不幂等 ⇒ 反复按同一个复选框会不断往表里塞重复项。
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

/** 一行计数（启动 / 设置两个 tab 共用）："插件：随包 N 项（启用 K）· 用户 M 项（启用 J）"。 */
inline std::string pluginCountsLine(const std::vector<AppPluginEntry>& entries) {
    return "插件：随包 " + std::to_string(countSource(entries, AppPluginSource::Bundled)) + " 项（启用 " +
           std::to_string(countEnabled(entries, AppPluginSource::Bundled)) + "）· 用户 " +
           std::to_string(countSource(entries, AppPluginSource::User)) + " 项（启用 " +
           std::to_string(countEnabled(entries, AppPluginSource::User)) + "）";
}

}  // namespace lift::aot
