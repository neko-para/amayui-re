// emulator-lift · GUI target 的**非交互**预检（CTest `gui-config-preflight`，pure 档）
//
// 判据（红了意味着什么）—— 全部在 GPU bring-up 之前，不需要 GPU / 游戏资产：
//   ① `--no-ui --config <temp:{"schema":99}>` ⇒ exit 2，stderr 点名文件 + `schema`。
//   ② `--no-ui --config <temp:{}>` ⇒ exit 2，stderr 含 `game_dir` / `AGE.EXE`，且**不出现**
//      "没有可用的 GPU"（证明拒绝点在 GPU 之前，而不是先跑到 GPU 才报配置）。
//   ③ `--no-ui --font-face <temp>/nope.ttf`（game_dir 有效）⇒ exit 2，stderr 含该路径。
//   ④ `--no-ui --bogus` ⇒ exit 2 + `未知参数：--bogus`（GUI 没有另抄一份解析器）。
//   ⑤ 有效 game_dir + `--no-ui --present headless --exe <不存在>` ⇒ **不因配置红**（exit 2 且
//      stderr 不含配置文件 / 游戏目录 / 主字体错误）；`--no-ui` 下**不写** `amayui.json`。
//   ⑥ C2 `plugin-ui-model`（纯段）：新窗口模型的启停计划（随包 / 用户不串表、坏 id 被拒、
//      写失败前不提交状态）+ 计数行。★ 旧的原生 message box spec 已删 —— 窗口是单一 ImGui 窗口，
//      CTest 里 ⛔ 不开真窗口（`config_window.cpp` 不编进本用例）。
//   ⑦ 写回决策（纯段）：首启写发行布局缺省；未改不写；CLI/env 覆盖不写进文件；玩家选过的目录
//      强制落盘；appdata 在 distRoot 之下写相对、之外写绝对。
//   ⑧ C2 子进程：坏 index ⇒ exit 2（点名 index.json / schema，且在 ensureAppData 之前）；
//      合法 index 缺入口 ⇒ exit 2 点名路径；index/manifest 都不在 ⇒ 不因插件红；
//      `--no-ui` 前后 `amayui.json` 全文一致（一个字节都不写）。
// ★ 子进程 = **复制到临时目录的 GUI exe**（distRoot = temp ⇒ appdata 缺省落在 temp、
//   ⛔ 不往 `out/` 写 `amayui.json` / AppData）；cwd 也钉在 temp。
// ★ win32：复制 exe 时必须**连宿主运行时 DLL 一起**复制（见 `copyHostRuntimeDlls`），否则子进程
//   `0xC0000135 STATUS_DLL_NOT_FOUND`（原地跑 / 只加 PATH 也救不了）。
// ★ 环境 `SDL_VIDEODRIVER=dummy`（CTest 属性）：case ⑤ 在没有 GPU 的机器上也能确定地走到
//   JSON 之后、GPU 之前；有 GPU 的机器同样被 dummy 挡在 GPU 拒绝（判据只关心"不是配置错"）。
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "aot/app_config.h"
#include "aot/app_paths.h"
#include "aot/app_plugin.h"
#include "check.h"
#include "support/subprocess.h"
#include "ui/config_window.h"

namespace {

namespace fs = std::filesystem;

lift_test::ChildOptions childOptions(const fs::path& cwd) {
    lift_test::ChildOptions opts;
    opts.cwd = cwd;
    opts.timeout = std::chrono::milliseconds(30000);
    return opts;
}

// ★ 清掉**父进程继承**的覆盖：开发机上常设 `AMAYUI_GAME_DIR` / `AMAYUI_INSTALL` / `LIFT_AGE_EXE`，
//   它们会绕过本用例的"缺 game_dir" / "显式 font-face" 判据（本机绿、带 env 红）。
//   空串 = "未设"（产品的 `envOr` 也把空当未设）。
void clearInheritedOverrides() {
#ifdef _WIN32
    _putenv_s("AMAYUI_GAME_DIR", "");
    _putenv_s("AMAYUI_INSTALL", "");
    _putenv_s("LIFT_AGE_EXE", "");
    _putenv_s("AMAYUI_AGE_EXE", "");
#else
    (void)unsetenv("AMAYUI_GAME_DIR");
    (void)unsetenv("AMAYUI_INSTALL");
    (void)unsetenv("LIFT_AGE_EXE");
    (void)unsetenv("AMAYUI_AGE_EXE");
#endif
}

void writeText(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string readText(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// ★ win32 夹具：GUI exe 从 `out/` 复制到 temp 后，宿主运行时 DLL（`SDL3.dll` / `freetype.dll` …）
//   仍留在 `out/` ⇒ 子进程 `0xC0000135 STATUS_DLL_NOT_FOUND`。把 exe 同目录的 `*.dll` 一并复制进
//   temp root（`_WIN32` 以外没有 DLL ⇒ 自然 no-op：mac 是 `.dylib` + rpath，复制 exe 不需要它）。
void copyHostRuntimeDlls(const fs::path& exe_src, const fs::path& dest) {
#ifdef _WIN32
    std::error_code ec;
    fs::directory_iterator it(exe_src.parent_path(), ec);
    if (ec) return;  // 复制失败会让下面的子进程用例红（⛔ 不静默降级断言）
    for (const fs::directory_entry& de : it) {
        std::error_code file_ec;
        if (!de.is_regular_file(file_ec) || file_ec) continue;
        if (de.path().extension() != ".dll") continue;
        fs::copy_file(de.path(), dest / de.path().filename(),
                      fs::copy_options::overwrite_existing, file_ec);
    }
#else
    (void)exe_src;
    (void)dest;
#endif
}

// C2 的子进程用例各自要一棵干净的 distRoot（复制 GUI exe 进去；⛔ 不往 `out/` 写环境件）。
fs::path makeDistRoot(const fs::path& exe_src, const std::string& tag) {
    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec) /
                          ("lift-gui-plugin-" + tag + "-" +
                           std::to_string(lift_test::processId()));
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const fs::path exe = root / "emulator-lift-gui";
    fs::copy_file(exe_src, exe, fs::copy_options::overwrite_existing, ec);
    fs::permissions(exe, fs::status(exe_src, ec).permissions(), ec);
    copyHostRuntimeDlls(exe_src, root);
    return root;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace lift_test;

    if (argc < 2) {
        LIFT_SKIP("需要 CTest 传 <emulator-lift-gui>（见 CMakeLists 的 gui-config-preflight）");
    }
    clearInheritedOverrides();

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


    const fs::path exe_src = fs::path(argv[1]);
    LIFT_CHECK(fs::exists(exe_src));

    std::error_code ec;
    const fs::path root = fs::temp_directory_path(ec) / ("lift-gui-config-" + std::to_string(processId()));
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    LIFT_CHECK(!ec);

    // 复制 exe ⇒ distRoot = temp（而不是 `out/`）；cwd 也钉在 temp。
    const fs::path exe = root / "emulator-lift-gui";
    fs::copy_file(exe_src, exe, fs::copy_options::overwrite_existing, ec);
    LIFT_CHECK(!ec);
    fs::permissions(exe, fs::status(exe_src, ec).permissions(), ec);
    LIFT_CHECK(!ec);
    copyHostRuntimeDlls(exe_src, root);

    // 一个"含 AGE.EXE 的目录"（内容为空即可：判据只看文件在场）。
    const fs::path game = root / "game";
    fs::create_directories(game, ec);
    LIFT_CHECK(!ec);
    writeText(game / "AGE.EXE", "");

    const fs::path schema99 = root / "schema99.json";
    writeText(schema99, R"({"schema":99})");
    const fs::path empty = root / "empty.json";
    writeText(empty, "{}");
    // ★ 走**产品序列化器**写 `game_dir`：手拼 JSON 在 win32 上会被路径里的 `\` 变成非法转义
    //   （`C:\Users\...` 里的 `\U`），子进程就停在"配置文件无效"、到不了 font 判据（F9 暴露）。
    const fs::path valid = root / "valid.json";
    {
        lift::aot::AppConfig valid_cfg;
        valid_cfg.has_game_dir = true;
        valid_cfg.game_dir = pathToUtf8(game);
        std::string valid_text;
        LIFT_CHECK(lift::aot::serializeAppConfigJsonText(valid_cfg, &valid_text));
        writeText(valid, valid_text);
    }
    const fs::path missing_font = root / "nope.ttf";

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

    // ---- ① 坏 schema ⇒ exit 2 + 点名 schema ----
    g_current_case = "schema-mismatch";
    {
        const ChildResult r =
            runChild(exe, {"--no-ui", "--config", pathToUtf8(schema99)}, childOptions(root));
        LIFT_CHECK(r.started);
        LIFT_CHECK(!r.timed_out);
        LIFT_CHECK_EQ_U32(r.exit_code, 2u);
        LIFT_CHECK(r.err.find("schema") != std::string::npos);
        LIFT_CHECK(r.err.find("schema99.json") != std::string::npos);
    }

    // ---- ② 缺 game_dir ⇒ exit 2 + game_dir / AGE.EXE，且**不**到 GPU ----
    g_current_case = "missing-game-dir-before-gpu";
    {
        const ChildResult r = runChild(exe, {"--no-ui", "--config", pathToUtf8(empty)}, childOptions(root));
        LIFT_CHECK(r.started);
        LIFT_CHECK(!r.timed_out);
        LIFT_CHECK_EQ_U32(r.exit_code, 2u);
        LIFT_CHECK(r.err.find("game_dir") != std::string::npos);
        LIFT_CHECK(r.err.find("AGE.EXE") != std::string::npos);
        // 证明拒绝点在 GPU bring-up 之前（否则这条会在没有 GPU 的机器上变成"GPU 拒绝"）。
        LIFT_CHECK(r.err.find("没有可用的 GPU") == std::string::npos);
        LIFT_CHECK(r.err.find("GPU 光栅化后端") == std::string::npos);
    }

    // ---- ③ 显式 --font-face 不存在 ⇒ exit 2 + 路径 ----
    g_current_case = "explicit-font-missing";
    {
        const ChildResult r = runChild(
            exe, {"--no-ui", "--config", pathToUtf8(valid), "--font-face", pathToUtf8(missing_font)},
            childOptions(root));
        LIFT_CHECK(r.started);
        LIFT_CHECK(!r.timed_out);
        LIFT_CHECK_EQ_U32(r.exit_code, 2u);
        LIFT_CHECK(r.err.find("--font-face") != std::string::npos);
        LIFT_CHECK(r.err.find(pathToUtf8(missing_font)) != std::string::npos);
        // ★ 入口真的跑过：载入成功时 GUI 必须打一行 `gui: config=<path>`（非交互分支的唯一 stdout 面）。
        LIFT_CHECK(r.out.find("gui: config=") != std::string::npos);
        LIFT_CHECK(r.out.find(pathToUtf8(valid)) != std::string::npos);
    }

    // ---- ④ 未知参数仍走同一份 core ----
    g_current_case = "unknown-arg-core";
    {
        const ChildResult r = runChild(exe, {"--no-ui", "--bogus"}, childOptions(root));
        LIFT_CHECK(r.started);
        LIFT_CHECK(!r.timed_out);
        LIFT_CHECK_EQ_U32(r.exit_code, 2u);
        LIFT_CHECK(r.err.find("未知参数：--bogus") != std::string::npos);
    }

    // ---- ⑤ 有效 game_dir ⇒ 不因配置红；--no-ui 不写 amayui.json ----
    g_current_case = "valid-game-dir-not-config-red";
    {
        // `--exe` 指向不存在的文件：无论 GPU 在不在，都会在配置检查之后、执行源定位处 exit 2。
        const ChildResult r = runChild(
            exe,
            {"--no-ui", "--present", "headless", "--game-dir", pathToUtf8(game), "--exe",
             pathToUtf8(root / "does-not-exist.exe")},
            childOptions(root));
        LIFT_CHECK(r.started);
        LIFT_CHECK(!r.timed_out);
        LIFT_CHECK_EQ_U32(r.exit_code, 2u);
        LIFT_CHECK(r.err.find("配置文件无效") == std::string::npos);
        LIFT_CHECK(r.err.find("游戏目录不可用") == std::string::npos);
        LIFT_CHECK(r.err.find("找不到可用的主字体") == std::string::npos);
        // appdata 缺省真的落到了 `<distRoot>/AppData`（而不是碰 out/）。
        LIFT_CHECK(fs::is_directory(root / "AppData", ec));
        // `--no-ui` 一律不写配置（环境件不许落进构建树 / 发行根）。
        LIFT_CHECK(!fs::exists(root / "amayui.json", ec));
    }

    // ---- C2：启动界面插件段的**子进程失败面 / 不写**（交互框本身没有 CTest 缝）--------------
    //   ① 坏 index ⇒ `--no-ui` exit 2 + 点名 index.json / schema，且不建 AppData（在 ensureAppData 前）
    //   ② 合法 index 但缺入口 ⇒ exit 2 + 点名路径
    //   ③ index/manifest 都不在（开发构建）⇒ 不因插件红，继续走到 --exe 缺失
    //   ④ `--no-ui` 一个字节都不写 `amayui.json`
    const std::string kEmptySha =
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";  // 空文件
    const auto writeValidPluginIndex = [&](const fs::path& r) {
        std::error_code fixture_ec;
        fs::create_directories(r / "resources" / "plugins", fixture_ec);
        writeText(r / "resources" / "manifest.json", "{}\n");
        writeText(r / "resources" / "plugins" / "index.json",
                  std::string(R"({"schema":1,"plugins":[{"id":"field-point-visible",)") +
                      R"("name":"FIELD points","entry":"resources/plugins/field-point-visible.ts",)" +
                      R"("sha256":")" + kEmptySha + R"("}]})");
    };

    g_current_case = "plugin-list-fatal-before-ui";
    {
        const fs::path r = makeDistRoot(exe_src, "fatal");
        LIFT_CHECK(fs::is_regular_file(r / "emulator-lift-gui", ec));
        fs::create_directories(r / "resources" / "plugins", ec);
        LIFT_CHECK(!ec);
        writeText(r / "resources" / "manifest.json", "{}\n");
        writeText(r / "resources" / "plugins" / "index.json", R"({"schema":2})");
        const ChildResult child = runChild(r / "emulator-lift-gui", {"--no-ui"}, childOptions(r));
        LIFT_CHECK(child.started);
        LIFT_CHECK(!child.timed_out);
        LIFT_CHECK_EQ_U32(child.exit_code, 2u);
        LIFT_CHECK(child.err.find("index.json") != std::string::npos);
        LIFT_CHECK(child.err.find("schema") != std::string::npos);
        // 致命错误在 `ensureAppData` 之前 ⇒ 连 AppData 目录都不建。
        LIFT_CHECK(!fs::exists(r / "AppData", ec));
        fs::remove_all(r, ec);
    }

    g_current_case = "plugin-list-missing-entry";
    {
        const fs::path r = makeDistRoot(exe_src, "missing-entry");
        LIFT_CHECK(fs::is_regular_file(r / "emulator-lift-gui", ec));
        writeValidPluginIndex(r);  // index 合法，但入口文件不写 ⇒ resolve 失败
        const ChildResult child = runChild(r / "emulator-lift-gui", {"--no-ui"}, childOptions(r));
        LIFT_CHECK(child.started);
        LIFT_CHECK(!child.timed_out);
        LIFT_CHECK_EQ_U32(child.exit_code, 2u);
        LIFT_CHECK(child.err.find("field-point-visible.ts") != std::string::npos);
        fs::remove_all(r, ec);
    }

    g_current_case = "plugin-list-absent-dev";
    {
        const fs::path r = makeDistRoot(exe_src, "absent-dev");
        LIFT_CHECK(fs::is_regular_file(r / "emulator-lift-gui", ec));
        fs::create_directories(r / "game", ec);
        writeText(r / "game" / "AGE.EXE", "");
        const ChildResult child = runChild(
            r / "emulator-lift-gui",
            {"--no-ui", "--present", "headless", "--game-dir", pathToUtf8(r / "game"), "--exe",
             pathToUtf8(r / "does-not-exist.exe")},
            childOptions(r));
        LIFT_CHECK(child.started);
        LIFT_CHECK(!child.timed_out);
        LIFT_CHECK_EQ_U32(child.exit_code, 2u);
        // 开发构建不因插件红：没有"插件清单不可用"这条致命错误（继续走到后面的启动失败面）。
        LIFT_CHECK(child.err.find("插件清单不可用") == std::string::npos);
        LIFT_CHECK(child.err.find("没有发行插件清单（开发构建）") != std::string::npos);
        fs::remove_all(r, ec);
    }

    g_current_case = "plugins-no-ui-no-write";
    {
        const fs::path r = makeDistRoot(exe_src, "no-write");
        LIFT_CHECK(fs::is_regular_file(r / "emulator-lift-gui", ec));
        writeValidPluginIndex(r);
        writeText(r / "resources" / "plugins" / "field-point-visible.ts", "");
        fs::create_directories(r / "game", ec);
        writeText(r / "game" / "AGE.EXE", "");
        writeText(r / "amayui.json", R"({"schema":1,"plugins":{"disabled":["x"]}})");
        const std::string before = readText(r / "amayui.json");
        const ChildResult child = runChild(
            r / "emulator-lift-gui",
            {"--no-ui", "--game-dir", pathToUtf8(r / "game"), "--exe",
             pathToUtf8(r / "does-not-exist.exe")},
            childOptions(r));
        LIFT_CHECK(child.started);
        LIFT_CHECK(!child.timed_out);
        LIFT_CHECK_EQ_U32(child.exit_code, 2u);
        const std::string after = readText(r / "amayui.json");
        LIFT_CHECK(before == after);
        LIFT_CHECK(after.find("\"plugins\"") != std::string::npos);
        fs::remove_all(r, ec);
    }

    fs::remove_all(root, ec);
    return lift_test::finish("gui-config-preflight");
}
