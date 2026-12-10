// emulator-lift · CLI 的 `--cli-config`（启动参数预置）——**纯**解析 / 展开（CTest `cli-config`，pure 档）
//
// 判据（红了意味着什么）：preset 的形状 / 展开顺序错 ⇒ 用户"照着文件改的参数没生效"或
// "显式命令行被 preset 压下去"，而这两件事**都没有症状**（程序照跑，读数是另一套参数）。
//
// 覆盖（与设计报告的 T1 一一对应）：
//   ① 最小 `{"args":[…]}` 顺序保持；② `{}` ⇒ 0 项；③ `_readme` 忽略；
//   ④ `schema:1` ok / `2` / `"1"` / `1.0` ⇒ 拒；⑤ 顶层数组 ⇒ 拒；
//   ⑥ `args` 非数组（串 / 数 / 对象）⇒ 拒；⑦ 非串项（数 / bool / null / 数组 / 嵌套对象）⇒ 点名 index；
//   ⑧ 未知键 ⇒ 点名键；⑨ 语法错 ⇒ 说 "JSON"；⑩ 空串 / 超长 / 超项数 / 文件过大 ⇒ 拒；
//   ⑪ 配置里 `--cli-config` ⇒ 递归拒；⑫ 多路径 ⇒ 拒、同路径 ⇒ 过；
//   ⑬ 裸写 ⇒ `<cwd>/amayui-cli.json`（cwd 作入参，⛔ 不读真 cwd）、缺失 ⇒ 文案带 abs 路径；
//   ⑭ `=` / 分离写法同结论、`--cli-config=` 空值 ⇒ 拒；
//   ⑮ 展开顺序（config 在前）+ 触发 token 已剥；⑯ 无触发 ⇒ 输出**逐字等于**输入（cwd 里放坏
//      preset 也不读 —— 钉住"⛔ 无自动装载"）。
//
// ★ 本用例**不 spawn** 产品 exe（那是 `cli-aot-flags` 的 T2）：只链 `lift-config`，不需要 GPU / 资产。
// ★ 所有路径都由入参 `cwd` 注入 ⇒ 纯测试的 cwd = 临时目录，⛔ 不读真的 `amayui-cli.json`。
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

#include "check.h"
#include "entry/cli_config.h"

namespace {

namespace fs = std::filesystem;
using lift::aot::CliConfigError;
using lift::aot::CliConfigExpand;

std::uint64_t processId() {
#if defined(_WIN32)
    return static_cast<std::uint64_t>(::_getpid());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
}

std::string pathToUtf8(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

void writeText(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

bool contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

/** `/` 与 `\` 统一成 `/`（只用于断言路径子串；⛔ 不参与真实路径计算）。 */
std::string normalizedSeparators(const std::string& text) {
    std::string out = text;
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    return out;
}

bool sameText(const std::string& a, const std::string& b) {
    return normalizedSeparators(a) == normalizedSeparators(b);
}

bool sameVector(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

/** 一次成功的 parse（失败会让上面的 LIFT_CHECK 记红，这里返回空串方便继续跑）。 */
std::vector<std::string> parseOk(const std::string& text, const char* file) {
    std::vector<std::string> args;
    CliConfigError err;
    LIFT_CHECK(lift::aot::parseCliConfigArgsJsonText(text, file, &args, &err));
    LIFT_CHECK(err.empty());
    return args;
}

/** 一次失败的 parse：`must` 是错误文案里必须出现的词。 */
void parseBad(const std::string& text, const char* must, const char* also = nullptr) {
    std::vector<std::string> args;
    CliConfigError err;
    LIFT_CHECK(!lift::aot::parseCliConfigArgsJsonText(text, "preset.json", &args, &err));
    LIFT_CHECK(!err.empty());
    LIFT_CHECK(args.empty());
    const std::string line = lift::aot::formatCliConfigError(err);
    LIFT_CHECK(contains(line, "amayui-cli: --cli-config"));
    LIFT_CHECK(contains(line, must));
    if (also != nullptr) LIFT_CHECK(contains(line, also));
}

}  // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    using namespace lift_test;

    std::error_code ec;
    const fs::path root =
        fs::temp_directory_path(ec) / ("lift-cli-config-" + std::to_string(processId()));
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    LIFT_CHECK(!ec);
    const std::string root_text = pathToUtf8(root);
    const std::string argv0 = pathToUtf8(root / "amayui-cli");

    // ---- ① 最小 `{"args":[…]}`：顺序保持（config args 是**文本 token**，不重排）----
    g_current_case = "json-args-order";
    {
        const std::vector<std::string> args = parseOk(
            R"({"schema":1,"args":["--present","headless","--plugin","hud","--max-frames","3"]})",
            "preset.json");
        const std::vector<std::string> expected = {"--present", "headless", "--plugin", "hud",
                                                   "--max-frames", "3"};
        LIFT_CHECK(sameVector(args, expected));
    }

    // ---- ② `{}` ⇒ 0 项（空 preset 合法：`args` 可选）----
    g_current_case = "json-empty-object";
    {
        LIFT_CHECK(parseOk("{}", "preset.json").empty());
        LIFT_CHECK(parseOk(R"({"schema":1})", "preset.json").empty());
    }

    // ---- ③ `_` 前缀键忽略（说明写 `_readme`，与 `amayui.json` 同一口径）----
    g_current_case = "json-ignored-underscore-key";
    {
        const std::vector<std::string> args =
            parseOk(R"({"_readme":["说明"],"_x":{"a":1},"args":["--audio","sdl"]})", "preset.json");
        LIFT_CHECK(sameVector(args, {"--audio", "sdl"}));
    }

    // ---- ④ schema：1 ok；2 / "1" / 1.0 / true ⇒ 拒并点名 schema ----
    g_current_case = "json-schema";
    {
        LIFT_CHECK(sameVector(parseOk(R"({"schema":1,"args":["--x"]})", "preset.json"), {"--x"}));
        for (const char* bad : {R"({"schema":2})", R"({"schema":"1"})", R"({"schema":1.0})",
                                R"({"schema":true})", R"({"schema":null})"}) {
            parseBad(bad, "schema");
        }
    }

    // ---- ⑤ 顶层数组 ⇒ 拒（将来要加键；数组不可扩展）----
    g_current_case = "json-top-level-array";
    parseBad(R"(["--present","headless"])", "顶层");
    parseBad(R"("args")", "顶层");
    parseBad("1", "顶层");

    // ---- ⑥ `args` 非数组（串 / 数 / 对象 / null）⇒ 拒并点名 args ----
    g_current_case = "json-args-not-array";
    for (const char* bad : {R"({"args":"--x"})", R"({"args":1})", R"({"args":{}})",
                            R"({"args":null})", R"({"args":true})"}) {
        parseBad(bad, "args", "字符串数组");
    }

    // ---- ⑦ 非串项（数 / bool / null / 数组 / 嵌套对象）⇒ 点名 index（0 起，与 app_config 一致）----
    g_current_case = "json-args-item-not-string";
    for (const char* bad : {R"({"args":[1]})", R"({"args":[true]})", R"({"args":[null]})",
                            R"({"args":[[1]]})", R"({"args":[{"a":1}]})"}) {
        parseBad(bad, "第 0 项", "必须是字符串");
    }
    parseBad(R"({"args":["--x",42]})", "第 1 项");

    // ---- ⑧ 未知键 ⇒ 点名（只认 schema / args；`_` 前缀除外）----
    g_current_case = "json-unknown-key";
    parseBad(R"({"args":[],"params":[]})", "未知键", "params");
    parseBad(R"({"schema":1,"arg":[]})", "未知键", "arg");

    // ---- ⑨ 语法错 / 非 UTF-8 ⇒ 说 "JSON"（GBK 文件也落这条）----
    g_current_case = "json-syntax-error";
    parseBad(R"({"args":[})", "JSON");
    parseBad("", "JSON");
    parseBad("{\"args\":[] // 不支持注释\n}", "JSON");
    parseBad("{\"args\":[] /* 块注释 */}", "JSON");
    {
        // 非 UTF-8 字节（GBK 文件会落这条）：把 0xFF 直接放进字符串值里。
        std::string invalid = R"({"args":[")";
        invalid.push_back(static_cast<char>(0xFF));
        invalid += R"("]})";
        parseBad(invalid, "JSON");
    }

    // ---- ⑩ 上限：空串 / 超长项 / 超项数 / 文件过大 ----
    g_current_case = "json-limits";
    {
        parseBad(R"({"args":[""]})", "空串");
        const std::string too_long(lift::aot::kCliConfigMaxArgBytes + 1, 'x');
        parseBad("{\"args\":[\"" + too_long + "\"]}", "过长");
        std::string many = R"({"args":[)";
        for (std::size_t i = 0; i <= lift::aot::kCliConfigMaxArgs; ++i) {
            if (i != 0) many += ",";
            many += "\"x\"";
        }
        many += "]}";
        parseBad(many, "项数过大");
        // 文件层上限：合法 JSON + 大量空白 ⇒ 超过 256 KiB。
        const fs::path huge = root / "huge.json";
        std::string huge_text = R"({"args":[]})";
        huge_text.append(lift::aot::kCliConfigMaxFileBytes, ' ');
        writeText(huge, huge_text);
        std::vector<std::string> out;
        CliConfigExpand info;
        CliConfigError err;
        LIFT_CHECK(!lift::aot::expandCliConfigArgv({argv0, "--cli-config", pathToUtf8(huge)},
                                                   root_text, &out, &info, &err));
        LIFT_CHECK(contains(lift::aot::formatCliConfigError(err), "过大"));
    }

    // ---- ⑪ 配置 args 里出现 `--cli-config` ⇒ 递归拒（两种写法都拒；⛔ 不静默忽略）----
    g_current_case = "json-recursion-rejected";
    {
        const fs::path rec = root / "recursion.json";
        const fs::path rec_eq = root / "recursion-eq.json";
        writeText(rec, R"({"args":["--present","headless","--cli-config"]})");
        writeText(rec_eq, R"({"args":["--cli-config=other.json"]})");
        for (const fs::path& p : {rec, rec_eq}) {
            std::vector<std::string> out;
            CliConfigExpand info;
            CliConfigError err;
            LIFT_CHECK(!lift::aot::expandCliConfigArgv({argv0, "--cli-config", pathToUtf8(p)},
                                                       root_text, &out, &info, &err));
            LIFT_CHECK(contains(lift::aot::formatCliConfigError(err), "递归"));
            LIFT_CHECK(!contains(lift::aot::formatCliConfigError(err), "未知参数"));
        }
    }

    // ---- ⑫ 多份不同路径 ⇒ 拒；同一路径重复 ⇒ 接受一次 ----
    g_current_case = "cli-config-multiple-paths";
    {
        const fs::path a = root / "multi-a.json";
        const fs::path b = root / "multi-b.json";
        writeText(a, R"({"args":["--audio","sdl"]})");
        writeText(b, R"({"args":["--max-frames","2"]})");
        std::vector<std::string> out;
        CliConfigExpand info;
        CliConfigError err;
        LIFT_CHECK(!lift::aot::expandCliConfigArgv(
            {argv0, "--cli-config", pathToUtf8(a), "--cli-config", pathToUtf8(b)}, root_text, &out,
            &info, &err));
        LIFT_CHECK(contains(lift::aot::formatCliConfigError(err), "两份不同的配置路径"));

        CliConfigExpand info_same;
        CliConfigError err_same;
        LIFT_CHECK(lift::aot::expandCliConfigArgv(
            {argv0, "--cli-config", pathToUtf8(a), "--cli-config=" + pathToUtf8(a)}, root_text,
            &out, &info_same, &err_same));
        LIFT_CHECK(err_same.empty());
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(info_same.arg_count), 2);
        LIFT_CHECK(sameVector(out, {argv0, "--audio", "sdl"}));
    }

    // ---- ⑬ 裸写 ⇒ `<cwd>/amayui-cli.json`（cwd 作入参）；缺失 ⇒ 文案带 abs 路径 ----
    g_current_case = "cli-config-bare-default";
    {
        const fs::path bare_dir = root / "bare";
        fs::create_directories(bare_dir, ec);
        const std::string bare_text = pathToUtf8(bare_dir);
        writeText(bare_dir / "amayui-cli.json", R"({"args":["--present","window"]})");
        std::vector<std::string> out;
        CliConfigExpand info;
        CliConfigError err;
        LIFT_CHECK(lift::aot::expandCliConfigArgv({argv0, "--cli-config"}, bare_text, &out, &info,
                                                  &err));
        LIFT_CHECK(err.empty());
        LIFT_CHECK(info.triggered);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(info.arg_count), 2);
        LIFT_CHECK(sameText(info.path, pathToUtf8(bare_dir / "amayui-cli.json")));
        LIFT_CHECK(sameVector(out, {argv0, "--present", "window"}));
        // 相对路径写法：同样按入参 cwd 解析（⛔ 不按进程 cwd）。
        CliConfigExpand info_rel;
        CliConfigError err_rel;
        LIFT_CHECK(lift::aot::expandCliConfigArgv({argv0, "--cli-config", "amayui-cli.json"},
                                                  bare_text, &out, &info_rel, &err_rel));
        LIFT_CHECK(err_rel.empty());
        LIFT_CHECK(sameText(info_rel.path, info.path));

        // 缺失：文案必须同时带绝对路径与 cwd。
        const fs::path empty_dir = root / "empty";
        fs::create_directories(empty_dir, ec);
        CliConfigExpand info_missing;
        CliConfigError err_missing;
        LIFT_CHECK(!lift::aot::expandCliConfigArgv({argv0, "--cli-config"}, pathToUtf8(empty_dir),
                                                   &out, &info_missing, &err_missing));
        const std::string line = lift::aot::formatCliConfigError(err_missing);
        LIFT_CHECK(contains(line, "找不到配置文件"));
        LIFT_CHECK(contains(normalizedSeparators(line),
                            normalizedSeparators(pathToUtf8(empty_dir / "amayui-cli.json"))));
    }

    // ---- ⑭ `=` 与分离写法同结论；`--cli-config=` / 空 token ⇒ 拒（⛔ 不静默当裸写）----
    g_current_case = "cli-config-equals-and-empty";
    {
        const fs::path p = root / "equals.json";
        writeText(p, R"({"args":["--audio","sdl"]})");
        std::vector<std::string> sep;
        std::vector<std::string> eq;
        CliConfigExpand info_sep;
        CliConfigExpand info_eq;
        CliConfigError err_sep;
        CliConfigError err_eq;
        LIFT_CHECK(lift::aot::expandCliConfigArgv({argv0, "--cli-config", pathToUtf8(p)},
                                                  root_text, &sep, &info_sep, &err_sep));
        LIFT_CHECK(lift::aot::expandCliConfigArgv(
            {argv0, "--cli-config=" + pathToUtf8(p), "--present", "headless"}, root_text, &eq,
            &info_eq, &err_eq));
        LIFT_CHECK(err_sep.empty());
        LIFT_CHECK(err_eq.empty());
        LIFT_CHECK(sameText(info_sep.path, info_eq.path));
        LIFT_CHECK(sameVector(sep, {argv0, "--audio", "sdl"}));
        LIFT_CHECK(sameVector(eq, {argv0, "--audio", "sdl", "--present", "headless"}));

        for (const std::vector<std::string>& bad :
             {std::vector<std::string>{argv0, "--cli-config="},
              std::vector<std::string>{argv0, "--cli-config", ""}}) {
            std::vector<std::string> out;
            CliConfigExpand info;
            CliConfigError err;
            LIFT_CHECK(!lift::aot::expandCliConfigArgv(bad, root_text, &out, &info, &err));
            LIFT_CHECK(contains(lift::aot::formatCliConfigError(err), "空"));
        }
    }

    // ---- ⑮ 展开顺序：config args 在显式 argv **之前**；触发 token 已剥掉 ----
    g_current_case = "cli-config-effective-order";
    {
        const fs::path p = root / "order.json";
        writeText(p, R"({"args":["--audio","sdl","--plugin","a"]})");
        std::vector<std::string> out;
        CliConfigExpand info;
        CliConfigError err;
        LIFT_CHECK(lift::aot::expandCliConfigArgv(
            {argv0, "--present", "headless", "--cli-config", pathToUtf8(p), "--plugin", "b",
             "--max-frames", "3"},
            root_text, &out, &info, &err));
        LIFT_CHECK(err.empty());
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(info.arg_count), 4);
        const std::vector<std::string> expected = {
            argv0,      "--audio", "sdl",     "--plugin", "a",  "--present",
            "headless", "--plugin", "b",      "--max-frames", "3"};
        LIFT_CHECK(sameVector(out, expected));
        for (const std::string& token : out) {
            LIFT_CHECK(token != "--cli-config");
            LIFT_CHECK(token.rfind("--cli-config=", 0) != 0);
        }
    }

    // ---- ⑯ 无触发 ⇒ 输出**逐字等于**输入（cwd 里放坏 preset 也不读：⛔ 无自动装载）----
    g_current_case = "cli-config-no-trigger-reads-nothing";
    {
        const fs::path no_trigger = root / "notrigger";
        fs::create_directories(no_trigger, ec);
        writeText(no_trigger / "amayui-cli.json", R"({"args":["--audio","bogus"]})");
        const std::vector<std::string> input = {argv0, "--present", "headless", "--plugin", "hud"};
        std::vector<std::string> out;
        CliConfigExpand info;
        CliConfigError err;
        LIFT_CHECK(lift::aot::expandCliConfigArgv(input, pathToUtf8(no_trigger), &out, &info, &err));
        LIFT_CHECK(err.empty());
        LIFT_CHECK(!info.triggered);
        LIFT_CHECK(info.path.empty());
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(info.arg_count), 0);
        LIFT_CHECK(sameVector(out, input));
        // 空 argv：不崩、逐字返回（防御性口径）。
        std::vector<std::string> out_empty;
        CliConfigExpand info_empty;
        CliConfigError err_empty;
        LIFT_CHECK(lift::aot::expandCliConfigArgv({}, pathToUtf8(no_trigger), &out_empty,
                                                  &info_empty, &err_empty));
        LIFT_CHECK(out_empty.empty());
    }

    fs::remove_all(root, ec);
    return lift_test::finish("cli-config");
}
