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
// ★ 子进程 = **复制到临时目录的 GUI exe**（distRoot = temp ⇒ appdata 缺省落在 temp、
//   ⛔ 不往 `out/` 写 `amayui.json` / AppData）；cwd 也钉在 temp。
// ★ 环境 `SDL_VIDEODRIVER=dummy`（CTest 属性）：case ⑤ 在没有 GPU 的机器上也能确定地走到
//   JSON 之后、GPU 之前；有 GPU 的机器同样被 dummy 挡在 GPU 拒绝（判据只关心"不是配置错"）。
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "aot/app_config.h"
#include "aot/app_paths.h"
#include "check.h"
#include "support/subprocess.h"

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

    // 一个"含 AGE.EXE 的目录"（内容为空即可：判据只看文件在场）。
    const fs::path game = root / "game";
    fs::create_directories(game, ec);
    LIFT_CHECK(!ec);
    writeText(game / "AGE.EXE", "");

    const fs::path schema99 = root / "schema99.json";
    writeText(schema99, R"({"schema":99})");
    const fs::path empty = root / "empty.json";
    writeText(empty, "{}");
    const fs::path valid = root / "valid.json";
    writeText(valid, std::string(R"({"schema":1,"game_dir":")") + pathToUtf8(game) + R"("})");
    const fs::path missing_font = root / "nope.ttf";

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

    fs::remove_all(root, ec);
    return lift_test::finish("gui-config-preflight");
}
