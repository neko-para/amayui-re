// emulator-lift · 单一配置窗口的**纯模型 + 宿主接口**（GUI target 专用；⛔ 不含 ImGui / SDL）
//
// ★ 分层：
//   · 本头 = 窗口的**状态机与决策**（tab 选择、插件启停、游戏目录、写回 amayui.json 的判据）；
//     纯 C++ / 头文件内联 ⇒ `tests/gui_config.cpp`（`lift-gui-config`）直接 include 就能判，
//     不需要 GPU、不需要真窗口、不链 `config_window.cpp`。
//   · `config_window.cpp` = ImGui + SDL_Renderer3 的**渲染与事件循环**（只在 GUI 壳里编）。
//   · `config_ui.cpp` = `AppPreflightInput` ⇄ 模型 ⇄ `AppPreflightResult` 的翻译。
//
// ★ 不变式（红了意味着什么）：
//   ① 插件开关先算 `PluginTogglePlan`，**写盘成功后**才提交到 `ConfigWindowState`
//      ⇒ 写失败时界面与 `amayui.json` 都保持旧值（⛔ 不做乐观更新：否则下次启动状态会"倒回去"）。
//   ② 写回决策只写"玩家在界面里改过 / 配置缺省"的项；CLI / env 覆盖值 ⛔ 不写进文件
//      （那不是用户的配置，只是这一趟的参数）。
//   ③ `game_dir_valid == false` ⇒ 「开始游戏」禁用（玩家必须选到含 AGE.EXE 的目录）。
//   ④ 关闭窗口 = 取消启动（`ConfigWindowOutcome::Quit`）；退出码 2 的语义在 `config_ui.cpp`。
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "entry/app_config.h"
#include "entry/app_paths.h"
#include "entry/app_plugin.h"

// SDL 的前置声明（只用于把本窗口当系统目录选择器的父窗口；⛔ 不在本头 include SDL）。
struct SDL_Window;

namespace lift::aot {

// ---- 窗口状态 -------------------------------------------------------------------------------

enum class ConfigTab { Startup, Settings };

enum class ConfigWindowOutcome {
    Start,  // 玩家点了「开始游戏」（写回并继续启动）
    Quit,   // 关闭窗口 / 「退出」⇒ 取消启动（exit 2）
};

// `config_ui.cpp` 把 `AppPreflightInput` 翻译成这个（窗口只认显示所需的东西）。
struct ConfigWindowInput {
    std::string dist_root;
    // config `font.face`（相对 distRoot；空 = 未配置）。窗口自己按发行布局找主字体。
    std::string font_face;
    std::string game_dir;        // 生效值（可能无效 / 空）
    std::string game_dir_error;  // 初始值无效时的原因（空 = 有效）
    std::string appdata_dir;
    std::string config_path;
    std::vector<AppPluginEntry> plugins;  // enabled 由 core 按配置算好
    AppPluginState plugin_state;
    std::string plugins_note;  // 开发构建的一行说明（给"没有插件"用）
    bool user_plugin_dir_exists = false;
    // 非空 ⇒ **致命错误**窗口：只显示这一段 + 「退出」（不建 tab、不写任何东西）。
    std::string fatal_error;
};

struct ConfigWindowState {
    ConfigWindowOutcome outcome = ConfigWindowOutcome::Quit;
    ConfigTab tab = ConfigTab::Startup;
    std::string game_dir;
    bool game_dir_valid = false;
    bool game_dir_picked = false;  // 玩家在窗口里成功选过目录（写回时强制落盘）
    AppPluginState plugin_state;
    std::vector<AppPluginEntry> plugins;
    // 窗口内提示（⛔ 不用 message box）：错误 / 警告 / 成功各一行。
    std::string banner_error;
    std::string banner_warning;
    std::string banner_info;
};

/** 从输入构造初始状态：目录判据只走 `validateGameDir`（与启动时的硬校验同一条）。 */
inline ConfigWindowState initialConfigWindowState(const ConfigWindowInput& in) {
    ConfigWindowState state;
    state.game_dir = in.game_dir;
    std::string why;
    state.game_dir_valid = validateGameDir(in.game_dir, &why);
    if (!state.game_dir_valid) {
        state.banner_error = in.game_dir_error.empty()
                                 ? (why + "；请选择游戏安装目录（含 AGE.EXE）。")
                                 : in.game_dir_error;
    }
    state.plugin_state = in.plugin_state;
    state.plugins = in.plugins;
    return state;
}

// ---- 插件启停决策（纯函数；窗口与测试共用）---------------------------------------------------

enum class PluginToggleStatus { Ok, OutOfRange, InvalidId };

struct PluginTogglePlan {
    PluginToggleStatus status = PluginToggleStatus::OutOfRange;
    std::size_t index = 0;
    bool enabled = false;  // 切换后的目标状态
    AppPluginState next_state;

    bool ok() const { return status == PluginToggleStatus::Ok; }
};

/**
 * 计算"把第 index 项切到反状态"的结果，**不改 state**。
 * 调用方顺序：plan → `host.writePluginState(plan.next_state)` → 成功才把
 * `state.plugin_state = plan.next_state` + `state.plugins[index].enabled = plan.enabled`。
 * 这样写盘失败时内存态不动（⛔ 不让界面显示一个没保存的状态）。
 */
inline PluginTogglePlan planPluginToggle(const ConfigWindowState& state, std::size_t index) {
    PluginTogglePlan plan;
    plan.index = index;
    if (index >= state.plugins.size()) return plan;  // OutOfRange
    const AppPluginEntry& entry = state.plugins[index];
    plan.enabled = !entry.enabled;
    plan.next_state = state.plugin_state;
    if (!setPluginEnabled(entry, plan.enabled, &plan.next_state)) {
        plan.status = PluginToggleStatus::InvalidId;
        return plan;
    }
    plan.status = PluginToggleStatus::Ok;
    return plan;
}

/** `plan` 成功后把它提交进状态（唯一的提交点；窗口与测试共用）。 */
inline void commitPluginToggle(ConfigWindowState* state, const PluginTogglePlan& plan) {
    if (state == nullptr || !plan.ok() || plan.index >= state->plugins.size()) return;
    state->plugin_state = plan.next_state;
    state->plugins[plan.index].enabled = plan.enabled;
}

// ---- 写回决策（纯函数；`config_ui.cpp` 的「开始游戏」分支与测试共用）-------------------------

struct ConfigWritebackRequest {
    AppConfig stored;  // 载入的配置（插件即时写已合并在内）
    bool config_found = false;
    std::string dist_root;
    std::string game_dir;  // 生效值（有效）
    bool game_dir_picked = false;
    bool game_dir_from_override = false;
    std::string appdata_dir;
    bool appdata_from_override = false;
};

struct ConfigWritebackDecision {
    AppConfig config;
    bool write = false;
};

/**
 * 计算「开始游戏」时要写回的配置：
 *   · 只写 `game_dir` / appdata / 发行布局缺省这四类；CLI / env 覆盖 ⛔ 不写；
 *   · appdata 在 distRoot 之下时写**相对**路径（整棵目录搬走不分裂），之外才写绝对；
 *   · 只读介质上"什么都没改" ⇒ `write == false`（一个字节都不碰）。
 * ★ 逻辑逐字来自旧 `config_ui.cpp` 的写回段（⛔ 不借机改语义）。
 */
inline ConfigWritebackDecision planConfigWriteback(const ConfigWritebackRequest& in) {
    ConfigWritebackDecision out;
    out.config = in.stored;
    AppConfig& next = out.config;
    bool changed = !in.config_found;

    const bool write_game_dir = in.game_dir_picked || !in.game_dir_from_override;
    if (write_game_dir) {
        if (!next.has_game_dir || next.game_dir != in.game_dir) changed = true;
        next.has_game_dir = true;
        next.game_dir = in.game_dir;
    }

    const std::string configured_appdata =
        (in.stored.appdata_mode == AppDataMode::Custom && in.stored.has_appdata_path)
            ? resolveAgainstDistRoot(in.dist_root, in.stored.appdata_path)
            : std::string();
    const bool appdata_matches_config =
        !configured_appdata.empty() &&
        lexicalHostPath(configured_appdata) == lexicalHostPath(in.appdata_dir);
    if (!in.appdata_from_override && !appdata_matches_config) {
        next.appdata_mode = AppDataMode::Custom;
        next.has_appdata_path = true;
        next.appdata_path = relativeToDistRootIfInside(in.dist_root, in.appdata_dir);
        changed = true;
    }

    // 首启 / 部分配置：补上发行布局的文档缺省（与 `release/amayui.json` 一致）。
    // ★ 关键是 `exe`：缺了它 GUI 会回落到 cwd 相对的开发候选 ⇒ 玩家机必然 exit 2。
    if (!next.has_exe) {
        next.has_exe = true;
        next.exe = "resources/age/AGE.EXE";
        changed = true;
    }
    if (!next.has_present) {
        next.has_present = true;
        next.present = "window";
        changed = true;
    }
    if (!next.has_audio) {
        next.has_audio = true;
        next.audio_mode = "sdl";
        next.has_sound = true;
        next.sound = true;
        changed = true;
    }
    // 玩家主动改过一次目录 ⇒ 即便值恰好相同也落盘（旧口径；保证"改过"可观测）。
    if (in.game_dir_picked && in.config_found) changed = true;

    out.write = changed;
    return out;
}

// ---- 窗口宿主（`config_ui.cpp` 实现；`config_window.cpp` 只调用）------------------------------

class ConfigWindowHost {
public:
    virtual ~ConfigWindowHost() = default;
    // 立即原子写插件启停表；失败 ⇒ false + why（窗口显示错误，⛔ 不退出）。
    virtual bool writePluginState(const AppPluginState& state, std::string* why) = 0;
    // 玩家点「开始游戏」⇒ 写回最终配置（game_dir / appdata / 发行布局缺省）。
    // 失败 ⇒ false + why，窗口留在原地显示错误（⛔ 不 exit）；成功才关窗继续启动。
    virtual bool commitStart(const std::string& game_dir, bool game_dir_picked,
                             std::string* why) = 0;
    // 窗口创建 / 销毁时由 `runConfigWindow` 设置（`SDL_ShowOpenFolderDialog` 的父窗口；
    // macOS 上是非阻塞 sheet，Windows 上把文件对话框挂到本窗口）。
    virtual void setNativeWindow(SDL_Window* window) = 0;
    // 打开系统目录选择器（`SDL_ShowOpenFolderDialog`，异步；回调可能来自另一个线程）。
    virtual void beginChooseGameDir(const std::string& initial) = 0;
    // 轮询选择器：true = 完成（`picked` 空 = 取消 / 超时）；false = 仍在等。
    virtual bool pollChooseGameDir(std::string* picked) = 0;
};

// ---- 窗口入口（`config_window.cpp` 实现；返回 false = 建窗失败，细节已打 stderr）-------------
//
// ★ 返回 true 只表示"窗口跑完了"：玩家按「开始游戏」还是「退出」看 `state->outcome`。
// ★ 窗口在函数返回前销毁 ⇒ 一定在 guest init（`SdlWindow` / `AotHost`）之前。
bool runConfigWindow(const ConfigWindowInput& in, ConfigWindowState* state, ConfigWindowHost* host);

}  // namespace lift::aot
