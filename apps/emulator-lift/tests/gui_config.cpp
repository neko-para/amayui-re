// emulator-lift · GUI 配置的**纯模型**预检（CTest `gui-config-preflight`，pure 档）
//
// ★ 产品 GUI 是**产品**，不是开发工具（S1b-2，2026-12-05）：参数面只有 `--user-run` /
//   `--appdata` / `--game-dir`；配置路径**固定** `<distRoot>/amayui.json`（没有 `--config`，
//   也没有 `--no-ui`）。⇒ 本用例**不再 spawn GUI 子进程**：不需要 install tree、不需要 GPU、
//   不需要 `SDL_VIDEODRIVER=dummy`。只编 `tests/gui_config.cpp` + `lift-config`（+ 纯头模型）。
//
// 判据（红了意味着什么）：
//   ① `writeback-roundtrip`：写回模板能被 `loadAppConfig` 无错载入（含 plugins 表、
//      appdata 的"distRoot 之下写相对 / 之外写绝对"）。
//   ② `plugins-strict-schema`：`plugins` 坏元素 / 未知子键各一条硬错（键要能落到一行给人看）。
//   ③ `plugin-ui-model`（需求锚点）：窗口模型的启停计划（随包 / 用户不串表、坏 id 被拒、
//      写失败前不提交状态）+ 计数行。
//   ④ `writeback-decision`：首启写发行布局缺省；未改不写；CLI/env 覆盖不写进文件；
//      玩家选过的目录强制落盘；appdata 相对 vs 绝对。
//   ⑤ `window-model-initial`：窗口初始状态（有效目录 / 缺目录；不建窗口、不需要 GPU）。
//   ⑥ `schema-mismatch`：坏 schema 的**载入判据**（`parseAppConfigJsonText` 报 schema + 文件名）。
//   ⑦ `missing-game-dir-before-gpu`（需求锚点）：preflight 纯判定 `checkAppPreflight` 给
//      "无 game_dir" ⇒ 返回 `game_dir` 错误、点名 `game_dir` / `AGE.EXE`，且**不含 GPU 文案**
//      （拒绝点在 GPU 之前）。
//   ⑧ `explicit-font-missing`（需求锚点）：`resolveHostFontFace`（`runApp` 用的同一条）给
//      "game_dir 有效 + 显式 `--font-face` 不存在" ⇒ 返回失败、点名该路径。
//   ⑨ `valid-game-dir-not-config-red`：有效 game_dir + 发行布局字体在场 ⇒ preflight 纯判定通过、
//      字体解析成功（不因配置红）。
//
// ★ **降级说明**（写进 S1b-2 的交付报告）：原 ①–⑤ 是 GUI 子进程（真退出码 / 真 stderr 文案）；
//   删 `--config` / `--no-ui` 后产品 GUI 没有非交互入口 ⇒ 这些面改成**同一判据的纯模型**：
//   退出码映射与"窗口真的弹出来"不再由本用例见证（那是 `runApp` 的代码面，靠代码审阅）。
// ★ 插件子进程段（坏 index / 缺 entry / index 不在 / `--no-ui` 不写配置）已删：
//   `loadPluginCatalog` / `formatPluginIndexError` 的纯决策由 CTest `plugin-index` 覆盖。
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

#include "entry/app_config.h"
#include "entry/app_paths.h"
#include "entry/app_plugin.h"
#include "entry/app_preflight.h"
#include "check.h"
#include "gui/config_window.h"

namespace {

namespace fs = std::filesystem;

/** `fs::path` → UTF-8 字节（本用例不再链 `lift-test-support`，所以自带一份）。 */
std::string pathToUtf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

std::uint64_t processId() {
#if defined(_WIN32)
    return static_cast<std::uint64_t>(::_getpid());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

void writeText(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

/** 一个"含 AGE.EXE 的目录"（内容为空即可：判据只看文件在场）。 */
void makeGameDir(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    writeText(dir / "AGE.EXE", "");
}

}  // namespace

int main() {
    using namespace lift_test;

    std::error_code ec;
    const fs::path root =
        fs::temp_directory_path(ec) / ("lift-gui-config-" + std::to_string(processId()));
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    LIFT_CHECK(!ec);

    // 夹具：有效游戏目录 + 发行布局主字体（`<distRoot>/fonts/Amayui-CN_cnjp.ttf`）。
    const fs::path game = root / "game";
    makeGameDir(game);
    const fs::path fonts = root / "fonts";
    fs::create_directories(fonts, ec);
    LIFT_CHECK(!ec);
    writeText(fonts / "Amayui-CN_cnjp.ttf", "");

    // ---- pure：写回模板（首启 default）必须能被 `loadAppConfig` 无错载入 ----
    //   ★ 覆盖 P1：首启写出的 JSON 带 `exe`（否则玩家机回落到 cwd 相对候选）。
    //   ★ `bundle_dir` / `font.face` **不写**：核心缺省分别落 `<distRoot>/resources` 与
    //     `<distRoot>/fonts/Amayui-CN_cnjp.ttf`；写进配置反而把 bundle 从"清单在场才启用"
    //     变成"显式必须完整"（缺 manifest 的目录第二次启动就会 exit 2）。
    //   ★ 同时钉住 appdata 的"distRoot 之下写相对、之外写绝对"口径。
    g_current_case = "writeback-roundtrip";
    {
        lift::aot::AppConfig cfg;
        cfg.has_game_dir = true;
        cfg.game_dir = "game";
        cfg.has_exe = true;
        cfg.exe = "resources/age/AGE.EXE";
        cfg.appdata_mode = lift::aot::AppDataMode::Custom;
        cfg.has_appdata_path = true;
        cfg.appdata_path = "AppData";
        cfg.has_present = true;
        cfg.present = "window";
        cfg.has_audio = true;
        cfg.audio_mode = "sdl";
        cfg.has_sound = true;
        cfg.sound = true;
        cfg.plugins_disabled = {"field-point-visible"};
        cfg.plugins_user_enabled = {"my-plugin", "foo.bar"};

        std::string text;
        LIFT_CHECK(lift::aot::serializeAppConfigJsonText(cfg, &text));
        lift::aot::AppConfig parsed;
        lift::aot::AppError err;
        LIFT_CHECK(lift::aot::parseAppConfigJsonText(text, "roundtrip.json", &parsed, &err));
        LIFT_CHECK(err.empty());
        LIFT_CHECK(parsed.has_exe && parsed.exe == "resources/age/AGE.EXE");
        // 写回模板不写这两项 ⇒ 解析后也必须是"未给"（由核心缺省接管）。
        LIFT_CHECK(!parsed.has_bundle_dir);
        LIFT_CHECK(!parsed.has_font_face);
        LIFT_CHECK(parsed.appdata_mode == lift::aot::AppDataMode::Custom);
        LIFT_CHECK(parsed.has_appdata_path && parsed.appdata_path == "AppData");
        LIFT_CHECK(parsed.has_present && parsed.present == "window");
        LIFT_CHECK(parsed.has_audio && parsed.audio_mode == "sdl");
        LIFT_CHECK(parsed.has_sound && parsed.sound);
        // 插件开关：非空表往返；空表**不写键**（模板干净）。
        LIFT_CHECK(parsed.plugins_disabled == std::vector<std::string>{"field-point-visible"});
        LIFT_CHECK(parsed.plugins_user_enabled ==
                   std::vector<std::string>({"my-plugin", "foo.bar"}));
        {
            lift::aot::AppConfig empty;
            std::string empty_text;
            LIFT_CHECK(lift::aot::serializeAppConfigJsonText(empty, &empty_text));
            LIFT_CHECK(empty_text.find("\"plugins\"") == std::string::npos);
        }

        LIFT_CHECK(lift::aot::relativeToDistRootIfInside("/dist/root/", "/dist/root/AppData") ==
                   "AppData");
        // ⛔ 不断言当前平台的路径分隔符：期望值也走同一个 `lexicalHostPath`。
        LIFT_CHECK(lift::aot::relativeToDistRootIfInside("/dist/root", "/home/me/Saves") ==
                   lift::aot::lexicalHostPath("/home/me/Saves"));
    }

    // ---- `plugins` 严格 schema：坏元素 / 未知子键各一条硬错（键要能落到一行给人看）----
    g_current_case = "plugins-strict-schema";
    {
        const auto parse = [](const std::string& text, lift::aot::AppConfig* out,
                              lift::aot::AppError* err) {
            return lift::aot::parseAppConfigJsonText(text, "plugins.json", out, err);
        };
        lift::aot::AppConfig cfg;
        lift::aot::AppError err;
        LIFT_CHECK(!parse(R"({"schema":1,"plugins":{"disabled":["bad id"]}})", &cfg, &err));
        LIFT_CHECK(!err.empty());
        LIFT_CHECK(err.key == "plugins.disabled");
        LIFT_CHECK(err.message.find("^[A-Za-z0-9._-]{1,64}$") != std::string::npos);

        err = lift::aot::AppError{};
        LIFT_CHECK(!parse(R"({"schema":1,"plugins":{"oops":[]}})", &cfg, &err));
        LIFT_CHECK(!err.empty());
        LIFT_CHECK(err.key == "plugins.oops");

        err = lift::aot::AppError{};
        LIFT_CHECK(!parse(R"({"schema":1,"plugins":{"user_enabled":"my-plugin"}})", &cfg, &err));
        LIFT_CHECK(!err.empty());
        LIFT_CHECK(err.key == "plugins.user_enabled");

        // 合法（空表 / `_readme` 子键）⇒ 通过；重复元素去重。
        err = lift::aot::AppError{};
        LIFT_CHECK(parse(
            R"({"schema":1,"plugins":{"_readme":"说明","disabled":[],"user_enabled":["a","a"]}})",
            &cfg, &err));
        LIFT_CHECK(err.empty());
        LIFT_CHECK(cfg.plugins_disabled.empty());
        LIFT_CHECK(cfg.plugins_user_enabled == std::vector<std::string>{"a"});
    }

    // ---- pure：C2 的插件管理模型（零 SDL / 零 I/O）----------------------------------------
    //   ★ 判据：随包/用户**不串表** · 幂等 · 坏 id 被拒且 state 不变 · 同来源去重 ·
    //     窗口的启停计划（plan 只算不改；写盘成功后才 commit）· 计数行。
    g_current_case = "plugin-ui-model";
    {
        using namespace lift::aot;

        AppPluginEntry bundled;
        bundled.id = "field-point-visible";
        bundled.name = "FIELD points";
        bundled.rel_path = "resources/plugins/field-point-visible.ts";
        bundled.path = "/dist/resources/plugins/field-point-visible.ts";
        bundled.source = AppPluginSource::Bundled;
        bundled.enabled = true;

        AppPluginEntry user;
        user.id = "my-plugin";
        user.name = "my-plugin.js";
        user.rel_path = "plugins/my-plugin.js";
        user.path = "/dist/plugins/my-plugin.js";
        user.source = AppPluginSource::User;
        user.enabled = false;

        // `setPluginEnabled`：随包只改 disabled、用户只改 user_enabled（⛔ 不串表）+ 幂等。
        {
            AppPluginState state;
            LIFT_CHECK(setPluginEnabled(bundled, false, &state));
            LIFT_CHECK(state.disabled == std::vector<std::string>{"field-point-visible"});
            LIFT_CHECK(state.user_enabled.empty());
            LIFT_CHECK(setPluginEnabled(bundled, false, &state));  // 幂等
            LIFT_CHECK(state.disabled == std::vector<std::string>{"field-point-visible"});
            LIFT_CHECK(setPluginEnabled(bundled, true, &state));
            LIFT_CHECK(state.disabled.empty());

            LIFT_CHECK(setPluginEnabled(user, true, &state));
            LIFT_CHECK(state.user_enabled == std::vector<std::string>{"my-plugin"});
            LIFT_CHECK(state.disabled.empty());  // 不串表
            LIFT_CHECK(setPluginEnabled(user, true, &state));  // 幂等
            LIFT_CHECK(state.user_enabled == std::vector<std::string>{"my-plugin"});
            LIFT_CHECK(setPluginEnabled(user, false, &state));
            LIFT_CHECK(state.user_enabled.empty());
        }

        // 窗口模型：`planPluginToggle` 只算不提交；`commitPluginToggle` 是唯一提交点。
        {
            ConfigWindowState window;
            window.plugins = {bundled, user};
            window.plugin_state = AppPluginState{};

            const PluginTogglePlan disable_bundled = planPluginToggle(window, 0);
            LIFT_CHECK(disable_bundled.ok());
            LIFT_CHECK(disable_bundled.status == PluginToggleStatus::Ok);
            LIFT_CHECK(!disable_bundled.enabled);
            LIFT_CHECK(disable_bundled.next_state.disabled ==
                       std::vector<std::string>{"field-point-visible"});
            LIFT_CHECK(disable_bundled.next_state.user_enabled.empty());
            // ★ plan 不碰窗口状态 —— 写盘失败时界面不能先变成"已禁用"。
            LIFT_CHECK(window.plugin_state.disabled.empty());
            LIFT_CHECK(window.plugins[0].enabled);
            commitPluginToggle(&window, disable_bundled);
            LIFT_CHECK(!window.plugins[0].enabled);
            LIFT_CHECK(window.plugin_state.disabled ==
                       std::vector<std::string>{"field-point-visible"});

            const PluginTogglePlan enable_bundled = planPluginToggle(window, 0);
            LIFT_CHECK(enable_bundled.ok() && enable_bundled.enabled);
            commitPluginToggle(&window, enable_bundled);
            LIFT_CHECK(window.plugins[0].enabled);
            LIFT_CHECK(window.plugin_state.disabled.empty());

            const PluginTogglePlan enable_user = planPluginToggle(window, 1);
            LIFT_CHECK(enable_user.ok() && enable_user.enabled);
            LIFT_CHECK(enable_user.next_state.user_enabled ==
                       std::vector<std::string>{"my-plugin"});
            LIFT_CHECK(enable_user.next_state.disabled.empty());  // 不串表
            commitPluginToggle(&window, enable_user);
            LIFT_CHECK(window.plugins[1].enabled);
            LIFT_CHECK(window.plugin_state.user_enabled ==
                       std::vector<std::string>{"my-plugin"});

            // 越界 ⇒ OutOfRange；commit 不给越界 plan 改任何东西。
            const PluginTogglePlan out_of_range = planPluginToggle(window, 9);
            LIFT_CHECK(!out_of_range.ok());
            LIFT_CHECK(out_of_range.status == PluginToggleStatus::OutOfRange);
            commitPluginToggle(&window, out_of_range);
            LIFT_CHECK(window.plugins[1].enabled);
        }

        // 坏 id：plan 报 InvalidId；commit 不提交；窗口状态保持旧值（防写出"下次启动硬错"的配置）。
        {
            ConfigWindowState window;
            window.plugins = {bundled};
            window.plugin_state = AppPluginState{};
            AppPluginEntry bad = user;
            bad.id = "bad id";
            window.plugins.push_back(bad);
            const PluginTogglePlan plan = planPluginToggle(window, 1);
            LIFT_CHECK(!plan.ok());
            LIFT_CHECK(plan.status == PluginToggleStatus::InvalidId);
            commitPluginToggle(&window, plan);
            LIFT_CHECK(window.plugin_state.disabled.empty());
            LIFT_CHECK(window.plugin_state.user_enabled.empty());
            LIFT_CHECK(!window.plugins[1].enabled);
            bad.id = "我的插件";
            window.plugins[1] = bad;
            LIFT_CHECK(planPluginToggle(window, 1).status == PluginToggleStatus::InvalidId);
            bad.id = std::string(65, 'a');
            window.plugins[1] = bad;
            LIFT_CHECK(planPluginToggle(window, 1).status == PluginToggleStatus::InvalidId);
        }

        // `dedupePluginEntries`：**同来源内**同 id 只留第一个（保持输入顺序）；跨来源同 id 是
        // 两个对象（随包 + 用户脚本各自可启停）⇒ 各留一条，⛔ 不合并。
        AppPluginEntry first = bundled;
        first.name = "first";
        AppPluginEntry duplicate = bundled;
        duplicate.name = "duplicate";
        AppPluginEntry other = user;
        other.id = "zzz";
        AppPluginEntry user_same_id = user;  // 与随包项同 id、不同来源
        user_same_id.id = first.id;
        user_same_id.name = "user-same-id";
        const std::vector<AppPluginEntry> deduped =
            dedupePluginEntries({first, other, duplicate, user_same_id});
        LIFT_CHECK(deduped.size() == 3);
        LIFT_CHECK(deduped[0].id == "field-point-visible" && deduped[0].name == "first" &&
                   deduped[0].source == AppPluginSource::Bundled);
        LIFT_CHECK(deduped[1].id == "zzz" && deduped[1].source == AppPluginSource::User);
        LIFT_CHECK(deduped[2].id == "field-point-visible" && deduped[2].name == "user-same-id" &&
                   deduped[2].source == AppPluginSource::User);

        // `countEnabled` / `countSource` / `pluginCountsLine`：两个 tab 共用的一行计数。
        const std::vector<AppPluginEntry> entries = {bundled, user};
        LIFT_CHECK(countEnabled(entries, AppPluginSource::Bundled) == 1);
        LIFT_CHECK(countEnabled(entries, AppPluginSource::User) == 0);
        LIFT_CHECK(countSource(entries, AppPluginSource::Bundled) == 1);
        LIFT_CHECK(countSource(entries, AppPluginSource::User) == 1);
        const std::string counts = pluginCountsLine(entries);
        LIFT_CHECK(counts.find("随包 1 项（启用 1）") != std::string::npos);
        LIFT_CHECK(counts.find("用户 1 项（启用 0）") != std::string::npos);
    }

    // ---- pure：窗口的写回决策（首启 / 未改 / CLI 覆盖 / 选过目录 / appdata 相对 vs 绝对）------
    g_current_case = "writeback-decision";
    {
        using namespace lift::aot;

        ConfigWritebackRequest first_run;
        first_run.stored = AppConfig{};
        first_run.config_found = false;
        first_run.dist_root = "/dist/root/";
        first_run.game_dir = "/dist/root/game";
        first_run.appdata_dir = "/dist/root/AppData";
        const ConfigWritebackDecision written = planConfigWriteback(first_run);
        LIFT_CHECK(written.write);
        LIFT_CHECK(written.config.has_game_dir && written.config.game_dir == "/dist/root/game");
        LIFT_CHECK(written.config.appdata_mode == AppDataMode::Custom);
        LIFT_CHECK(written.config.has_appdata_path && written.config.appdata_path == "AppData");
        // ★ 首启写出的 JSON 必须带 `exe`（否则玩家机回落到 cwd 相对候选）。
        LIFT_CHECK(written.config.has_exe && written.config.exe == "resources/age/AGE.EXE");
        LIFT_CHECK(written.config.has_present && written.config.present == "window");
        LIFT_CHECK(written.config.has_audio && written.config.audio_mode == "sdl" &&
                   written.config.has_sound && written.config.sound);

        // 什么都没改（只读介质）⇒ 一个字节都不写。
        ConfigWritebackRequest unchanged;
        unchanged.stored = written.config;
        unchanged.config_found = true;
        unchanged.dist_root = first_run.dist_root;
        unchanged.game_dir = first_run.game_dir;
        unchanged.appdata_dir = first_run.appdata_dir;
        LIFT_CHECK(!planConfigWriteback(unchanged).write);

        // CLI `--game-dir` / env 覆盖：⛔ 不写进文件（那不是用户的配置）。
        ConfigWritebackRequest game_override = unchanged;
        game_override.game_dir = "/elsewhere/game";
        game_override.game_dir_from_override = true;
        const ConfigWritebackDecision game_override_decision = planConfigWriteback(game_override);
        LIFT_CHECK(!game_override_decision.write);
        LIFT_CHECK(game_override_decision.config.game_dir == first_run.game_dir);

        // 玩家在窗口里主动选过目录 ⇒ 即便值相同也强制落盘（旧口径）。
        ConfigWritebackRequest picked = unchanged;
        picked.game_dir_picked = true;
        LIFT_CHECK(planConfigWriteback(picked).write);

        // appdata 在 distRoot 之外（玩家自选目录）⇒ 写绝对路径。
        ConfigWritebackRequest outside = unchanged;
        outside.appdata_dir = "/home/me/Saves";
        const ConfigWritebackDecision outside_decision = planConfigWriteback(outside);
        LIFT_CHECK(outside_decision.write);
        LIFT_CHECK(outside_decision.config.appdata_path == lexicalHostPath("/home/me/Saves"));

        // CLI `--appdata` 覆盖：⛔ 不写 appdata（其它项不动 ⇒ 整次不写）。
        ConfigWritebackRequest appdata_override = unchanged;
        appdata_override.appdata_dir = "/tmp/other";
        appdata_override.appdata_from_override = true;
        const ConfigWritebackDecision appdata_override_decision =
            planConfigWriteback(appdata_override);
        LIFT_CHECK(!appdata_override_decision.write);
        LIFT_CHECK(appdata_override_decision.config.appdata_path == "AppData");
    }

    // ---- pure：窗口初始状态（有效目录 / 缺目录；不建窗口、不需要 GPU）------------------------
    g_current_case = "window-model-initial";
    {
        using namespace lift::aot;
        ConfigWindowInput good;
        good.game_dir = pathToUtf8(game);
        const ConfigWindowState valid_state = initialConfigWindowState(good);
        LIFT_CHECK(valid_state.game_dir_valid);
        LIFT_CHECK(valid_state.banner_error.empty());
        LIFT_CHECK(valid_state.outcome == ConfigWindowOutcome::Quit);
        LIFT_CHECK(valid_state.game_dir == good.game_dir);

        ConfigWindowInput missing;
        missing.game_dir = pathToUtf8(root / "does-not-exist");
        const ConfigWindowState missing_state = initialConfigWindowState(missing);
        LIFT_CHECK(!missing_state.game_dir_valid);
        LIFT_CHECK(!missing_state.banner_error.empty());
        LIFT_CHECK(missing_state.banner_error.find("AGE.EXE") != std::string::npos);
    }

    // ---- ① 坏 schema 的载入判据（原 `--no-ui --config schema99.json` 子进程段的纯模型）----
    g_current_case = "schema-mismatch";
    {
        lift::aot::AppConfig cfg;
        lift::aot::AppError err;
        LIFT_CHECK(!lift::aot::parseAppConfigJsonText(R"({"schema":99})", "schema99.json", &cfg,
                                                      &err));
        LIFT_CHECK(!err.empty());
        LIFT_CHECK(err.key == "schema");
        LIFT_CHECK(err.file == "schema99.json");
        const std::string text = lift::aot::formatAppError(err);
        LIFT_CHECK(text.find("schema") != std::string::npos);
        LIFT_CHECK(text.find("schema99.json") != std::string::npos);
    }

    // ---- ② 缺 game_dir ⇒ preflight 纯判定返回 `game_dir` 错误（拒绝点在 GPU 之前）----
    //   ★ 原子进程段断言"exit 2 + stderr 不含 GPU 文案"；产品 GUI 现在**没有**非交互入口
    //     （删 `--no-ui`）⇒ 见证改成 `checkAppPreflight` 的同一条判据：它只读路径 / 文件，
    //     连 GPU 的名字都不认识 ⇒ "不含 GPU 文案"是结构性的。
    g_current_case = "missing-game-dir-before-gpu";
    {
        using namespace lift::aot;
        AppPreflightInput in;
        in.dist_root = pathToUtf8(root);
        in.game_dir = std::string();  // 无 game_dir
        in.config = AppConfig{};
        const AppPreflightCheck check = checkAppPreflight(in);
        LIFT_CHECK(!check.ok());
        LIFT_CHECK(check.key == "game_dir");
        LIFT_CHECK(check.error.key == "game_dir");
        LIFT_CHECK(check.error.message.find("game_dir") != std::string::npos);
        LIFT_CHECK(check.error.message.find("AGE.EXE") != std::string::npos);
        // 证明这条判据不可能是"GPU 拒绝"：纯模型里没有 GPU 文案（也没有 GPU 依赖）。
        LIFT_CHECK(check.error.message.find("GPU") == std::string::npos);
        LIFT_CHECK(check.error.message.find("光栅") == std::string::npos);

        // 同一判据对"目录在、但里面没有 AGE.EXE"也报 game_dir。
        const fs::path no_exe = root / "no-exe";
        fs::create_directories(no_exe, ec);
        LIFT_CHECK(!ec);
        in.game_dir = pathToUtf8(no_exe);
        const AppPreflightCheck check_no_exe = checkAppPreflight(in);
        LIFT_CHECK(!check_no_exe.ok());
        LIFT_CHECK(check_no_exe.key == "game_dir");
        LIFT_CHECK(check_no_exe.error.message.find("AGE.EXE") != std::string::npos);
    }

    // ---- ③ 显式字体路径不存在 ⇒ 主字体解析失败并点名该路径 ----
    //   ★ 与 `runApp` 的字体校验是**同一条** `resolveHostFontFace`（`aot/app_paths.h`）。
    //   ★ 两条显式入口都判：`--font-face`（CLI 仍有；GUI 已删）与 config `font.face`
    //     （产品 GUI 可达的那条，相对 distRoot）。
    g_current_case = "explicit-font-missing";
    {
        using namespace lift::aot;
        // 夹具前提：game_dir 有效（这个用例判的是字体，不是目录）。
        std::string game_why;
        LIFT_CHECK(validateGameDir(pathToUtf8(game), &game_why));

        const std::string missing_font = pathToUtf8(root / "nope.ttf");
        std::vector<std::string> tried;
        std::string why;
        const std::string resolved =
            resolveHostFontFace(missing_font, std::string(), pathToUtf8(root), std::string(),
                                &tried, &why);
        LIFT_CHECK(resolved.empty());
        LIFT_CHECK(why.find("--font-face") != std::string::npos);
        LIFT_CHECK(why.find(missing_font) != std::string::npos);
        LIFT_CHECK(why.find("GPU") == std::string::npos);

        // 产品 GUI 可达的那条：config `font.face`（相对 distRoot）指向不存在的文件。
        std::vector<std::string> tried_cfg;
        std::string why_cfg;
        const std::string resolved_cfg =
            resolveHostFontFace(std::string(), "fonts/missing-face.ttf", pathToUtf8(root),
                                std::string(), &tried_cfg, &why_cfg);
        LIFT_CHECK(resolved_cfg.empty());
        LIFT_CHECK(why_cfg.find("font.face") != std::string::npos);
        LIFT_CHECK(why_cfg.find("missing-face.ttf") != std::string::npos);
        LIFT_CHECK(why_cfg.find("GPU") == std::string::npos);
    }

    // ---- ④ 有效 game_dir + 发行布局字体在场 ⇒ 不因配置红 ----
    g_current_case = "valid-game-dir-not-config-red";
    {
        using namespace lift::aot;
        AppPreflightInput in;
        in.dist_root = pathToUtf8(root);
        in.game_dir = pathToUtf8(game);
        in.config = AppConfig{};
        const AppPreflightCheck check = checkAppPreflight(in);
        LIFT_CHECK(check.ok());
        LIFT_CHECK(check.error.empty());

        // 同一解析器：缺省按 `<distRoot>/fonts/Amayui-CN_cnjp.ttf` 找到主字体。
        std::vector<std::string> tried;
        std::string why;
        const std::string font =
            resolveHostFontFace(std::string(), std::string(), pathToUtf8(root), std::string(),
                                &tried, &why);
        LIFT_CHECK(!font.empty());
        LIFT_CHECK(font.find("Amayui-CN_cnjp.ttf") != std::string::npos);
        LIFT_CHECK(why.empty());
    }

    fs::remove_all(root, ec);
    return lift_test::finish("gui-config-preflight");
}
