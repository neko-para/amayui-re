// emulator-lift · **`ctx.patch` 的索引加载 / 查询 / 失败口径**（`plugin-patch-index`，pure 档）
//
// 判据（红了意味着什么）——索引 = `<--overlay-index>/manifest.json` + 逐脚本 `<SCRIPT>.json`
// （生成物；schema 真源 `pnpm tools adv-overlay-index describe`）：
//   · `patch/attach-lookup`        ：manifest 白名单 + 懒加载；有效 `lookup`（2 页 / 3 site）与
//                                    `group`（japanese / furigana 对 / **tokens 行序（含 line）** /
//                                    **font 元数据（30/10 + global 主色）** / sites；含 `japanese: []` 的页）。
//   · `patch/miss-and-unknown`     ：pos 不在 ⇒ false（**不**把索引标坏）；脚本不在 manifest /
//                                    空串 / 带分隔符的脚本名 ⇒ false；`id` 越界 ⇒ false。
//   · `patch/lazy-parse`           ：`attach` **不**预解析逐脚本 JSON（坏 JSON 也能先 attach 成功），
//                                    第一次 `lookup` 才失败并降级。
//   · `patch/bad-script-json`      ：逐脚本坏 JSON ⇒ `available=false` + reason 点名文件；之后
//                                    `lookup/group` 全 false；再 `attach` 好索引能恢复。
//   · `patch/missing-script-file`  ：manifest 列了但文件缺 ⇒ 同上（整份不可用，⛔ 不半可用）。
//   · `patch/field-types`          ：`id` 不是下标 / furigana 不是两字符串 / **tokens 缺失 / 不是数组 /
//                                    未知 kind / text 不是字符串 / ruby 缺 word/reading** / **font 形状坏 /
//                                    字号 0 / 颜色 kind 未知** / `siteToGroup` 键不是十进制 / 数量对不上 /
//                                    `script` 与文件名不符 ⇒ 整份不可用。
//   · `patch/bad-manifest`         ：缺 dir / 缺 manifest / 坏 JSON / schemaVersion != 3 /
//                                    `scripts` 不是数组 / 非法脚本名（`../evil`）/ `mismatches` 形状错
//                                    ⇒ `attach` false + reason；`lookup` 也 false。
//   · `patch/mismatches`           ：manifest 有 mismatch ⇒ `available` 仍 true（列出的脚本完整），
//                                    但 `reason` 记下"这些脚本没有索引"（调用方 warn / 插件展示）。
//   · `patch/adv-layout`           ：manifest 的可选 `advLayout`（层几何 + 默认层规则）能读出来；
//                                    坏 `advLayout` **不**判整份索引坏（几何缺 ⇒ 插件退回 `adv.rect`）。
//
// ★ 端口：只用 `tests/plugin_fixtures/adv-index/` 的小索引 + `std::filesystem::temp_directory_path()`
//   下的临时树 ⇒ 零游戏安装 / 零 GPU / 零窗口；**⛔ 不依赖 `dist/`**（顶层无条件注册 = pure 档）。
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "plugin/plugin_patch_index.h"
#include "runtime/host_encoding.h"

namespace {

namespace fs = std::filesystem;
using lift::PatchGroup;
using lift::PatchLookup;
using lift::plugin::PluginPatchIndex;

std::uint32_t processId() {
#ifdef _WIN32
    return static_cast<std::uint32_t>(::_getpid());
#else
    return static_cast<std::uint32_t>(::getpid());
#endif
}

std::string toUtf8(const fs::path& p) {
#ifdef _WIN32
    return lift::wideToUtf8(p.wstring().c_str());
#else
    return p.string();
#endif
}

fs::path fixtureDir() { return fs::path(LIFT_PLUGIN_FIXTURES_DIR) / "adv-index"; }

struct TempRoot {
    fs::path path;
    bool ok = false;

    TempRoot() {
        std::error_code ec;
        path = fs::temp_directory_path(ec) / ("lift-plugin-patch-index-" + std::to_string(processId()));
        if (ec) return;
        fs::remove_all(path, ec);
        ec.clear();
        fs::create_directories(path, ec);
        ok = !ec;
    }
    ~TempRoot() {
        if (path.empty()) return;
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempRoot(const TempRoot&) = delete;
    TempRoot& operator=(const TempRoot&) = delete;
};

bool writeText(const fs::path& path, const std::string& text) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    return static_cast<bool>(out);
}

// 把夹具索引整棵拷进临时目录（用例可以随意改 / 删其中一份）。
bool copyFixture(const fs::path& dst) {
    std::error_code ec;
    fs::create_directories(dst, ec);
    if (ec) return false;
    fs::copy(fixtureDir(), dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing,
             ec);
    return !ec;
}

const char* kManifest =
    "{\n"
    "  \"schemaVersion\": 3,\n"
    "  \"scripts\": [ { \"name\": \"TEST01.BIN\", \"pages\": 2, \"groups\": 2, \"sites\": 3 } ],\n"
    "  \"mismatches\": []\n"
    "}\n";

// 一份**形状正确**的逐脚本索引（`bad` 用例在它上面做单点破坏；schema v2 = 每页必带 tokens）。
const char* kScript =
    "{\n"
    "  \"script\": \"TEST01.BIN\",\n"
    "  \"pages\": [\n"
    "    { \"id\": 0, \"japanese\": [\"あ\", \"い\"], \"furigana\": [[\"漢\", \"かん\"]],"
    " \"tokens\": [ {\"kind\":\"text\",\"text\":\"あ\"}, {\"kind\":\"ruby\",\"word\":\"漢\","
    "\"reading\":\"かん\"}, {\"kind\":\"text\",\"text\":\"い\"} ], \"sites\": [100, 108] },\n"
    "    { \"id\": 1, \"japanese\": [], \"furigana\": [], \"tokens\": [], \"sites\": [200] }\n"
    "  ],\n"
    "  \"siteToGroup\": { \"100\": 0, \"108\": 0, \"200\": 1 }\n"
    "}\n";

bool reasonHas(const std::string& reason, const char* needle) {
    return reason.find(needle) != std::string::npos;
}

// ---------------------------------------------------------------------------------------
// `patch/attach-lookup`：valid lookup / group（含空页 `japanese: []`）
// ---------------------------------------------------------------------------------------
void caseAttachLookup() {
    lift_test::g_current_case = "patch/attach-lookup";
    PluginPatchIndex index;
    std::string err;
    LIFT_CHECK(index.attach(toUtf8(fixtureDir()), &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK(index.available());
    LIFT_CHECK(index.reason().empty());

    PatchLookup hit;
    LIFT_CHECK(index.lookup("TEST01.BIN", 100, &hit));
    LIFT_CHECK_EQ_U32(hit.group_id, 0u);
    LIFT_CHECK_EQ_U32(hit.page, 0u);
    LIFT_CHECK(index.lookup("TEST01.BIN", 108, &hit));
    LIFT_CHECK_EQ_U32(hit.group_id, 0u);
    LIFT_CHECK(index.lookup("TEST01.BIN", 200, &hit));
    LIFT_CHECK_EQ_U32(hit.group_id, 1u);
    LIFT_CHECK_EQ_U32(hit.page, 1u);

    PatchGroup group;
    LIFT_CHECK(index.group("TEST01.BIN", 0, &group));
    LIFT_CHECK_EQ_U32(group.id, 0u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(group.japanese.size()), 2);
    if (group.japanese.size() == 2) {
        LIFT_CHECK(group.japanese[0] == "二つの世界が");
        LIFT_CHECK(group.japanese[1] == "して生まれた『");
    }
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(group.furigana.size()), 1);
    if (group.furigana.size() == 1) {
        LIFT_CHECK(group.furigana[0].first == "融合");
        LIFT_CHECK(group.furigana[0].second == "ゆうごう");
    }
    // ★ schema v2/v3 主字段：tokens **按基线页内行序** = text / ruby / text / line（⛔ 不是先 2 个 text 再 ruby）。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(group.tokens.size()), 4);
    if (group.tokens.size() == 4) {
        LIFT_CHECK(group.tokens[0].kind == lift::PatchToken::Kind::Text);
        LIFT_CHECK(group.tokens[0].text == "二つの世界が");
        LIFT_CHECK(group.tokens[1].kind == lift::PatchToken::Kind::Ruby);
        LIFT_CHECK(group.tokens[1].word == "融合");
        LIFT_CHECK(group.tokens[1].reading == "ゆうごう");
        LIFT_CHECK(group.tokens[2].kind == lift::PatchToken::Kind::Text);
        LIFT_CHECK(group.tokens[2].text == "して生まれた『");
        LIFT_CHECK(group.tokens[3].kind == lift::PatchToken::Kind::Line);
    }
    // ★ v3 字体元数据：页级 30 / 10 / global 主色 / 黑副色。
    LIFT_CHECK_EQ_U32(group.font.font_size, 30u);
    LIFT_CHECK_EQ_U32(group.font.ruby_size, 10u);
    LIFT_CHECK(group.font.main_color.kind == lift::PatchColor::Kind::Global);
    LIFT_CHECK_EQ_U32(group.font.main_color.global_int, 1015931u);
    LIFT_CHECK(group.font.sub_color.kind == lift::PatchColor::Kind::Literal);
    LIFT_CHECK_EQ_U32(group.font.sub_color.value, 0u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(group.sites.size()), 3);
    if (group.sites.size() == 3) {
        LIFT_CHECK_EQ_U32(group.sites[0], 100u);
        LIFT_CHECK_EQ_U32(group.sites[1], 108u);
        LIFT_CHECK_EQ_U32(group.sites[2], 116u);
    }

    // 空页：有 site 可查，但**没有日文字面量**（索引的诚实形态，不是"索引缺了"）。
    LIFT_CHECK(index.group("TEST01.BIN", 1, &group));
    LIFT_CHECK_EQ_U32(group.id, 1u);
    LIFT_CHECK(group.japanese.empty());
    LIFT_CHECK(group.furigana.empty());
    // 只有 line token 的页（`end-text-line` 的封口；不是空数组）。
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(group.tokens.size()), 1);
    if (group.tokens.size() == 1) LIFT_CHECK(group.tokens[0].kind == lift::PatchToken::Kind::Line);
    LIFT_CHECK_EQ_U32(group.font.font_size, 24u);
    LIFT_CHECK_EQ_U32(group.font.ruby_size, 8u);
    LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(group.sites.size()), 1);
    if (group.sites.size() == 1) LIFT_CHECK_EQ_U32(group.sites[0], 200u);
}

// ---------------------------------------------------------------------------------------
// `patch/miss-and-unknown`：pos 没命中 / 脚本不在名单 / id 越界 ⇒ false 但**不**标坏索引
// ---------------------------------------------------------------------------------------
void caseMissAndUnknown() {
    lift_test::g_current_case = "patch/miss-and-unknown";
    PluginPatchIndex index;
    std::string err;
    LIFT_CHECK(index.attach(toUtf8(fixtureDir()), &err));
    PatchLookup hit;
    PatchGroup group;
    LIFT_CHECK(!index.lookup("TEST01.BIN", 999, &hit));
    LIFT_CHECK(!index.lookup("TEST01.BIN", 0, &hit));
    LIFT_CHECK(!index.lookup("OTHER.BIN", 100, &hit));       // 不在 manifest
    LIFT_CHECK(!index.lookup("", 100, &hit));                // 空串
    LIFT_CHECK(!index.lookup("../TEST01.BIN", 100, &hit));   // 路径注入（名单里也没有）
    LIFT_CHECK(!index.lookup("adv-index/TEST01.BIN", 100, &hit));
    LIFT_CHECK(!index.group("TEST01.BIN", 2, &group));       // id 越界
    LIFT_CHECK(!index.group("TEST01.BIN", 999, &group));
    LIFT_CHECK(!index.group("OTHER.BIN", 0, &group));
    LIFT_CHECK(!index.group("", 0, &group));
    // ★ 这些都不是"索引坏了"：available 仍是 true，别的查询照常。
    LIFT_CHECK(index.available());
    LIFT_CHECK(index.reason().empty());
    LIFT_CHECK(index.lookup("TEST01.BIN", 100, &hit));
    LIFT_CHECK_EQ_U32(hit.group_id, 0u);
}

// ---------------------------------------------------------------------------------------
// `patch/lazy-parse`：attach 只读 manifest（坏逐脚本 JSON 也能先 attach 成功）
// ---------------------------------------------------------------------------------------
void caseLazyParse() {
    lift_test::g_current_case = "patch/lazy-parse";
    TempRoot temp;
    LIFT_CHECK(temp.ok);
    if (!temp.ok) return;
    LIFT_CHECK(copyFixture(temp.path));
    LIFT_CHECK(writeText(temp.path / "TEST01.BIN.json", "{ this is not json"));

    PluginPatchIndex index;
    std::string err;
    LIFT_CHECK(index.attach(toUtf8(temp.path), &err));
    LIFT_CHECK(index.available());  // 还没解析逐脚本
    PatchLookup hit;
    LIFT_CHECK(!index.lookup("TEST01.BIN", 100, &hit));
    LIFT_CHECK(!index.available());  // 第一次查询才发现并整份降级
    LIFT_CHECK(reasonHas(index.reason(), "TEST01.BIN.json"));
}

// ---------------------------------------------------------------------------------------
// `patch/bad-script-json`：坏 JSON ⇒ 整份不可用 + 点名文件；再 attach 好索引能恢复
// ---------------------------------------------------------------------------------------
void caseBadScriptJson() {
    lift_test::g_current_case = "patch/bad-script-json";
    TempRoot temp;
    LIFT_CHECK(temp.ok);
    if (!temp.ok) return;
    LIFT_CHECK(copyFixture(temp.path));
    LIFT_CHECK(writeText(temp.path / "TEST01.BIN.json", "{ \"script\": \"TEST01.BIN\", oops"));

    PluginPatchIndex index;
    std::string err;
    LIFT_CHECK(index.attach(toUtf8(temp.path), &err));
    PatchLookup hit;
    LIFT_CHECK(!index.lookup("TEST01.BIN", 100, &hit));
    LIFT_CHECK(!index.available());
    LIFT_CHECK(reasonHas(index.reason(), "TEST01.BIN.json"));
    // 之后所有查询都 false（⛔ 不半可用）。
    PatchGroup group;
    LIFT_CHECK(!index.group("TEST01.BIN", 0, &group));
    LIFT_CHECK(!index.lookup("TEST01.BIN", 108, &hit));
    // attach 一份好索引 ⇒ 恢复（attach 是重置点）。
    std::string err2;
    LIFT_CHECK(index.attach(toUtf8(fixtureDir()), &err2));
    LIFT_CHECK(index.available());
    LIFT_CHECK(index.lookup("TEST01.BIN", 100, &hit));
}

// ---------------------------------------------------------------------------------------
// `patch/missing-script-file`：manifest 列了但文件缺 ⇒ 整份不可用
// ---------------------------------------------------------------------------------------
void caseMissingScriptFile() {
    lift_test::g_current_case = "patch/missing-script-file";
    TempRoot temp;
    LIFT_CHECK(temp.ok);
    if (!temp.ok) return;
    LIFT_CHECK(copyFixture(temp.path));
    std::error_code ec;
    fs::remove(temp.path / "TEST01.BIN.json", ec);
    LIFT_CHECK(!ec);

    PluginPatchIndex index;
    std::string err;
    LIFT_CHECK(index.attach(toUtf8(temp.path), &err));
    PatchLookup hit;
    LIFT_CHECK(!index.lookup("TEST01.BIN", 100, &hit));
    LIFT_CHECK(!index.available());
    LIFT_CHECK(reasonHas(index.reason(), "TEST01.BIN.json"));
    LIFT_CHECK(reasonHas(index.reason(), "manifest"));
}

// ---------------------------------------------------------------------------------------
// `patch/field-types`：逐脚本字段类型 / 自洽错 ⇒ 整份不可用并点名文件
// ---------------------------------------------------------------------------------------
void caseFieldTypes() {
    lift_test::g_current_case = "patch/field-types";
    TempRoot temp;
    LIFT_CHECK(temp.ok);
    if (!temp.ok) return;
    LIFT_CHECK(writeText(temp.path / "manifest.json", kManifest));

    struct Variant {
        const char* what;
        const char* json;
    };
    const Variant variants[] = {
        {"script-mismatch",
         "{\"script\":\"OTHER.BIN\",\"pages\":[],\"siteToGroup\":{}}"},
        {"pages-not-array",
         "{\"script\":\"TEST01.BIN\",\"pages\":{},\"siteToGroup\":{}}"},
        {"id-not-index",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":3,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":[]}],\"siteToGroup\":{}}"},
        {"japanese-not-array",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":7,\"furigana\":[],"
         "\"tokens\":[],\"sites\":[]}],\"siteToGroup\":{}}"},
        {"furigana-not-pair",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],"
         "\"furigana\":[[\"a\"]],\"tokens\":[],\"sites\":[]}],\"siteToGroup\":{}}"},
        // ★ v2：tokens 缺失 / 形状错 / 未知 kind / 字段类型错都 ⇒ 整份不可用（⛔ 不按"空"兜底）。
        {"tokens-missing",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"sites\":[]}],\"siteToGroup\":{}}"},
        {"tokens-not-array",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":{},\"sites\":[]}],\"siteToGroup\":{}}"},
        {"token-not-object",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[7],\"sites\":[]}],\"siteToGroup\":{}}"},
        {"token-kind-unknown",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[{\"kind\":\"ruby2\"}],\"sites\":[]}],\"siteToGroup\":{}}"},
        {"token-text-not-string",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[{\"kind\":\"text\",\"text\":7}],\"sites\":[]}],\"siteToGroup\":{}}"},
        {"token-ruby-missing-reading",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[{\"kind\":\"ruby\",\"word\":\"a\"}],\"sites\":[]}],\"siteToGroup\":{}}"},
        // ★ v3：`font` 形状坏 / 字号 0 / 颜色 kind 未知 ⇒ 整份不可用（缺 font 则用缺省，不算坏）。
        {"font-bad-kind",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":[],\"font\":{\"fontSize\":24,\"rubySize\":8,"
         "\"mainColor\":{\"kind\":\"bgra\",\"value\":1},\"subColor\":{\"kind\":\"literal\",\"value\":0}}}],"
         "\"siteToGroup\":{}}"},
        {"font-size-zero",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":[],\"font\":{\"fontSize\":0,\"rubySize\":8,"
         "\"mainColor\":{\"kind\":\"literal\",\"value\":1},\"subColor\":{\"kind\":\"literal\",\"value\":0}}}],"
         "\"siteToGroup\":{}}"},
        {"font-missing-color",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":[],\"font\":{\"fontSize\":24,\"rubySize\":8,"
         "\"mainColor\":{\"kind\":\"literal\",\"value\":1}}}],\"siteToGroup\":{}}"},
        {"sites-not-array",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":\"x\"}],\"siteToGroup\":{}}"},
        {"bad-site-key",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":[]}],\"siteToGroup\":{\"0x64\":0}}"},
        {"site-group-out-of-range",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":[]}],\"siteToGroup\":{\"100\":1}}"},
        {"site-count-mismatch",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":[100]}],\"siteToGroup\":{}}"},
        {"site-group-mismatch",
         "{\"script\":\"TEST01.BIN\",\"pages\":[{\"id\":0,\"japanese\":[],\"furigana\":[],"
         "\"tokens\":[],\"sites\":[100]}],\"siteToGroup\":{\"100\":1}}"},
    };
    for (const Variant& v : variants) {
        std::printf("  [patch/field-types] variant=%s\n", v.what);
        LIFT_CHECK(writeText(temp.path / "TEST01.BIN.json", v.json));
        PluginPatchIndex index;
        std::string err;
        LIFT_CHECK(index.attach(toUtf8(temp.path), &err));
        LIFT_CHECK(index.available());  // 懒加载：attach 还没碰到坏脚本
        PatchLookup hit;
        LIFT_CHECK(!index.lookup("TEST01.BIN", 100, &hit));
        LIFT_CHECK(!index.available());
        LIFT_CHECK(reasonHas(index.reason(), "TEST01.BIN.json"));
    }
}

// ---------------------------------------------------------------------------------------
// `patch/bad-manifest`：缺 dir / 缺 manifest / 坏 JSON / schema / scripts / 名字 / mismatches
// ---------------------------------------------------------------------------------------
void caseBadManifest() {
    lift_test::g_current_case = "patch/bad-manifest";
    TempRoot temp;
    LIFT_CHECK(temp.ok);
    if (!temp.ok) return;

    // 缺 dir：attach false + reason（lookup 之后也 false）。
    {
        PluginPatchIndex index;
        std::string err;
        LIFT_CHECK(!index.attach(toUtf8(temp.path / "no-such-dir"), &err));
        LIFT_CHECK(!err.empty());
        LIFT_CHECK(!index.available());
        LIFT_CHECK(reasonHas(index.reason(), "不存在"));
        PatchLookup hit;
        LIFT_CHECK(!index.lookup("TEST01.BIN", 100, &hit));
    }
    // 空 dir：manifest.json 不缺（目录在）但清单不在。
    {
        const fs::path dir = temp.path / "empty";
        std::error_code ec;
        fs::create_directories(dir, ec);
        LIFT_CHECK(!ec);
        PluginPatchIndex index;
        std::string err;
        LIFT_CHECK(!index.attach(toUtf8(dir), &err));
        LIFT_CHECK(!index.available());
        LIFT_CHECK(reasonHas(index.reason(), "manifest.json"));
    }
    // 空串：没有索引目录。
    {
        PluginPatchIndex index;
        std::string err;
        LIFT_CHECK(!index.attach("", &err));
        LIFT_CHECK(!index.available());
        PatchLookup hit;
        LIFT_CHECK(!index.lookup("TEST01.BIN", 100, &hit));
    }

    struct Variant {
        const char* what;
        const char* json;
        const char* needle;
    };
    const Variant variants[] = {
        {"bad-json", "{ oops", "JSON 解析失败"},
        {"schema-1", "{\"schemaVersion\":1,\"scripts\":[],\"mismatches\":[]}", "schemaVersion"},
        {"schema-2", "{\"schemaVersion\":2,\"scripts\":[],\"mismatches\":[]}", "schemaVersion"},
        {"scripts-not-array", "{\"schemaVersion\":3,\"scripts\":{},\"mismatches\":[]}", "scripts"},
        {"script-name-missing",
         "{\"schemaVersion\":3,\"scripts\":[{\"pages\":0}],\"mismatches\":[]}", "name"},
        {"script-name-traversal",
         "{\"schemaVersion\":3,\"scripts\":[{\"name\":\"../evil.BIN\"}],\"mismatches\":[]}",
         "非法脚本名"},
        {"script-name-separator",
         "{\"schemaVersion\":3,\"scripts\":[{\"name\":\"a/b.BIN\"}],\"mismatches\":[]}",
         "非法脚本名"},
        {"script-name-duplicate",
         "{\"schemaVersion\":3,\"scripts\":[{\"name\":\"A.BIN\"},{\"name\":\"A.BIN\"}],"
         "\"mismatches\":[]}",
         "重复"},
        {"mismatches-not-array",
         "{\"schemaVersion\":3,\"scripts\":[],\"mismatches\":{}}", "mismatches"},
        {"mismatch-entry-not-object",
         "{\"schemaVersion\":3,\"scripts\":[],\"mismatches\":[7]}", "mismatches"},
        {"mismatch-script-not-string",
         "{\"schemaVersion\":3,\"scripts\":[],\"mismatches\":[{\"script\":7}]}", "script"},
    };
    for (const Variant& v : variants) {
        std::printf("  [patch/bad-manifest] variant=%s\n", v.what);
        const fs::path dir = temp.path / v.what;
        LIFT_CHECK(writeText(dir / "manifest.json", v.json));
        PluginPatchIndex index;
        std::string err;
        LIFT_CHECK(!index.attach(toUtf8(dir), &err));
        LIFT_CHECK(!err.empty());
        LIFT_CHECK(!index.available());
        LIFT_CHECK(reasonHas(index.reason(), v.needle));
        PatchLookup hit;
        LIFT_CHECK(!index.lookup("TEST01.BIN", 100, &hit));
    }
}

// ---------------------------------------------------------------------------------------
// `patch/mismatches`：非空 mismatch ⇒ available 仍 true，但 reason 记下"这些脚本没有索引"
// ---------------------------------------------------------------------------------------
void caseMismatches() {
    lift_test::g_current_case = "patch/mismatches";
    TempRoot temp;
    LIFT_CHECK(temp.ok);
    if (!temp.ok) return;
    LIFT_CHECK(writeText(temp.path / "manifest.json",
                         "{\"schemaVersion\":3,"
                         "\"scripts\":[{\"name\":\"TEST01.BIN\"}],"
                         "\"mismatches\":[{\"script\":\"BROKEN.BIN\",\"basePages\":3,"
                         "\"resultPages\":4,\"reason\":\"page-count\"}]}"));
    LIFT_CHECK(writeText(temp.path / "TEST01.BIN.json", kScript));
    PluginPatchIndex index;
    std::string err;
    LIFT_CHECK(index.attach(toUtf8(temp.path), &err));
    LIFT_CHECK(index.available());
    LIFT_CHECK(reasonHas(index.reason(), "mismatch"));
    LIFT_CHECK(reasonHas(index.reason(), "BROKEN.BIN"));
    PatchLookup hit;
    LIFT_CHECK(index.lookup("TEST01.BIN", 100, &hit));
    LIFT_CHECK_EQ_U32(hit.group_id, 0u);
    // mismatch 的脚本不在 scripts 名单 ⇒ 查它只是"没有"，不进一步标坏。
    LIFT_CHECK(!index.lookup("BROKEN.BIN", 100, &hit));
    LIFT_CHECK(index.available());
}

// ---------------------------------------------------------------------------------------
// `patch/adv-layout`：manifest 的可选 `advLayout`（ADV 文本层几何 + 默认层规则）
// ---------------------------------------------------------------------------------------
void caseAdvLayout() {
    lift_test::g_current_case = "patch/adv-layout";
    TempRoot temp;
    LIFT_CHECK(temp.ok);
    if (!temp.ok) return;
    LIFT_CHECK(writeText(temp.path / "manifest.json",
                         "{\"schemaVersion\":3,"
                         "\"scripts\":[{\"name\":\"TEST01.BIN\",\"pages\":2}],"
                         "\"mismatches\":[],"
                         "\"advLayout\":{"
                         "\"layerRule\":{\"globalInt\":0,\"equals\":6,\"whenTrue\":8,\"whenFalse\":1},"
                         "\"layers\":{"
                         "\"1\":{\"layer\":1,\"x\":190,\"y\":557,\"w\":880,\"h\":148,"
                         "\"originX\":36,\"originY\":15,\"alignMode\":0,\"alignBase\":0,"
                         "\"textRight\":846,\"textBottom\":145},"
                         "\"8\":{\"layer\":8,\"x\":0,\"y\":0,\"w\":1280,\"h\":720,"
                         "\"originX\":140,\"originY\":16,\"alignMode\":1,\"alignBase\":500}}}}"));
    LIFT_CHECK(writeText(temp.path / "TEST01.BIN.json", kScript));
    PluginPatchIndex index;
    std::string err;
    LIFT_CHECK(index.attach(toUtf8(temp.path), &err));
    LIFT_CHECK(index.available());
    lift::PatchAdvLayout layout;
    LIFT_CHECK(index.advLayout(&layout));
    LIFT_CHECK(layout.valid);
    LIFT_CHECK(layout.has_rule);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(layout.global_int), 0u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(layout.equals), 6u);
    LIFT_CHECK_EQ_U32(layout.when_true, 8u);
    LIFT_CHECK_EQ_U32(layout.when_false, 1u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(layout.layers.size()), 2u);
    // `textRight` / `textBottom`（`0x1c1` 的宽 / 高拷贝）是**可选**字段：层 1 有、层 8 没有。
    {
        const lift::PatchAdvLayer* one = nullptr;
        const lift::PatchAdvLayer* eight = nullptr;
        for (const lift::PatchAdvLayer& item : layout.layers) {
            if (item.layer == 1u) one = &item;
            if (item.layer == 8u) eight = &item;
        }
        LIFT_CHECK(one != nullptr);
        LIFT_CHECK(eight != nullptr);
        if (one != nullptr) {
            LIFT_CHECK(one->has_text_right);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(one->text_right), 846u);
            LIFT_CHECK(one->has_text_bottom);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(one->text_bottom), 145u);
        }
        if (eight != nullptr) {
            // 层 8 没被 `0x1c1` 写过 ⇒ ⛔ 不补 0（"没写"≠"右界 0"）。
            LIFT_CHECK(!eight->has_text_right);
            LIFT_CHECK(!eight->has_text_bottom);
        }
    }
    // 坏 `advLayout` 不判整份索引坏：几何块拿不到，lookup 照旧可用。
    LIFT_CHECK(writeText(temp.path / "manifest.json",
                         "{\"schemaVersion\":3,"
                         "\"scripts\":[{\"name\":\"TEST01.BIN\",\"pages\":2}],"
                         "\"mismatches\":[],\"advLayout\":{\"layers\":\"bad\"}}"));
    PluginPatchIndex degraded;
    LIFT_CHECK(degraded.attach(toUtf8(temp.path), &err));
    LIFT_CHECK(degraded.available());
    LIFT_CHECK(!degraded.advLayout(&layout));
    PatchLookup hit;
    LIFT_CHECK(degraded.lookup("TEST01.BIN", 100, &hit));
    // `textRight` 类型坏 ⇒ 只当"没写"（该层仍有效、仍然有 `w`），⛔ 不判这一层坏。
    LIFT_CHECK(writeText(temp.path / "manifest.json",
                         "{\"schemaVersion\":3,"
                         "\"scripts\":[{\"name\":\"TEST01.BIN\",\"pages\":2}],"
                         "\"mismatches\":[],"
                         "\"advLayout\":{\"layers\":{"
                         "\"1\":{\"layer\":1,\"x\":190,\"y\":557,\"w\":880,\"h\":148,"
                         "\"originX\":36,\"originY\":15,\"alignMode\":0,\"alignBase\":0,"
                         "\"textRight\":\"846\"}}}}"));
    PluginPatchIndex badText;
    LIFT_CHECK(badText.attach(toUtf8(temp.path), &err));
    lift::PatchAdvLayout badLayout;
    LIFT_CHECK(badText.advLayout(&badLayout));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(badLayout.layers.size()), 1u);
    if (!badLayout.layers.empty()) {
        LIFT_CHECK(!badLayout.layers[0].has_text_right);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(badLayout.layers[0].w), 880u);
    }
}

}  // namespace

int main() {
    caseAttachLookup();
    caseMissAndUnknown();
    caseLazyParse();
    caseBadScriptJson();
    caseMissingScriptFile();
    caseFieldTypes();
    caseBadManifest();
    caseMismatches();
    caseAdvLayout();
    return lift_test::finish("plugin-patch-index");
}
