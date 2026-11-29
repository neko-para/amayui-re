// emulator-lift · `ctx.patch` 的宿主索引实现（manifest 白名单 + 逐脚本懒加载 + 缓存）
//
// 口径见头注释。本文件是 `src/plugin/` 下**两个** include `<nlohmann/json.hpp>` 的 TU 之一
// （另一个是 `plugin_config.cpp`）；头是 PIMPL，别的 TU 只 include `plugin/plugin_patch_index.h`。
#include "plugin/plugin_patch_index.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "runtime/host_encoding.h"

namespace lift::plugin {

namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

// ★ 上限只防"坏文件把宿主吃光"，不是 schema 的一部分：真实 manifest 40 KB 量级、最大逐脚本
//   ~640 KB（schema v3 的 tokens + 每页 font；`dist/adv-overlay/manifest.json` 的 totals）。给足两个数量级余量。
constexpr std::uintmax_t kMaxManifestBytes = 16ull * 1024ull * 1024ull;
constexpr std::uintmax_t kMaxScriptBytes = 64ull * 1024ull * 1024ull;

fs::path pathFromUtf8(const std::string& text) {
#ifdef _WIN32
    return fs::path(lift::utf8ToWide(text));
#else
    return fs::path(text);
#endif
}

std::string pathToUtf8(const fs::path& p) {
#ifdef _WIN32
    return lift::wideToUtf8(p.wstring().c_str());
#else
    return p.string();
#endif
}

// manifest 里的脚本名会拼进 `<dir>/<name>.json` ⇒ 只收**纯文件名**（⛔ 不认分隔符 / 盘符 /
// `.` / `..` / 控制字节）。这是"插件不能传任意路径"的第二道门（第一道 = manifest 白名单）。
bool validScriptName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    if (name.size() > 255) return false;
    for (const unsigned char c : name) {
        if (c == 0 || c < 0x20 || c == 0x7f) return false;
        if (c == '/' || c == '\\' || c == ':') return false;
    }
    return true;
}

bool readWholeFile(const fs::path& file, std::uintmax_t cap, std::string* out, std::string* why) {
    std::error_code ec;
    const fs::file_status st = fs::status(file, ec);
    if (ec) {
        *why = "无法检查文件（" + ec.message() + "）";
        return false;
    }
    if (!fs::exists(st)) {
        *why = "文件不存在";
        return false;
    }
    if (!fs::is_regular_file(st)) {
        *why = "不是普通文件";
        return false;
    }
    const std::uintmax_t size = fs::file_size(file, ec);
    if (!ec && size > cap) {
        *why = "文件太大（" + std::to_string(size) + " 字节，上限 " + std::to_string(cap) + "）";
        return false;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        *why = "读不到文件（I/O / 权限）";
        return false;
    }
    out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (in.bad()) {
        *why = "读文件失败（I/O）";
        return false;
    }
    if (out->size() > cap) {
        *why = "文件太大（上限 " + std::to_string(cap) + " 字节）";
        return false;
    }
    return true;
}

// JSON 整数 → uint32。⛔ 不收负数 / 小数 / 超界 / 字符串化数字（坏索引要**响亮**）。
bool jsonU32(const json& j, std::uint32_t* out) {
    if (!j.is_number_integer()) return false;
    if (j.is_number_unsigned()) {
        const std::uint64_t v = j.get<std::uint64_t>();
        if (v > 0xFFFFFFFFull) return false;
        *out = static_cast<std::uint32_t>(v);
        return true;
    }
    const std::int64_t v = j.get<std::int64_t>();
    if (v < 0 || v > 0xFFFFFFFFll) return false;
    *out = static_cast<std::uint32_t>(v);
    return true;
}

// `siteToGroup` 的键 = 十进制 pos。只认纯数字（`String(pos)` 的形状）；重复数值键 ⇒ 不自洽。
bool parseSiteKey(const std::string& key, std::uint32_t* out) {
    if (key.empty() || key.size() > 10) return false;
    std::uint64_t v = 0;
    for (const char c : key) {
        if (c < '0' || c > '9') return false;
        v = v * 10ull + static_cast<std::uint64_t>(c - '0');
        if (v > 0xFFFFFFFFull) return false;
    }
    *out = static_cast<std::uint32_t>(v);
    return true;
}

struct Page {
    std::uint32_t id = 0;
    std::vector<std::string> japanese;
    std::vector<std::pair<std::string, std::string>> furigana;
    std::vector<lift::PatchToken> tokens;
    lift::PatchFont font;
    std::vector<std::uint32_t> sites;
};

struct ScriptIndex {
    std::string script;
    lift::PatchFont font;
    std::vector<Page> pages;
    std::map<std::uint32_t, std::uint32_t> site_to_group;
};

// JSON 整数 → int32（⛔ 不收字符串化数字 / 小数；坏字段 = 这一整块不要）。
bool jsonI32(const json& j, std::int32_t* out) {
    if (!j.is_number_integer()) return false;
    const std::int64_t v = j.is_number_unsigned() ? static_cast<std::int64_t>(j.get<std::uint64_t>())
                                                  : j.get<std::int64_t>();
    if (v < -2147483647ll - 1 || v > 2147483647ll) return false;
    *out = static_cast<std::int32_t>(v);
    return true;
}

// `advLayout` 是**可选**字段（schema 仍是 2）：形状不符 ⇒ `valid=false`（⛔ 不因此判整份索引坏）。
bool parseAdvLayoutJson(const json& doc, lift::PatchAdvLayout* out) {
    *out = lift::PatchAdvLayout{};
    if (!doc.contains("advLayout") || !doc["advLayout"].is_object()) return false;
    const json& block = doc["advLayout"];
    lift::PatchAdvLayout parsed;
    if (block.contains("layerRule") && block["layerRule"].is_object()) {
        const json& rule = block["layerRule"];
        std::int32_t global_int = 0;
        std::int32_t equals = 0;
        std::uint32_t when_true = 0;
        std::uint32_t when_false = 0;
        const bool ok = rule.contains("globalInt") && jsonI32(rule["globalInt"], &global_int) &&
                        rule.contains("equals") && jsonI32(rule["equals"], &equals) &&
                        rule.contains("whenTrue") && jsonU32(rule["whenTrue"], &when_true) &&
                        rule.contains("whenFalse") && jsonU32(rule["whenFalse"], &when_false);
        if (ok) {
            parsed.has_rule = true;
            parsed.global_int = global_int;
            parsed.equals = equals;
            parsed.when_true = when_true;
            parsed.when_false = when_false;
        }
    }
    if (!block.contains("layers") || !block["layers"].is_object()) return false;
    for (auto it = block["layers"].begin(); it != block["layers"].end(); ++it) {
        if (!it.value().is_object()) continue;
        const json& src = it.value();
        lift::PatchAdvLayer layer;
        const bool ok = src.contains("layer") && jsonU32(src["layer"], &layer.layer) &&
                        src.contains("x") && jsonI32(src["x"], &layer.x) &&
                        src.contains("y") && jsonI32(src["y"], &layer.y) &&
                        src.contains("w") && jsonI32(src["w"], &layer.w) &&
                        src.contains("h") && jsonI32(src["h"], &layer.h) &&
                        src.contains("originX") && jsonI32(src["originX"], &layer.origin_x) &&
                        src.contains("originY") && jsonI32(src["originY"], &layer.origin_y) &&
                        src.contains("alignMode") && jsonI32(src["alignMode"], &layer.align_mode) &&
                        src.contains("alignBase") && jsonI32(src["alignBase"], &layer.align_base);
        if (!ok || layer.w <= 0 || layer.h <= 0) continue;
        // ★ `textRight` / `textBottom`（`0x1c1` 的宽 / 高拷贝）是**可选**字段：
        //   该层没被 `0x1c1` 写过（如层 8）⇒ 没有这两个键。坏类型 ⇒ **不**判这一层坏，
        //   只当"没写"（消费方退回 `w` / `h`）—— 它们是几何的**附加**信息，不是索引的骨架。
        std::int32_t text_right = 0;
        if (src.contains("textRight") && jsonI32(src["textRight"], &text_right)) {
            layer.text_right = text_right;
            layer.has_text_right = true;
        }
        std::int32_t text_bottom = 0;
        if (src.contains("textBottom") && jsonI32(src["textBottom"], &text_bottom)) {
            layer.text_bottom = text_bottom;
            layer.has_text_bottom = true;
        }
        parsed.layers.push_back(layer);
    }
    if (parsed.layers.empty()) return false;
    parsed.valid = true;
    *out = std::move(parsed);
    return true;
}

/**
 * 解析一个颜色设置（`font.mainColor` / `subColor`）。
 *
 * 形状（schema v3）：`{kind:"literal",value}`（操作数原值，脚本侧 0xRRGGBB）或
 * `{kind:"global",globalInt}`（guest global id）。⛔ 构建期已经决定**不折算 RGB**，
 * 所以在宿主这里也不需要（也不允许）猜字节序。
 */
bool parseColorJson(const json& j, const std::string& where, lift::PatchColor* out, std::string* why) {
    if (!j.is_object()) {
        *why = where + " 必须是对象";
        return false;
    }
    if (!j.contains("kind") || !j["kind"].is_string()) {
        *why = where + ".kind 必须是字符串";
        return false;
    }
    const std::string kind = j["kind"].get<std::string>();
    lift::PatchColor color;
    if (kind == "literal") {
        std::uint32_t value = 0;
        if (!j.contains("value") || !jsonU32(j["value"], &value)) {
            *why = where + ".value 必须是 0..0xFFFFFF 的整数（kind=literal）";
            return false;
        }
        if (value > 0xFFFFFFu) {
            *why = where + ".value 超出 24 位颜色（kind=literal）";
            return false;
        }
        color.kind = lift::PatchColor::Kind::Literal;
        color.value = value;
    } else if (kind == "global") {
        std::uint32_t global_int = 0;
        if (!j.contains("globalInt") || !jsonU32(j["globalInt"], &global_int)) {
            *why = where + ".globalInt 必须是 0..0xFFFFFFFF 的整数（kind=global）";
            return false;
        }
        color.kind = lift::PatchColor::Kind::Global;
        color.global_int = global_int;
    } else {
        *why = where + ".kind 必须是 \"literal\" 或 \"global\"（收到 `" + kind + "`）";
        return false;
    }
    *out = color;
    return true;
}

/**
 * 解析一份字体元数据（schema v3；script 级与每页各一份，四个字段都必填）。
 *
 * ★ 缺字段 / 类型错 ⇒ 整份索引坏（⛔ 不按缺省兜底）：缺省只在**生成器**那一侧补，
 *   宿主读到的必须是显式值 —— 否则"v3 但少字段"会静默用 24/8/白/黑 盖掉游戏设置。
 */
bool parseFontJson(const json& j, const std::string& where, lift::PatchFont* out, std::string* why) {
    if (!j.is_object()) {
        *why = where + " 必须是对象";
        return false;
    }
    lift::PatchFont font;
    std::uint32_t size = 0;
    if (!j.contains("fontSize") || !jsonU32(j["fontSize"], &size) || size == 0 || size > 4096) {
        *why = where + ".fontSize 必须是 1..4096 的整数";
        return false;
    }
    font.font_size = size;
    if (!j.contains("rubySize") || !jsonU32(j["rubySize"], &size) || size == 0 || size > 4096) {
        *why = where + ".rubySize 必须是 1..4096 的整数";
        return false;
    }
    font.ruby_size = size;
    if (!j.contains("mainColor")) {
        *why = where + ".mainColor 缺失";
        return false;
    }
    if (!parseColorJson(j["mainColor"], where + ".mainColor", &font.main_color, why)) return false;
    if (!j.contains("subColor")) {
        *why = where + ".subColor 缺失";
        return false;
    }
    if (!parseColorJson(j["subColor"], where + ".subColor", &font.sub_color, why)) return false;
    *out = std::move(font);
    return true;
}

}  // namespace

struct PluginPatchIndex::Impl {
    bool available = false;
    std::string reason;
    fs::path dir;
    std::string dir_utf8;
    std::set<std::string> scripts;  // manifest 白名单（唯一允许的脚本名）
    // manifest 的可选 `advLayout`（ADV 文本层几何 + 默认层规则）。`valid=false` = 没有 / 形状不符。
    lift::PatchAdvLayout layout;
    // ★ 懒加载缓存：`std::map`（不透明指针）⇒ 解析过的脚本只留一份；`attach` 失败会清空。
    std::map<std::string, std::unique_ptr<ScriptIndex>> cache;

    // 懒加载（定义在 `parseScriptIndex` 之后：只有成功解析的脚本才进缓存）。
    const ScriptIndex* load(const std::string& script);

    void fail(const std::string& why) {
        available = false;
        reason = why;
        cache.clear();
    }
};

PluginPatchIndex::PluginPatchIndex() : impl_(std::make_unique<Impl>()) {}
PluginPatchIndex::~PluginPatchIndex() = default;

bool PluginPatchIndex::attach(const std::string& dir, std::string* err) {
    impl_ = std::make_unique<Impl>();
    Impl& s = *impl_;
    auto fail_attach = [&](const std::string& why) {
        s.fail(why);
        if (err != nullptr) *err = why;
        return false;
    };
    if (dir.empty()) return fail_attach("没有索引目录（--overlay-index 为空）");
    s.dir = pathFromUtf8(dir);
    s.dir_utf8 = pathToUtf8(s.dir);

    std::error_code ec;
    const fs::file_status dst = fs::status(s.dir, ec);
    if (ec) {
        if (ec == std::errc::no_such_file_or_directory) {
            return fail_attach(s.dir_utf8 + ": 索引目录不存在");
        }
        return fail_attach(s.dir_utf8 + ": 无法检查索引目录（" + ec.message() + "）");
    }
    if (!fs::exists(dst)) return fail_attach(s.dir_utf8 + ": 索引目录不存在");
    if (!fs::is_directory(dst)) return fail_attach(s.dir_utf8 + ": 不是目录");

    const fs::path manifest = s.dir / "manifest.json";
    const std::string manifest_utf8 = pathToUtf8(manifest);
    std::string text;
    std::string why;
    if (!readWholeFile(manifest, kMaxManifestBytes, &text, &why)) {
        return fail_attach(manifest_utf8 + ": " + why + "（缺清单 ⇒ 先跑 `pnpm tools adv-overlay-index gen --write`）");
    }

    json doc;
    try {
        doc = json::parse(text);
    } catch (const json::parse_error& e) {
        return fail_attach(manifest_utf8 + ": JSON 解析失败（byte " + std::to_string(e.byte) + "）：" + e.what());
    } catch (const std::exception& e) {
        return fail_attach(manifest_utf8 + ": JSON 解析失败：" + e.what());
    }
    if (!doc.is_object()) return fail_attach(manifest_utf8 + ": 顶层必须是对象");
    if (!doc.contains("schemaVersion") || !doc["schemaVersion"].is_number_integer() ||
        doc["schemaVersion"].get<std::int64_t>() != 3) {
        return fail_attach(manifest_utf8 +
                           ": `schemaVersion` 必须是数字 3（v3 每页带 `tokens`（含 line）/ `font`）");
    }
    if (!doc.contains("scripts") || !doc["scripts"].is_array()) {
        return fail_attach(manifest_utf8 + ": `scripts` 必须是数组");
    }
    for (const json& entry : doc["scripts"]) {
        if (!entry.is_object() || !entry.contains("name") || !entry["name"].is_string()) {
            return fail_attach(manifest_utf8 + ": `scripts[]` 的每一项都必须是带字符串 `name` 的对象");
        }
        const std::string name = entry["name"].get<std::string>();
        if (!validScriptName(name)) {
            return fail_attach(manifest_utf8 + ": 非法脚本名 `" + name + "`（只认纯文件名）");
        }
        if (!s.scripts.insert(name).second) {
            return fail_attach(manifest_utf8 + ": 脚本名重复 `" + name + "`");
        }
    }

    // `mismatches`：页数不等的脚本**不产索引**。当前全量 453 支为 0；非 0 时索引仍可用
    // （列出来的脚本都完整），但 reason 要如实记下来（调用方 warn / 插件展示）。
    std::size_t mismatches = 0;
    std::string first_mismatch;
    if (doc.contains("mismatches")) {
        if (!doc["mismatches"].is_array()) return fail_attach(manifest_utf8 + ": `mismatches` 必须是数组");
        mismatches = doc["mismatches"].size();
        for (const json& entry : doc["mismatches"]) {
            if (!entry.is_object()) {
                return fail_attach(manifest_utf8 + ": `mismatches[]` 的每一项都必须是对象");
            }
            if (entry.contains("script")) {
                if (!entry["script"].is_string()) {
                    return fail_attach(manifest_utf8 + ": `mismatches[].script` 必须是字符串");
                }
                if (first_mismatch.empty()) first_mismatch = entry["script"].get<std::string>();
            }
        }
    }
    if (mismatches != 0) {
        std::string reason = "索引清单有 " + std::to_string(mismatches) + " 支脚本页数不等（mismatch）";
        if (!first_mismatch.empty()) reason += "，例如 `" + first_mismatch + "`";
        reason += "；这些脚本没有索引（其余脚本可查）";
        s.reason = std::move(reason);
    }

    // ★ 可选：ADV 文本层几何（`advLayout`）。坏形状**不**判整份索引坏 —— 它只是插件的一个
    //   "自动定位"输入，缺了插件退回 `adv.rect`（显式覆盖）或干脆不画。
    parseAdvLayoutJson(doc, &s.layout);

    s.available = true;
    return true;
}

bool PluginPatchIndex::available() const { return impl_ != nullptr && impl_->available; }

std::string PluginPatchIndex::reason() const {
    if (impl_ == nullptr) return {};
    return impl_->reason;
}

namespace {

// 对象成员必须是字符串（⛔ 不收数字 / null / 数组）。
bool jsonStringField(const json& obj, const char* key, std::string* out) {
    if (!obj.contains(key) || !obj[key].is_string()) return false;
    *out = obj[key].get<std::string>();
    return true;
}

// 逐脚本 JSON 的**整份**校验：任何字段类型 / 范围 / 自洽错都返回 false + `why`（调用方把整份索引
// 标成不可用并点名文件）。⛔ 不"跳过坏条目"—— 那会造出"看起来能用、其实少一页"的半索引。
bool parseScriptIndex(const json& doc, const std::string& script, const std::string& where,
                      ScriptIndex* out, std::string* why) {
    *why = where + ": ";
    if (!doc.is_object()) {
        *why += "顶层必须是对象";
        return false;
    }
    if (!doc.contains("script") || !doc["script"].is_string()) {
        *why += "`script` 必须是字符串";
        return false;
    }
    if (doc["script"].get<std::string>() != script) {
        *why += "`script` 与文件名不符（" + doc["script"].get<std::string>() + "）";
        return false;
    }
    if (!doc.contains("pages") || !doc["pages"].is_array()) {
        *why += "`pages` 必须是数组";
        return false;
    }
    if (!doc.contains("siteToGroup") || !doc["siteToGroup"].is_object()) {
        *why += "`siteToGroup` 必须是对象";
        return false;
    }

    ScriptIndex parsed;
    parsed.script = script;
    // ★ v3：script 级字体元数据（**可选**；生成器一定会写，手工 / 旧夹具可缺 ⇒ 用引擎缺省）。
    //   形状**存在但坏** ⇒ 整份坏（⛔ 不静默降级）。插件拿到的是**每页**的 `font`。
    if (doc.contains("font")) {
        std::string font_why;
        if (!parseFontJson(doc["font"], "font", &parsed.font, &font_why)) {
            *why += font_why;
            return false;
        }
    }
    parsed.pages.reserve(doc["pages"].size());
    for (std::size_t i = 0; i < doc["pages"].size(); ++i) {
        const json& jp = doc["pages"][i];
        if (!jp.is_object()) {
            *why += "pages[" + std::to_string(i) + "] 必须是对象";
            return false;
        }
        Page page;
        if (!jp.contains("id") || !jsonU32(jp["id"], &page.id)) {
            *why += "pages[" + std::to_string(i) + "].id 必须是 0..0xFFFFFFFF 的整数";
            return false;
        }
        // ★ 索引的不变量：`id` 是 `pages` 下标（空页已跳过 ⇒ 不是物理页号）。不是 ⇒ 整份坏。
        if (page.id != i) {
            *why += "pages[" + std::to_string(i) + "].id 必须是数组下标（" + std::to_string(page.id) + "）";
            return false;
        }
        if (!jp.contains("japanese") || !jp["japanese"].is_array()) {
            *why += "pages[" + std::to_string(i) + "].japanese 必须是数组";
            return false;
        }
        page.japanese.reserve(jp["japanese"].size());
        for (const json& jt : jp["japanese"]) {
            if (!jt.is_string()) {
                *why += "pages[" + std::to_string(i) + "].japanese 的每一项必须是字符串";
                return false;
            }
            page.japanese.push_back(jt.get<std::string>());
        }
        if (!jp.contains("furigana") || !jp["furigana"].is_array()) {
            *why += "pages[" + std::to_string(i) + "].furigana 必须是数组";
            return false;
        }
        page.furigana.reserve(jp["furigana"].size());
        for (const json& jf : jp["furigana"]) {
            if (!jf.is_array() || jf.size() != 2 || !jf[0].is_string() || !jf[1].is_string()) {
                *why += "pages[" + std::to_string(i) + "].furigana 的每一项必须是 [主词, よみ] 两个字符串";
                return false;
            }
            page.furigana.emplace_back(jf[0].get<std::string>(), jf[1].get<std::string>());
        }
        // ★ v2 主字段：按基线页内行序的片段。⛔ 不收 v1（`schemaVersion` 已在 attach 挡掉），
        //   ⛔ 不"缺了就当空"—— 那会让插件静默丢词（正是本 schema 要修的 bug）。
        if (!jp.contains("tokens") || !jp["tokens"].is_array()) {
            *why += "pages[" + std::to_string(i) + "].tokens 必须是数组（schema v2）";
            return false;
        }
        page.tokens.reserve(jp["tokens"].size());
        for (std::size_t t = 0; t < jp["tokens"].size(); ++t) {
            const json& jt = jp["tokens"][t];
            const std::string where_token =
                "pages[" + std::to_string(i) + "].tokens[" + std::to_string(t) + "]";
            if (!jt.is_object()) {
                *why += where_token + " 必须是对象";
                return false;
            }
            std::string kind;
            if (!jsonStringField(jt, "kind", &kind)) {
                *why += where_token + ".kind 必须是字符串";
                return false;
            }
            lift::PatchToken token;
            if (kind == "text") {
                token.kind = lift::PatchToken::Kind::Text;
                if (!jsonStringField(jt, "text", &token.text)) {
                    *why += where_token + ".text 必须是字符串（kind=text）";
                    return false;
                }
            } else if (kind == "ruby") {
                token.kind = lift::PatchToken::Kind::Ruby;
                if (!jsonStringField(jt, "word", &token.word) ||
                    !jsonStringField(jt, "reading", &token.reading)) {
                    *why += where_token + ".word / .reading 必须是字符串（kind=ruby）";
                    return false;
                }
            } else if (kind == "line") {
                // v3：`end-text-line` 的行封口符号；没有字符字段（多出来的字段忽略）。
                token.kind = lift::PatchToken::Kind::Line;
            } else {
                *why += where_token + ".kind 必须是 \"text\" / \"ruby\" / \"line\"（收到 `" + kind + "`）";
                return false;
            }
            page.tokens.push_back(std::move(token));
        }
        if (!jp.contains("sites") || !jp["sites"].is_array()) {
            *why += "pages[" + std::to_string(i) + "].sites 必须是数组";
            return false;
        }
        page.sites.reserve(jp["sites"].size());
        for (const json& js : jp["sites"]) {
            std::uint32_t pos = 0;
            if (!jsonU32(js, &pos)) {
                *why += "pages[" + std::to_string(i) + "].sites 的每一项必须是 0..0xFFFFFFFF 的整数";
                return false;
            }
            page.sites.push_back(pos);
        }
        // ★ v3：每页字体元数据（**可选**；生成器一定写，缺 ⇒ 引擎缺省；存在但坏 ⇒ 整份坏）。
        if (jp.contains("font")) {
            std::string font_why;
            if (!parseFontJson(jp["font"], "pages[" + std::to_string(i) + "].font", &page.font,
                               &font_why)) {
                *why += font_why;
                return false;
            }
        }
        parsed.pages.push_back(std::move(page));
    }

    std::size_t listed_sites = 0;
    for (const Page& page : parsed.pages) listed_sites += page.sites.size();
    for (const auto& member : doc["siteToGroup"].items()) {
        std::uint32_t pos = 0;
        if (!parseSiteKey(member.key(), &pos)) {
            *why += "siteToGroup 的键必须是十进制 pos（收到 `" + member.key() + "`）";
            return false;
        }
        std::uint32_t group_id = 0;
        if (!jsonU32(member.value(), &group_id) || group_id >= parsed.pages.size()) {
            *why += "siteToGroup[\"" + member.key() + "\"] 必须是 < pages 长度的整数";
            return false;
        }
        if (!parsed.site_to_group.emplace(pos, group_id).second) {
            *why += "siteToGroup 有重复的 pos（" + std::to_string(pos) + "）";
            return false;
        }
    }
    if (parsed.site_to_group.size() != listed_sites) {
        *why += "siteToGroup 与 pages[].sites 数量不等（" +
                std::to_string(parsed.site_to_group.size()) + " / " + std::to_string(listed_sites) + "）";
        return false;
    }
    for (const Page& page : parsed.pages) {
        for (const std::uint32_t pos : page.sites) {
            const auto it = parsed.site_to_group.find(pos);
            if (it == parsed.site_to_group.end() || it->second != page.id) {
                *why += "pages[" + std::to_string(page.id) + "].sites 里的 " + std::to_string(pos) +
                        " 与 siteToGroup 对不上";
                return false;
            }
        }
    }

    *out = std::move(parsed);
    return true;
}

}  // namespace

// 懒加载：只有 manifest 名单里的脚本才会被拼路径；解析失败 ⇒ 整份索引不可用（⛔ 不半可用）。
const ScriptIndex* PluginPatchIndex::Impl::load(const std::string& script) {
    if (!available) return nullptr;
    if (scripts.find(script) == scripts.end()) return nullptr;  // 不在名单：无错误
    const auto cached = cache.find(script);
    if (cached != cache.end()) return cached->second.get();

    const fs::path file = dir / (script + ".json");
    const std::string file_utf8 = pathToUtf8(file);
    std::string text;
    std::string why;
    if (!readWholeFile(file, kMaxScriptBytes, &text, &why)) {
        fail(file_utf8 + ": " + why + "（manifest 列了它，索引不完整）");
        return nullptr;
    }
    json doc;
    try {
        doc = json::parse(text);
    } catch (const json::parse_error& e) {
        fail(file_utf8 + ": JSON 解析失败（byte " + std::to_string(e.byte) + "）：" + e.what());
        return nullptr;
    } catch (const std::exception& e) {
        fail(file_utf8 + ": JSON 解析失败：" + e.what());
        return nullptr;
    }
    auto parsed = std::make_unique<ScriptIndex>();
    if (!parseScriptIndex(doc, script, file_utf8, parsed.get(), &why)) {
        fail(why);
        return nullptr;
    }
    const ScriptIndex* out = parsed.get();
    cache.emplace(script, std::move(parsed));
    return out;
}

bool PluginPatchIndex::lookup(const std::string& script, std::uint32_t pos, lift::PatchLookup* out) {
    if (!available()) return false;
    const ScriptIndex* index = impl_->load(script);
    if (index == nullptr) return false;
    const auto hit = index->site_to_group.find(pos);
    if (hit == index->site_to_group.end()) return false;
    if (hit->second >= index->pages.size()) return false;  // 理论不可达（parse 已校验）
    if (out != nullptr) {
        out->group_id = hit->second;
        // ★ 物理页号不在索引 schema 里；`pages[].id` 是 group 序（= 下标）⇒ page 与 group_id 同值。
        out->page = index->pages[hit->second].id;
    }
    return true;
}

bool PluginPatchIndex::group(const std::string& script, std::uint32_t id, lift::PatchGroup* out) {
    if (!available()) return false;
    const ScriptIndex* index = impl_->load(script);
    if (index == nullptr) return false;
    if (id >= index->pages.size()) return false;
    if (out != nullptr) {
        const Page& page = index->pages[id];
        out->id = page.id;
        out->japanese = page.japanese;
        out->furigana = page.furigana;
        out->tokens = page.tokens;
        out->font = page.font;
        out->sites = page.sites;
    }
    return true;
}

bool PluginPatchIndex::advLayout(lift::PatchAdvLayout* out) const {
    if (!available() || !impl_->layout.valid) return false;
    if (out != nullptr) *out = impl_->layout;
    return true;
}

}  // namespace lift::plugin
