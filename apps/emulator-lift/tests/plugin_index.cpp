// emulator-lift · 随包插件清单 / 用户目录 / 启停决策的**纯**判据（CTest `plugin-index`，C1b）
//
// 红了意味着什么（三条都"改了就是 bug、而且没有运行期症状"）：
//   ① 清单不再是**唯一枚举面**（改成扫 `resources/plugins/`）⇒ 用户丢一个未列出的文件就会被执行；
//   ② `plugins.disabled` 被无视 ⇒ 玩家关掉的随包插件照装；
//   ③ `entry` 越界 / 缺件 / sha 不符被降级成 warn ⇒ 包不完整时仍启动（跑的是另一份字节）。
//
// ★ 只碰 `temp_directory_path()` 下的注入目录 + 文本：零 exe / GPU / 资产 ⇒ 顶层注册 = pure 档
//   （`AGENTS.md` §12.4）。断言的是**分类 / 集合 / 决策**，⛔ 不断言"当前发行有几个插件"。
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "plugin/plugin_host.h"
#include "plugin/plugin_index.h"
#include "runtime/host_encoding.h"
#include "runtime/sha256.h"

namespace {

namespace fs = std::filesystem;
using lift::plugin::collectPluginPaths;
using lift::plugin::enabledBundledEntries;
using lift::plugin::loadPluginCatalog;
using lift::plugin::parsePluginIndex;
using lift::plugin::PluginIndex;
using lift::plugin::PluginIndexEntry;
using lift::plugin::PluginIndexError;
using lift::plugin::ResolvedPluginEntry;
using lift::plugin::scanUserPlugins;

std::uint32_t processId() {
#ifdef _WIN32
    return static_cast<std::uint32_t>(::_getpid());
#else
    return static_cast<std::uint32_t>(::getpid());
#endif
}

std::string toUtf8(const fs::path& path) {
#ifdef _WIN32
    return lift::wideToUtf8(path.wstring().c_str());
#else
    return path.string();
#endif
}

struct TempRoot {
    fs::path path;
    bool ok = false;

    explicit TempRoot(const std::string& name) {
        std::error_code ec;
        path = fs::temp_directory_path(ec) / (name + "-" + std::to_string(processId()));
        if (ec) return;
        fs::remove_all(path, ec);
        ec.clear();
        fs::create_directories(path, ec);
        ok = !ec;
    }
    ~TempRoot() {
        if (!path.empty()) {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
    TempRoot(const TempRoot&) = delete;
    TempRoot& operator=(const TempRoot&) = delete;
};

bool writeFile(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(out);
}

std::string shaOf(const std::string& text) {
    return lift::toHex(lift::sha256(text.data(), text.size()));
}

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out += '"';
    return out;
}

/** 一条测试清单：`plugins` 里按给的 `{id, entry, sha}` 拼；`name` 固定给 id。 */
std::string indexText(const std::vector<PluginIndexEntry>& entries) {
    std::string text = "{\"schema\":1,\"plugins\":[";
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (i != 0) text += ',';
        const PluginIndexEntry& e = entries[i];
        text += "{\"id\":" + quoted(e.id);
        if (!e.name.empty()) text += ",\"name\":" + quoted(e.name);
        text += ",\"entry\":" + quoted(e.entry);
        text += ",\"sha256\":" + quoted(e.sha256);
        text += '}';
    }
    text += "]}";
    return text;
}

bool parseOk(const std::string& text, PluginIndex* out) {
    PluginIndexError err;
    if (!parsePluginIndex(text, "fixture-index.json", out, &err)) {
        lift_test::failf(__FILE__, __LINE__, "parse 期望成功，实际 %s",
                         lift::plugin::formatPluginIndexError(err).c_str());
        return false;
    }
    return true;
}

bool parseFails(const std::string& text, const std::string& want_key) {
    PluginIndex out;
    PluginIndexError err;
    const bool ok = parsePluginIndex(text, "fixture-index.json", &out, &err);
    ++lift_test::g_checks;
    if (ok) {
        lift_test::failf(__FILE__, __LINE__, "parse 期望失败（key=%s）但成功了",
                         want_key.c_str());
        return false;
    }
    ++lift_test::g_checks;
    if (err.empty()) {
        lift_test::failf(__FILE__, __LINE__, "parse 失败但错误为空");
        return false;
    }
    ++lift_test::g_checks;
    if (err.key != want_key) {
        lift_test::failf(__FILE__, __LINE__, "错误 key 期望 `%s`，实际 `%s`（%s）",
                         want_key.c_str(), err.key.c_str(), err.message.c_str());
        return false;
    }
    return true;
}

std::vector<std::string> idsOf(const std::vector<PluginIndexEntry>& entries) {
    std::vector<std::string> out;
    for (const PluginIndexEntry& e : entries) out.push_back(e.id);
    return out;
}

}  // namespace

int main() {
    using namespace lift_test;

    TempRoot bundle("lift-plugin-index-bundle");
    TempRoot user("lift-plugin-index-user");
    TempRoot dev("lift-plugin-index-dev");
    TempRoot dev_user("lift-plugin-index-dev-user");
    LIFT_CHECK(bundle.ok);
    LIFT_CHECK(user.ok);
    LIFT_CHECK(dev.ok);
    LIFT_CHECK(dev_user.ok);

    const fs::path plugins_dir = bundle.path / "resources" / "plugins";
    LIFT_CHECK(writeFile(plugins_dir / "alpha.ts", "export const alpha = 1;\n"));
    LIFT_CHECK(writeFile(plugins_dir / "beta.js", "export const beta = 2;\n"));
    const std::string alpha_sha = shaOf("export const alpha = 1;\n");
    const std::string beta_sha = shaOf("export const beta = 2;\n");
    // ★ 未列出的文件：⛔ 不许被枚举 / 装载（清单是唯一枚举面）。
    LIFT_CHECK(writeFile(plugins_dir / "unlisted.ts", "export const nope = 3;\n"));

    // ---- ① 合法清单：两条；未列出的文件不出现 ----
    g_current_case = "index/valid";
    {
        const std::vector<PluginIndexEntry> entries = {
            {"alpha", "Alpha", "resources/plugins/alpha.ts", alpha_sha},
            {"beta", "", "resources/plugins/beta.js", beta_sha},
        };
        PluginIndex index;
        LIFT_CHECK(parseOk(indexText(entries), &index));
        LIFT_CHECK(index.entries.size() == 2);
        LIFT_CHECK(index.entries[0].id == "alpha");
        LIFT_CHECK(index.entries[0].name == "Alpha");
        LIFT_CHECK(index.entries[1].name.empty());
        LIFT_CHECK(index.warnings.empty());

        std::vector<ResolvedPluginEntry> resolved;
        PluginIndexError err;
        LIFT_CHECK(lift::plugin::resolvePluginIndex(toUtf8(bundle.path), index.entries, &resolved,
                                                    &err));
        LIFT_CHECK(resolved.size() == 2);
        LIFT_CHECK(resolved[0].id == "alpha");
        LIFT_CHECK(resolved[0].path == toUtf8(plugins_dir / "alpha.ts"));
        LIFT_CHECK(resolved[1].id == "beta");
        LIFT_CHECK(resolved[1].path == toUtf8(plugins_dir / "beta.js"));
        for (const ResolvedPluginEntry& r : resolved) {
            LIFT_CHECK(r.id != "unlisted");
            LIFT_CHECK(r.entry.find("alpha") != std::string::npos ||
                       r.entry.find("beta") != std::string::npos);
        }
    }

    // ---- ② 空清单合法（空发行也有一份可审计清单） ----
    g_current_case = "index/empty";
    {
        PluginIndex index;
        LIFT_CHECK(parseOk(R"({"schema":1,"plugins":[]})", &index));
        LIFT_CHECK(index.entries.empty());
        LIFT_CHECK(index.warnings.empty());
        std::vector<ResolvedPluginEntry> resolved;
        PluginIndexError err;
        LIFT_CHECK(lift::plugin::resolvePluginIndex(toUtf8(bundle.path), index.entries, &resolved,
                                                    &err));
        LIFT_CHECK(resolved.empty());
    }

    // ---- ③ 坏 schema / 缺 plugins / 顶层形状 ----
    g_current_case = "index/bad-schema";
    {
        parseFails(R"({"schema":2,"plugins":[]})", "schema");
        parseFails(R"({"schema":"1","plugins":[]})", "schema");
        parseFails(R"({"schema":1})", "plugins");
        parseFails(R"({"schema":1,"plugins":{}})", "plugins");
        parseFails("[]", "");
        parseFails("{not json", "");
    }

    // ---- ④ 重复 id / 保留 id `hud` ----
    g_current_case = "index/duplicate-and-hud";
    {
        const std::vector<PluginIndexEntry> dup = {
            {"alpha", "", "resources/plugins/alpha.ts", alpha_sha},
            {"alpha", "", "resources/plugins/alpha.ts", alpha_sha},
        };
        parseFails(indexText(dup), "plugins[1].id");
        const std::vector<PluginIndexEntry> hud = {
            {"hud", "", "resources/plugins/hud.ts", alpha_sha},
        };
        parseFails(indexText(hud), "plugins[0].id");
    }

    // ---- ⑤ entry 越界：`..` / 绝对 / 反斜杠 / 不在 resources/plugins/ / stem != id ----
    g_current_case = "index/entry-escape";
    {
        const auto one = [&alpha_sha](const std::string& id, const std::string& entry) {
            return indexText({{id, "", entry, alpha_sha}});
        };
        parseFails(one("alpha", "resources/plugins/../alpha.ts"), "plugins[0].entry");
        parseFails(one("alpha", "/tmp/alpha.ts"), "plugins[0].entry");
        parseFails(one("alpha", "C:/tmp/alpha.ts"), "plugins[0].entry");
        parseFails(one("alpha", "resources\\plugins\\alpha.ts"), "plugins[0].entry");
        parseFails(one("alpha", "scripts/plugins/alpha.ts"), "plugins[0].entry");
        parseFails(one("alpha", "resources/plugins/beta.ts"), "plugins[0].entry");
        // 直接构造条目（绕过 parse）时 resolve 也必须拒绝越界（⛔ 只靠 parse 一处判据）。
        std::vector<ResolvedPluginEntry> resolved;
        PluginIndexError err;
        const std::vector<PluginIndexEntry> bad = {
            {"alpha", "", "resources/plugins/../alpha.ts", alpha_sha}};
        LIFT_CHECK(!lift::plugin::resolvePluginIndex(toUtf8(bundle.path), bad, &resolved, &err));
        LIFT_CHECK(err.key == "entry");
    }

    // ---- ⑥ 缺件 / sha 不符 ----
    g_current_case = "index/missing-and-sha";
    {
        std::vector<ResolvedPluginEntry> resolved;
        PluginIndexError err;
        const std::vector<PluginIndexEntry> missing = {
            {"gamma", "", "resources/plugins/gamma.ts", alpha_sha}};
        LIFT_CHECK(!lift::plugin::resolvePluginIndex(toUtf8(bundle.path), missing, &resolved, &err));
        LIFT_CHECK(err.key == "entry");
        LIFT_CHECK(err.file.find("gamma.ts") != std::string::npos);

        const std::vector<PluginIndexEntry> bad_sha = {
            {"alpha", "", "resources/plugins/alpha.ts", std::string(64, '0')}};
        LIFT_CHECK(!lift::plugin::resolvePluginIndex(toUtf8(bundle.path), bad_sha, &resolved, &err));
        LIFT_CHECK(err.key == "sha256");
        LIFT_CHECK(err.file.find("alpha.ts") != std::string::npos);
    }

    // ---- ⑦ 未知字段：运行期忽略 + warning（前向兼容） ----
    g_current_case = "index/unknown-fields";
    {
        const std::string text =
            R"({"schema":1,"extra":true,"plugins":[{"id":"alpha","entry":"resources/plugins/alpha.ts","sha256":")" +
            alpha_sha + R"(","future":1}]})";
        PluginIndex index;
        LIFT_CHECK(parseOk(text, &index));
        LIFT_CHECK(index.entries.size() == 1);
        LIFT_CHECK(index.warnings.size() == 2);
    }

    // ---- ⑧ enabledBundledEntries：全启用 / 禁一项 / 未知 id / 重复 ----
    g_current_case = "enabled/default-all";
    {
        const std::vector<PluginIndexEntry> entries = {
            {"alpha", "", "resources/plugins/alpha.ts", alpha_sha},
            {"beta", "", "resources/plugins/beta.js", beta_sha},
        };
        std::vector<std::string> warnings;
        LIFT_CHECK(idsOf(enabledBundledEntries(entries, {}, &warnings)) ==
                   std::vector<std::string>({"alpha", "beta"}));
        LIFT_CHECK(warnings.empty());
        // 稀疏禁用：缺省全启用，只有被点名的去掉。
        warnings.clear();
        LIFT_CHECK(idsOf(enabledBundledEntries(entries, {"beta"}, &warnings)) ==
                   std::vector<std::string>({"alpha"}));
        LIFT_CHECK(warnings.empty());
        // 未知 id（语法合法、清单里没有）⇒ warning + 忽略；重复项只算一次。
        warnings.clear();
        LIFT_CHECK(idsOf(enabledBundledEntries(entries, {"nope", "nope"}, &warnings)) ==
                   std::vector<std::string>({"alpha", "beta"}));
        LIFT_CHECK(warnings.size() == 1);
        warnings.clear();
        LIFT_CHECK(idsOf(enabledBundledEntries(entries, {"beta", "beta"}, &warnings)) ==
                   std::vector<std::string>({"alpha"}));
        LIFT_CHECK(warnings.empty());
    }

    // ---- ⑨ 用户目录：只列允许扩展名、不递归；启用表才进路径 ----
    g_current_case = "user/scan";
    {
        const fs::path udir = user.path / "plugins";
        LIFT_CHECK(writeFile(udir / "a.ts", "export {};\n"));
        LIFT_CHECK(writeFile(udir / "b.js", "export {};\n"));
        LIFT_CHECK(writeFile(udir / "c.mts", "export {};\n"));
        LIFT_CHECK(writeFile(udir / "notes.txt", "not a plugin\n"));
        LIFT_CHECK(writeFile(udir / "nested" / "deep.ts", "export {};\n"));
        // 非法 stem（中文 / 超长）⛔ 不进 discovered（否则下次载入硬错）；同 stem 只留一个。
        LIFT_CHECK(writeFile(udir / "中文.ts", "export {};\n"));
        LIFT_CHECK(writeFile(udir / (std::string(65, 'a') + ".ts"), "export {};\n"));
        LIFT_CHECK(writeFile(udir / "dup.ts", "export {};\n"));
        LIFT_CHECK(writeFile(udir / "dup.js", "export {};\n"));

        const lift::plugin::UserPluginScan scan =
            scanUserPlugins(toUtf8(user.path), {"c", "missing", "c"});
        LIFT_CHECK(scan.discovered.size() == 4);
        LIFT_CHECK(scan.discovered[0] == toUtf8(udir / "a.ts"));
        LIFT_CHECK(scan.discovered[1] == toUtf8(udir / "b.js"));
        LIFT_CHECK(scan.discovered[2] == toUtf8(udir / "c.mts"));
        LIFT_CHECK(scan.discovered[3] == toUtf8(udir / "dup.js"));
        for (const std::string& path : scan.discovered) {
            LIFT_CHECK(path.find("notes.txt") == std::string::npos);
            LIFT_CHECK(path.find("deep.ts") == std::string::npos);
            LIFT_CHECK(path.find("中文") == std::string::npos);
            LIFT_CHECK(path.find(std::string(65, 'a')) == std::string::npos);
        }
        // 默认禁用：只有 user_enabled 命中项进装载路径；重复只算一次；未知 id 进 warning。
        LIFT_CHECK(scan.enabled.size() == 1);
        LIFT_CHECK(scan.enabled[0] == toUtf8(udir / "c.mts"));
        LIFT_CHECK(scan.warnings.size() == 2);
        bool saw_missing = false;
        bool saw_dup = false;
        for (const std::string& warning : scan.warnings) {
            if (warning.find("missing") != std::string::npos) saw_missing = true;
            if (warning.find("dup") != std::string::npos) saw_dup = true;
        }
        LIFT_CHECK(saw_missing);
        LIFT_CHECK(saw_dup);
    }

    // ---- ⑩ catalog：可在 preflight 前读；过滤/拼路径单独调用；开发构建不报错 ----
    g_current_case = "catalog/load-and-collect";
    {
        const std::vector<PluginIndexEntry> entries = {
            {"alpha", "Alpha", "resources/plugins/alpha.ts", alpha_sha},
            {"beta", "", "resources/plugins/beta.js", beta_sha},
        };
        LIFT_CHECK(writeFile(plugins_dir / "index.json", indexText(entries)));

        const lift::plugin::PluginCatalog catalog = loadPluginCatalog(toUtf8(bundle.path));
        LIFT_CHECK(catalog.ok());
        LIFT_CHECK(catalog.entries.size() == 2);
        LIFT_CHECK(catalog.resolved.size() == 2);

        const lift::plugin::PluginPathPlan disabled_beta =
            collectPluginPaths(catalog, toUtf8(bundle.path), {"beta"}, {});
        LIFT_CHECK(disabled_beta.paths.size() == 1);
        LIFT_CHECK(disabled_beta.paths[0] == toUtf8(plugins_dir / "alpha.ts"));
        LIFT_CHECK(disabled_beta.bundle_ids == std::vector<std::string>({"alpha"}));
        LIFT_CHECK(disabled_beta.warnings.empty());

        // 用户启用项追加在随包之后；未知项 / 同名 stem 仍 warn。
        const lift::plugin::PluginPathPlan with_user =
            collectPluginPaths(catalog, toUtf8(user.path), {"beta"}, {"c", "missing"});
        LIFT_CHECK(with_user.paths.size() == 2);
        LIFT_CHECK(with_user.paths[0] == toUtf8(plugins_dir / "alpha.ts"));
        LIFT_CHECK(with_user.paths[1] == toUtf8(user.path / "plugins" / "c.mts"));
        bool saw_missing = false;
        for (const std::string& warning : with_user.warnings) {
            if (warning.find("missing") != std::string::npos) saw_missing = true;
        }
        LIFT_CHECK(saw_missing);
    }

    // ---- ⑪ catalog：开发构建（index + manifest 都不在）⇒ 空 + 一行说明；有 manifest 缺 index ⇒ 错误 ----
    g_current_case = "catalog/dev-build-and-incomplete";
    {
        const lift::plugin::PluginCatalog dev_catalog = loadPluginCatalog(toUtf8(dev.path));
        LIFT_CHECK(dev_catalog.devBuild());
        LIFT_CHECK(dev_catalog.entries.empty());
        LIFT_CHECK(!dev_catalog.note.empty());
        LIFT_CHECK(!dev_catalog.failed());

        LIFT_CHECK(writeFile(dev.path / "resources" / "manifest.json", "{}"));
        const lift::plugin::PluginCatalog incomplete = loadPluginCatalog(toUtf8(dev.path));
        LIFT_CHECK(incomplete.failed());
        LIFT_CHECK(incomplete.error.message.find("index.json") != std::string::npos);
    }

    // ---- ⑫ 开发构建：随包来源关闭，但**用户脚本**照常（设计 §1：两个来源独立） ----
    g_current_case = "catalog/dev-build-user-plugin";
    {
        LIFT_CHECK(writeFile(dev_user.path / "plugins" / "dev-user.ts", "export {};\n"));
        const lift::plugin::PluginCatalog catalog = loadPluginCatalog(toUtf8(dev_user.path));
        LIFT_CHECK(catalog.devBuild());
        const lift::plugin::PluginPathPlan plan =
            collectPluginPaths(catalog, toUtf8(dev_user.path), {}, {"dev-user"});
        LIFT_CHECK(plan.paths.size() == 1);
        LIFT_CHECK(plan.paths[0] == toUtf8(dev_user.path / "plugins" / "dev-user.ts"));
        LIFT_CHECK(plan.bundle_ids.empty());
        LIFT_CHECK(plan.warnings.empty());
    }

    // ---- ⑬ 发行 builtin settings 的**显式根**优先于 `LIFT_PLUGIN_DIR`（C1b 硬点） ----
    //   ★ 用一个"一求值就 throw"的 settings.ts 当显式根：若候选顺序正确，装载失败并点名
    //     `explicit-root-used`；若退回 LIFT_PLUGIN_DIR（开发根，正常 settings.ts），就会装载成功。
    g_current_case = "builtin-settings/explicit-root-first";
    {
        const fs::path root = dev.path / "packaged-plugins";
        LIFT_CHECK(writeFile(root / "settings.ts", "throw new Error('explicit-root-used');\n"));
        LIFT_CHECK(writeFile(root / "probe.js", "registerPlugin({name:'probe', start(){}});\n"));
        lift::plugin::PluginHost host;
        host.setPluginRoot(toUtf8(root));
        lift::ui::PluginParams params;
        std::string err;
        const bool loaded =
            host.initFromFiles({toUtf8(root / "probe.js")}, params, nullptr, &err);
        LIFT_CHECK(!loaded);
        LIFT_CHECK(err.find("explicit-root-used") != std::string::npos);
    }

    // ---- ⑭ 用户目录不存在 = 正常（开发机 / 没放脚本） ----
    g_current_case = "user/missing-dir";
    {
        const lift::plugin::UserPluginScan scan =
            scanUserPlugins(toUtf8(dev.path), {"anything"});
        LIFT_CHECK(scan.discovered.empty());
        LIFT_CHECK(scan.enabled.empty());
        LIFT_CHECK(scan.warnings.size() == 1);  // 目录不在 ≠ 静默：说一句"没有这个 id"
    }

    return lift_test::finish("plugin-index");
}
