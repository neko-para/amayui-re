// emulator-lift · GUI 配置界面（v1 = SDL 原生对话框；不引第三方 GUI、不建自绘窗口）
//
// ★ 流程（全部在 `runApp` 的 guest init 之前）：
//   ① 载入/严格校验 `<distRoot>/amayui.json`（或 `--config <path>`）；坏 ⇒ 弹一次 message box + exit 2。
//   ② appdata 缺省：`<distRoot>/AppData`（缺目录就建；建不了 ⇒ exit 2）。custom 路径不可用 ⇒ 回落。
//   ③ game_dir 缺失/无效 ⇒ message box + `SDL_ShowOpenFolderDialog`（校验含 AGE.EXE；取消/仍无效 ⇒ exit 2）。
//   ④ 每次启动显示摘要框（游戏目录 / AppData / 插件计数 / [开始游戏] [设置…] [退出]）；
//      `设置…` 的二级菜单 = [修改游戏目录] [插件管理] [返回]，插件管理逐项串行问答
//      （C2：只列清单 / 用户目录 + 启停，不做逐项设置表单）。
//   ⑤ 值变化或首次 ⇒ 原子写回 `amayui.json`；插件每次切换**立即**写（成功才前进内存态）。
//      只读介质上"未改"⇒ 跳过写；插件写失败 ⇒ 错误框 + 保持旧状态 + 继续（不 exit）。
//   `--no-ui`：跳过 ②③④⑤ 的界面部分，只做 appdata 缺省 + 校验，错误只打 stderr。
// ★ `ensureProcessDpiAware()` 由 `gui_main` 在任何 SDL 调用之前调；本文件只额外启 EVENTS 子系统
//   来驱动原生对话框的回调（⛔ 不 `SDL_Init(VIDEO)`、⛔ 不建窗口）。
#include "ui/config_ui.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>

#include <SDL3/SDL.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_messagebox.h>

#include "aot/app_paths.h"
#include "aot/app_plugin.h"

namespace lift::aot {

namespace {

namespace fs = std::filesystem;

void printStderr(const std::string& text) {
    std::fprintf(stderr, "%s\n", text.c_str());
    std::fflush(stderr);
}

bool ensureDirectory(const std::string& dir, std::string* why) {
    if (dir.empty()) {
        if (why != nullptr) *why = "路径为空";
        return false;
    }
    std::error_code ec;
    fs::create_directories(hostPathFromUtf8(dir), ec);
    if (ec) {
        if (why != nullptr) *why = "无法创建目录：" + dir;
        return false;
    }
    if (!fs::is_directory(hostPathFromUtf8(dir), ec)) {
        if (why != nullptr) *why = "不是目录：" + dir;
        return false;
    }
    return true;
}

// ---- 原生对话框 ----------------------------------------------------------------
// ★ SDL3 的 dialog 回调可能在**另一个线程**调用（`SDL_dialog.h` 的 contract）⇒ 主线程等待与
//   回调共享的状态必须有同步：完成 / 错误用 `std::atomic`，路径用 `std::mutex`。
// ★ 生命周期：`userdata` 是一个**堆上的 `shared_ptr<PickState>` holder**。回调拿到它、读完 / 写完后
//   释放 holder（`unique_ptr` 析构）——如果主线程已超时返回，holder 里的引用仍让 state 活着，
//   晚到的回调安全；主线程**从不** delete holder（超时也不销毁 state）。
struct PickState {
    std::atomic<bool> done{false};
    std::atomic<bool> error{false};
    std::mutex mutex;
    std::string path;
};

void SDLCALL onFolderPicked(void* userdata, const char* const* filelist, int /*filter*/) {
    // holder 在回调返回时析构；主线程可能已走（超时），state 由 holder 里的 shared_ptr 保活。
    const std::unique_ptr<std::shared_ptr<PickState>> holder(
        static_cast<std::shared_ptr<PickState>*>(userdata));
    if (!holder || !*holder) return;
    PickState& state = **holder;
    if (filelist == nullptr) {
        state.error.store(true, std::memory_order_release);
    } else if (filelist[0] != nullptr) {
        const std::lock_guard<std::mutex> lock(state.mutex);
        state.path = filelist[0];
    }
    // release：路径先写完 / 错误先置位，再让主线程看到 done=true。
    state.done.store(true, std::memory_order_release);
}

// ---- `AppDialog` spec → SDL message box（C2）----------------------------------------------
// ★ 唯一判据是 `buttonID`：macOS 的 NSAlert 默认把首按钮放最右、Windows 的 TaskDialog 从左往右
//   ⇒ ⛔ 不按位置 / 下标判语义（两个平台会把"退出"落到"开始游戏"）。
// ★ SDL 失败 / 返回的 id 对不上任何 spec 按钮（X 关闭 / 平台未定义）⇒ `kDialogDismissed`
//   （与 `present_sdl.cpp` 的 `showSystemMessageBox` 同一口径；⛔ 不回落"第一个按钮"）。
int showAppDialog(const AppDialog& dialog) {
    if (dialog.buttons.empty()) return kDialogDismissed;
    std::vector<SDL_MessageBoxButtonData> buttons;
    buttons.reserve(dialog.buttons.size());
    for (const AppDialogButton& button : dialog.buttons) {
        SDL_MessageBoxButtonData data{};
        if (button.return_default) data.flags |= SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT;
        if (button.escape_default) data.flags |= SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT;
        data.buttonID = button.id;
        data.text = button.label.c_str();
        buttons.push_back(data);
    }
    Uint32 flags = SDL_MESSAGEBOX_INFORMATION;
    switch (dialog.kind) {
        case AppDialogKind::Warning: flags = SDL_MESSAGEBOX_WARNING; break;
        case AppDialogKind::Error: flags = SDL_MESSAGEBOX_ERROR; break;
        case AppDialogKind::Info: break;
    }
    SDL_MessageBoxData data{};
    data.flags = flags;
    data.window = nullptr;
    data.title = dialog.title.empty() ? "AmayuiCN" : dialog.title.c_str();
    data.message = dialog.body.c_str();
    data.numbuttons = static_cast<int>(buttons.size());
    data.buttons = buttons.data();
    data.colorScheme = nullptr;
    int button_id = -1;
    if (!SDL_ShowMessageBox(&data, &button_id)) return kDialogDismissed;
    for (const AppDialogButton& button : dialog.buttons) {
        if (button.id == button_id) return button.id;
    }
    return kDialogDismissed;
}

// 单按钮 [确定]（错误框；不是消费语义的按钮）。
AppDialog acknowledgeDialog(AppDialogKind kind, const std::string& body) {
    AppDialog dialog;
    dialog.kind = kind;
    dialog.title = "AmayuiCN";
    dialog.body = body;
    dialog.buttons = {AppDialogButton{kDialogPrimary, "确定", true, true}};
    return dialog;
}

}  // namespace

void GuiConfigHooks::report(const AppError& err) const {
    const std::string text = formatAppError(err);
    printStderr(text);
    if (no_ui_) return;  // `--no-ui`：只 stderr，⛔ 不弹窗、不等待输入
    const SDL_MessageBoxButtonData button{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "确定"};
    const SDL_MessageBoxData data{SDL_MESSAGEBOX_ERROR, nullptr, "AmayuiCN", text.c_str(), 1, &button,
                                  nullptr};
    int button_id = -1;
    SDL_ShowMessageBox(&data, &button_id);
}

bool GuiConfigHooks::ensureSdlEvents() {
    if (sdl_events_ready_) return true;
    if ((SDL_WasInit(SDL_INIT_EVENTS) & SDL_INIT_EVENTS) != 0) {
        sdl_events_ready_ = true;
        return true;
    }
    if (!SDL_InitSubSystem(SDL_INIT_EVENTS)) {
        printStderr(std::string("emulator-lift-gui: 无法初始化 SDL 事件子系统（原生对话框需要）：") +
                    SDL_GetError());
        return false;
    }
    sdl_events_ready_ = true;
    return true;
}

bool GuiConfigHooks::loadConfig(const AppGuiOptions& gui, const std::string& /*exe_dir*/,
                                const std::string& dist_root, AppConfig* config, AppError* err) {
    no_ui_ = gui.no_ui;
    stored_ = AppConfig{};
    config_found_ = false;

    // `--config` 的路径按 **cwd**（与其它 CLI 参数一致）；默认配置按 distRoot。
    config_path_ = gui.config_set ? gui.config_path : joinHostPath(dist_root, "amayui.json");
    std::error_code ec;
    const bool exists = !config_path_.empty() && fs::is_regular_file(hostPathFromUtf8(config_path_), ec);

    if (!exists) {
        if (gui.config_set) {
            if (err != nullptr) {
                *err = AppError{config_path_, "", "显式 --config 指定的配置文件不存在"};
            }
            report(err != nullptr ? *err : AppError{config_path_, "", "配置文件不存在"});
            return false;
        }
        // 默认配置不存在 = **首启**，不是错误（GUI 总是弹界面 / 首启写出来）。
        std::printf("gui: config=%s (missing)\n", config_path_.c_str());
        std::fflush(stdout);
        *config = AppConfig{};
        return true;
    }

    AppError load_err;
    if (!lift::aot::loadAppConfig(config_path_, &stored_, &load_err)) {
        if (err != nullptr) *err = load_err;
        report(load_err);
        return false;
    }
    config_found_ = true;
    std::printf("gui: config=%s\n", config_path_.c_str());
    std::fflush(stdout);
    *config = stored_;
    return true;
}

bool GuiConfigHooks::ensureAppData(const AppPreflightInput& in, std::string* out, AppError* err) {
    std::string why;
    if (!in.appdata_dir.empty()) {
        if (ensureDirectory(in.appdata_dir, &why)) {
            *out = in.appdata_dir;
            return true;
        }
        // custom 路径不可用 ⇒ 回落 `<distRoot>/AppData`（父级裁决；⛔ 不 exit）。
        printStderr("emulator-lift-gui: AppData 目录不可用（" + why + "）⇒ 回落 <distRoot>/AppData");
    }
    const std::string fallback = joinHostPath(in.dist_root, "AppData");
    if (!ensureDirectory(fallback, &why)) {
        if (err != nullptr) *err = AppError{fallback, "appdata", why};
        return false;
    }
    *out = fallback;
    return true;
}

bool GuiConfigHooks::chooseGameDir(const AppPreflightInput& in, const std::string& why,
                                   std::string* out) {
    // 交互：先说明为什么需要选，再开系统目录选择器（同步等回调；不建第二事件循环）。
    const std::string message =
        why + "\n\n请选择游戏安装目录（目录里必须有 AGE.EXE）。\n"
        "也可以在 amayui.json 里填 game_dir，或用 --game-dir 指定。";
    if (!no_ui_) {
        const SDL_MessageBoxButtonData button{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "选择目录"};
        const SDL_MessageBoxData data{SDL_MESSAGEBOX_WARNING, nullptr, "AmayuiCN", message.c_str(), 1,
                                      &button, nullptr};
        int button_id = -1;
        SDL_ShowMessageBox(&data, &button_id);
    }
    if (!ensureSdlEvents()) return false;
    // ★ holder 故意由回调拥有 / 释放（主线程**不** delete）：超时后回调仍可能晚到。
    auto state = std::make_shared<PickState>();
    auto* holder = new std::shared_ptr<PickState>(state);
    const std::string initial =
        in.config.has_game_dir ? resolveAgainstDistRoot(in.dist_root, in.config.game_dir) : std::string();
    SDL_ShowOpenFolderDialog(onFolderPicked, holder, nullptr,
                             initial.empty() ? nullptr : initial.c_str(), false);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    while (!state->done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        SDL_WaitEventTimeout(nullptr, 50);
    }
    std::string picked;
    {
        const std::lock_guard<std::mutex> lock(state->mutex);
        picked = state->path;
    }
    if (!state->done.load(std::memory_order_acquire) ||
        state->error.load(std::memory_order_acquire) || picked.empty()) {
        // ★ 超时 / 取消：只放弃等待；**不**碰 holder（晚到的回调会安全地释放 state）。
        printStderr("emulator-lift-gui: 没有选择游戏目录（已取消）⇒ exit 2");
        return false;
    }
    *out = picked;
    return true;
}

// ★ 兼容包装（`config_ui.h` 的私有声明保持不变；当前流程用带插件计数的
//   `buildSummaryDialog` + 文件内 `showAppDialog`，不再经这里）。
int GuiConfigHooks::showSummary(const std::string& game_dir, const std::string& appdata) const {
    if (no_ui_) return 0;
    return showAppDialog(buildSummaryDialog(game_dir, appdata, {}));
}

bool GuiConfigHooks::preflight(const AppPreflightInput& in, AppPreflightResult* out, AppError* err) {
    no_ui_ = in.gui.no_ui;

    // ★ C2：最终启停表的**无条件**初值。`--no-ui` 不弹不写，但状态照旧由 out 回传；
    //   少了这一句，"忘赋值"会变成"空表 = 随包全启用 / 用户全禁用"的静默反向。
    if (out != nullptr) {
        out->plugins_disabled = in.config.plugins_disabled;
        out->plugins_user_enabled = in.config.plugins_user_enabled;
    }

    // ---- 插件清单致命错误（C2）：**在 ensureAppData 之前**报，GUI 弹框 / `--no-ui` 只 stderr ----
    //   ★ 不在 `aot_app` 里直接 exit：玩家双击发行包时 stderr 无人接收，这是最需要对话框的错误。
    if (!in.plugins_fatal.empty()) {
        const std::string text = "插件清单不可用（exit 2）：" + in.plugins_fatal;
        printStderr("emulator-lift-gui: " + text);
        if (!no_ui_) showAppDialog(acknowledgeDialog(AppDialogKind::Error, text));
        if (err != nullptr) *err = AppError{std::string(), "plugins", in.plugins_fatal};
        return false;
    }

    // ---- mac `.app` 包完整性：兄弟目录（fonts/、resources/）缺失 ⇒ 响亮报错 ----
    //   ⛔ 不猜 `~/Library`、⛔ 不静默用空资源跑。
    if (in.app_bundle) {
        const char* required[] = {"fonts", "resources"};
        for (const char* name : required) {
            std::error_code ec;
            const std::string candidate = joinHostPath(in.dist_root, name);
            if (!fs::is_directory(hostPathFromUtf8(candidate), ec)) {
                if (err != nullptr) {
                    *err = AppError{in.dist_root, name,
                                    std::string("包不完整：缺兄弟目录 ") + name +
                                        "/（.app 必须与 fonts/ resources/ 一起分发）"};
                }
                report(err != nullptr ? *err : AppError{in.dist_root, name, "包不完整"});
                return false;
            }
        }
    }

    // ---- appdata：custom 不可用 / 缺键 ⇒ `<distRoot>/AppData`（缺目录就建，建不了 exit 2）----
    std::string appdata;
    if (!ensureAppData(in, &appdata, err)) {
        report(err != nullptr ? *err : AppError{in.dist_root, "appdata", "AppData 目录不可用"});
        return false;
    }

    // ---- game_dir：缺失 / 无效 ⇒ 交互选择；`--no-ui` ⇒ 只 stderr exit 2 ----
    std::string game_dir;
    std::string why;
    bool game_dir_picked = false;
    if (validateGameDir(in.game_dir, &why)) {
        game_dir = in.game_dir;
    } else {
        if (no_ui_) {
            if (err != nullptr) {
                *err = AppError{config_path_, "game_dir",
                                why + "；期望：游戏安装目录（含 AGE.EXE）"};
            }
            printStderr(std::string("emulator-lift-gui: 游戏目录不可用：") + why +
                        "\n  需要：游戏安装目录（含 AGE.EXE）。\n  ⇒ 用 --game-dir <path>，或按"
                        " 安装说明.md 填 <distRoot>/amayui.json");
            return false;
        }
        if (!chooseGameDir(in, why, &game_dir)) {
            if (err != nullptr) {
                *err = AppError{config_path_, "game_dir", "没有选择有效的游戏目录"};
            }
            return false;
        }
        if (!validateGameDir(game_dir, &why)) {
            if (err != nullptr) {
                *err = AppError{game_dir, "game_dir", why + "；期望：游戏安装目录（含 AGE.EXE）"};
            }
            report(err != nullptr ? *err : AppError{game_dir, "game_dir", why});
            return false;
        }
        game_dir_picked = true;
    }

    // ---- C2：插件状态 = 配置里的两张表；成功切换立即写回并同步这里 / `stored_` ----
    std::vector<AppPluginEntry> plugins = in.plugins;
    AppPluginState plugin_state{in.config.plugins_disabled, in.config.plugins_user_enabled};
    std::error_code plugin_dir_ec;
    const bool user_plugin_dir_exists =
        fs::is_directory(hostPathFromUtf8(joinHostPath(in.dist_root, "plugins")), plugin_dir_ec) &&
        !plugin_dir_ec;

    // 插件循环（串行问答；每个插件一个原生框）。n == 0 ⇒ 单按钮"没有可管理的插件"。
    const auto run_plugin_manager = [&]() {
        if (plugins.empty()) {
            showAppDialog(buildNoPluginDialog(in.plugins_note, user_plugin_dir_exists));
            return;
        }
        std::size_t index = 0;
        std::size_t saved_index = static_cast<std::size_t>(-1);
        std::string saved_note;
        for (;;) {
            const std::string note = (saved_index == index) ? saved_note : std::string();
            const int button = showAppDialog(buildPluginDialog(plugins, index, note));
            if (button == kDialogPrimary) {
                const bool want = !plugins[index].enabled;
                AppPluginState next_state = plugin_state;
                if (!setPluginEnabled(plugins[index], want, &next_state)) {
                    showAppDialog(acknowledgeDialog(
                        AppDialogKind::Error,
                        "无法切换插件开关：id 形状非法（不会写入 amayui.json）：" +
                            plugins[index].id));
                    saved_index = static_cast<std::size_t>(-1);
                    continue;
                }
                // ★ 立即原子写：基座 = `stored_`（不是 `next` 的旧快照），成功才前进内存态。
                AppConfig next = stored_;
                next.plugins_disabled = next_state.disabled;
                next.plugins_user_enabled = next_state.user_enabled;
                AppError werr;
                if (!writeAppConfig(config_path_, next, &werr)) {
                    // ⛔ 不改 stored_ / state / entry；⛔ 不 exit（插件开关写不进去只该少一个偏好）。
                    showAppDialog(acknowledgeDialog(
                        AppDialogKind::Error,
                        "无法写入配置文件：" + config_path_ + "\n  - " +
                            (werr.message.empty() ? std::string("未知原因") : werr.message) +
                            "\n⇒ 插件开关没有保存：本次启动仍按原来的状态。\n"
                            "发行包放在只读介质上时，请把整个目录复制到可写位置。"));
                    saved_index = static_cast<std::size_t>(-1);
                    continue;  // 重画旧状态
                }
                stored_ = next;
                config_found_ = true;
                plugin_state = next_state;
                plugins[index].enabled = want;
                saved_index = index;
                saved_note = want ? "已保存到 amayui.json：本次启动即生效。"
                                  : (plugins[index].source == AppPluginSource::User
                                         ? "已保存到 amayui.json：本次启动不装载它。"
                                         : "已保存到 amayui.json：本次启动即生效。");
                continue;  // 留在同一项：切换必须可见
            }
            if (button == kDialogSecondary) {
                index = nextPluginIndex(index, plugins.size());
                saved_index = static_cast<std::size_t>(-1);
                continue;
            }
            break;  // Esc / X / 弹不出来 ⇒ 回设置菜单
        }
    };

    // ---- 每次启动显示摘要框（首启 / 事后改设置都走这里）----
    if (!no_ui_) {
        for (;;) {
            const int summary = showAppDialog(buildSummaryDialog(game_dir, appdata, plugins));
            if (summary == kDialogPrimary) break;
            if (summary == kDialogSecondary) {
                // 设置二级菜单：改目录 / 插件管理 / 返回。
                for (;;) {
                    const int settings = showAppDialog(buildSettingsMenuDialog(game_dir, plugins));
                    if (settings == kDialogPrimary) {
                        std::string picked;
                        if (!chooseGameDir(in, "修改游戏目录", &picked)) {
                            if (err != nullptr) {
                                *err = AppError{config_path_, "game_dir", "没有选择有效的游戏目录"};
                            }
                            return false;
                        }
                        if (!validateGameDir(picked, &why)) {
                            if (err != nullptr) {
                                *err = AppError{picked, "game_dir",
                                                why + "；期望：游戏安装目录（含 AGE.EXE）"};
                            }
                            report(err != nullptr ? *err : AppError{picked, "game_dir", why});
                            return false;
                        }
                        game_dir = picked;
                        game_dir_picked = true;
                        break;  // 目录改完回摘要（让玩家看到新的游戏目录）
                    }
                    if (settings == kDialogSecondary) {
                        run_plugin_manager();
                        continue;  // 插件管理结束 ⇒ 回设置菜单（可能还要改目录 / 再复查）
                    }
                    break;  // 返回 / Esc / X
                }
                continue;  // 回摘要
            }
            // 退出（含 message box 弹不出来）：玩家主动取消 ⇒ exit 2（与"取消选择"同档）。
            if (err != nullptr) *err = AppError{config_path_, "", "用户取消了启动"};
            printStderr("emulator-lift-gui: 用户取消了启动 ⇒ exit 2");
            return false;
        }
    }

    // ---- 写回：只在 **首次 / 值真的变了** 时写；只读介质上"未改"绝不碰文件 ----
    //   `--no-ui` 一律不写（CI / 脚本；⛔ 不往构建树 / 发行根写环境件）。
    if (!no_ui_) {
        AppConfig next = stored_;
        bool changed = !config_found_;
        // ⛔ CLI/env 的覆盖**不写进文件**（那不是"用户的配置"，只是这一趟的参数）。
        const bool write_game_dir = game_dir_picked || !in.game_dir_from_override;
        if (write_game_dir) {
            if (!next.has_game_dir || next.game_dir != game_dir) changed = true;
            next.has_game_dir = true;
            next.game_dir = game_dir;
        }
        // ---- appdata：配置里的路径不可用 / 缺键 ⇒ 把**生效的 fallback** 写回 ----
        //   ★ 在 distRoot 之下时写**相对**路径（`AppData`），整棵发行目录搬走后存档不分裂；
        //     distRoot 之外（玩家自选目录）才写绝对路径。⛔ 不写 CLI `--appdata`。
        const std::string configured_appdata =
            (in.config.appdata_mode == AppDataMode::Custom && in.config.has_appdata_path)
                ? resolveAgainstDistRoot(in.dist_root, in.config.appdata_path)
                : std::string();
        const bool appdata_matches_config =
            !configured_appdata.empty() &&
            lexicalHostPath(configured_appdata) == lexicalHostPath(appdata);
        if (!in.appdata_from_override && !appdata_matches_config) {
            next.appdata_mode = AppDataMode::Custom;
            next.has_appdata_path = true;
            next.appdata_path = relativeToDistRootIfInside(in.dist_root, appdata);
            changed = true;
        }
        // ---- 首启 / 部分配置：补上发行布局的文档缺省（与 `release/amayui.json` 一致）----
        //   ★ 关键是 `exe`：缺了它 GUI 会回落到 cwd 相对的开发候选 ⇒ 玩家机必然 exit 2。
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
        if (game_dir_picked && config_found_) changed = true;
        if (changed) {
            AppError werr;
            if (!writeAppConfig(config_path_, next, &werr)) {
                if (err != nullptr) *err = werr;
                report(werr);
                return false;
            }
            stored_ = next;
        }
    }

    if (out != nullptr) {
        out->game_dir = game_dir;
        out->appdata_dir = appdata;
        // ★ 最后一步才把界面里累积的状态交回：早退路径不会留下半截状态。
        out->plugins_disabled = plugin_state.disabled;
        out->plugins_user_enabled = plugin_state.user_enabled;
    }
    return true;
}

}  // namespace lift::aot
