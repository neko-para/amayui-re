// emulator-lift · GUI 配置界面（v2：一个 Dear ImGui 窗口 + 启动 / 设置两个 tab）
//
// ★ 流程（全部在 `runApp` 的 guest init 之前）：
//   ① 载入/严格校验 `<distRoot>/amayui.json`（或 `--config <path>`）；坏 ⇒ 错误窗口 + exit 2。
//   ② appdata 缺省：`<distRoot>/AppData`（缺目录就建；建不了 ⇒ 错误窗口 + exit 2）。custom 路径不可用 ⇒ 回落。
//   ③ game_dir 缺失/无效 ⇒ **同一个窗口**里给「选择目录…」（系统目录选择器）；取消不退出窗口。
//   ④ 单一窗口：「启动」tab = 游戏目录 / AppData / 插件计数 + [开始游戏] [退出]；
//      「设置」tab = 目录（显示 + 修改…）/ AppData（只读）/ 插件列表（随包·用户 + 启用复选框）。
//      插件每次切换**立即**原子写 `amayui.json`（成功才前进内存态；失败只在窗口内报错，不退出）。
//   ⑤ 关闭窗口 = 取消启动（exit 2，与旧语义一致）；「开始游戏」= 写回配置并继续启动。
//   `--no-ui`：跳过 ③④⑤ 的界面部分，只做 appdata 缺省 + 校验，错误只打 stderr（逐字节同旧行为）。
// ★ 窗口由 `ui/config_window.cpp` 建 / 销毁，返回时一定已关闭 ⇒ 在 `SdlWindow` / `AotHost` 之前。
#include "ui/config_ui.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

#include <SDL3/SDL.h>
#include <SDL3/SDL_dialog.h>

#include "aot/app_paths.h"
#include "aot/app_plugin.h"

namespace lift::aot {

// 异步目录选择器的共享状态：SDL3 的 dialog 回调可能在**另一个线程**调用 ⇒ 完成 / 错误用
// `std::atomic`，路径用 `std::mutex`。★ 生命周期：`userdata` 是一个**堆上的
// `shared_ptr<GuiFolderPickState>` holder**；回调拿到它、读完 / 写完后释放 holder。
// 主线程超时返回时 holder 里的引用仍让 state 活着，晚到的回调安全；主线程**从不** delete holder。
struct GuiFolderPickState {
    std::atomic<bool> done{false};
    std::atomic<bool> error{false};
    std::mutex mutex;
    std::string path;
};

namespace {

namespace fs = std::filesystem;

void printStderr(const std::string& text) {
    std::fprintf(stderr, "%s\n", text.c_str());
    std::fflush(stderr);
}

void SDLCALL onFolderPicked(void* userdata, const char* const* filelist, int /*filter*/) {
    // holder 在回调返回时析构；主线程可能已超时返回（state 由 holder 里的 shared_ptr 保活）。
    const std::unique_ptr<std::shared_ptr<GuiFolderPickState>> holder(
        static_cast<std::shared_ptr<GuiFolderPickState>*>(userdata));
    if (!holder || !*holder) return;
    GuiFolderPickState& state = **holder;
    if (filelist == nullptr) {
        state.error.store(true, std::memory_order_release);
    } else if (filelist[0] != nullptr) {
        const std::lock_guard<std::mutex> lock(state.mutex);
        state.path = filelist[0];
    }
    // release：路径先写完 / 错误先置位，再让主线程看到 done=true。
    state.done.store(true, std::memory_order_release);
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

}  // namespace

GuiConfigHooks::~GuiConfigHooks() = default;

void GuiConfigHooks::report(const AppError& err) const {
    printStderr(formatAppError(err));
}

void GuiConfigHooks::showFatalWindow(const std::string& dist_root, const std::string& font_face,
                                     const std::string& text) const {
    ConfigWindowInput in;
    in.dist_root = dist_root;
    in.font_face = font_face;
    in.fatal_error = text;
    ConfigWindowState state;
    if (!runConfigWindow(in, &state, nullptr)) {
        printStderr("emulator-lift-gui: 配置窗口不可用（只能看上一条 stderr）");
    }
}

bool GuiConfigHooks::writePluginState(const AppPluginState& state, std::string* why) {
    AppConfig next = stored_;
    next.plugins_disabled = state.disabled;
    next.plugins_user_enabled = state.user_enabled;
    AppError werr;
    if (!writeAppConfig(config_path_, next, &werr)) {
        if (why != nullptr) *why = werr.message.empty() ? "未知原因" : werr.message;
        printStderr("emulator-lift-gui: 插件开关写回失败（" + config_path_ + "）：" + werr.message);
        return false;
    }
    stored_ = next;
    config_found_ = true;
    return true;
}

bool GuiConfigHooks::commitStart(const std::string& game_dir, bool game_dir_picked,
                                 std::string* why) {
    if (active_input_ == nullptr) {
        if (why != nullptr) *why = "内部错误：写回上下文缺失";
        return false;
    }
    ConfigWritebackRequest req;
    req.stored = stored_;
    req.config_found = config_found_;
    req.dist_root = active_input_->dist_root;
    req.game_dir = game_dir;
    req.game_dir_picked = game_dir_picked;
    req.game_dir_from_override = active_input_->game_dir_from_override;
    req.appdata_dir = active_appdata_;
    req.appdata_from_override = active_input_->appdata_from_override;
    const ConfigWritebackDecision decision = planConfigWriteback(req);
    if (decision.write) {
        AppError werr;
        if (!writeAppConfig(config_path_, decision.config, &werr)) {
            if (why != nullptr) *why = werr.message.empty() ? "未知原因" : werr.message;
            printStderr("emulator-lift-gui: 配置写回失败（" + config_path_ + "）：" + werr.message);
            return false;
        }
        stored_ = decision.config;
        config_found_ = true;
    }
    return true;
}

void GuiConfigHooks::setNativeWindow(SDL_Window* window) { native_window_ = window; }

void GuiConfigHooks::beginChooseGameDir(const std::string& initial) {
    if (folder_pick_) return;  // 已经有一个选择器在等
    auto state = std::make_shared<GuiFolderPickState>();
    folder_pick_ = state;
    folder_pick_deadline_ = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    // ★ holder 故意由回调拥有 / 释放（主线程**不** delete）：超时后回调仍可能晚到。
    // ★ 传本窗口作父窗口：macOS 走 `beginSheetModalForWindow`（非阻塞 sheet，主事件循环继续跑），
    //   Windows 把文件对话框挂到本窗口上。⛔ 不传 nullptr（macOS 会走 `runModal`，冻住主循环）。
    auto* holder = new std::shared_ptr<GuiFolderPickState>(state);
    SDL_ShowOpenFolderDialog(onFolderPicked, holder, native_window_,
                             initial.empty() ? nullptr : initial.c_str(), false);
}

bool GuiConfigHooks::pollChooseGameDir(std::string* picked) {
    if (!folder_pick_) return true;  // 没有在等（调用方只在 begin 之后轮询）
    if (!folder_pick_->done.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= folder_pick_deadline_) {
            // ★ 超时：只放弃等待；**不**碰 holder（晚到的回调会安全地释放 state）。
            printStderr("emulator-lift-gui: 没有选择游戏目录（等待超时）");
            folder_pick_.reset();
            return true;
        }
        return false;
    }
    std::string path;
    {
        const std::lock_guard<std::mutex> lock(folder_pick_->mutex);
        path = folder_pick_->path;
    }
    const bool error = folder_pick_->error.load(std::memory_order_acquire);
    folder_pick_.reset();
    if (error || path.empty()) {
        printStderr("emulator-lift-gui: 没有选择游戏目录（已取消）");
        return true;
    }
    if (picked != nullptr) *picked = path;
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
            const AppError e{config_path_, "", "显式 --config 指定的配置文件不存在"};
            if (err != nullptr) *err = e;
            report(e);
            if (!no_ui_) showFatalWindow(dist_root, std::string(), formatAppError(e));
            return false;
        }
        // 默认配置不存在 = **首启**，不是错误（GUI 总是开窗口 / 首启写出来）。
        std::printf("gui: config=%s (missing)\n", config_path_.c_str());
        std::fflush(stdout);
        *config = AppConfig{};
        return true;
    }

    AppError load_err;
    if (!lift::aot::loadAppConfig(config_path_, &stored_, &load_err)) {
        if (err != nullptr) *err = load_err;
        report(load_err);
        if (!no_ui_) showFatalWindow(dist_root, std::string(), formatAppError(load_err));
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

bool GuiConfigHooks::preflight(const AppPreflightInput& in, AppPreflightResult* out, AppError* err) {
    no_ui_ = in.gui.no_ui;
    const std::string config_face = in.config.has_font_face ? in.config.font_face : std::string();

    // ★ C2：最终启停表的**无条件**初值。`--no-ui` 不弹不写，但状态照旧由 out 回传；
    //   少了这一句，"忘赋值"会变成"空表 = 随包全启用 / 用户全禁用"的静默反向。
    if (out != nullptr) {
        out->plugins_disabled = in.config.plugins_disabled;
        out->plugins_user_enabled = in.config.plugins_user_enabled;
    }

    // ---- 插件清单致命错误（C2）：**在 ensureAppData 之前**报，GUI 开错误窗口 / `--no-ui` 只 stderr ----
    //   ★ 不在 `aot_app` 里直接 exit：玩家双击发行包时 stderr 无人接收，这是最需要窗口的错误。
    if (!in.plugins_fatal.empty()) {
        const std::string text = "插件清单不可用（exit 2）：" + in.plugins_fatal;
        printStderr("emulator-lift-gui: " + text);
        if (!no_ui_) showFatalWindow(in.dist_root, config_face, text);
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
                const AppError e{in.dist_root, name,
                                 std::string("包不完整：缺兄弟目录 ") + name +
                                     "/（.app 必须与 fonts/ resources/ 一起分发）"};
                if (err != nullptr) *err = e;
                report(e);
                if (!no_ui_) showFatalWindow(in.dist_root, config_face, formatAppError(e));
                return false;
            }
        }
    }

    // ---- appdata：custom 不可用 / 缺键 ⇒ `<distRoot>/AppData`（缺目录就建，建不了 exit 2）----
    std::string appdata;
    AppError appdata_err;
    if (!ensureAppData(in, &appdata, &appdata_err)) {
        if (err != nullptr) *err = appdata_err;
        report(appdata_err);
        if (!no_ui_) showFatalWindow(in.dist_root, config_face, formatAppError(appdata_err));
        return false;
    }

    // ---- game_dir：缺失 / 无效 ⇒ 窗口里选；`--no-ui` ⇒ 只 stderr exit 2 ----
    std::string game_dir;
    std::string why;
    const bool game_dir_valid = validateGameDir(in.game_dir, &why);
    if (game_dir_valid) {
        game_dir = in.game_dir;
    } else if (no_ui_) {
        if (err != nullptr) {
            *err = AppError{config_path_, "game_dir",
                            why + "；期望：游戏安装目录（含 AGE.EXE）"};
        }
        printStderr(std::string("emulator-lift-gui: 游戏目录不可用：") + why +
                    "\n  需要：游戏安装目录（含 AGE.EXE）。\n  ⇒ 用 --game-dir <path>，或按"
                    " 安装说明.md 填 <distRoot>/amayui.json");
        return false;
    } else {
        // ★ 有效与否由窗口模型持续判定；这里只把初始值交过去（无效 ⇒ 窗口里「开始游戏」禁用）。
        game_dir = in.game_dir;
        printStderr("emulator-lift-gui: 游戏目录不可用（" + why + "）⇒ 在配置窗口里选择");
    }

    // ---- C2：插件状态 = 配置里的两张表；成功切换立即写回并同步这里 / `stored_` ----
    std::vector<AppPluginEntry> plugins = in.plugins;
    AppPluginState plugin_state{in.config.plugins_disabled, in.config.plugins_user_enabled};
    std::error_code plugin_dir_ec;
    const bool user_plugin_dir_exists =
        fs::is_directory(hostPathFromUtf8(joinHostPath(in.dist_root, "plugins")), plugin_dir_ec) &&
        !plugin_dir_ec;

    // ---- 单一窗口：启动 / 设置（全部在 guest init 之前）----
    if (!no_ui_) {
        ConfigWindowInput win_in;
        win_in.dist_root = in.dist_root;
        win_in.font_face = config_face;
        win_in.game_dir = game_dir;
        win_in.game_dir_error = game_dir_valid ? std::string() : why;
        win_in.appdata_dir = appdata;
        win_in.config_path = config_path_;
        win_in.plugins = plugins;
        win_in.plugin_state = plugin_state;
        win_in.plugins_note = in.plugins_note;
        win_in.user_plugin_dir_exists = user_plugin_dir_exists;

        ConfigWindowState win_state;
        // ★ 窗口循环期间 host 的 commitStart 要读生效的 appdata / CLI 覆盖来源。
        active_input_ = &in;
        active_appdata_ = appdata;
        const bool window_ok = runConfigWindow(win_in, &win_state, this);
        active_input_ = nullptr;
        if (!window_ok) {
            const AppError e{config_path_, "ui", "无法显示配置窗口（界面不可用）"};
            if (err != nullptr) *err = e;
            report(e);
            return false;
        }
        if (win_state.outcome != ConfigWindowOutcome::Start) {
            // 关闭窗口 / 「退出」= 取消启动（保持旧 exit 2 语义）。
            if (err != nullptr) *err = AppError{config_path_, "", "用户取消了启动"};
            printStderr("emulator-lift-gui: 用户取消了启动 ⇒ exit 2");
            return false;
        }
        // ★ 不能只信窗口里的 bool：开始前再用启动路径的**同一条**硬校验判一次。
        std::string final_why;
        if (!win_state.game_dir_valid || !validateGameDir(win_state.game_dir, &final_why)) {
            const AppError e{win_state.game_dir, "game_dir",
                             (final_why.empty() ? why : final_why) +
                                 "；期望：游戏安装目录（含 AGE.EXE）"};
            if (err != nullptr) *err = e;
            report(e);
            return false;
        }
        game_dir = win_state.game_dir;
        plugin_state = win_state.plugin_state;
    }

    // ★ 写回已经在窗口里点「开始游戏」时由 `commitStart` 做掉（失败 ⇒ 窗口内 banner、
    //   ⛔ 不 exit）；`--no-ui` 一律不写（CI / 脚本；⛔ 不往构建树 / 发行根写环境件）。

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
